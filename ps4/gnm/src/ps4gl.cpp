// PS4GL_GNM: OpenGL ES-подобный драйвер для PS4 прямо на GNM, без SDK Sony.
//
// Функции glXxx складывают состояние, а при рисовании пишут команды видеокарте (PM4)
// в буфер кадра. Кадр целиком отправляется в ps4glSwapBuffers. Шейдеры заранее собраны
// на ПК (tools/shadersbC.py) и приходят через glShaderBinary.
//
// Лицензия: MIT (см. LICENSE).
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/GnmDriver.h>
#include <orbis/SystemService.h>
#include <algorithm>
#include <iterator>
#include <map>
#include <deque>
#include <vector>
#include <string>
#include "ps4gl.h"
#include "gen/ps4gl_fetch.h"
#include "gen/ps4gl_builtin_shaders.h"

// ---- журнал ----
static Ps4glLogFn s_logFn;
void ps4glSetLogCallback( Ps4glLogFn fn ) { s_logFn = fn; }
void ps4glLog( const char *fmt, ... )
{
	char line[512];
	va_list ap;
	va_start( ap, fmt );
	vsnprintf( line, sizeof( line ), fmt, ap );
	va_end( ap );
	if ( s_logFn ) { s_logFn( line ); return; }
	static bool s_started;
	if ( !s_started ) { mkdir( "/data/ps4gl", 0777 ); unlink( "/data/ps4gl/log.txt" ); s_started = true; }
	FILE *f = fopen( "/data/ps4gl/log.txt", "a" );
	if ( f ) { fprintf( f, "%s\n", line ); fclose( f ); }
}

// ---- числа OpenGL ES 3, которых нет в gl2.h ----
#define GL_ALREADY_SIGNALED_ 0x911A
#define GL_SIGNALED_ 0x9119
#define GL_SYNC_STATUS_ 0x9114
#define GL_FRAMEBUFFER_BINDING_ 0x8CA6
#define GL_MAX_SAMPLES_ 0x8D57
#define GL_MAX_DRAW_BUFFERS_ 0x8824
#define GL_MAX_COLOR_ATTACHMENTS_ 0x8CDF
#define GL_NUM_EXTENSIONS_ 0x821D
#define GL_MAJOR_VERSION_ 0x821B
#define GL_MINOR_VERSION_ 0x821C
#define GL_MAX_3D_TEXTURE_SIZE_ 0x8073
#define GL_MAX_ARRAY_TEXTURE_LAYERS_ 0x88FF

// ---- glGetError: хранится первая ошибка, пока программа её не прочитает ----
static GLenum s_glError = GL_NO_ERROR;
static void GlError( GLenum e ) { if ( s_glError == GL_NO_ERROR ) s_glError = e; }

static const int SCREEN_W = 1920, SCREEN_H = 1080;

// =====================================================================
// Устройство: VideoOut, прямая память, буфер команд, показ кадра
// =====================================================================
static int s_video = -1;
static OrbisKernelEqueue s_flipQueue;
static uint8_t *s_pool, *s_poolEnd;					// прямая память видеокарты (пул)
static uint32_t *s_fb[3];								// кадры на экран (BGRA, линейные): тройная буферизация
static int s_fbIdx;										// в какой из трёх рисуем этот кадр
static int s_flipsPending;								// отправлено на показ, но ещё не показано
static uint32_t s_ctxShadow[0x400];
static uint8_t s_ctxValid[0x400];
static uint32_t *s_dcb[2];								// буферы команд
static const size_t DCB_BYTES = 4u << 20;
static uint32_t *s_cmd;									// куда пишем команды текущего кадра
static uint32_t *s_cmdStart;							// начало ещё не отправленной части кадра
static volatile uint32_t *s_frameDone; // One end-of-pipe completion word per command/upload slot.
static int s_back;										// какой кадр сейчас рисуем
static int s_frame;
static bool s_clearedBackThisFrame;
static uint32_t s_lastClearBGRA = 0xFF000000u;
static bool s_noMips;		// /data/ps4gl/nomips.txt: sample level 0 only (if mips look wrong on hardware)

// ---- данные рисований на кадр (константы, таблицы V#, вершины переноса) ----
// Two arenas, one per frame in flight (s_back), like the command buffers: a frame's
// arena is reused only after the GPU signalled the end of that frame (s_frameDone).
static uint8_t *s_upload[2];
static const size_t UPLOAD_BYTES = 48u << 20;
// how much of the arena and of the command buffer a frame may use before it is split:
// all of it, except in the host test (PS4GL_HOSTCHECK: PS4GL_SPLIT_KB=n, to make
// the frame split happen all the time)
static size_t s_uploadLimit = UPLOAD_BYTES, s_cmdLimitDwords = DCB_BYTES / 4;
static size_t s_uploadOff;
static bool s_uploadFull;								// an Upload failed since this was cleared

// this frame so far (for the stats line and the frame split)
static int s_frameDraws, s_frameSplits;
static size_t s_frameCmdBytes, s_frameUploadBytes;		// parts already submitted by a split
static bool FrameRoom( size_t dwords, size_t bytes );

// ---- распределитель видеопамяти: свободные куски по адресу, первый подходящий ----
static std::map<uintptr_t, size_t> s_free;				// начало -> размер
static size_t s_gpuUsed, s_gpuPeak;
struct PendingFree { void *p; size_t size; int frame; };
static std::vector<PendingFree> s_pendingFree;			// освободить, когда видеокарта закончит кадр

// свободные куски: по адресу (для слияния) и по размеру (быстрый поиск)
static std::multimap<size_t, uintptr_t> s_freeBySize;
static void FreeInsert( uintptr_t p, size_t n ) { s_free[p] = n; s_freeBySize.insert( { n, p } ); }
static void FreeErase( std::map<uintptr_t, size_t>::iterator it )
{
	auto r = s_freeBySize.equal_range( it->second );
	for ( auto j = r.first; j != r.second; ++j ) if ( j->second == it->first ) { s_freeBySize.erase( j ); break; }
	s_free.erase( it );
}

static void *GpuAlloc( size_t bytes, size_t align )
{
	if ( align < 256 ) align = 256;
	bytes = ( bytes + 255 ) & ~(size_t)255;
	// самый маленький подходящий кусок (с запасом на выравнивание — проверяем несколько)
	for ( auto j = s_freeBySize.lower_bound( bytes ); j != s_freeBySize.end(); ++j )
	{
		uintptr_t start = j->second, end = start + j->first;
		uintptr_t p = ( start + align - 1 ) & ~(uintptr_t)( align - 1 );
		if ( p + bytes > end ) continue;
		FreeErase( s_free.find( start ) );
		if ( p > start ) FreeInsert( start, p - start );
		if ( p + bytes < end ) FreeInsert( p + bytes, end - ( p + bytes ) );
		s_gpuUsed += bytes;
		if ( s_gpuUsed > s_gpuPeak ) s_gpuPeak = s_gpuUsed;
		return (void *)p;
	}
	GlError( GL_OUT_OF_MEMORY );
	ps4glLog( "ps4gl: out of video memory (asked %llu bytes, used %llu MiB)", (unsigned long long)bytes,
	              (unsigned long long)( s_gpuUsed >> 20 ) );
	return NULL;
}

static void GpuFree( void *ptr, size_t bytes )
{
	if ( !ptr ) return;
	bytes = ( bytes + 255 ) & ~(size_t)255;
	uintptr_t p = (uintptr_t)ptr;
	s_gpuUsed -= bytes;
	auto next = s_free.lower_bound( p );
	if ( next != s_free.end() && next->first == p + bytes ) { bytes += next->second; auto n2 = std::next( next ); FreeErase( next ); next = n2; }
	if ( next != s_free.begin() )
	{
		auto prev = std::prev( next );
		if ( prev->first + prev->second == p ) { uintptr_t ps = prev->first; size_t pn = prev->second; FreeErase( prev ); FreeInsert( ps, pn + bytes ); return; }
	}
	FreeInsert( p, bytes );
}

static int s_frameNo;									// номер кадра (растёт на каждом показе)
// Видеокарта могла ещё не выполнить команды текущего кадра — освободим после показа.
static void GpuFreeLater( void *p, size_t bytes ) { if ( p ) s_pendingFree.push_back( { p, bytes, s_frameNo } ); }

static void *PoolAlloc( size_t bytes, size_t align ) { return GpuAlloc( bytes, align ); }

static inline uint32_t Pkt3( uint32_t op, uint32_t body ) { return 0xC0000000u | ( ( body - 1 ) << 16 ) | ( op << 8 ); }
static void DrawInit();
static void DrawFrameReset();
static void FlushCaches();
static int s_frameDrawsFb0;

// DMA_DATA: заполнить память числом (до 2 МБ за пакет)
static void DmaFill( void *dst, uint32_t value, size_t bytes )
{
	for ( size_t o = 0; o < bytes; o += 1024 * 1024 )
	{
		uint32_t n = (uint32_t)( bytes - o < 1024 * 1024 ? bytes - o : 1024 * 1024 );
		uint64_t a = (uint64_t)(uintptr_t)( (char *)dst + o );
		*s_cmd++ = 0xC0055000u;
		*s_cmd++ = ( 1u << 31 ) | ( 2u << 29 );
		*s_cmd++ = value;
		*s_cmd++ = 0;
		*s_cmd++ = (uint32_t)a;
		*s_cmd++ = (uint32_t)( a >> 32 );
		*s_cmd++ = n & 0x1FFFFF;
	}
}

static void BeginFrameCommands()
{
	// всё, что освободили до прошлого показа, видеокарта уже отработала
	size_t keep = 0;
	for ( size_t i = 0; i < s_pendingFree.size(); i++ )
		if ( s_pendingFree[i].frame < s_frameNo - 1 ) GpuFree( s_pendingFree[i].p, s_pendingFree[i].size );
		else s_pendingFree[keep++] = s_pendingFree[i];
	s_pendingFree.resize( keep );
	s_cmd = s_cmdStart = s_dcb[s_back];
	s_cmd += sceGnmDrawInitDefaultHardwareState350( s_cmd, 256 );
	DrawFrameReset();
	s_frameDraws = s_frameSplits = 0;
	s_frameCmdBytes = s_frameUploadBytes = 0;
	memset( s_ctxValid, 0, sizeof( s_ctxValid ) );
	s_clearedBackThisFrame = false;
}

static void *s_screenDepth;								// буфер глубины экрана (FBO 0), Z32F

// Суперсэмплинг: FBO 0 рисуется в буфер 3840x2160, а при показе сжимается до 1080p.
// Ровно вдвое по каждой стороне: линейный фильтр в центре пикселя экрана попадает точно
// между четырьмя пикселями буфера и даёт их среднее. Программа по-прежнему видит 1920x1080.
static int s_ssScale = 1, s_ssWanted = 1;				// сейчас и со следующего кадра
static void *s_ssColor, *s_ssDepth;
static void ResolveSupersampling();

void ps4glSetSupersampling( int scale ) { s_ssWanted = scale == 2 ? 2 : 1; }
int ps4glGetSupersampling( void ) { return s_ssScale; }
int ps4glIsProMode( void ) { return sceKernelIsNeoMode() ? 1 : 0; }

// меняем только между кадрами: внутри кадра все рисования идут в одну цель
static void ApplySupersampling()
{
	if ( s_ssWanted == s_ssScale )
		return;
	if ( s_ssWanted > 1 && !s_ssColor )
	{
		const size_t bytes = (size_t)SCREEN_W * s_ssWanted * SCREEN_H * s_ssWanted * 4;
		void *color = GpuAlloc( bytes, 0x10000 ), *depth = color ? GpuAlloc( bytes, 0x10000 ) : NULL;
		if ( !depth )
		{
			GpuFree( color, bytes );
			s_ssWanted = 1;
			ps4glLog( "ps4gl: not enough video memory for supersampling" );
			return;
		}
		s_ssColor = color;
		s_ssDepth = depth;
	}
	s_ssScale = s_ssWanted;
	ps4glLog( "ps4gl: rendering at %dx%d", SCREEN_W * s_ssScale, SCREEN_H * s_ssScale );
}

int ps4glInit( size_t videoPoolBytes )
{
	if ( s_video >= 0 )
		return 1;
	sceSystemServiceHideSplashScreen();
	s_video = sceVideoOutOpen( ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0 );
	if ( s_video < 0 )
	{
		ps4glLog( "ps4gl: sceVideoOutOpen failed: %x", s_video );
		return 0;
	}
	sceKernelCreateEqueue( &s_flipQueue, "ps4gl flip" );
	sceVideoOutAddFlipEvent( s_flipQueue, s_video, 0 );

	// пул прямой памяти для видеокарты: кадры, буферы, шейдеры, текстуры, цели рендера
	const size_t align = 0x200000;
	size_t poolBytes = videoPoolBytes ? videoPoolBytes : (size_t)1 << 30;
	poolBytes = ( poolBytes + align - 1 ) & ~( align - 1 );
	off_t off = 0;
	int ra = sceKernelAllocateDirectMemory( 0, sceKernelGetDirectMemorySize(), poolBytes, align, 3, &off );
	void *mem = NULL;
	int rm = ra < 0 ? -1 : sceKernelMapDirectMemory( &mem, poolBytes, 0x33, 0, off, align );
	if ( !mem )
	{
		ps4glLog( "ps4gl: no video memory (%llu MiB): allocate %x, map %x", (unsigned long long)( poolBytes >> 20 ), ra, rm );
		return 0;
	}
	s_pool = (uint8_t *)mem;
	s_poolEnd = s_pool + poolBytes;
	FreeInsert( (uintptr_t)s_pool, poolBytes );

	const size_t fbBytes = (size_t)SCREEN_W * SCREEN_H * 4;
	for ( int i = 0; i < 3; i++ )
	{
		s_fb[i] = (uint32_t *)PoolAlloc( fbBytes, 0x10000 );
		memset( s_fb[i], 0, fbBytes );
	}
	s_screenDepth = PoolAlloc( fbBytes, 0x10000 );
	for ( int i = 0; i < 2; i++ ) s_dcb[i] = (uint32_t *)PoolAlloc( DCB_BYTES, 0x1000 );
	OrbisVideoOutBufferAttribute attr;
	sceVideoOutSetBufferAttribute( &attr, 0x80000000, 1, 0, SCREEN_W, SCREEN_H, SCREEN_W );
	int rr = sceVideoOutRegisterBuffers( s_video, 0, (void **)s_fb, 3, &attr );
	sceVideoOutSetFlipRate( s_video, 0 );
	ps4glLog( "ps4gl: started, video pool %llu MiB, display buffers registered: %d", (unsigned long long)( poolBytes >> 20 ), rr );
	ps4glLog( "ps4gl: PS4 Pro mode: %s", ps4glIsProMode() ? "on" : "off" );
	s_frameDone = (volatile uint32_t *)PoolAlloc( 256, 256 );
	if ( !s_frameDone ) return 0;
	s_frameDone[0] = s_frameDone[1] = 1;
	{
		// The mip layout (linear aligned, as shadPS4 computes it) was never checked on a
		// console: this file turns mip sampling off without a rebuild.
		struct stat st;
		s_noMips = stat( "/data/ps4gl/nomips.txt", &st ) == 0;
		ps4glLog( "ps4gl: mipmaps %s", s_noMips ? "OFF (/data/ps4gl/nomips.txt)" : "on (RGBA8, power of two, >= 64 wide; /data/ps4gl/nomips.txt turns them off)" );
	}
	s_back = 0; s_fbIdx = 0; s_flipsPending = 0;
	ps4glLog( "ps4gl: init: draw resources" );
	DrawInit();
	ps4glLog( "ps4gl: init: draw resources ready (upload %p %p)", s_upload[0], s_upload[1] );
	ApplySupersampling();
	ps4glLog( "ps4gl: init: first command buffer (sceGnmDrawInitDefaultHardwareState350)" );
	BeginFrameCommands();
	ps4glLog( "ps4gl: init: done, %d dwords of hardware state", (int)( s_cmd - s_dcb[s_back] ) );
	return 1;
}

// One log line every 600 frames (~10 s): what frames cost and how full things are.
// "split" counts frames that ran out of command or upload space (each a CPU stall).
static int s_lastFrameDraws[2];
static size_t s_textureCount;
static void FrameStats()
{
	static int n, maxDraws, splitFrames, splits;
	static size_t maxCmd, maxUp, sumDraws;
	const size_t cmd = s_frameCmdBytes + (size_t)( s_cmd - s_dcb[s_back] ) * 4;
	const size_t up = s_frameUploadBytes + s_uploadOff;
	s_lastFrameDraws[s_back] = s_frameDraws;
	n++;
	sumDraws += (size_t)s_frameDraws;
	if ( s_frameDraws > maxDraws ) maxDraws = s_frameDraws;
	if ( cmd > maxCmd ) maxCmd = cmd;
	if ( up > maxUp ) maxUp = up;
	if ( s_frameSplits ) { splitFrames++; splits += s_frameSplits; }
	if ( n < 600 && s_frame > 1 ) return;
	ps4glLog( "ps4gl: stats frame %d: draws avg %d max %d, commands max %llu/%llu KiB, uploads max %llu/%llu KiB, "
	          "split frames %d (%d splits), video memory %llu MiB used, peak %llu of %llu MiB, %llu textures",
	          s_frame, n ? (int)( sumDraws / n ) : 0, maxDraws,
	          (unsigned long long)( maxCmd >> 10 ), (unsigned long long)( DCB_BYTES >> 10 ),
	          (unsigned long long)( maxUp >> 10 ), (unsigned long long)( UPLOAD_BYTES >> 10 ),
	          splitFrames, splits, (unsigned long long)( s_gpuUsed >> 20 ), (unsigned long long)( s_gpuPeak >> 20 ),
	          (unsigned long long)( ( s_poolEnd - s_pool ) >> 20 ), (unsigned long long)s_textureCount );
	n = maxDraws = splitFrames = splits = 0;
	maxCmd = maxUp = sumDraws = 0;
}

void ps4glSwapBuffers( void )
{
	if ( s_video < 0 )
		return;
	FlushCaches();
	// в этот кадр ничего не рисовали: иначе на экран попал бы один из старых кадров
	if ( !s_clearedBackThisFrame && !s_frameDrawsFb0 )
		DmaFill( s_fb[s_fbIdx], s_lastClearBGRA, (size_t)SCREEN_W * SCREEN_H * 4 );
	else if ( s_ssScale > 1 && FrameRoom( 600, 4096 ) )
		ResolveSupersampling();
	FrameStats();
	s_frameDrawsFb0 = 0;
	// заготовка для показа: последние 64 слова — NOP с меткой PrepareFlip,
	// без неё sceGnmSubmitAndFlipCommandBuffers возвращает ошибку
	uint64_t label = (uintptr_t)&s_frameDone[s_back];
	s_frameDone[s_back] = 0;
	*s_cmd++ = Pkt3( 0x47, 5 );
	*s_cmd++ = 0x28u | ( 5u << 8 );
	*s_cmd++ = (uint32_t)label;
	*s_cmd++ = (uint32_t)( label >> 32 ) | ( 1u << 29 );
	*s_cmd++ = 1;
	*s_cmd++ = 0;
	s_cmd[0] = 0xC03E1000u;
	s_cmd[1] = 0x68750777u;
	for ( int k = 2; k < 64; k++ ) s_cmd[k] = 0;
	s_cmd += 64;
	__sync_synchronize();
	void *addrs[1] = { s_cmdStart };
	uint32_t sizes[1] = { (uint32_t)( ( s_cmd - s_cmdStart ) * 4 ) };
	int rs = sceGnmSubmitAndFlipCommandBuffers( 1, addrs, sizes, NULL, NULL, s_video, s_fbIdx, ORBIS_VIDEO_OUT_FLIP_VSYNC, s_frame );
	sceGnmSubmitDone();
	if ( rs != 0 )
	{
		s_frameDone[s_back] = 1; // This submission was rejected.
		static int s_said;
		if ( s_said++ < 10 ) ps4glLog( "ps4gl: frame %d: submit failed: %x", s_frame, rs );
	}
	// внахлёст: пока видеокарта рисует этот кадр, процессор считает следующий —
	// ждём показа только предыдущего (в очереди на показ не больше одного кадра)
	s_flipsPending++;
	while ( s_flipsPending > 1 )
	{
		OrbisKernelEvent ev;
		int n = 0;
		uint32_t timeout = 500000;
		int rw = sceKernelWaitEqueue( s_flipQueue, &ev, 1, &n, &timeout );
		if ( rw < 0 || n <= 0 ) { s_flipsPending = 0; break; }	// не дождались (зависание?) — не копим
		s_flipsPending--;
	}
	s_frame++;
	s_frameNo = s_frame;
	s_back ^= 1;
	// the GPU must be done with the frame that used this slot (its command buffer and
	// upload arena are reused now). A GPU hang shows up here: say so in the log.
	for ( uint64_t waited = 0, nextSay = 2000000; !s_frameDone[s_back]; waited += 100 )
	{
		if ( waited >= nextSay )
		{
			ps4glLog( "ps4gl: GPU hang? frame %d not finished after %llu s (%d draws in it)", s_frame - 2,
			          (unsigned long long)( waited / 1000000 ), s_lastFrameDraws[s_back] );
			nextSay += 10000000;
		}
		sceKernelUsleep( 100 );
	}
	s_fbIdx = ( s_fbIdx + 1 ) % 3;
	ApplySupersampling();
	BeginFrameCommands();
}

// =====================================================================
// Объекты GL
// =====================================================================
static GLuint s_nextName = 1;
static GLuint NewName() { return s_nextName++; }

// ---- буферы: данные — в видеопамяти. Кадр выполняется целиком при показе,
// поэтому если буфер уже нужен рисованию этого кадра, а программа его меняет —
// берём новую память (копию), старую освобождаем после показа.
struct Buffer { void *data = NULL; size_t size = 0; int usedFrame = -1; bool deleted = false; };
// Buffer names index s_buffers. Deleted names are reused (oldest first, once
// enough have piled up): a game that streams models makes and deletes buffers
// all the time, and a fixed table of never-reused names ran out after 65535
// buffers in total (glGenBuffers gave 0 and the game drew from address 0).
static std::vector<Buffer> s_buffers( 1 );
static std::deque<GLuint> s_freeBufferNames;
static Buffer *FindBuffer( GLuint name ) { return name && name < s_buffers.size() ? &s_buffers[name] : NULL; }

static bool BufferRealloc( Buffer *b, size_t size, bool keepData )
{
	void *nd = GpuAlloc( size ? size : 4, 256 );
	if ( !nd ) return false;
	if ( keepData && b->data ) memcpy( nd, b->data, size < b->size ? size : b->size );
	if ( b->data ) GpuFreeLater( b->data, b->size ? b->size : 4 );
	b->data = nd;
	b->size = size;
	b->usedFrame = -1;
	return true;
}

// перед записью на CPU: если буфер уже в рисовании этого кадра — работаем с копией
static bool BufferBeforeWrite( Buffer *b )
{
	if ( b->data && b->usedFrame >= 0 && b->usedFrame >= s_frameNo - 1 )
		return BufferRealloc( b, b->size, true );
	return true;
}
static GLuint s_boundBuffer[8];
static bool BufferTargetOk( GLenum target )
{
	switch ( target )
	{
	case GL_ARRAY_BUFFER: case GL_ELEMENT_ARRAY_BUFFER: case 0x88EB: case 0x88EC:
	case 0x8F36: case 0x8F37: case 0x8A11: case 0x8C8E: return true;
	}
	return false;
}
static int BufferSlot( GLenum target )
{
	switch ( target )
	{
	case GL_ARRAY_BUFFER: return 0;
	case GL_ELEMENT_ARRAY_BUFFER: return 1;
	case 0x88EB: return 2;		// PIXEL_PACK
	case 0x88EC: return 3;		// PIXEL_UNPACK
	case 0x8F36: return 4;		// COPY_READ
	case 0x8F37: return 5;		// COPY_WRITE
	case 0x8A11: return 6;		// UNIFORM
	default: return 7;
	}
}

static GLuint s_drawFbo, s_readFbo;
static bool s_fbChanged = true;	// цель сменилась: перед следующим рисованием сбросить кэши (то, что
								// нарисовали в прошлую цель, иначе читается как текстура наполовину старым —
								// рваные полосы bloom: уменьшенная картинка из кэша цвета не дошла до памяти)
static GLfloat s_clearColor[4];
static GLint s_viewport[4] = { 0, 0, SCREEN_W, SCREEN_H };
static GLboolean s_enabled[65536];
static int CapSlot( GLenum cap ) { return (int)cap; }

// =====================================================================
// Шейдеры и программы: .sb из tools/shadersbC.py (разбор как в tools/sbformat.py)
// =====================================================================
struct UniformElem { std::string name; int off; int size; int count; };
struct SamplerDecl { std::string name; int index; };
struct Shader
{
	GLenum type = 0;
	bool valid = false;
	void *code = NULL;			// машинный код в видеопамяти (адрес кратен 256)
	size_t codeBytes = 0;
	uint32_t crc = 0;			// FNV-1a кода (tools: найти файл .sb по отпечатку)
	uint32_t hdr[64] = {};		// заголовок Shdr: [4] RSRC1, [5] RSRC2, VS [6] VS_OUT_CONFIG, PS [7] COL_FORMAT…
	int hdrDw = 0;
	std::vector<uint32_t> slots;	// {тип, номер в API, регистр (>=16 — расширенная таблица), доп.}
	int cbSize = 0;
	std::vector<UniformElem> elems;
	std::vector<SamplerDecl> samplers;
	std::vector<std::string> ins, outs;	// у VS outs — без gl_Position
};
static std::map<GLuint, Shader *> s_shaders;

struct ProgUniform { std::string name; int vsOff, psOff, size; int sampler; };	// sampler >= 0 — номер текстуры PS
struct Program
{
	GLuint vs = 0, ps = 0;
	bool linked = false;
	std::map<std::string, GLuint> attribLoc;	// glBindAttribLocation
	int vsAttribLoc[16];						// вход VS k -> номер массива вершин
	int nAttribs = 0;
	int psInputParam[32];						// вход PS k -> параметр VS
	int nPsInputs = 0;
	std::vector<ProgUniform> uniforms;
	std::vector<uint8_t> vsCB, psCB;			// «тень» буферов констант (копируется в кадр при рисовании)
	int samplerUnit[16];
};
static std::map<GLuint, Program *> s_programs;
static GLuint s_curProgram;

static inline uint32_t RdU32( const uint8_t *p ) { uint32_t v; memcpy( &v, p, 4 ); return v; }
static std::string RdStr( const uint8_t *p, const uint8_t *end )
{
	const uint8_t *e = p;
	while ( e < end && *e ) e++;
	return std::string( (const char *)p, e - p );
}

// Разобрать блок glShaderBinary (формат 0): u32 0xE891BC71, 100, 1, len(src), src, u32 len(prog), 0xBEEF0400, prog
static bool ParseSb( Shader *sh, const uint8_t *b, size_t n )
{
	size_t at = 0;
	while ( at + 4 <= n && RdU32( b + at ) != 0xE891BC71u ) at += 4;
	if ( at + 16 > n ) return false;
	b += at; n -= at;
	uint32_t srcLen = RdU32( b + 12 );
	if ( 24 + srcLen > n || RdU32( b + 20 + srcLen ) != 0xBEEF0400u ) return false;
	const uint8_t *prog = b + 24 + srcLen;
	size_t progLen = RdU32( b + 16 + srcLen );
	// в поле длины засчитан и 4-байтный тег 0xBEEF0400 — программа на 4 байта короче
	// (tools/sbformat.py режет срезом и этого не замечает); берём, сколько есть
	if ( 24 + srcLen + progLen > n ) progLen = n - ( 24 + srcLen );
	const uint8_t *progEnd = prog + progLen;
	uint32_t gsize = RdU32( prog + 12 );
	const uint8_t *g = prog + 32;
	if ( memcmp( g, "Shdr", 4 ) ) return false;
	int hdrDw = g[9];
	if ( hdrDw > 64 ) return false;
	sh->hdrDw = hdrDw;
	for ( int i = 0; i < hdrDw; i++ ) sh->hdr[i] = RdU32( g + 16 + i * 4 );
	size_t codeAt = 16 + hdrDw * 4;
	size_t shaderSize = sh->hdr[0] & 0x7FFFFF;
	size_t infoAt = codeAt + shaderSize - 28;
	if ( infoAt + 28 > gsize || memcmp( g + infoAt, "OrbShdr", 7 ) ) return false;
	size_t length = RdU32( g + infoAt + 8 ) >> 8;
	int chunkBase = g[infoAt + 12], nslots = g[infoAt + 13];
	size_t slotsAt = infoAt - ( chunkBase + nslots ) * 4;
	sh->slots.clear();
	for ( int i = 0; i < nslots; i++ ) sh->slots.push_back( RdU32( g + slotsAt + i * 4 ) );
	// код без первой инструкции (s_mov_b32 vcc_hi, K)
	sh->codeBytes = length - 8;
	sh->code = GpuAlloc( sh->codeBytes + 256, 256 );
	if ( !sh->code ) return false;
	memcpy( sh->code, g + codeAt + 8, sh->codeBytes );
	{
		uint32_t h = 2166136261u;
		const uint8_t *c = g + codeAt + 8;
		for ( size_t i = 0; i < sh->codeBytes; i++ ) { h ^= c[i]; h *= 16777619u; }
		sh->crc = h;
	}
	// описание: буферы, константы, элементы, входы, выходы
	const uint8_t *m = g + gsize;
	uint32_t nbuf = RdU32( m ), ncon = RdU32( m + 4 ), nel = RdU32( m + 8 );
	int nin = m[16], nout = m[17];
	size_t o = 28;
	for ( uint32_t i = 0; i < nbuf; i++, o += 24 )
	{
		std::string name = RdStr( m + o + 20 + RdU32( m + o + 20 ), progEnd );
		if ( name == "__GLOBAL_CB__" ) sh->cbSize = (int)RdU32( m + o + 4 );
		else sh->samplers.push_back( { name, (int)RdU32( m + o ) } );
	}
	o += ncon * 32;
	for ( uint32_t i = 0; i < nel; i++, o += 36 )
	{
		UniformElem e;
		e.name = RdStr( m + o + 28 + RdU32( m + o + 28 ), progEnd );
		e.off = (int)RdU32( m + o + 4 );
		e.size = (int)RdU32( m + o + 8 );
		e.count = (int)RdU32( m + o + 12 );
		sh->elems.push_back( e );
	}
	for ( int i = 0; i < nin; i++, o += 16 ) sh->ins.push_back( RdStr( m + o + 8 + RdU32( m + o + 8 ), progEnd ) );
	for ( int i = 0; i < nout; i++, o += 16 )
	{
		std::string name = RdStr( m + o + 8 + RdU32( m + o + 8 ), progEnd );
		if ( name != "gl_Position" && name != "gl_FragColor" ) sh->outs.push_back( name );
	}
	return true;
}

static void ShaderFree( Shader *sh )
{
	if ( sh && sh->code ) GpuFreeLater( sh->code, sh->codeBytes + 256 );
	delete sh;
}

static bool LinkProgram( GLuint id, Program *p )
{
	p->linked = false;
	p->uniforms.clear();
	Shader *vs = s_shaders.count( p->vs ) ? s_shaders[p->vs] : NULL;
	Shader *ps = s_shaders.count( p->ps ) ? s_shaders[p->ps] : NULL;
	if ( !vs || !ps || !vs->valid || !ps->valid ) return false;
	// атрибуты: вход VS k (по имени) -> номер массива вершин из glBindAttribLocation
	p->nAttribs = (int)vs->ins.size();
	if ( p->nAttribs > 16 ) return false;
	for ( int k = 0; k < p->nAttribs; k++ )
	{
		auto it = p->attribLoc.find( vs->ins[k] );
		p->vsAttribLoc[k] = it != p->attribLoc.end() ? (int)it->second : k;
	}
	// входы PS -> параметры VS по именам
	p->nPsInputs = (int)ps->ins.size();
	for ( int k = 0; k < p->nPsInputs && k < 32; k++ )
	{
		p->psInputParam[k] = -1;
		for ( size_t j = 0; j < vs->outs.size(); j++ )
			if ( vs->outs[j] == ps->ins[k] ) { p->psInputParam[k] = (int)j; break; }
		if ( p->psInputParam[k] < 0 )
		{
			static int s_said;
			if ( s_said++ < 10 ) ps4glLog( "ps4gl: program %u: pixel shader input \"%s\" is missing in the vertex shader", id, ps->ins[k].c_str() );
			p->psInputParam[k] = 0;
		}
	}
	// uniform: общий список по именам, у каждого — место в константах VS и/или PS
	auto add = [&]( const UniformElem &e, bool isVs ) {
		for ( auto &u : p->uniforms )
			if ( u.name == e.name ) { ( isVs ? u.vsOff : u.psOff ) = e.off; if ( e.size > u.size ) u.size = e.size; return; }
		ProgUniform u = { e.name, isVs ? e.off : -1, isVs ? -1 : e.off, e.size, -1 };
		p->uniforms.push_back( u );
	};
	for ( auto &e : vs->elems ) add( e, true );
	for ( auto &e : ps->elems ) add( e, false );
	for ( auto &sd : ps->samplers )
	{
		ProgUniform u = { sd.name, -1, -1, 0, sd.index };
		p->uniforms.push_back( u );
	}
	p->vsCB.assign( vs->cbSize > 0 ? vs->cbSize : 16, 0 );
	p->psCB.assign( ps->cbSize > 0 ? ps->cbSize : 16, 0 );
	for ( int i = 0; i < 16; i++ ) p->samplerUnit[i] = i;
	p->linked = true;
	return true;
}

static Program *CurProgram() { return s_programs.count( s_curProgram ) ? s_programs[s_curProgram] : NULL; }

// запись значения uniform: location = номер_в_списке * 1024 + индекс_в_массиве
static void UniformWrite( GLint loc, const void *data, size_t bytes, bool scalarInt, GLint ival )
{
	Program *p = CurProgram();
	if ( !p ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( loc < 0 ) return;				// -1 по правилам GL молча пропускается
	size_t i = (size_t)loc >> 10, idx = (size_t)loc & 1023;
	if ( i >= p->uniforms.size() ) { GlError( GL_INVALID_OPERATION ); return; }
	ProgUniform &u = p->uniforms[i];
	if ( u.sampler >= 0 )
	{
		if ( scalarInt && u.sampler < 16 ) p->samplerUnit[u.sampler] = ival;
		return;
	}
	auto put = [&]( std::vector<uint8_t> &cb, int off ) {
		if ( off < 0 ) return;
		size_t at = (size_t)off + idx * 16, lim = (size_t)off + (size_t)u.size;
		if ( at >= lim || at >= cb.size() ) return;
		size_t n = bytes;
		if ( at + n > lim ) n = lim - at;
		if ( at + n > cb.size() ) n = cb.size() - at;
		memcpy( &cb[at], data, n );
	};
	put( p->vsCB, u.vsOff );
	put( p->psCB, u.psOff );
}

// =====================================================================
// Текстуры, FBO, состояние, рисование, перенос кадра
// =====================================================================
static inline uint32_t F2U( float f ) { uint32_t u; memcpy( &u, &f, 4 ); return u; }
// «тень» регистров контекста (0xA000..0xA3FF): каждая смена контекстного регистра
// заставляет видеокарту заводить новый контекст (их 8) и ждать старые рисования —
// поэтому пишем только то, что изменилось. Сбрасывается в начале кадра
// (InitDefaultHardwareState всё переставляет).
static void SetRegs( uint32_t op, uint32_t base, uint32_t reg, const uint32_t *v, uint32_t n )
{
	if ( op == 0x69 && reg >= 0xA000 && reg + n <= 0xA400 )
	{
		uint32_t r0 = reg - 0xA000, i = 0;
		while ( i < n && s_ctxValid[r0 + i] && s_ctxShadow[r0 + i] == v[i] ) i++;
		if ( i == n ) return;										// всё уже так
		for ( uint32_t k = 0; k < n; k++ ) { s_ctxShadow[r0 + k] = v[k]; s_ctxValid[r0 + k] = 1; }
	}
	*s_cmd++ = Pkt3( op, n + 1 );
	*s_cmd++ = reg - base;
	for ( uint32_t i = 0; i < n; i++ ) *s_cmd++ = v[i];
}
static void Ctx( uint32_t reg, uint32_t v ) { SetRegs( 0x69, 0xA000, reg, &v, 1 ); }
static void Uc( uint32_t reg, uint32_t v ) { SetRegs( 0x79, 0xC000, reg, &v, 1 ); }

// сбросить кэши цвета/глубины в память и сбросить кэш текстур (перед очисткой DMA,
// перед чтением цели рендера как текстуры и перед показом)
static void FlushCaches()
{
	*s_cmd++ = Pkt3( 0x46, 1 ); *s_cmd++ = 0x16;			// EVENT_WRITE: CACHE_FLUSH_AND_INV_EVENT
	*s_cmd++ = Pkt3( 0x43, 4 );								// SURFACE_SYNC
	*s_cmd++ = ( 1u << 25 ) | ( 1u << 26 ) | ( 1u << 23 ) | ( 1u << 22 ) | ( 1u << 6 );	// CB, DB, TC, TCL1
	*s_cmd++ = 0xFFFFFFFFu; *s_cmd++ = 0; *s_cmd++ = 10;
}

// ---- данные рисований на кадр (константы, таблицы V#, вершины переноса) ----
// (the arenas: s_upload, at the top)

static void *Upload( const void *src, size_t bytes, size_t align = 256 )
{
	size_t o = ( s_uploadOff + align - 1 ) & ~( align - 1 );
	if ( o > s_uploadLimit || bytes > s_uploadLimit - o )
	{
		s_uploadFull = true;		// the caller splits the frame and tries again (DrawCommon)
		return NULL;
	}
	s_uploadOff = o + bytes;
	uint8_t *p = s_upload[s_back] + o;
	if ( src ) memcpy( p, src, bytes );
	return p;
}

// Отправить всё нарисованное видеокарте и дождаться конца работы, не показывая кадр.
// Обычно команды копятся до ps4glSwapBuffers, но процессору иногда нужен готовый результат.
// rewind: once the GPU is done, the frame's command buffer and upload arena start
// over from the beginning (everything in them has been executed).
static volatile uint32_t *s_waitLabel;
static uint32_t s_waitValue;
static bool SubmitAndWait( bool rewind = false )
{
	if ( !s_waitLabel )
	{
		s_waitLabel = (volatile uint32_t *)GpuAlloc( 256, 256 );
		if ( !s_waitLabel ) return false;
		*s_waitLabel = 0;
	}
	const uint32_t value = ++s_waitValue;
	FlushCaches();
	uint64_t a = (uint64_t)(uintptr_t)s_waitLabel;
	*s_cmd++ = Pkt3( 0x47, 5 );									// EVENT_WRITE_EOP: метка после всей работы
	*s_cmd++ = 0x28u | ( 5u << 8 );								// BOTTOM_OF_PIPE_TS
	*s_cmd++ = (uint32_t)a;
	*s_cmd++ = (uint32_t)( a >> 32 & 0xFFFF ) | ( 1u << 29 );	// DATA_SEL = 32 бита
	*s_cmd++ = value;
	*s_cmd++ = 0;
	__sync_synchronize();
	void *addrs[1] = { s_cmdStart };
	uint32_t sizes[1] = { (uint32_t)( ( s_cmd - s_cmdStart ) * 4 ) };
	int rs = sceGnmSubmitCommandBuffers( 1, addrs, sizes, NULL, NULL );
	if ( rs != 0 )
	{
		ps4glLog( "ps4gl: submit before reading failed: %x", rs );
		return false;
	}
	bool done = true;
	for ( int waited = 0; *s_waitLabel != value; waited++ )
	{
		if ( waited > 20000 )									// больше двух секунд: видеокарта зависла
		{
			ps4glLog( "ps4gl: GPU did not finish in time (frame %d, mid-frame submit)", s_frameNo );
			done = false;
			break;
		}
		sceKernelUsleep( 100 );
	}
	if ( done && rewind )
	{
		s_frameCmdBytes += (size_t)( s_cmd - s_dcb[s_back] ) * 4;
		s_frameUploadBytes += s_uploadOff;
		s_cmd = s_dcb[s_back];
		s_uploadOff = 0;
	}
	// продолжение кадра — новая отправка: состояние видеокарты задаём заново, как в начале кадра
	s_cmdStart = s_cmd;
	s_cmd += sceGnmDrawInitDefaultHardwareState350( s_cmd, 256 );
	memset( s_ctxValid, 0, sizeof( s_ctxValid ) );
	s_fbChanged = true;
	return done;
}

// The frame's command buffer or upload arena is full: submit what the frame has so
// far, wait for the GPU, and start both over. Costs a CPU stall, but nothing is lost
// (before, the draws were dropped). The frame is still shown whole at the swap.
static bool SplitFrame( const char *why )
{
	static int s_said;
	if ( s_said++ < 10 )
		ps4glLog( "ps4gl: frame %d: %s full after %d draws (%llu KiB commands, %llu KiB uploads): "
		          "submitting the frame so far and waiting for the GPU", s_frameNo, why, s_frameDraws,
		          (unsigned long long)( ( s_frameCmdBytes + (size_t)( s_cmd - s_dcb[s_back] ) * 4 ) >> 10 ),
		          (unsigned long long)( ( s_frameUploadBytes + s_uploadOff ) >> 10 ) );
	if ( !SubmitAndWait( true ) ) { GlError( GL_OUT_OF_MEMORY ); return false; }
	s_frameSplits++;
	return true;
}

// Room for <dwords> more commands (plus the 1024 kept for the end of the frame) and
// <bytes> more uploads; splits the frame when there isn't.
static bool FrameRoom( size_t dwords, size_t bytes )
{
	const size_t cmdUsed = (size_t)( s_cmd - s_dcb[s_back] );
	const bool cmdOk = cmdUsed + dwords + 1024 < s_cmdLimitDwords;
	const bool upOk = s_uploadOff + bytes + 1024 <= s_uploadLimit;
	if ( cmdOk && upOk ) return true;
	if ( dwords + 2048 + 512 >= s_cmdLimitDwords || bytes + 1024 > s_uploadLimit )
	{
		GlError( GL_OUT_OF_MEMORY );
		return false;
	}
	return SplitFrame( cmdOk ? "upload memory" : "command buffer" );
}

// ---- текстуры: раскладка «линейная» (индекс 8) ----
struct Texture
{
	GLenum target = 0;
	int w = 0, h = 0, pitch = 0, rows = 0;	// pitch и rows — в элементах (у BC — в блоках)
	int bpe = 4, block = 1;					// байт на элемент, размер блока (4 у BC)
	uint32_t dfmt = 10, nfmt = 0, sel = 0;	// формат T#, перестановка каналов
	bool bgra = false, depth = false;
	int cbFormat = 0xA, cbNumber = 0;		// формат как цели рендера (CB)
	void *mem = NULL;
	size_t bytes = 0;
	GLenum wrapS = 0x2901, wrapT = 0x2901, minF = 0x2601, magF = 0x2601;
	// мип-уровни (только RGBA8 со сторонами — степенями двойки): раскладка как у
	// «линейной выровненной» (shadPS4 ImageSizeLinearAligned): шаг уровня кратен 16
	// пикселям, уровни подряд; уровень 0 — как раньше (шаг кратен 64, у степеней двойки
	// >= 64 это одно и то же). Цепочка до 16x4 — у мелких уровней правила не проверены.
	int levels = 1, sampleLevels = 1;
	GLenum immutableFormat = 0, compressedFormat = 0;
	uint32_t filled = 1;					// какие уровни уже загружены
	int usedFrame = -1000;					// last frame that sampled it (TexBeforeCpuWrite)
	size_t mipOff[16] = {};
	int mipPitch[16] = {}, mipW[16] = {}, mipH[16] = {};
};
static std::map<GLuint, Texture *> s_textures;
static GLuint s_activeUnit;
static GLuint s_bound2D[32];
static bool s_unitNot2D[32];				// в слот последней привязали куб/3D — их пока нет: даём чёрную
struct SamplerObj { GLenum wrapS = 0x2901, wrapT = 0x2901, minF = 0x2601, magF = 0x2601; };
static std::map<GLuint, SamplerObj> s_samplers;
static GLuint s_boundSampler[32];
static GLint s_unpackAlign = 4;

static const uint32_t SEL_RGBA = 4u | ( 5u << 3 ) | ( 6u << 6 ) | ( 7u << 9 );
static const uint32_t SEL_BGRA = 6u | ( 5u << 3 ) | ( 4u << 6 ) | ( 7u << 9 );

static Texture *TexOf( GLuint t ) { auto it = s_textures.find( t ); return it == s_textures.end() ? NULL : it->second; }

// выделить память под уровень 0 (под цель рендера — с запасом по 8 строк)
static bool TexAlloc( Texture *t, int w, int h, int requested = 0 )
{
	int ew = ( w + t->block - 1 ) / t->block, eh = ( h + t->block - 1 ) / t->block;
	int pitch = ( ew + 63 ) & ~63, rows = ( eh + 7 ) & ~7;
	size_t bytes = (size_t)pitch * rows * t->bpe;
	int levels = 1;
	size_t mipOff[16] = {};
	int mipPitch[16] = { pitch }, mipW[16] = { w }, mipH[16] = { h };
	bool pow2 = w >= 64 && h >= 4 && !( w & ( w - 1 ) ) && !( h & ( h - 1 ) );
	if ( pow2 && t->bpe == 4 && t->block == 1 && !t->depth )
	{
		size_t off = (size_t)pitch * h * t->bpe;
		for ( int l = 1; l < 16; l++ )
		{
			int wl = w >> l, hl = h >> l;
			if ( wl < 16 || hl < 4 ) break;
			off = ( off + 255 ) & ~(size_t)255;
			mipOff[l] = off; mipPitch[l] = ( wl + 15 ) & ~15; mipW[l] = wl; mipH[l] = hl;
			off += (size_t)mipPitch[l] * hl * t->bpe;
			levels = l + 1;
		}
		if ( off > bytes ) bytes = off;
	}
	int sampleLevels = levels;
	if ( requested )
	{
		// Keep smaller/NPOT levels addressable for uploads even when the
		// linear texture descriptor cannot expose them for sampling.
		for ( int l = levels; l < requested; l++ )
		{
			mipW[l] = std::max( 1, w >> l ); mipH[l] = std::max( 1, h >> l );
			mipPitch[l] = ( mipW[l] + 63 ) & ~63;
			bytes = ( bytes + 255 ) & ~(size_t)255;
			mipOff[l] = bytes;
			bytes += (size_t)mipPitch[l] * (( mipH[l] + 7 ) & ~7) * t->bpe;
		}
		levels = requested;
		sampleLevels = std::min( levels, sampleLevels );
	}
	t->sampleLevels = sampleLevels;
	// (memory a frame on the GPU may still sample is not cleared under it: new memory then)
	bool same = t->mem && t->bytes == bytes && t->w == w && t->h == h && t->levels == levels && t->usedFrame < s_frameNo - 1;
	if ( !same )
	{
		void *mem = GpuAlloc( bytes ? bytes : 256, 0x10000 );
		if ( !mem ) return false;
		if ( t->mem ) GpuFreeLater( t->mem, t->bytes );
		t->mem = mem;
		t->bytes = bytes ? bytes : 256;
		memset( t->mem, 0, bytes );
		t->filled = 1;
		t->usedFrame = -1000;
	}
	t->w = w; t->h = h; t->pitch = pitch; t->rows = rows; t->levels = levels;
	memcpy( t->mipOff, mipOff, sizeof( mipOff ) ); memcpy( t->mipPitch, mipPitch, sizeof( mipPitch ) );
	memcpy( t->mipW, mipW, sizeof( mipW ) ); memcpy( t->mipH, mipH, sizeof( mipH ) );
	return t->mem != NULL;
}
// The CPU is about to write texels. Frames are recorded whole and run on the GPU after
// the swap, one of them possibly still running: if this or the previous frame samples
// the texture, the write would show up in those draws (a video frame torn, an earlier
// draw of this frame seeing the new picture). Give the texture new memory instead, as
// glBufferData does for buffers; the old one is freed once those frames are done.
// whole: the write replaces all there is (level 0 of a texture without mips), so the
// old texels needn't be copied (reading video memory with the CPU is slow).
static void TexBeforeCpuWrite( Texture *t, bool whole )
{
	if ( !t->mem || t->usedFrame < s_frameNo - 1 ) return;
	void *mem = GpuAlloc( t->bytes, 0x10000 );
	if ( !mem ) return;									// no memory: write in place (may tear)
	if ( !whole || t->levels > 1 ) memcpy( mem, t->mem, t->bytes );
	GpuFreeLater( t->mem, t->bytes );
	t->mem = mem;
	t->usedFrame = -1000;
}

// сколько уровней подряд от 0 загружено (минус один) — это LAST_LEVEL у T#
static int TexLastLevel( const Texture *t )
{
	if ( s_noMips ) return 0;
	int last = 0;
	while ( last + 1 < t->sampleLevels && ( t->filled >> ( last + 1 ) & 1 ) ) last++;
	return last;
}

static int FmtComps( GLenum fmt )
{
	switch ( fmt )
	{
	case GL_ALPHA: case GL_LUMINANCE: case 0x1903: case 0x1902: return 1;		// RED, DEPTH
	case GL_LUMINANCE_ALPHA: case 0x8227: case 0x84F9: return 2;				// RG, DEPTH_STENCIL
	case GL_RGB: case 0x80E0: return 3;
	}
	return 4;
}
static int TypeBytes( GLenum type )
{
	switch ( type )
	{
	case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
	case GL_UNSIGNED_SHORT: case GL_SHORT: case 0x140B: case 0x8D61: return 2;
	}
	return 4;
}

// формат хранения по параметрам glTexImage2D
static void TexChooseFormat( Texture *t, GLenum ifmt, GLenum fmt, GLenum type )
{
	t->block = 1; t->bpe = 4; t->dfmt = 10; t->nfmt = 0; t->sel = SEL_RGBA; t->bgra = false; t->depth = false;
	t->cbFormat = 0xA; t->cbNumber = 0;
	bool srgb = ifmt == 0x8C43 || ifmt == 0x8C41 || ifmt == 0x8C47 || ifmt == 0x8C45;	// SRGB8_ALPHA8, SRGB8, SLUMINANCE8…
	if ( fmt == 0x1902 || fmt == 0x84F9 )					// DEPTH_COMPONENT, DEPTH_STENCIL
	{ t->depth = true; t->dfmt = 4; t->nfmt = 7; t->sel = 4u | ( 4u << 3 ) | ( 4u << 6 ) | ( 1u << 9 ); return; }
	if ( type == GL_UNSIGNED_SHORT && !( fmt == 0x1902 || fmt == 0x84F9 ) )
	{
		// 16 бит на канал без знака — формат 16_16_16_16 UNORM;
		// 3 компоненты храним как 4 (недостающие — нулями/единицей в ConvertRow)
		t->bpe = 8; t->dfmt = 12; t->nfmt = 0; t->cbFormat = 0xC; t->cbNumber = 0;
		int comps = FmtComps( fmt );
		if ( comps == 1 ) t->sel = 4u | ( 4u << 3 ) | ( 4u << 6 ) | ( 1u << 9 );
		else if ( comps == 2 ) t->sel = 4u | ( 4u << 3 ) | ( 4u << 6 ) | ( 5u << 9 );
		else if ( comps == 3 ) t->sel = 4u | ( 5u << 3 ) | ( 6u << 6 ) | ( 1u << 9 );
		return;
	}
	bool half = type == 0x140B || type == 0x8D61;
	if ( half || type == GL_FLOAT )
	{
		// 1..4 компоненты; 3 храним как 4 (у цели рендера 3-компонентных float нет)
		int comps = FmtComps( fmt );
		static const uint32_t dHalf[5] = { 0, 2, 5, 12, 12 }, dFloat[5] = { 0, 4, 11, 14, 14 };
		static const uint32_t cHalf[5] = { 0, 2, 5, 0xC, 0xC }, cFloat[5] = { 0, 4, 0xB, 0xE, 0xE };
		int store = comps == 3 ? 4 : comps;
		t->bpe = store * ( half ? 2 : 4 );
		t->dfmt = half ? dHalf[comps] : dFloat[comps];
		t->cbFormat = half ? cHalf[comps] : cFloat[comps];
		t->nfmt = 7; t->cbNumber = 7;
		if ( fmt == GL_LUMINANCE ) t->sel = 4u | ( 4u << 3 ) | ( 4u << 6 ) | ( 1u << 9 );
		else if ( fmt == GL_ALPHA ) t->sel = 0u | ( 0u << 3 ) | ( 0u << 6 ) | ( 4u << 9 );
		else if ( fmt == GL_LUMINANCE_ALPHA ) t->sel = 4u | ( 4u << 3 ) | ( 4u << 6 ) | ( 5u << 9 );
		else if ( comps == 1 ) t->sel = 4u | ( 0u << 3 ) | ( 0u << 6 ) | ( 1u << 9 );
		else if ( comps == 2 ) t->sel = 4u | ( 5u << 3 ) | ( 0u << 6 ) | ( 1u << 9 );
		else if ( comps == 3 ) t->sel = 4u | ( 5u << 3 ) | ( 6u << 6 ) | ( 1u << 9 );
		return;
	}
	if ( fmt == 0x80E1 && ( type == GL_UNSIGNED_BYTE || type == 0x8367 ) )	// BGRA, 8_8_8_8_REV
		t->bgra = true, t->sel = SEL_BGRA;
	if ( srgb ) t->nfmt = 9, t->cbNumber = 6;
}

static void TexChooseCompressed( Texture *t, GLenum ifmt )
{
	t->block = 4; t->sel = SEL_RGBA; t->bgra = false; t->depth = false; t->nfmt = 0;
	switch ( ifmt )
	{
	case 0x83F0: case 0x83F1: case 0x8C4C: case 0x8C4D: t->dfmt = 35; t->bpe = 8; break;	// DXT1 -> BC1
	case 0x83F2: case 0x8C4E: t->dfmt = 36; t->bpe = 16; break;							// DXT3 -> BC2
	default: t->dfmt = 37; t->bpe = 16; break;												// DXT5 -> BC3
	}
	if ( ifmt >= 0x8C4C && ifmt <= 0x8C4F ) t->nfmt = 9;
}

// одна строка исходных пикселей -> строка хранения (RGBA8 или как есть)
static void ConvertRow( const Texture *t, uint8_t *dst, const uint8_t *src, int w, GLenum fmt, GLenum type )
{
	if ( t->bpe != 4 || t->depth || t->nfmt == 7 )
	{
		int se = FmtComps( fmt ) * TypeBytes( type );			// байт на пиксель в источнике
		if ( type == 0x84FA || type == 0x8367 ) se = 4;			// UNSIGNED_INT_24_8 и т. п. — одно слово
		if ( se == t->bpe ) { memcpy( dst, src, (size_t)w * se ); return; }
		int n = se < t->bpe ? se : t->bpe;
		for ( int x = 0; x < w; x++ ) { memcpy( dst + (size_t)x * t->bpe, src + (size_t)x * se, n ); if ( n < t->bpe ) memset( dst + (size_t)x * t->bpe + n, 0, t->bpe - n ); }
		return;
	}
	if ( type == GL_UNSIGNED_BYTE || type == 0x8367 )
	{
		switch ( fmt )
		{
		case GL_RGBA: case 0x80E1: memcpy( dst, src, (size_t)w * 4 ); return;
		case GL_RGB: for ( int x = 0; x < w; x++ ) { dst[4 * x] = src[3 * x]; dst[4 * x + 1] = src[3 * x + 1]; dst[4 * x + 2] = src[3 * x + 2]; dst[4 * x + 3] = 255; } return;
		case 0x80E0: for ( int x = 0; x < w; x++ ) { dst[4 * x] = src[3 * x + 2]; dst[4 * x + 1] = src[3 * x + 1]; dst[4 * x + 2] = src[3 * x]; dst[4 * x + 3] = 255; } return;	// BGR
		case GL_LUMINANCE: for ( int x = 0; x < w; x++ ) { dst[4 * x] = dst[4 * x + 1] = dst[4 * x + 2] = src[x]; dst[4 * x + 3] = 255; } return;
		case GL_ALPHA: for ( int x = 0; x < w; x++ ) { dst[4 * x] = dst[4 * x + 1] = dst[4 * x + 2] = 0; dst[4 * x + 3] = src[x]; } return;
		case GL_LUMINANCE_ALPHA: for ( int x = 0; x < w; x++ ) { dst[4 * x] = dst[4 * x + 1] = dst[4 * x + 2] = src[2 * x]; dst[4 * x + 3] = src[2 * x + 1]; } return;
		}
	}
	const uint16_t *s16 = (const uint16_t *)src;
	for ( int x = 0; x < w; x++ )
	{
		uint16_t v = s16[x];
		uint8_t r, g, b, a;
		if ( type == 0x8365 ) { a = ( v >> 12 ) * 17; r = ( ( v >> 8 ) & 15 ) * 17; g = ( ( v >> 4 ) & 15 ) * 17; b = ( v & 15 ) * 17; }		// 4_4_4_4_REV (A4R4G4B4)
		else if ( type == 0x8366 ) { a = ( v >> 15 ) ? 255 : 0; r = ( ( v >> 10 ) & 31 ) * 255 / 31; g = ( ( v >> 5 ) & 31 ) * 255 / 31; b = ( v & 31 ) * 255 / 31; }	// 1_5_5_5_REV
		else { r = ( v >> 11 ) * 255 / 31; g = ( ( v >> 5 ) & 63 ) * 255 / 63; b = ( v & 31 ) * 255 / 31; a = 255; }						// 5_6_5
		dst[4 * x] = r; dst[4 * x + 1] = g; dst[4 * x + 2] = b; dst[4 * x + 3] = a;
	}
}

static int SrcBytesPerPixel( GLenum fmt, GLenum type, const Texture *t )
{
	if ( t->bpe != 4 || t->depth || t->nfmt == 7 )
		return ( type == 0x84FA || type == 0x8367 ) ? 4 : FmtComps( fmt ) * TypeBytes( type );
	if ( type == 0x8365 || type == 0x8366 || type == 0x8363 ) return 2;
	switch ( fmt ) { case GL_RGB: case 0x80E0: return 3; case GL_LUMINANCE: case GL_ALPHA: return 1; case GL_LUMINANCE_ALPHA: return 2; }
	return 4;
}

static const uint8_t *UnpackSource( const void *pixels )
{
	if ( s_boundBuffer[3] )		// PIXEL_UNPACK_BUFFER: pixels — смещение в буфере
	{
		Buffer *b = FindBuffer( s_boundBuffer[3] );
		return b && b->data ? (const uint8_t *)b->data + (uintptr_t)pixels : NULL;
	}
	return (const uint8_t *)pixels;
}

static void TexUpload( Texture *t, int x0, int y0, int w, int h, GLenum fmt, GLenum type, const void *pixels, int level = 0 )
{
	const uint8_t *src = UnpackSource( pixels );
	if ( !src || !t->mem || level < 0 || level >= t->levels || w <= 0 || h <= 0 ) return;
	int sbpp = SrcBytesPerPixel( fmt, type, t );
	size_t srow = ( (size_t)w * sbpp + s_unpackAlign - 1 ) / s_unpackAlign * s_unpackAlign;
	if ( s_boundBuffer[3] )
	{
		Buffer *b = FindBuffer( s_boundBuffer[3] );
		size_t off = (uintptr_t)pixels, need = (size_t)(h-1) * srow + (size_t)w * sbpp;
		if ( off > b->size || need > b->size - off ) { GlError( GL_INVALID_OPERATION ); return; }
	}
	TexBeforeCpuWrite( t, level == 0 && x0 == 0 && y0 == 0 && w >= t->w && h >= t->h );
	uint8_t *base = (uint8_t *)t->mem + t->mipOff[level];
	int pitch = t->mipPitch[level], maxRows = level ? t->mipH[level] : t->rows, maxW = level ? t->mipW[level] : t->pitch;
	if ( x0 + w > maxW ) w = maxW - x0;
	if ( w <= 0 ) return;
	for ( int y = 0; y < h && y0 + y < maxRows; y++ )
		ConvertRow( t, base + ( (size_t)( y0 + y ) * pitch + x0 ) * t->bpe, src + y * srow, w, fmt, type );
}

static Texture *BoundTex( GLenum target )
{
	if ( target != GL_TEXTURE_2D ) return NULL;
	return TexOf( s_bound2D[s_activeUnit & 31] );
}

static void TSharp( uint32_t *d, const Texture *t )
{
	uint64_t a = (uint64_t)(uintptr_t)t->mem;
	d[0] = (uint32_t)( a >> 8 );
	d[1] = (uint32_t)( a >> 40 & 0xFF ) | ( t->dfmt << 20 ) | ( t->nfmt << 26 );
	d[2] = (uint32_t)( t->w - 1 ) | ( (uint32_t)( t->h - 1 ) << 14 );
	d[3] = t->sel | ( (uint32_t)TexLastLevel( t ) << 16 ) | ( 8u << 20 ) | ( 9u << 28 );	// LAST_LEVEL, раскладка 8, 2D
	d[4] = (uint32_t)( t->pitch * t->block - 1 ) << 13;			// шаг строки в пикселях
	d[5] = d[6] = d[7] = 0;
}

// What the texture unit may read for this T# (size, pitch, sampled levels) must lie
// inside the texture's memory: a read past it can fault the GPU. Never expected to
// fail; logged and replaced by the white texture if it does.
static bool TexFitsMemory( const Texture *t )
{
	bool ok = t->mem && t->w >= 1 && t->h >= 1 && t->w <= 16384 && t->h <= 16384 &&
	          ( t->w + t->block - 1 ) / t->block <= t->pitch && ( t->h + t->block - 1 ) / t->block <= t->rows &&
	          (size_t)t->pitch * t->rows * t->bpe <= t->bytes;
	for ( int l = 1, last = ok ? TexLastLevel( t ) : 0; l <= last && ok; l++ )
		ok = t->mipW[l] == std::max( 1, t->w >> l ) && t->mipH[l] == std::max( 1, t->h >> l ) && t->mipPitch[l] >= t->mipW[l] &&
		     t->mipOff[l] + (size_t)t->mipPitch[l] * t->mipH[l] * t->bpe <= t->bytes;
	if ( !ok )
	{
		static int s_said;
		if ( s_said++ < 5 ) ps4glLog( "ps4gl: texture %dx%d (pitch %d, rows %d, %llu bytes, %d levels) doesn't fit its memory: drawn white",
		                              t->w, t->h, t->pitch, t->rows, (unsigned long long)t->bytes, TexLastLevel( t ) + 1 );
	}
	return ok;
}

static uint32_t WrapMode( GLenum w ) { return w == 0x8370 ? 1 : w == 0x812F ? 2 : w == 0x812D ? 6 : 0; }
static uint32_t FilterMode( GLenum f ) { return ( f == GL_NEAREST || f == GL_NEAREST_MIPMAP_NEAREST || f == GL_NEAREST_MIPMAP_LINEAR ) ? 0 : 1; }
static void SSharp( uint32_t *d, GLenum ws, GLenum wt, GLenum minF, GLenum magF, int lastLevel = 0 )
{
	// мип-фильтр: *_MIPMAP_NEAREST — ближайший уровень, *_MIPMAP_LINEAR — смесь двух
	uint32_t mip = ( minF == 0x2700 || minF == 0x2701 ) ? 1 : ( minF == 0x2702 || minF == 0x2703 ) ? 2 : 0;
	if ( lastLevel <= 0 ) mip = 0;
	d[0] = WrapMode( ws ) | ( WrapMode( wt ) << 3 ) | ( 2u << 6 );
	d[1] = (uint32_t)( lastLevel > 0 ? lastLevel * 256 : 0 ) << 12;		// MAX_LOD (4.8)
	d[2] = ( FilterMode( magF ) << 20 ) | ( FilterMode( minF ) << 22 ) | ( mip << 26 );
	d[3] = 0;
}

// пустая текстура 1x1 (белая) — когда нужной нет
static Texture s_whiteTex, s_blackTex;

// ---- FBO и рендербуферы ----
struct Fbo { GLuint color = 0, depth = 0; bool colorRb = false, depthRb = false; };
static std::map<GLuint, Fbo> s_fbos;
static std::map<GLuint, Texture *> s_rbs;		// рендербуфер хранится как текстура
static GLuint s_boundRb;

// куда рисовать: цель цвета и глубины
struct Target
{
	void *color = NULL; int pitch = 0, w = 0, h = 0, rows = 0; uint32_t cbFormat = 0xA, cbNumber = 0, swap = 0;
	bool flipY = false;				// кадр на экран: строка 0 — сверху (у GL — снизу)
	void *depth = NULL; int dpitch = 0, drows = 0;
	int scale = 1;					// во сколько раз цель больше координат программы (суперсэмплинг FBO 0)
};

static bool GetTarget( GLuint fboId, Target &t )
{
	if ( fboId == 0 )
	{
		const bool ss = s_ssScale > 1;
		t.scale = s_ssScale;
		t.color = ss ? s_ssColor : s_fb[s_fbIdx];
		t.pitch = t.w = SCREEN_W * t.scale; t.h = t.rows = SCREEN_H * t.scale;
		t.cbFormat = 0xA; t.cbNumber = 0; t.swap = ss ? 0 : 1; t.flipY = true;	// большой буфер — RGBA, как текстура
		t.depth = ss ? s_ssDepth : s_screenDepth; t.dpitch = t.pitch; t.drows = t.rows;
		return true;
	}
	auto it = s_fbos.find( fboId );
	if ( it == s_fbos.end() ) return false;
	Texture *c = it->second.colorRb ? ( s_rbs.count( it->second.color ) ? s_rbs[it->second.color] : NULL ) : TexOf( it->second.color );
	if ( !c || !c->mem || c->depth || c->w < 1 || c->h < 1 ) return false;
	t.color = c->mem; t.pitch = c->pitch; t.w = c->w; t.h = c->h; t.rows = c->rows;
	t.cbFormat = c->cbFormat; t.cbNumber = c->cbNumber; t.swap = c->bgra ? 1 : 0; t.flipY = false;
	Texture *d = it->second.depthRb ? ( s_rbs.count( it->second.depth ) ? s_rbs[it->second.depth] : NULL ) : TexOf( it->second.depth );
	if ( d && d->mem && d->depth )
	{
		// The rasteriser covers the colour target (scissor = its size): a smaller depth
		// buffer would be written past its end by the GPU. Draw without depth then.
		if ( d->pitch < t.w || d->rows < t.h )
		{
			static int s_said;
			if ( s_said++ < 5 ) ps4glLog( "ps4gl: framebuffer %u: depth %dx%d smaller than colour %dx%d: drawing without depth",
			                              fboId, d->w, d->h, t.w, t.h );
		}
		else { t.depth = d->mem; t.dpitch = d->pitch; t.drows = d->rows; }
	}
	return true;
}

// ---- состояние GL, нужное рисованию ----
static GLenum s_blendSrc = GL_ONE, s_blendDst = GL_ZERO, s_blendEq = 0x8006;
static GLenum s_blendSrcA = GL_ONE, s_blendDstA = GL_ZERO, s_blendEqA = 0x8006;
static GLenum s_cullFace = GL_BACK;
static GLfloat s_blendColor[4];
static GLenum s_depthFunc = GL_LESS;
static GLboolean s_depthMask = GL_TRUE;
static GLfloat s_polyFactor, s_polyUnits;		// glPolygonOffset: наклейки и оверлеи «над» поверхностью
static GLfloat s_depthNear = 0, s_depthFar = 1, s_clearDepth = 1;
static GLboolean s_colorMask[4] = { 1, 1, 1, 1 };
static GLint s_scissor[4] = { 0, 0, SCREEN_W, SCREEN_H };
static GLenum s_frontFace = GL_CCW;
struct Attrib { bool enabled = false; GLint size = 4; GLenum type = GL_FLOAT; GLboolean norm = 0; GLsizei stride = 0; GLuint buffer = 0; uintptr_t offset = 0; };
static Attrib s_attr[16];

static uint32_t BlendFactor( GLenum f )
{
	switch ( f )
	{
	case GL_ZERO: return 0; case GL_ONE: return 1; case GL_SRC_COLOR: return 2; case GL_ONE_MINUS_SRC_COLOR: return 3;
	case GL_SRC_ALPHA: return 4; case GL_ONE_MINUS_SRC_ALPHA: return 5; case GL_DST_ALPHA: return 6; case GL_ONE_MINUS_DST_ALPHA: return 7;
	case GL_DST_COLOR: return 8; case GL_ONE_MINUS_DST_COLOR: return 9; case GL_SRC_ALPHA_SATURATE: return 10;
	case GL_CONSTANT_COLOR: return 13; case GL_ONE_MINUS_CONSTANT_COLOR: return 14;
	case GL_CONSTANT_ALPHA: return 15; case GL_ONE_MINUS_CONSTANT_ALPHA: return 16;
	}
	return 1;
}
static uint32_t BlendFunc( GLenum e ) { return e == 0x800A ? 1 : e == 0x800B ? 4 : e == 0x8007 ? 2 : e == 0x8008 ? 3 : 0; }
static uint32_t CompareFunc( GLenum f ) { return f >= 0x0200 && f <= 0x0207 ? f - 0x0200 : 1; }

// цель + окно + ножницы + глубина + смешивание; blendOn/depthOn — с учётом GL
static void EmitTargetState( const Target &t, bool useGlState )
{
	uint64_t a = (uint64_t)(uintptr_t)t.color;
	Ctx( 0xA318, (uint32_t)( a >> 8 ) );						// CB_COLOR0_BASE
	Ctx( 0xA319, (uint32_t)( t.pitch / 8 - 1 ) );				// CB_COLOR0_PITCH
	Ctx( 0xA31A, (uint32_t)( (size_t)t.pitch * t.rows / 64 - 1 ) );	// CB_COLOR0_SLICE
	Ctx( 0xA31B, 0 );											// CB_COLOR0_VIEW
	Ctx( 0xA31C, ( t.cbFormat << 2 ) | ( t.cbNumber << 8 ) | ( t.swap << 11 ) );	// CB_COLOR0_INFO
	Ctx( 0xA31D, 8 );											// CB_COLOR0_ATTRIB: линейная раскладка
	uint32_t mask = useGlState ? ( ( s_colorMask[0] ? 1 : 0 ) | ( s_colorMask[1] ? 2 : 0 ) | ( s_colorMask[2] ? 4 : 0 ) | ( s_colorMask[3] ? 8 : 0 ) ) : 0xF;
	Ctx( 0xA08E, mask );										// CB_TARGET_MASK
	Ctx( 0xA08F, 0xF );											// CB_SHADER_MASK
	Ctx( 0xA202, ( 1u << 4 ) | ( 0xCCu << 16 ) );				// CB_COLOR_CONTROL
	bool blend = useGlState && s_enabled[CapSlot( GL_BLEND )];
	uint32_t bs = BlendFactor( s_blendSrc ), bd = BlendFactor( s_blendDst ), be = BlendFunc( s_blendEq );
	uint32_t bsA = BlendFactor( s_blendSrcA ), bdA = BlendFactor( s_blendDstA ), beA = BlendFunc( s_blendEqA );
	uint32_t sepA = ( bsA != bs || bdA != bd || beA != be ) ? ( 1u << 29 ) : 0;
	Ctx( 0xA1E0, blend ? ( bs | ( be << 5 ) | ( bd << 8 ) | ( bsA << 16 ) | ( beA << 21 ) | ( bdA << 24 ) | sepA | ( 1u << 30 ) ) : 0 );	// CB_BLEND0_CONTROL
	const uint32_t bc[4] = { F2U( s_blendColor[0] ), F2U( s_blendColor[1] ), F2U( s_blendColor[2] ), F2U( s_blendColor[3] ) };
	SetRegs( 0x69, 0xA000, 0xA105, bc, 4 );						// CB_BLEND_RED..ALPHA
	// глубина: Z_32_FLOAT, плитки Depth1DThin (индекс 5)
	bool depthOn = useGlState && t.depth && s_enabled[CapSlot( GL_DEPTH_TEST )];
	if ( t.depth )
	{
		uint64_t da = (uint64_t)(uintptr_t)t.depth;
		Ctx( 0xA00F, 2u << 4 );									// DB_DEPTH_INFO: 1D_TILED_THIN1
		Ctx( 0xA010, 3u | ( 5u << 20 ) );						// DB_Z_INFO
		Ctx( 0xA011, 0 );										// DB_STENCIL_INFO
		const uint32_t db[4] = { (uint32_t)( da >> 8 ), (uint32_t)( da >> 8 ), (uint32_t)( da >> 8 ), (uint32_t)( da >> 8 ) };
		SetRegs( 0x69, 0xA000, 0xA012, db, 4 );
		Ctx( 0xA016, (uint32_t)( t.dpitch / 8 - 1 ) | ( (uint32_t)( t.drows / 8 - 1 ) << 11 ) );
		Ctx( 0xA017, (uint32_t)( (size_t)t.dpitch * t.drows / 64 - 1 ) );
	}
	else
	{
		Ctx( 0xA010, 0 ); Ctx( 0xA011, 0 );
	}
	Ctx( 0xA002, 0 ); Ctx( 0xA005, 0 );
	Ctx( 0xA003, 2u | ( 2u << 2 ) | ( 2u << 4 ) );				// DB_RENDER_OVERRIDE: HiZ/HiS выкл
	Ctx( 0xA200, depthOn ? ( ( 1u << 1 ) | ( s_depthMask ? ( 1u << 2 ) : 0 ) | ( CompareFunc( s_depthFunc ) << 4 ) ) : 0 );
	Ctx( 0xA000, 0 );
	// окно: GL — снизу вверх. В целях рендера строка 0 = низ (как у GL текстур), на экране — верх
	int vx = useGlState ? s_viewport[0] * t.scale : 0, vy = useGlState ? s_viewport[1] * t.scale : 0;
	int vw = useGlState ? s_viewport[2] * t.scale : t.w, vh = useGlState ? s_viewport[3] * t.scale : t.h;
	float ys = vh / 2.0f, yo = vy + vh / 2.0f;
	if ( t.flipY ) { ys = -ys; yo = t.h - yo; }
	const uint32_t vp[6] = { F2U( vw / 2.0f ), F2U( vx + vw / 2.0f ), F2U( ys ), F2U( yo ),
	                         F2U( ( s_depthFar - s_depthNear ) / 2 ), F2U( ( s_depthFar + s_depthNear ) / 2 ) };
	SetRegs( 0x69, 0xA000, 0xA10F, vp, 6 );
	Ctx( 0xA206, 0x43F );										// PA_CL_VTE_CNTL
	Ctx( 0xA204, 0 );											// PA_CL_CLIP_CNTL
	{
		// защитная полоса
		const uint32_t gb[4] = { F2U( 1.0f ), F2U( 1.0f ), F2U( 1.0f ), F2U( 1.0f ) };
		SetRegs( 0x69, 0xA000, 0xA2FA, gb, 4 );					// PA_CL_GB_VERT_CLIP/DISC, HORZ_CLIP/DISC
	}
	uint32_t su = 0;
	if ( useGlState && s_enabled[CapSlot( GL_CULL_FACE )] )
	{
		// видеокарта считает обход в экранных координатах (Y вниз), GL — с Y вверх:
		// в целях без переворота (FBO) числа Y те же, значит обход виден зеркально
		bool cw = s_frontFace == GL_CW;
		if ( !t.flipY ) cw = !cw;
		su = ( s_cullFace != GL_BACK ? 1u : 0 ) | ( s_cullFace != GL_FRONT ? ( 1u << 1 ) : 0 ) | ( cw ? ( 1u << 2 ) : 0 );	// CULL_FRONT, CULL_BACK, FACE
	}
	// смещение глубины (glPolygonOffset). Глубина Z_32_FLOAT — как в Mesa radeonsi:
	// NEG_NUM_DB_BITS = -23, DB_IS_FLOAT_FMT, scale = factor * 16, offset = units
	if ( useGlState && t.depth && s_enabled[CapSlot( 0x8037 )] && ( s_polyFactor != 0.0f || s_polyUnits != 0.0f ) )
	{
		su |= ( 1u << 11 ) | ( 1u << 12 );						// POLY_OFFSET_FRONT/BACK_ENABLE
		Ctx( 0xA2DE, ( (uint32_t)-23 & 0xFF ) | ( 1u << 8 ) );	// PA_SU_POLY_OFFSET_DB_FMT_CNTL
		Ctx( 0xA2DF, 0 );										// PA_SU_POLY_OFFSET_CLAMP
		const uint32_t po[4] = { F2U( s_polyFactor * 16.0f ), F2U( s_polyUnits ), F2U( s_polyFactor * 16.0f ), F2U( s_polyUnits ) };
		SetRegs( 0x69, 0xA000, 0xA2E0, po, 4 );					// FRONT_SCALE, FRONT_OFFSET, BACK_SCALE, BACK_OFFSET
	}
	Ctx( 0xA205, su );											// PA_SU_SC_MODE_CNTL
	const uint32_t br = ( (uint32_t)t.h << 16 ) | (uint32_t)t.w;
	const uint32_t ssc[2] = { 0, br }, wsc[2] = { 0x80000000u, br };
	SetRegs( 0x69, 0xA000, 0xA00C, ssc, 2 );
	Ctx( 0xA080, 0 );
	SetRegs( 0x69, 0xA000, 0xA081, wsc, 2 );
	SetRegs( 0x69, 0xA000, 0xA094, wsc, 2 );
	uint32_t gsc[2] = { 0x80000000u, br };
	if ( useGlState && s_enabled[CapSlot( GL_SCISSOR_TEST )] )
	{
		int x0 = s_scissor[0] * t.scale, y0 = s_scissor[1] * t.scale;
		int x1 = ( s_scissor[0] + s_scissor[2] ) * t.scale, y1 = ( s_scissor[1] + s_scissor[3] ) * t.scale;
		if ( t.flipY ) { int a0 = t.h - y1, a1 = t.h - y0; y0 = a0; y1 = a1; }
		if ( x0 < 0 ) x0 = 0; if ( y0 < 0 ) y0 = 0; if ( x1 > t.w ) x1 = t.w; if ( y1 > t.h ) y1 = t.h;
		if ( x1 < x0 ) x1 = x0; if ( y1 < y0 ) y1 = y0;
		gsc[0] = 0x80000000u | (uint32_t)x0 | ( (uint32_t)y0 << 16 );
		gsc[1] = (uint32_t)x1 | ( (uint32_t)y1 << 16 );
	}
	SetRegs( 0x69, 0xA000, 0xA090, gsc, 2 );					// PA_SC_GENERIC_SCISSOR
	Ctx( 0xA2D5, 0 );											// VGT_SHADER_STAGES_EN
}

// V# для атрибута по glVertexAttribPointer
struct CurrentAttrib { GLfloat v[4] = { 0, 0, 0, 1 }; };
static CurrentAttrib s_currentAttrib[16];

#ifdef PS4GL_HOSTCHECK
// ps4/hosttest (HOST_GNM=1): every address the GPU would touch is checked against the
// live video memory: inside the pool, and no part of it free.
extern "C" void PS4_Log( const char *fmt, ... );
extern "C" int ps4glHostCheckRange( uint64_t addr, uint64_t bytes )
{
	if ( addr < (uintptr_t)s_pool || bytes > (uint64_t)( s_poolEnd - s_pool ) || addr + bytes > (uintptr_t)s_poolEnd ) return 0;
	auto it = s_free.lower_bound( (uintptr_t)( addr + bytes ) );
	if ( it == s_free.begin() ) return 1;
	--it;
	return it->first + it->second <= addr ? 1 : 0;
}
static long s_hostProblems;
static void HostProblem( const char *what, uint64_t a, uint64_t n )
{
	if ( s_hostProblems++ < 200 )
		PS4_Log( "[gnmcheck] frame %d draw %d: %s: 0x%llx + %llu bytes is not inside live video memory", s_frameNo, s_frameDraws,
		         what, (unsigned long long)a, (unsigned long long)n );
}
static void HostCheckV( const uint32_t *d, const char *what )
{
	static const uint8_t elem[16] = { 0, 1, 2, 2, 4, 4, 4, 4, 4, 4, 4, 8, 8, 12, 16, 0 };
	uint64_t a = d[0] | ( (uint64_t)( d[1] & 0xFFFF ) << 32 );
	uint64_t stride = ( d[1] >> 16 ) & 0x3FFF, recs = d[2], e = elem[( d[3] >> 15 ) & 15];
	uint64_t n = stride ? ( recs ? ( recs - 1 ) * stride + ( e ? e : stride ) : 0 ) : recs;
	if ( n && !ps4glHostCheckRange( a, n ) ) HostProblem( what, a, n );
}
static void HostCheckT( const uint32_t *d )
{
	uint64_t a = ( (uint64_t)d[0] << 8 ) | ( (uint64_t)( d[1] & 0xFF ) << 40 );
	uint32_t dfmt = ( d[1] >> 20 ) & 63;
	int bpe = dfmt == 10 || dfmt == 4 || dfmt == 5 ? 4 : dfmt == 12 || dfmt == 11 || dfmt == 35 ? 8 :
	          dfmt == 14 || dfmt == 36 || dfmt == 37 ? 16 : dfmt == 2 || dfmt == 3 ? 2 : 1;
	int block = dfmt >= 35 && dfmt <= 37 ? 4 : 1;
	int w = ( d[2] & 0x3FFF ) + 1, h = ( ( d[2] >> 14 ) & 0x3FFF ) + 1, pitch = ( ( d[4] >> 13 ) & 0x3FFF ) + 1;
	int last = ( d[3] >> 16 ) & 15;
	if ( w > pitch ) HostProblem( "texture wider than its pitch", a, 0 );
	// level 0, then the levels as the linear-aligned layout puts them (each 256-aligned)
	uint64_t n = (uint64_t)( pitch / block ) * ( ( h + block - 1 ) / block ) * bpe;
	const int pitchAlign = std::max( 8, 64 / bpe );
	for ( int l = 1; l <= last; l++ )
	{
		int wl = std::max( 1, w >> l ), hl = std::max( 1, h >> l );
		n = ( n + 255 ) & ~(uint64_t)255;
		n += (uint64_t)( ( wl + pitchAlign - 1 ) / pitchAlign * pitchAlign ) * hl * bpe;
	}
	if ( !ps4glHostCheckRange( a, n ) ) HostProblem( "texture", a, n );
}
#define HOSTCHECK_V( d, what ) HostCheckV( d, what )
#define HOSTCHECK_T( d ) HostCheckT( d )
#else
#define HOSTCHECK_V( d, what ) ( (void)0 )
#define HOSTCHECK_T( d ) ( (void)0 )
#endif

static bool VSharpAttrib( uint32_t *d, GLuint loc, uint32_t first, uint32_t last )
{
	const Attrib &a = s_attr[loc];
	if ( !a.enabled )
	{
		uint64_t za = (uintptr_t)Upload( s_currentAttrib[loc].v, 16, 16 );
		if ( !za ) return false;
		d[0] = (uint32_t)za; d[1] = (uint32_t)( za >> 32 & 0xFFFF ); d[2] = 16;
		d[3] = SEL_RGBA | ( 7u << 12 ) | ( 14u << 15 );
		HOSTCHECK_V( d, "constant vertex attribute" );
		return true;
	}
	int size = a.size;
	bool bgra = size == 0x80E1;
	if ( bgra ) size = 4;
	uint32_t dfmt = 14, nfmt = 7, comp = 4;
	switch ( a.type )
	{
	case GL_FLOAT: { static const uint32_t f[5] = { 0, 4, 11, 13, 14 }; dfmt = f[size < 5 ? size : 4]; nfmt = 7; comp = 4; break; }
	case 0x140B: case 0x8D61: { static const uint32_t f[5] = { 0, 2, 5, 12, 12 }; dfmt = f[size < 5 ? size : 4]; nfmt = 7; comp = 2; break; }
	case GL_UNSIGNED_BYTE: { static const uint32_t f[5] = { 0, 1, 3, 10, 10 }; dfmt = f[size < 5 ? size : 4]; nfmt = a.norm ? 0 : 2; comp = 1; break; }
	case GL_BYTE: { static const uint32_t f[5] = { 0, 1, 3, 10, 10 }; dfmt = f[size < 5 ? size : 4]; nfmt = a.norm ? 1 : 3; comp = 1; break; }
	case GL_UNSIGNED_SHORT: { static const uint32_t f[5] = { 0, 2, 5, 12, 12 }; dfmt = f[size < 5 ? size : 4]; nfmt = a.norm ? 0 : 2; comp = 2; break; }
	case GL_SHORT: { static const uint32_t f[5] = { 0, 2, 5, 12, 12 }; dfmt = f[size < 5 ? size : 4]; nfmt = a.norm ? 1 : 3; comp = 2; break; }
	default: break;
	}
	uint32_t elem = comp * ( size == 3 && comp < 4 ? 4 : size );
	uint32_t width = comp * size;
	uint32_t stride = a.stride ? (uint32_t)a.stride : width;
	uint64_t va;
	uint32_t recs;
	if ( a.buffer )
	{
		Buffer *b = FindBuffer( a.buffer );
		if ( !b || !b->data || a.offset > b->size ) { GlError( GL_INVALID_OPERATION ); return false; }
		b->usedFrame = s_frameNo;
		size_t skip = (size_t)first * stride;
		if ( skip > b->size - a.offset ) { GlError( GL_INVALID_OPERATION ); return false; }
		va = (uintptr_t)b->data + a.offset + skip;
		size_t bytes = b->size - a.offset - skip;
		recs = bytes < width ? 0 : (bytes - width) / stride + 1;
	}
	else
	{
		if ( !a.offset ) { GlError( GL_INVALID_OPERATION ); return false; }
		recs = last - first + 1;
		uint8_t *copy = (uint8_t *)Upload( NULL, (size_t)recs * elem, 16 );
		if ( !copy ) return false;
		const uint8_t *src = (const uint8_t *)a.offset + (size_t)first * stride;
		if ( stride == elem && width == elem ) memcpy( copy, src, (size_t)recs * elem );
		else
		{
			// GCN fetches four lanes for packed byte/short triples.
			// The descriptor supplies the last lane, so copy only the GL lanes.
			for ( uint32_t k = 0; k < recs; k++ )
				memcpy( copy + (size_t)k * elem, src + (size_t)k * stride, width );
		}
		va = (uintptr_t)copy;
		stride = elem;
	}
	uint32_t sel;
	if ( bgra ) sel = SEL_BGRA;
	else if ( size >= 4 ) sel = SEL_RGBA;
	else if ( size == 3 ) sel = 4u | ( 5u << 3 ) | ( 6u << 6 ) | ( 1u << 9 );
	else if ( size == 2 ) sel = 4u | ( 5u << 3 ) | ( 0u << 6 ) | ( 1u << 9 );
	else sel = 4u | ( 0u << 3 ) | ( 0u << 6 ) | ( 1u << 9 );
	d[0] = (uint32_t)va;
	d[1] = (uint32_t)( va >> 32 & 0xFFFF ) | ( stride << 16 );
	d[2] = recs;
	d[3] = sel | ( nfmt << 12 ) | ( dfmt << 15 );
	HOSTCHECK_V( d, a.buffer ? "vertex buffer" : "client vertex array" );
	return true;
}

static void *s_fetchCode[17], *s_fetchCodeI[2][17];
static void *FetchCodeIdx( int n, bool idx32 )
{
	if ( n < 1 || n > 16 ) return NULL;
	void *&c = s_fetchCodeI[idx32][n];
	if ( !c )
	{
		const unsigned char *code = idx32 ? g_fetchI32[n].code : g_fetchI16[n].code;
		unsigned size = idx32 ? g_fetchI32[n].size : g_fetchI16[n].size;
		c = GpuAlloc( size + 256, 256 );
		if ( c ) memcpy( c, code, size );
	}
	return c;
}
static void *FetchCode( int n )
{
	if ( n < 1 || n > 16 ) return NULL;
	if ( !s_fetchCode[n] )
	{
		s_fetchCode[n] = GpuAlloc( g_fetch[n].size + 256, 256 );
		if ( s_fetchCode[n] ) memcpy( s_fetchCode[n], g_fetch[n].code, g_fetch[n].size );
	}
	return s_fetchCode[n];
}

// пользовательские SGPR и расширенная таблица по слотам .sb
static void FillSlots( const Shader *sh, uint32_t *ud, uint8_t *ext, void *cbMem, int cbSize, void *fetch, void *vtable,
                       const Program *p )
{
	for ( uint32_t s : sh->slots )
	{
		uint32_t type = s & 0xFF, api = ( s >> 8 ) & 0xFF, reg = ( s >> 16 ) & 0xFF;
		uint32_t v[8] = {};
		int n = 0;
		if ( type == 0x12 && fetch ) { uint64_t a = (uint64_t)(uintptr_t)fetch; v[0] = (uint32_t)a; v[1] = (uint32_t)( a >> 32 ); n = 2; }
		else if ( type == 0x17 && vtable ) { uint64_t a = (uint64_t)(uintptr_t)vtable; v[0] = (uint32_t)a; v[1] = (uint32_t)( a >> 32 ); n = 2; }
		else if ( type == 0x02 && cbMem )
		{
			uint64_t a = (uint64_t)(uintptr_t)cbMem;
			v[0] = (uint32_t)a; v[1] = (uint32_t)( a >> 32 & 0xFFFF ); v[2] = (uint32_t)cbSize;
			v[3] = SEL_RGBA | ( 7u << 12 ) | ( 14u << 15 ); n = 4;
			HOSTCHECK_V( v, "constant buffer" );
		}
		else if ( type == 0x00 || type == 0x01 )
		{
			int unit = p && api < 16 ? p->samplerUnit[api] : (int)api;
			Texture *t = TexOf( s_bound2D[unit & 31] );
			if ( !t || !t->mem ) t = &s_whiteTex;
			if ( s_unitNot2D[unit & 31] ) t = &s_blackTex;
			if ( !TexFitsMemory( t ) ) t = &s_whiteTex;
			t->usedFrame = s_frameNo;
			if ( type == 0x00 ) { TSharp( v, t ); n = 8; HOSTCHECK_T( v ); }
			else
			{
				GLuint so = s_boundSampler[unit & 31];
				if ( so && s_samplers.count( so ) )
				{
					const SamplerObj &sm = s_samplers[so];
					SSharp( v, sm.wrapS, sm.wrapT, sm.minF, sm.magF, TexLastLevel( t ) );
				}
				else SSharp( v, t->wrapS, t->wrapT, t->minF, t->magF, TexLastLevel( t ) );
				n = 4;
			}
		}
		else if ( type == 0x1B && ext ) { uint64_t a = (uint64_t)(uintptr_t)ext; v[0] = (uint32_t)a; v[1] = (uint32_t)( a >> 32 ); n = 2; }
		for ( int i = 0; i < n; i++ )
		{
			uint32_t r = reg + i;
			if ( r < 16 ) ud[r] = v[i];
			else if ( ext ) memcpy( ext + ( r - 16 ) * 4, &v[i], 4 );
		}
	}
}

static uint32_t PrimType( GLenum mode )
{
	switch ( mode ) { case GL_POINTS: return 1; case GL_LINES: return 2; case GL_LINE_STRIP: return 3; case GL_TRIANGLE_STRIP: return 6; case GL_TRIANGLE_FAN: return 5; }
	return 4;
}

static void DrawOnce( GLenum mode, GLsizei count, bool indexed, GLenum itype, const void *indices, GLint baseVertex, GLint first )
{
	if ( mode > GL_TRIANGLE_FAN ) { GlError( GL_INVALID_ENUM ); return; }
	if ( indexed && itype != GL_UNSIGNED_BYTE && itype != GL_UNSIGNED_SHORT && itype != GL_UNSIGNED_INT ) { GlError( GL_INVALID_ENUM ); return; }
	if ( count < 0 || first < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	if ( count == 0 || s_video < 0 ) return;
	Program *p = CurProgram();
	Shader *vs = p && p->linked && s_shaders.count( p->vs ) ? s_shaders[p->vs] : NULL;
	Shader *ps = p && p->linked && s_shaders.count( p->ps ) ? s_shaders[p->ps] : NULL;
	Target t;
	if ( !vs || !ps ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( !GetTarget( s_drawFbo, t ) ) { GlError( GL_INVALID_FRAMEBUFFER_OPERATION ); return; }
	if ( !FrameRoom( 600, 16384 ) ) return;
	GLuint ibName = s_boundBuffer[1];
	bool stagedIndices = false;
	if ( indexed && itype == GL_UNSIGNED_BYTE )
	{
		// байтовых индексов загрузчик не читает: расширяем до 16 бит в данных кадра
		const uint8_t *src = (const uint8_t *)indices;
		if ( ibName )
		{
			Buffer *ib = FindBuffer( ibName );
			uintptr_t off = (uintptr_t)indices;
			src = ib && ib->data && off <= ib->size && (size_t)count <= ib->size - off ? (const uint8_t *)ib->data + off : NULL;
		}
		uint16_t *wide = src ? (uint16_t *)Upload( NULL, (size_t)count * 2, 16 ) : NULL;
		if ( !wide ) return;
		for ( GLsizei k = 0; k < count; k++ ) wide[k] = src[k];
		indices = wide; stagedIndices = true; ibName = 0; itype = GL_UNSIGNED_SHORT;
	}
	// то, что нарисовали в прошлую цель, могло остаться в кэше цвета: если читать её
	// как текстуру сразу, получаются рваные полосы
	if ( s_fbChanged ) { FlushCaches(); s_fbChanged = false; }
	EmitTargetState( t, true );
	// связь VS -> PS и форматы вывода — из заголовков .sb
	Ctx( 0xA1B1, vs->hdr[6] );									// SPI_VS_OUT_CONFIG
	Ctx( 0xA1C3, 4 );											// SPI_SHADER_POS_FORMAT
	Ctx( 0xA1C5, ps->hdr[7] );									// SPI_SHADER_COL_FORMAT
	Ctx( 0xA1B3, ps->hdr[8] ); Ctx( 0xA1B4, ps->hdr[9] );		// SPI_PS_INPUT_ENA / ADDR
	Ctx( 0xA1B6, (uint32_t)p->nPsInputs );						// SPI_PS_IN_CONTROL
	Ctx( 0xA203, ps->hdr[12] );									// DB_SHADER_CONTROL
	for ( int k = 0; k < p->nPsInputs && k < 32; k++ ) Ctx( 0xA191 + k, (uint32_t)p->psInputParam[k] );
	// VS: загрузчик, таблица V#, константы
	uint32_t vsud[16] = {};
	void *vtab = NULL;
	// DRAW_INDEX_2 на PS4 вешает видеокарту, поэтому индексы читает сам загрузчик вершин:
	// рисуем DRAW_INDEX_AUTO, а номер вершины v0 служит адресом в буфере индексов
	bool emu = indexed && p->nAttribs > 0;
	bool idx32 = itype == GL_UNSIGNED_INT;
	uint32_t isz = idx32 ? 4 : 2;
	uint64_t emuIa = 0;
	uint32_t emuBytes = 0;
	const uint8_t *indexSrc = (const uint8_t *)indices;			// индексы в памяти процессора
	if ( indexed && ibName )
	{
		Buffer *ib = FindBuffer( ibName );
		uintptr_t off = (uintptr_t)indices;
		indexSrc = ib && ib->data && off <= ib->size && (size_t)count * isz <= ib->size - off ? (const uint8_t *)ib->data + off : NULL;
		if ( indexSrc ) ib->usedFrame = s_frameNo;
	}
	if ( indexed && !indexSrc ) { GlError( GL_INVALID_OPERATION ); return; }
	int seqFirst = -1;			// без атрибутов: индексы должны идти подряд, тогда рисуем без них
	if ( indexed && !emu )
	{
		uint32_t v0 = idx32 ? ( (const uint32_t *)indexSrc )[0] : ( (const uint16_t *)indexSrc )[0];
		bool seq = true;
		for ( int k = 1; k < count && seq; k++ )
			seq = ( idx32 ? ( (const uint32_t *)indexSrc )[k] : ( (const uint16_t *)indexSrc )[k] ) == v0 + (uint32_t)k;
		if ( !seq )
		{
			static int s_said;
			if ( s_said++ < 5 ) ps4glLog( "ps4gl: indexed draw without vertex attributes and with non-sequential indices is not supported" );
			GlError( GL_INVALID_OPERATION );
			return;
		}
		seqFirst = (int)v0 + baseVertex;
	}
	if ( p->nAttribs > 0 )
	{
		uint32_t tab[17 * 4];
		uint32_t lo = first, hi = lo + (uint32_t)count - 1;
		bool client = false;
		for ( int k = 0; k < p->nAttribs; k++ )
		{
			const Attrib &a = s_attr[p->vsAttribLoc[k] & 15];
			client |= a.enabled && !a.buffer;
		}
		if ( indexed && ( client || baseVertex < 0 ) )
		{
			lo = UINT32_MAX; hi = 0;
			for ( int k = 0; k < count; k++ )
			{
				uint32_t id = idx32 ? ((const uint32_t *)indexSrc)[k] : ((const uint16_t *)indexSrc)[k];
				int64_t vertex = (int64_t)id + baseVertex;
				if ( vertex < 0 || vertex >= UINT32_MAX ) { GlError( GL_INVALID_OPERATION ); return; }
				if ( vertex < lo ) lo = vertex;
				if ( vertex > hi ) hi = vertex;
			}
		}
		else if ( indexed ) lo = (uint32_t)baseVertex;
		if ( !indexed && !client ) lo = 0;
		if ( !indexed && client ) first = 0;
		for ( int k = 0; k < p->nAttribs; k++ )
			if ( !VSharpAttrib( tab + 4 * k, p->vsAttribLoc[k] & 15, lo, hi ) ) return;
		int n = p->nAttribs;
		if ( emu )
		{
			if ( (size_t)count * isz > UINT32_MAX ) { GlError( GL_OUT_OF_MEMORY ); return; }
			emuBytes = (uint32_t)count * isz;
			uint32_t bias = lo - (uint32_t)baseVertex;
			if ( bias )
			{
				void *rebased = Upload( NULL, emuBytes, 16 );
				if ( !rebased ) return;
				for ( int k = 0; k < count; k++ )
					if ( idx32 ) ((uint32_t *)rebased)[k] = ((const uint32_t *)indexSrc)[k] - bias;
					else ((uint16_t *)rebased)[k] = ((const uint16_t *)indexSrc)[k] - bias;
				emuIa = (uintptr_t)rebased;
			}
			else emuIa = ibName || stagedIndices ? (uintptr_t)indexSrc : (uintptr_t)Upload( indexSrc, emuBytes, 16 );
			if ( !emuIa ) return;
			uint32_t *d = tab + 4 * n;									// V# буфера индексов
			d[0] = (uint32_t)emuIa; d[1] = (uint32_t)( emuIa >> 32 & 0xFFFF );
			d[2] = emuBytes; d[3] = SEL_RGBA | ( 4u << 12 ) | ( 4u << 15 );	// 32 бита, UINT (для ushort/dword без формата)
			HOSTCHECK_V( d, "index buffer" );
			n++;
		}
		vtab = Upload( tab, 16 * n, 16 );
		if ( !vtab ) return;
	}
	void *vcb = Upload( p->vsCB.data(), p->vsCB.size() );
	if ( !vcb && !p->vsCB.empty() ) return;
	FillSlots( vs, vsud, NULL, vcb, (int)p->vsCB.size(), emu ? FetchCodeIdx( p->nAttribs, idx32 ) : FetchCode( p->nAttribs ), vtab, p );
	uint64_t a = (uint64_t)(uintptr_t)vs->code;
	const uint32_t vsr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), vs->hdr[4], vs->hdr[5] };
	SetRegs( 0x76, 0x2C00, 0x2C48, vsr, 4 );
	SetRegs( 0x76, 0x2C00, 0x2C4C, vsud, 16 );
	// PS: текстуры, сэмплеры, константы (часть — в расширенной таблице)
	uint32_t psud[16] = {};
	uint8_t *ext = (uint8_t *)Upload( NULL, 1024 );				// до 16 текстур: константы с 720 байт
	if ( !ext ) return;
	memset( ext, 0, 1024 );
	void *pcb = Upload( p->psCB.data(), p->psCB.size() );
	if ( !pcb && !p->psCB.empty() ) return;
	FillSlots( ps, psud, ext, pcb, (int)p->psCB.size(), NULL, NULL, p );
	a = (uint64_t)(uintptr_t)ps->code;
	const uint32_t psr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), ps->hdr[4], ps->hdr[5] };
	SetRegs( 0x76, 0x2C00, 0x2C08, psr, 4 );
	SetRegs( 0x76, 0x2C00, 0x2C0C, psud, 16 );
	// рисуем
	Uc( 0xC242, PrimType( mode ) );								// VGT_PRIMITIVE_TYPE
	Ctx( 0xA100, 0xFFFFFFFFu ); Ctx( 0xA101, 0 );				// VGT_MAX/MIN_VTX_INDX
	Ctx( 0xA102, emu ? 0u : seqFirst >= 0 ? (uint32_t)seqFirst : (uint32_t)first );	// VGT_INDX_OFFSET
	*s_cmd++ = Pkt3( 0x2F, 1 ); *s_cmd++ = 1;					// NUM_INSTANCES
	*s_cmd++ = Pkt3( 0x2D, 2 ); *s_cmd++ = (uint32_t)count; *s_cmd++ = 2;	// DRAW_INDEX_AUTO
	if ( s_drawFbo == 0 ) s_frameDrawsFb0++;
	s_frameDraws++;
}

// A draw whose data didn't fit in what is left of the upload arena is tried once more
// after a frame split (the first try only left register writes behind, which the new
// submission sets again).
static void DrawCommon( GLenum mode, GLsizei count, bool indexed, GLenum itype, const void *indices, GLint baseVertex, GLint first )
{
	s_uploadFull = false;
	DrawOnce( mode, count, indexed, itype, indices, baseVertex, first );
	if ( !s_uploadFull ) return;
	s_uploadFull = false;
	if ( s_uploadOff > 0 && SplitFrame( "upload memory" ) )
		DrawOnce( mode, count, indexed, itype, indices, baseVertex, first );
	else
		s_uploadFull = true;
	if ( s_uploadFull )
	{
		s_uploadFull = false;
		static int s_said;
		if ( s_said++ < 5 ) ps4glLog( "ps4gl: a draw of %d vertices needs more upload memory than a frame has: skipped", (int)count );
		GlError( GL_OUT_OF_MEMORY );
	}
}

// ---- перенос (glBlitFramebuffer): прямоугольник с текстурой ----
static void *s_blitVs, *s_blitPs, *s_clearPs;
static void BlitTexture( const Texture *src, const Target &t, GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLenum filter )
{
	FlushCaches();						// источник только что был целью рендера
	EmitTargetState( t, false );
	// вершины: позиция (в координатах цели -> NDC) и u, v источника
	auto nx = [&]( float x ) { return x / t.w * 2.0f - 1.0f; };
	auto ny = [&]( float y ) { return y / t.h * 2.0f - 1.0f; };
	float u0 = (float)sx0 / src->w, u1 = (float)sx1 / src->w, v0 = (float)sy0 / src->h, v1 = (float)sy1 / src->h;
	const float q[6][8] = {
		{ nx( dx0 ), ny( dy0 ), 0, 1, u0, v0, 0, 0 }, { nx( dx1 ), ny( dy0 ), 0, 1, u1, v0, 0, 0 }, { nx( dx0 ), ny( dy1 ), 0, 1, u0, v1, 0, 0 },
		{ nx( dx1 ), ny( dy0 ), 0, 1, u1, v0, 0, 0 }, { nx( dx1 ), ny( dy1 ), 0, 1, u1, v1, 0, 0 }, { nx( dx0 ), ny( dy1 ), 0, 1, u0, v1, 0, 0 },
	};
	void *vb = Upload( q, sizeof( q ), 256 );
	if ( !vb ) return;
	Ctx( 0xA1B1, 0 ); Ctx( 0xA1C3, 4 ); Ctx( 0xA1C5, 9 );		// 1 параметр, позиция, цвет 32_ABGR
	Ctx( 0xA191, 0 ); Ctx( 0xA1B3, 2 ); Ctx( 0xA1B4, 2 ); Ctx( 0xA1B6, 1 ); Ctx( 0xA203, 0x10 );
	uint64_t a = (uint64_t)(uintptr_t)s_blitVs, va = (uint64_t)(uintptr_t)vb;
	const uint32_t vsr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), ( 2u << 0 ) | ( 1u << 6 ), 4u << 1 };
	SetRegs( 0x76, 0x2C00, 0x2C48, vsr, 4 );
	const uint32_t vsh[4] = { (uint32_t)va, (uint32_t)( va >> 32 & 0xFFFF ) | ( 32u << 16 ), 6, SEL_RGBA | ( 7u << 12 ) | ( 14u << 15 ) };
	SetRegs( 0x76, 0x2C00, 0x2C4C, vsh, 4 );
	a = (uint64_t)(uintptr_t)s_blitPs;
	const uint32_t psr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), ( 1u << 0 ) | ( 2u << 6 ), 12u << 1 };
	SetRegs( 0x76, 0x2C00, 0x2C08, psr, 4 );
	uint32_t ud[12];
	TSharp( ud, src );
	SSharp( ud + 8, 0x812F, 0x812F, filter, filter );
	SetRegs( 0x76, 0x2C00, 0x2C0C, ud, 12 );
	Uc( 0xC242, 4 );
	Ctx( 0xA100, 0xFFFFFFFFu ); Ctx( 0xA101, 0 ); Ctx( 0xA102, 0 );
	*s_cmd++ = Pkt3( 0x2F, 1 ); *s_cmd++ = 1;
	*s_cmd++ = Pkt3( 0x2D, 2 ); *s_cmd++ = 6; *s_cmd++ = 2;
	FlushCaches();
}

static void DoBlit( GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLenum filter )
{
	auto it = s_fbos.find( s_readFbo );
	if ( it == s_fbos.end() ) { GlError( GL_INVALID_FRAMEBUFFER_OPERATION ); return; }
	Texture *src = it->second.colorRb ? ( s_rbs.count( it->second.color ) ? s_rbs[it->second.color] : NULL ) : TexOf( it->second.color );
	Target t;
	if ( !src || !src->mem || !GetTarget( s_drawFbo, t ) ) { GlError( GL_INVALID_FRAMEBUFFER_OPERATION ); return; }
	if ( !FrameRoom( 600, 4096 ) ) return;
	BlitTexture( src, t, sx0, sy0, sx1, sy1, dx0 * t.scale, dy0 * t.scale, dx1 * t.scale, dy1 * t.scale, filter );
	if ( s_drawFbo == 0 ) s_frameDrawsFb0++;
}

// Сжать большой буфер в настоящий кадр экрана. Строка 0 буфера — верх картинки.
// Место в буфере команд не проверяем: рисования всегда оставляют запас в 1024 слова.
static void ResolveSupersampling()
{
	Texture src;
	src.w = src.pitch = SCREEN_W * s_ssScale;
	src.h = src.rows = SCREEN_H * s_ssScale;
	src.sel = SEL_RGBA;
	src.mem = s_ssColor;
	Target t;
	t.color = s_fb[s_fbIdx];
	t.pitch = t.w = SCREEN_W; t.h = t.rows = SCREEN_H;
	t.swap = 1; t.flipY = true;
	memset( s_ctxValid, 0, sizeof( s_ctxValid ) );		// цель сменила размер (как при очистке)
	BlitTexture( &src, t, 0, 0, src.w, src.h, 0, SCREEN_H, SCREEN_W, 0, GL_LINEAR );
}

// Очистка цели. Быстрый путь — прямоугольник на всю цель самой видеокартой
// (заливка DMA в 1080p стоит порядка 20 мс на кадр). Цвет — шейдер g_clearPs из s0..s3,
// глубина — z в вершинах через обычное окно вывода.
static void DoClear( GLbitfield mask )
{
	Target t;
	if ( !GetTarget( s_drawFbo, t ) || !FrameRoom( 4096, 4096 ) ) return;
	bool doColor = ( mask & GL_COLOR_BUFFER_BIT ) != 0, doDepth = ( mask & GL_DEPTH_BUFFER_BIT ) && t.depth;
	// буфер глубины другого размера, чем цель: прямоугольник накроет его не целиком — заливаем DMA
	if ( doDepth && ( t.dpitch > t.pitch + 64 || t.drows > t.rows + 64 || t.dpitch < t.w || t.drows < t.h ) )
	{
		FlushCaches();
		DmaFill( t.depth, F2U( s_clearDepth ), (size_t)t.dpitch * t.drows * 4 );
		doDepth = false;
		if ( !doColor ) return;
	}
	if ( !doColor && !doDepth ) return;
	// Тень регистров здесь надо забыть: с ней очистка ложилась только в часть цели
	memset( s_ctxValid, 0, sizeof( s_ctxValid ) );
	EmitTargetState( t, false );
	uint32_t cm = doColor ? ( ( s_colorMask[0] ? 1 : 0 ) | ( s_colorMask[1] ? 2 : 0 ) | ( s_colorMask[2] ? 4 : 0 ) | ( s_colorMask[3] ? 8 : 0 ) ) : 0;
	Ctx( 0xA08E, cm );												// CB_TARGET_MASK
	Ctx( 0xA1E0, 0 );												// без смешивания
	Ctx( 0xA200, doDepth ? ( ( 1u << 1 ) | ( 1u << 2 ) | ( 7u << 4 ) ) : 0 );	// глубина: запись, ALWAYS
	// z_окна = z * (f-n)/2 + (f+n)/2 = clearDepth
	float zr = s_depthFar - s_depthNear;
	float zn = zr != 0.0f ? ( 2.0f * s_clearDepth - ( s_depthFar + s_depthNear ) ) / zr : 1.0f;
	if ( zn > 1.0f ) zn = 1.0f;
	if ( zn < -1.0f ) zn = -1.0f;
	const float q[6][8] = {
		{ -1, -1, zn, 1, 0, 0, 0, 0 }, { 1, -1, zn, 1, 0, 0, 0, 0 }, { -1, 1, zn, 1, 0, 0, 0, 0 },
		{ 1, -1, zn, 1, 0, 0, 0, 0 }, { 1, 1, zn, 1, 0, 0, 0, 0 }, { -1, 1, zn, 1, 0, 0, 0, 0 },
	};
	void *vb = Upload( q, sizeof( q ), 256 );
	if ( !vb ) return;
	Ctx( 0xA1B1, 0 ); Ctx( 0xA1C3, 4 ); Ctx( 0xA1C5, 4 );			// 1 параметр, позиция, цвет FP16
	Ctx( 0xA191, 0 ); Ctx( 0xA1B3, 2 ); Ctx( 0xA1B4, 2 ); Ctx( 0xA1B6, 1 ); Ctx( 0xA203, 0x10 );
	uint64_t a = (uint64_t)(uintptr_t)s_blitVs, va = (uint64_t)(uintptr_t)vb;
	const uint32_t vsr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), ( 2u << 0 ) | ( 1u << 6 ), 4u << 1 };
	SetRegs( 0x76, 0x2C00, 0x2C48, vsr, 4 );
	const uint32_t vsh[4] = { (uint32_t)va, (uint32_t)( va >> 32 & 0xFFFF ) | ( 32u << 16 ), 6, SEL_RGBA | ( 7u << 12 ) | ( 14u << 15 ) };
	SetRegs( 0x76, 0x2C00, 0x2C4C, vsh, 4 );
	a = (uint64_t)(uintptr_t)s_clearPs;
	const uint32_t psr[4] = { (uint32_t)( a >> 8 ), (uint32_t)( a >> 40 ), 0u, 4u << 1 };	// 4 VGPR, 8 SGPR; USER_SGPR = 4
	SetRegs( 0x76, 0x2C00, 0x2C08, psr, 4 );
	const uint32_t col[4] = { F2U( s_clearColor[0] ), F2U( s_clearColor[1] ), F2U( s_clearColor[2] ), F2U( s_clearColor[3] ) };
	SetRegs( 0x76, 0x2C00, 0x2C0C, col, 4 );
	Uc( 0xC242, 4 );
	Ctx( 0xA100, 0xFFFFFFFFu ); Ctx( 0xA101, 0 ); Ctx( 0xA102, 0 );
	*s_cmd++ = Pkt3( 0x2F, 1 ); *s_cmd++ = 1;
	*s_cmd++ = Pkt3( 0x2D, 2 ); *s_cmd++ = 6; *s_cmd++ = 2;
	if ( doColor && s_drawFbo == 0 ) s_clearedBackThisFrame = true;
}

static void *GpuCopy( const void *code, size_t bytes )
{
	void *p = GpuAlloc( bytes + 256, 256 );
	if ( p ) memcpy( p, code, bytes );
	return p;
}

static void DrawInit()
{
	s_enabled[GL_DITHER] = GL_TRUE;
	for ( int i = 0; i < 2; i++ ) s_upload[i] = (uint8_t *)GpuAlloc( UPLOAD_BYTES, 0x10000 );
#ifdef PS4GL_HOSTCHECK
	if ( const char *kb = getenv( "PS4GL_SPLIT_KB" ) )
	{
		s_uploadLimit = std::min( UPLOAD_BYTES, (size_t)atoi( kb ) << 10 );
		s_cmdLimitDwords = std::min( DCB_BYTES / 4, ( (size_t)atoi( kb ) << 10 ) / 4 + 4096 );
		ps4glLog( "ps4gl: host test: frames split at %llu KiB of uploads, %llu KiB of commands",
		          (unsigned long long)( s_uploadLimit >> 10 ), (unsigned long long)( s_cmdLimitDwords >> 8 ) );
	}
#endif
	s_blitVs = GpuCopy( g_blitVs, sizeof( g_blitVs ) );
	s_blitPs = GpuCopy( g_blitPs, sizeof( g_blitPs ) );
	s_clearPs = GpuCopy( g_clearPs, sizeof( g_clearPs ) );
	s_whiteTex.w = s_whiteTex.h = 1; s_whiteTex.pitch = 64; s_whiteTex.rows = 8; s_whiteTex.bpe = 4; s_whiteTex.bytes = 64 * 8 * 4;
	s_whiteTex.sel = SEL_RGBA;			// без этого все каналы = 0 (прозрачно-чёрная «белая» заглушка)
	s_blackTex = s_whiteTex;
	s_blackTex.mem = GpuAlloc( 64 * 8 * 4, 0x10000 );
	if ( s_blackTex.mem ) { uint32_t *b = (uint32_t *)s_blackTex.mem; for ( int i = 0; i < 64 * 8; i++ ) b[i] = 0xFF000000u; }
	s_whiteTex.mem = GpuAlloc( 64 * 8 * 4, 0x10000 );
	if ( s_whiteTex.mem ) memset( s_whiteTex.mem, 0xFF, 64 * 8 * 4 );
}
static void DrawFrameReset() { s_uploadOff = 0; }

// ---- объекты массивов вершин (VAO). Рабочее состояние лежит в s_attr и s_boundBuffer[1],
// а при смене объекта копируется: так рисованию не приходится каждый раз искать VAO ----
struct Vao { Attrib attr[16]; GLuint elements = 0; bool used = false; };
static std::map<GLuint, Vao> s_vaos;				// 0 — объект по умолчанию
static GLuint s_curVao;
static GLint s_packAlign = 4;						// glPixelStorei( GL_PACK_ALIGNMENT )

static bool CapOk( GLenum cap )
{
	switch ( cap )
	{
	case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_DITHER: case GL_POLYGON_OFFSET_FILL:
	case GL_SAMPLE_ALPHA_TO_COVERAGE: case GL_SAMPLE_COVERAGE: case GL_SCISSOR_TEST: case GL_STENCIL_TEST:
	case 0x8D69: case 0x8C89: return true;			// PRIMITIVE_RESTART_FIXED_INDEX, RASTERIZER_DISCARD
	}
	return false;
}

// =====================================================================
// Функции GL
// =====================================================================
extern "C" {

void glActiveTexture( GLenum u )
{
	if ( u < GL_TEXTURE0 || u >= GL_TEXTURE0 + 32 ) { GlError( GL_INVALID_ENUM ); return; }
	s_activeUnit = u - GL_TEXTURE0;
}
void glAttachShader( GLuint prog, GLuint sh )
{
		if ( !s_programs.count( prog ) || !s_shaders.count( sh ) ) return;
	( s_shaders[sh]->type == GL_VERTEX_SHADER ? s_programs[prog]->vs : s_programs[prog]->ps ) = sh;
}
// Timer entry points are available to direct callers. There is no GPU clock result.
static std::map<GLuint, GLenum> s_queries;
static GLuint s_elapsedQuery;
void glGenQueriesEXT( GLsizei n, GLuint *ids )
{
	if ( n < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	for ( int i = 0; i < n; i++ ) { ids[i] = NewName(); s_queries[ids[i]] = 0; }
}
GLboolean glIsQueryEXT( GLuint id )
{
	auto it = s_queries.find( id );
	return it != s_queries.end() && it->second != 0;
}
void glDeleteQueriesEXT( GLsizei n, const GLuint *ids )
{
	if ( n < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	for ( int i = 0; i < n; i++ )
	{
		if ( s_elapsedQuery == ids[i] ) s_elapsedQuery = 0;
		s_queries.erase( ids[i] );
	}
}
static bool SetQueryTarget( GLuint id, GLenum target )
{
	auto it = s_queries.find( id );
	if ( it == s_queries.end() || ( it->second && it->second != target ) )
		{ GlError( GL_INVALID_OPERATION ); return false; }
	it->second = target;
	return true;
}
void glBeginQueryEXT( GLenum target, GLuint id )
{
	if ( target != 0x88BF ) { GlError( GL_INVALID_ENUM ); return; }
	if ( s_elapsedQuery ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( SetQueryTarget( id, target ) ) s_elapsedQuery = id;
}
void glEndQueryEXT( GLenum target )
{
	if ( target != 0x88BF ) { GlError( GL_INVALID_ENUM ); return; }
	if ( !s_elapsedQuery ) GlError( GL_INVALID_OPERATION );
	s_elapsedQuery = 0;
}
void glQueryCounterEXT( GLuint id, GLenum target )
{
	if ( target != 0x8E28 ) { GlError( GL_INVALID_ENUM ); return; }
	SetQueryTarget( id, target );
}
static GLuint QueryResult( GLuint id, GLenum pname )
{
	if ( !glIsQueryEXT( id ) || id == s_elapsedQuery ) { GlError( GL_INVALID_OPERATION ); return 0; }
	if ( pname == 0x8867 ) return GL_TRUE; // QUERY_RESULT_AVAILABLE
	if ( pname != 0x8866 ) GlError( GL_INVALID_ENUM );
	return 0;
}
void glGetQueryObjectivEXT( GLuint id, GLenum pname, GLint *v ) { *v = QueryResult( id, pname ); }
void glGetQueryObjectuivEXT( GLuint id, GLenum pname, GLuint *v ) { *v = QueryResult( id, pname ); }
void glGetQueryObjecti64vEXT( GLuint id, GLenum pname, GLint64 *v ) { *v = QueryResult( id, pname ); }
void glGetQueryObjectui64vEXT( GLuint id, GLenum pname, GLuint64 *v ) { *v = QueryResult( id, pname ); }
void glBeginQuery( GLenum, GLuint ) { }
void glBindAttribLocation( GLuint prog, GLuint index, const GLchar *name )
{
		if ( s_programs.count( prog ) && name ) s_programs[prog]->attribLoc[name] = index;
}
void glBindBuffer( GLenum target, GLuint b )
{
	if ( !BufferTargetOk( target ) ) { GlError( GL_INVALID_ENUM ); return; }
	s_boundBuffer[BufferSlot( target )] = b;
}
void glBindFramebuffer( GLenum target, GLuint fb )
{
	if ( target != GL_FRAMEBUFFER && target != 0x8CA9 && target != 0x8CA8 ) { GlError( GL_INVALID_ENUM ); return; }
		if ( ( target == GL_FRAMEBUFFER || target == 0x8CA9 ) && s_drawFbo != fb ) s_fbChanged = true;
	if ( target == GL_FRAMEBUFFER || target == 0x8CA9 ) s_drawFbo = fb;		// DRAW
	if ( target == GL_FRAMEBUFFER || target == 0x8CA8 ) s_readFbo = fb;		// READ
}
void glBindRenderbuffer( GLenum, GLuint rb ) { s_boundRb = rb; }
void glBindSampler( GLuint unit, GLuint smp ) { s_boundSampler[unit & 31] = smp; }
void glBindTexture( GLenum target, GLuint tex )
{
		if ( target != GL_TEXTURE_2D ) { if ( tex ) s_unitNot2D[s_activeUnit & 31] = true; return; }	// кубы и 3D — позже
	s_bound2D[s_activeUnit & 31] = tex;
	if ( tex ) s_unitNot2D[s_activeUnit & 31] = false;
	if ( tex && !s_textures.count( tex ) ) { s_textures[tex] = new Texture(); s_textureCount++; }
}
void glBindVertexArray( GLuint id )
{
	if ( id && !s_vaos.count( id ) ) { GlError( GL_INVALID_OPERATION ); return; }
	Vao &cur = s_vaos[id];
	cur.used = true;
	if ( id == s_curVao ) return;
	Vao &old = s_vaos[s_curVao];
	for ( int i = 0; i < 16; i++ ) { old.attr[i] = s_attr[i]; s_attr[i] = cur.attr[i]; }
	old.elements = s_boundBuffer[1];
	s_boundBuffer[1] = cur.elements;
	s_curVao = id;
}
void glBlendColor( GLfloat r, GLfloat g, GLfloat b, GLfloat a ) { s_blendColor[0] = r; s_blendColor[1] = g; s_blendColor[2] = b; s_blendColor[3] = a; }
void glBlendEquation( GLenum e ) { s_blendEq = s_blendEqA = e; }
void glBlendFunc( GLenum src, GLenum dst ) { s_blendSrc = s_blendSrcA = src; s_blendDst = s_blendDstA = dst; }
void glBlitFramebuffer( GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter )
{
		if ( !( mask & GL_COLOR_BUFFER_BIT ) ) return;
	DoBlit( sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, filter );
	if ( s_drawFbo == 0 ) s_frameDrawsFb0++;
}
void glBufferData( GLenum target, GLsizeiptr size, const void *data, GLenum )
{
		if ( !BufferTargetOk( target ) ) { GlError( GL_INVALID_ENUM ); return; }
	if ( size < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	Buffer *b = FindBuffer( s_boundBuffer[BufferSlot( target )] );
	if ( !b ) { GlError( GL_INVALID_OPERATION ); return; }
	// всегда новая память: так делает и настоящий драйвер («осиротить» старую)
	if ( !BufferRealloc( b, (size_t)size, false ) ) return;
	if ( data && b->data ) memcpy( b->data, data, size );
}
void glBufferSubData( GLenum target, GLintptr off, GLsizeiptr size, const void *data )
{
	if ( !BufferTargetOk( target ) ) { GlError( GL_INVALID_ENUM ); return; }
	Buffer *b = FindBuffer( s_boundBuffer[BufferSlot( target )] );
	if ( !b || !b->data ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( off < 0 || size < 0 || (size_t)off > b->size || (size_t)size > b->size - (size_t)off ) { GlError( GL_INVALID_VALUE ); return; }
	if ( !data ) return;
	if ( !BufferBeforeWrite( b ) ) return;
	if ( b->data ) memcpy( (char *)b->data + off, data, size );
}
GLenum glCheckFramebufferStatus( GLenum ) { return GL_FRAMEBUFFER_COMPLETE; }
void glClear( GLbitfield mask )
{
		DoClear( mask );
}
void glClearColor( GLfloat r, GLfloat g, GLfloat b, GLfloat a ) { s_clearColor[0] = r; s_clearColor[1] = g; s_clearColor[2] = b; s_clearColor[3] = a; }
void glClearDepthf( GLfloat d ) { s_clearDepth = d; }
void glClearStencil( GLint ) {}
GLenum glClientWaitSync( GLsync, GLbitfield, GLuint64 ) { return GL_ALREADY_SIGNALED_; }
void glColorMask( GLboolean r, GLboolean g, GLboolean b, GLboolean a ) { s_colorMask[0] = r; s_colorMask[1] = g; s_colorMask[2] = b; s_colorMask[3] = a; }
void glCompileShader( GLuint ) { }
// ---- сжатые текстуры (DXT1/3/5) распаковываем при загрузке в RGBA8:
// в линейной раскладке видеокарта PS4 на BC-форматах зависала (кадр 3, опыт notex)
static inline void Rgb565( uint16_t c, uint8_t *o )
{
	uint32_t r = ( c >> 11 ) & 31, g = ( c >> 5 ) & 63, b = c & 31;
	o[0] = (uint8_t)( ( r << 3 ) | ( r >> 2 ) ); o[1] = (uint8_t)( ( g << 2 ) | ( g >> 4 ) ); o[2] = (uint8_t)( ( b << 3 ) | ( b >> 2 ) );
}
// цвет блока BC1/BC2/BC3: 8 байт -> 16 пикселей RGBA (альфа ставится 255 или 0 у «дырки» BC1)
static void DecodeColorBlock( const uint8_t *b, uint8_t out[16][4], bool bc1 )
{
	uint16_t c0 = (uint16_t)( b[0] | ( b[1] << 8 ) ), c1 = (uint16_t)( b[2] | ( b[3] << 8 ) );
	uint8_t pal[4][4];
	Rgb565( c0, pal[0] ); Rgb565( c1, pal[1] );
	pal[0][3] = pal[1][3] = 255;
	if ( !bc1 || c0 > c1 )
	{
		for ( int k = 0; k < 3; k++ )
		{
			pal[2][k] = (uint8_t)( ( 2 * pal[0][k] + pal[1][k] ) / 3 );
			pal[3][k] = (uint8_t)( ( pal[0][k] + 2 * pal[1][k] ) / 3 );
		}
		pal[2][3] = pal[3][3] = 255;
	}
	else
	{
		for ( int k = 0; k < 3; k++ ) { pal[2][k] = (uint8_t)( ( pal[0][k] + pal[1][k] ) / 2 ); pal[3][k] = 0; }
		pal[2][3] = 255; pal[3][3] = 0;
	}
	uint32_t bits = (uint32_t)b[4] | ( (uint32_t)b[5] << 8 ) | ( (uint32_t)b[6] << 16 ) | ( (uint32_t)b[7] << 24 );
	for ( int i = 0; i < 16; i++ ) memcpy( out[i], pal[( bits >> ( 2 * i ) ) & 3], 4 );
}
static void DecodeBlock( int kind, const uint8_t *b, uint8_t out[16][4] )
{
	if ( kind == 1 ) { DecodeColorBlock( b, out, true ); return; }
	DecodeColorBlock( b + 8, out, false );
	if ( kind == 2 )
	{
		for ( int i = 0; i < 16; i++ ) { uint32_t a = ( b[i / 2] >> ( 4 * ( i & 1 ) ) ) & 15; out[i][3] = (uint8_t)( a * 17 ); }
		return;
	}
	uint8_t a[8];
	a[0] = b[0]; a[1] = b[1];
	if ( a[0] > a[1] ) for ( int k = 1; k < 7; k++ ) a[k + 1] = (uint8_t)( ( ( 7 - k ) * a[0] + k * a[1] ) / 7 );
	else { for ( int k = 1; k < 5; k++ ) a[k + 1] = (uint8_t)( ( ( 5 - k ) * a[0] + k * a[1] ) / 5 ); a[6] = 0; a[7] = 255; }
	uint64_t bits = 0;
	for ( int k = 0; k < 6; k++ ) bits |= (uint64_t)b[2 + k] << ( 8 * k );
	for ( int i = 0; i < 16; i++ ) out[i][3] = a[( bits >> ( 3 * i ) ) & 7];
}
static int CompressedKind( GLenum ifmt )
{
	switch ( ifmt )
	{
	case 0x83F0: case 0x83F1: case 0x8C4C: case 0x8C4D: return 1;		// DXT1
	case 0x83F2: case 0x8C4E: return 2;									// DXT3
	}
	return 3;															// DXT5
}
// распаковать прямоугольник блоков в текстуру RGBA8 (x0, y0 — в пикселях, кратны 4)
static void DecodeInto( Texture *t, int kind, int x0, int y0, int w, int h, const uint8_t *src, size_t size, int level = 0 )
{
	if ( level < 0 || level >= t->levels || !t->mem ) return;
	TexBeforeCpuWrite( t, level == 0 && x0 == 0 && y0 == 0 && w >= t->w && h >= t->h );
	uint8_t *dstBase = (uint8_t *)t->mem + t->mipOff[level];
	int dPitch = t->mipPitch[level], dW = t->mipW[level], dH = t->mipH[level];
	int bw = ( w + 3 ) / 4, bh = ( h + 3 ) / 4, bb = kind == 1 ? 8 : 16;
	std::vector<uint8_t> rows( (size_t)bw * 4 * 4 * 4 );
	for ( int by = 0; by < bh; by++ )
	{
		if ( (size_t)( by + 1 ) * bw * bb > size ) break;
		for ( int bx = 0; bx < bw; bx++ )
		{
			uint8_t px[16][4];
			DecodeBlock( kind, src + ( (size_t)by * bw + bx ) * bb, px );
			for ( int yy = 0; yy < 4; yy++ ) memcpy( &rows[( (size_t)yy * bw * 4 + bx * 4 ) * 4], px[yy * 4], 16 );
		}
		for ( int yy = 0; yy < 4; yy++ )
		{
			int y = y0 + by * 4 + yy;
			if ( by * 4 + yy >= h || y >= dH ) break;
			int cw = w;
			if ( x0 + cw > dW ) cw = dW - x0;
			if ( cw <= 0 ) break;
			memcpy( dstBase + ( (size_t)y * dPitch + x0 ) * 4, &rows[(size_t)yy * bw * 4 * 4], (size_t)cw * 4 );
		}
	}
}
void glCompressedTexImage2D( GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h, GLint, GLsizei size, const void *data )
{
		Texture *t = BoundTex( target );
	if ( t && t->immutableFormat ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( t && level > 0 )
	{
		if ( t->mem && level < t->levels && w == t->mipW[level] && h == t->mipH[level] && t->bpe == 4 )
		{
			const uint8_t *src = UnpackSource( data );
			if ( src ) { DecodeInto( t, CompressedKind( ifmt ), 0, 0, w, h, src, (size_t)size, level ); t->filled |= 1u << level; }
		}
		return;
	}
	if ( !t || level != 0 ) return;
	t->compressedFormat = ifmt;
	TexChooseFormat( t, ( ifmt >= 0x8C4C && ifmt <= 0x8C4F ) ? 0x8C43 : GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE );
	if ( ifmt == 0x83F0 || ifmt == 0x8C4C ) t->sel = (SEL_RGBA & 0x1FF) | (1u << 9);
	if ( !TexAlloc( t, w, h ) ) return;
	const uint8_t *src = UnpackSource( data );
	if ( !src ) return;
	DecodeInto( t, CompressedKind( ifmt ), 0, 0, w, h, src, (size_t)size );
}
static bool DxtFormat( GLenum fmt )
{
	return ( fmt >= 0x83F0 && fmt <= 0x83F3 ) || ( fmt >= 0x8C4C && fmt <= 0x8C4F );
}
void glTexStorage2DEXT( GLenum target, GLsizei levels, GLenum fmt, GLsizei w, GLsizei h )
{
	if ( target != GL_TEXTURE_2D ) { GlError( GL_INVALID_ENUM ); return; }
	if ( w < 1 || h < 1 || w > 8192 || h > 8192 || levels < 1 || levels > 14 ||
	     ( std::max( w, h ) >> (levels - 1) ) == 0 ) { GlError( GL_INVALID_VALUE ); return; }
	Texture *t = BoundTex( target );
	if ( !t || t->immutableFormat ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( fmt != 0x8051 && fmt != 0x8058 && !DxtFormat( fmt ) ) { GlError( GL_INVALID_ENUM ); return; }
	Texture storage = *t;
	TexChooseFormat( &storage, fmt >= 0x8C4C && fmt <= 0x8C4F ? 0x8C43 : fmt, GL_RGBA, GL_UNSIGNED_BYTE );
	if ( !TexAlloc( &storage, w, h, levels ) ) return;
	storage.immutableFormat = fmt;
	storage.compressedFormat = DxtFormat( fmt ) ? fmt : 0;
	if ( fmt == 0x8051 || fmt == 0x83F0 || fmt == 0x8C4C ) storage.sel = (SEL_RGBA & 0x1FF) | (1u << 9);
	storage.filled = (1u << levels) - 1;
	*t = storage;
}

void glCompressedTexSubImage2D( GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                GLenum fmt, GLsizei size, const void *data )
{
	Texture *t = BoundTex( target );
	if ( target != GL_TEXTURE_2D || !DxtFormat( fmt ) ) { GlError( GL_INVALID_ENUM ); return; }
	if ( !t || !t->mem || t->compressedFormat != fmt ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( level < 0 || level >= t->levels || x < 0 || y < 0 || w < 0 || h < 0 ||
	     x > t->mipW[level] - w || y > t->mipH[level] - h ) { GlError( GL_INVALID_VALUE ); return; }
	if ( (x & 3) || (y & 3) || ((w & 3) && x + w != t->mipW[level]) ||
	     ((h & 3) && y + h != t->mipH[level]) ) { GlError( GL_INVALID_OPERATION ); return; }
	int kind = CompressedKind( fmt );
	if ( size != ((w+3)/4) * ((h+3)/4) * (kind == 1 ? 8 : 16) ) { GlError( GL_INVALID_VALUE ); return; }
	if ( s_boundBuffer[3] )
	{
		Buffer *b = FindBuffer( s_boundBuffer[3] );
		if ( !b || (uintptr_t)data > b->size || (size_t)size > b->size - (uintptr_t)data )
			{ GlError( GL_INVALID_OPERATION ); return; }
	}
	const uint8_t *src = UnpackSource( data );
	if ( !src || !w || !h ) return;
	DecodeInto( t, kind, x, y, w, h, src, size, level );
	t->filled |= 1u << level;
}

void glCopyTexSubImage2D( GLenum target, GLint level, GLint dx, GLint dy, GLint x, GLint y, GLsizei w, GLsizei h )
{
	Texture *tex = BoundTex( target );
	if ( target != GL_TEXTURE_2D ) { GlError( GL_INVALID_ENUM ); return; }
	if ( !tex || !tex->mem || tex->depth || tex->compressedFormat ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( level < 0 || level >= tex->levels || dx < 0 || dy < 0 || w < 0 || h < 0 ||
	     dx > tex->mipW[level] - w || dy > tex->mipH[level] - h ) { GlError( GL_INVALID_VALUE ); return; }
	Target read, dst;
	if ( !GetTarget( s_readFbo, read ) ) { GlError( GL_INVALID_FRAMEBUFFER_OPERATION ); return; }
	if ( !w || !h || !FrameRoom( 600, 4096 ) ) return;
	Texture src;
	if ( s_readFbo )
	{
		const Fbo &fb = s_fbos[s_readFbo];
		src = *( fb.colorRb ? s_rbs[fb.color] : TexOf( fb.color ) );
	}
	else
	{
		src.mem = read.color; src.w = read.w; src.h = read.h; src.pitch = read.pitch;
		src.sel = ((read.swap ? SEL_BGRA : SEL_RGBA) & 0x1FF) | (1u << 9);
	}
	dst.color = (uint8_t *)tex->mem + tex->mipOff[level];
	dst.w = tex->mipW[level]; dst.h = tex->mipH[level]; dst.pitch = tex->mipPitch[level];
	dst.rows = level ? dst.h : tex->rows;
	if ( dst.pitch * dst.rows < 64 ) dst.rows = 64 / dst.pitch;
	dst.cbFormat = tex->cbFormat; dst.cbNumber = tex->cbNumber; dst.swap = tex->bgra;
	int scale = read.scale;
	// Clip before scaling so even extreme out-of-bounds source coordinates are safe.
	int x0 = std::max( 0, x ), y0 = std::max( 0, y );
	int x1 = std::min<int64_t>( read.w / scale, (int64_t)x + w );
	int y1 = std::min<int64_t>( read.h / scale, (int64_t)y + h );
	if ( x1 <= x0 || y1 <= y0 ) return;
	dx += x0 - x; dy += y0 - y;
	BlitTexture( &src, dst, x0 * scale, read.flipY ? read.h - y0 * scale : y0 * scale,
	             x1 * scale, read.flipY ? read.h - y1 * scale : y1 * scale,
	             dx, dy, dx + x1 - x0, dy + y1 - y0, scale > 1 ? GL_LINEAR : GL_NEAREST );
	tex->filled |= 1u << level;
}
void glCopyTexImage2D( GLenum target, GLint level, GLenum fmt, GLint x, GLint y, GLsizei w, GLsizei h, GLint border )
{
	Texture *t = BoundTex( target );
	if ( target != GL_TEXTURE_2D || (fmt != GL_RGB && fmt != GL_RGBA && fmt != GL_ALPHA &&
	     fmt != GL_LUMINANCE && fmt != GL_LUMINANCE_ALPHA) ) { GlError( GL_INVALID_ENUM ); return; }
	if ( border || level < 0 || level >= 14 || w < 0 || h < 0 || w > (8192 >> level) || h > (8192 >> level) )
		{ GlError( GL_INVALID_VALUE ); return; }
	if ( !t || t->immutableFormat ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( !level )
	{
		TexChooseFormat( t, fmt, GL_RGBA, GL_UNSIGNED_BYTE );
		t->compressedFormat = 0;
		if ( !w || !h )
		{
			// an empty image: no memory (drawn as the white texture), never a T# of width 0
			if ( t->mem ) GpuFreeLater( t->mem, t->bytes );
			t->mem = NULL; t->bytes = 0; t->levels = 1;
			t->w = t->mipW[0] = w; t->h = t->mipH[0] = h;
			return;
		}
		if ( !TexAlloc( t, w, h ) ) return;
		if ( fmt == GL_RGB ) t->sel = (SEL_RGBA & 0x1FF) | (1u << 9);
		else if ( fmt == GL_ALPHA ) t->sel = 7u << 9;
		else if ( fmt != GL_RGBA ) t->sel = 4u | (4u << 3) | (4u << 6) | ((fmt == GL_LUMINANCE ? 1u : 7u) << 9);
	}
	else if ( level >= t->levels || w != t->mipW[level] || h != t->mipH[level] )
		{ GlError( GL_INVALID_OPERATION ); return; }
	glCopyTexSubImage2D( target, level, 0, 0, x, y, w, h );
}
void glCompressedTexImage3D( GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLsizei, const void * ) { }
void glCopyBufferSubData( GLenum rt, GLenum wt, GLintptr ro, GLintptr wo, GLsizeiptr size )
{
	Buffer *r = FindBuffer( s_boundBuffer[BufferSlot( rt )] ), *w = FindBuffer( s_boundBuffer[BufferSlot( wt )] );
	if ( r && w && r->data && w->data && (size_t)( ro + size ) <= r->size && (size_t)( wo + size ) <= w->size )
	{
		if ( !BufferBeforeWrite( w ) ) return;
		if ( w->data ) memmove( (char *)w->data + wo, (char *)r->data + ro, size );
	}
}
GLuint glCreateProgram( void )
{
		GLuint id = NewName();
	s_programs[id] = new Program();
	return id;
}
GLuint glCreateShader( GLenum type )
{
		GLuint id = NewName();
	Shader *sh = new Shader();
	sh->type = type;
	s_shaders[id] = sh;
	return id;
}
void glDeleteBuffers( GLsizei n, const GLuint *ids )
{
	for ( GLsizei i = 0; i < n; i++ )
	{
		Buffer *b = FindBuffer( ids[i] );
		if ( !b || b->deleted ) continue;				// 0, a name never made, or deleted twice
		if ( b->data ) GpuFreeLater( b->data, b->size ? b->size : 4 );
		*b = Buffer();
		b->deleted = true;
		s_freeBufferNames.push_back( ids[i] );
		// удалённый буфер отвязывается от текущих привязок и от текущего VAO
		for ( GLuint &bound : s_boundBuffer ) if ( bound == ids[i] ) bound = 0;
		for ( Attrib &a : s_attr ) if ( a.buffer == ids[i] ) { a.buffer = 0; a.offset = 0; }
	}
}
void glDeleteFramebuffers( GLsizei n, const GLuint *ids ) { for ( GLsizei i = 0; i < n; i++ ) s_fbos.erase( ids[i] ); }
void glDeleteProgram( GLuint id )
{
	auto it = s_programs.find( id );
	if ( it == s_programs.end() ) return;
	delete it->second;
	s_programs.erase( it );
	if ( s_curProgram == id ) s_curProgram = 0;
}
void glDeleteQueries( GLsizei, const GLuint * ) {}
void glDeleteRenderbuffers( GLsizei n, const GLuint *ids )
{
	for ( GLsizei i = 0; i < n; i++ )
	{
		auto it = s_rbs.find( ids[i] );
		if ( it == s_rbs.end() ) continue;
		if ( it->second->mem ) GpuFreeLater( it->second->mem, it->second->bytes );
		delete it->second;
		s_rbs.erase( it );
	}
}
void glDeleteSamplers( GLsizei, const GLuint * ) {}
void glDeleteShader( GLuint id )
{
	// не удаляем, пока на шейдер ссылается хоть одна программа
	for ( auto &pp : s_programs ) if ( pp.second->vs == id || pp.second->ps == id ) return;
	auto it = s_shaders.find( id );
	if ( it == s_shaders.end() ) return;
	ShaderFree( it->second );
	s_shaders.erase( it );
}
void glDeleteSync( GLsync ) {}
void glDeleteTextures( GLsizei n, const GLuint *ids )
{
	for ( GLsizei i = 0; i < n; i++ )
	{
		auto it = s_textures.find( ids[i] );
		if ( it == s_textures.end() ) continue;
		if ( it->second->mem ) GpuFreeLater( it->second->mem, it->second->bytes );
		delete it->second;
		s_textures.erase( it );
		s_textureCount--;
		for ( int u = 0; u < 32; u++ ) if ( s_bound2D[u] == ids[i] ) s_bound2D[u] = 0;
	}
}
void glDeleteVertexArrays( GLsizei n, const GLuint *ids )
{
	if ( n < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	for ( GLsizei i = 0; i < n; i++ )
	{
		if ( !ids[i] ) continue;						// объект по умолчанию не удаляется
		if ( ids[i] == s_curVao ) glBindVertexArray( 0 );
		s_vaos.erase( ids[i] );
	}
}
void glDepthFunc( GLenum f ) { s_depthFunc = f; }
void glDepthMask( GLboolean m ) { s_depthMask = m; }
void glDepthRangef( GLfloat n, GLfloat f ) { s_depthNear = n; s_depthFar = f; }
void glDetachShader( GLuint, GLuint ) {}		// связь нужна программе и после glLinkProgram
void glDisable( GLenum cap ) { if ( !CapOk( cap ) ) { GlError( GL_INVALID_ENUM ); return; } s_enabled[CapSlot( cap )] = GL_FALSE; }
void glDisableVertexAttribArray( GLuint i ) { if ( i < 16 ) s_attr[i].enabled = false; else GlError( GL_INVALID_VALUE ); }
void glDrawArrays( GLenum mode, GLint first, GLsizei count )
{
		DrawCommon( mode, count, false, 0, NULL, 0, first );
	if ( s_drawFbo == 0 ) s_frameDrawsFb0++;
}
void glDrawBuffers( GLsizei, const GLenum * ) { }
void glDrawRangeElements( GLenum mode, GLuint, GLuint, GLsizei count, GLenum type, const void *idx )
{
		DrawCommon( mode, count, true, type, idx, 0, 0 );
	if ( s_drawFbo == 0 ) s_frameDrawsFb0++;
}
void glEnable( GLenum cap ) { if ( !CapOk( cap ) ) { GlError( GL_INVALID_ENUM ); return; } s_enabled[CapSlot( cap )] = GL_TRUE; }
void glEnableVertexAttribArray( GLuint i ) { if ( i < 16 ) s_attr[i].enabled = true; else GlError( GL_INVALID_VALUE ); }
void glEndQuery( GLenum ) {}
GLsync glFenceSync( GLenum, GLbitfield ) { return (GLsync)(uintptr_t)1; }
void glFinish( void ) {}
void glFlush( void ) {}
void glFlushMappedBufferRange( GLenum, GLintptr, GLsizeiptr ) {}
void glFramebufferRenderbuffer( GLenum target, GLenum att, GLenum, GLuint rb )
{
		GLuint fb = target == 0x8CA8 ? s_readFbo : s_drawFbo;
	if ( !fb ) return;
	Fbo &f = s_fbos[fb];
	if ( att == GL_COLOR_ATTACHMENT0 ) { f.color = rb; f.colorRb = true; }
	else if ( att == GL_DEPTH_ATTACHMENT || att == 0x821A ) { f.depth = rb; f.depthRb = true; }	// DEPTH_STENCIL
}
void glFramebufferTexture2D( GLenum target, GLenum att, GLenum, GLuint tex, GLint )
{
		GLuint fb = target == 0x8CA8 ? s_readFbo : s_drawFbo;
	if ( !fb ) return;
	Fbo &f = s_fbos[fb];
	if ( att == GL_COLOR_ATTACHMENT0 ) { f.color = tex; f.colorRb = false; }
	else if ( att == GL_DEPTH_ATTACHMENT || att == 0x821A ) { f.depth = tex; f.depthRb = false; }
}
void glFrontFace( GLenum m ) { s_frontFace = m; }
static void GenNames( GLsizei n, GLuint *ids )
{
	if ( n < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	for ( GLsizei i = 0; i < n; i++ ) ids[i] = NewName();
}
void glGenBuffers( GLsizei n, GLuint *ids )
{
	if ( n < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	for ( GLsizei i = 0; i < n; i++ )
	{
		// a deleted name only comes back after 1024 others were deleted: a stale
		// reference (another VAO's attribute) then rarely meets a new buffer
		if ( s_freeBufferNames.size() > 1024 )
		{
			ids[i] = s_freeBufferNames.front();
			s_freeBufferNames.pop_front();
			s_buffers[ids[i]] = Buffer();
			continue;
		}
		if ( s_buffers.size() >= 0x7FFFFFFF ) { GlError( GL_OUT_OF_MEMORY ); ids[i] = 0; continue; }
		ids[i] = (GLuint)s_buffers.size();
		s_buffers.push_back( Buffer() );
	}
}
void glGenFramebuffers( GLsizei n, GLuint *ids ) { GenNames( n, ids ); }
void glGenQueries( GLsizei n, GLuint *ids ) { GenNames( n, ids ); }
void glGenRenderbuffers( GLsizei n, GLuint *ids ) { GenNames( n, ids ); }
void glGenSamplers( GLsizei n, GLuint *ids ) { GenNames( n, ids ); }
void glGenTextures( GLsizei n, GLuint *ids ) { GenNames( n, ids ); }
void glGenVertexArrays( GLsizei n, GLuint *ids )
{
	GenNames( n, ids );
	for ( GLsizei i = 0; i < n; i++ ) s_vaos[ids[i]];
}
void glGetIntegerv( GLenum pname, GLint *v );
void glGetBooleanv( GLenum pname, GLboolean *v )
{
	GLint values[4] = {};
	glGetIntegerv( pname, values );
	for ( int i = 0; v && i < (pname == GL_VIEWPORT ? 4 : 1); i++ ) v[i] = values[i] != 0;
}
GLenum glGetError( void ) { GLenum e = s_glError; s_glError = GL_NO_ERROR; return e; }
void glGetFloatv( GLenum pname, GLfloat *v )
{
	GLint values[4] = {};
	glGetIntegerv( pname, values );
	for ( int i = 0; v && i < (pname == GL_VIEWPORT ? 4 : 1); i++ ) v[i] = (GLfloat)values[i];
}
void glGetFramebufferAttachmentParameteriv( GLenum, GLenum, GLenum, GLint *v ) { if ( v ) *v = 0; }
void glGetIntegerv( GLenum pname, GLint *v )
{
	if ( !v ) return;
	switch ( pname )
	{
	case GL_MAX_TEXTURE_SIZE: case GL_MAX_RENDERBUFFER_SIZE: case GL_MAX_CUBE_MAP_TEXTURE_SIZE: *v = 8192; return;
	case GL_MAX_3D_TEXTURE_SIZE_: *v = 2048; return;
	case GL_MAX_ARRAY_TEXTURE_LAYERS_: *v = 256; return;
	case GL_MAX_VERTEX_ATTRIBS: *v = 16; return;
	case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: *v = 16; return;
	case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: *v = 32; return;
	case GL_MAX_VERTEX_UNIFORM_VECTORS: *v = 256; return;
	case GL_MAX_FRAGMENT_UNIFORM_VECTORS: *v = 224; return;
	case GL_MAX_VARYING_VECTORS: *v = 16; return;
	case GL_MAX_SAMPLES_: *v = 1; return;
	case GL_MAX_DRAW_BUFFERS_: case GL_MAX_COLOR_ATTACHMENTS_: *v = 4; return;
	case GL_MAJOR_VERSION_: *v = 2; return;
	case GL_MINOR_VERSION_: *v = 0; return;
	case GL_FRAMEBUFFER_BINDING_: *v = (GLint)s_drawFbo; return;
	case GL_VIEWPORT: memcpy( v, s_viewport, sizeof( s_viewport ) ); return;
	case GL_NUM_EXTENSIONS_: *v = 0; return;
	case 0x85B5: *v = (GLint)s_curVao; return;				// VERTEX_ARRAY_BINDING
	case GL_ACTIVE_TEXTURE: *v = GL_TEXTURE0 + s_activeUnit; return;
	case GL_TEXTURE_BINDING_2D: *v = s_bound2D[s_activeUnit]; return;
	case GL_CURRENT_PROGRAM: *v = s_curProgram; return;
	case GL_ARRAY_BUFFER_BINDING: *v = (GLint)s_boundBuffer[0]; return;
	case GL_ELEMENT_ARRAY_BUFFER_BINDING: *v = (GLint)s_boundBuffer[1]; return;
	case GL_PACK_ALIGNMENT: *v = s_packAlign; return;
	case GL_UNPACK_ALIGNMENT: *v = (GLint)s_unpackAlign; return;
	case GL_IMPLEMENTATION_COLOR_READ_FORMAT: *v = GL_RGBA; return;
	case GL_IMPLEMENTATION_COLOR_READ_TYPE: *v = GL_UNSIGNED_BYTE; return;
	default: *v = 0; return;
	}
}
void glGetProgramInfoLog( GLuint, GLsizei, GLsizei *len, GLchar *log ) { if ( len ) *len = 0; if ( log ) log[0] = 0; }
void glGetProgramiv( GLuint id, GLenum pname, GLint *v )
{
	if ( !v ) return;
	*v = 0;
	if ( pname == GL_LINK_STATUS || pname == GL_VALIDATE_STATUS )
		*v = s_programs.count( id ) && s_programs[id]->linked ? 1 : 0;
}
void glGetQueryObjectuiv( GLuint, GLenum, GLuint *v ) { if ( v ) *v = 1; }
void glGetShaderInfoLog( GLuint, GLsizei, GLsizei *len, GLchar *log ) { if ( len ) *len = 0; if ( log ) log[0] = 0; }
void glGetShaderiv( GLuint id, GLenum pname, GLint *v )
{
	if ( !v ) return;
	*v = 0;
	if ( pname == GL_COMPILE_STATUS ) *v = s_shaders.count( id ) && s_shaders[id]->valid ? 1 : 0;
	else if ( pname == GL_SHADER_TYPE ) *v = s_shaders.count( id ) ? (GLint)s_shaders[id]->type : 0;
}
const GLubyte *glGetString( GLenum name )
{
	switch ( name )
	{
	case GL_VENDOR: return (const GLubyte *)"PS4GL_GNM";
	case GL_RENDERER: return (const GLubyte *)"PS4GL_GNM";
	case GL_VERSION: return (const GLubyte *)"OpenGL ES 2.0 PS4GL_GNM";
	case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
	case GL_EXTENSIONS:
		return (const GLubyte *)"GL_OES_vertex_array_object GL_OES_element_index_uint GL_OES_rgb8_rgba8 GL_EXT_texture_compression_s3tc GL_EXT_texture_storage";
	default: return (const GLubyte *)"";
	}
}
void glGetSynciv( GLsync, GLenum pname, GLsizei, GLsizei *len, GLint *v ) { if ( len ) *len = 1; if ( v ) *v = pname == GL_SYNC_STATUS_ ? GL_SIGNALED_ : 0; }
GLint glGetUniformLocation( GLuint prog, const GLchar *name )
{
	if ( !name || !s_programs.count( prog ) ) return -1;
	Program *p = s_programs[prog];
	// «имя[индекс]» -> имя и индекс; location = номер * 1024 + индекс
	std::string base = name;
	int idx = 0;
	size_t br = base.find( '[' );
	if ( br != std::string::npos ) { idx = atoi( base.c_str() + br + 1 ); base.resize( br ); }
	for ( size_t i = 0; i < p->uniforms.size(); i++ )
		if ( p->uniforms[i].name == base ) return (GLint)( i * 1024 + ( idx & 1023 ) );
	return -1;
}
GLboolean glIsEnabled( GLenum cap ) { if ( !CapOk( cap ) ) { GlError( GL_INVALID_ENUM ); return GL_FALSE; } return s_enabled[CapSlot( cap )]; }
GLboolean glIsTexture( GLuint t ) { return t ? GL_TRUE : GL_FALSE; }
GLboolean glIsVertexArray( GLuint id )
{
	auto it = s_vaos.find( id );
	return id && it != s_vaos.end() && it->second.used ? GL_TRUE : GL_FALSE;	// имя становится объектом при первой привязке
}
void glLinkProgram( GLuint id )
{
		if ( !s_programs.count( id ) ) { GlError( GL_INVALID_VALUE ); return; }
	Program *p = s_programs[id];
	if ( !LinkProgram( id, p ) )
	{
		static int s_said;
		if ( s_said++ < 10 ) ps4glLog( "ps4gl: program %u failed to link (VS %u, PS %u)", id, p->vs, p->ps );
	}
}
void *glMapBufferRange( GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access )
{
		Buffer *b = FindBuffer( s_boundBuffer[BufferSlot( target )] );
	if ( b && b->data )
	{
		if ( access & 0x0008 )
		{
			if ( !BufferRealloc( b, b->size, false ) ) return NULL;
		}
		else if ( !( access & 0x0020 ) && !BufferBeforeWrite( b ) ) return NULL;
	}
	if ( !b || !b->data || (size_t)( off + len ) > b->size )
	{
		GlError( GL_INVALID_VALUE );
		static int s_bad;
		if ( s_bad++ < 5 ) ps4glLog( "ps4gl: glMapBufferRange out of range (%u, %lld+%lld)", s_boundBuffer[BufferSlot( target )], (long long)off, (long long)len );
		return NULL;
	}
	return (char *)b->data + off;
}
void glPixelStorei( GLenum p, GLint v )
{
	if ( p != GL_UNPACK_ALIGNMENT && p != GL_PACK_ALIGNMENT ) return;
	if ( v != 1 && v != 2 && v != 4 && v != 8 ) { GlError( GL_INVALID_VALUE ); return; }
	if ( p == GL_PACK_ALIGNMENT ) s_packAlign = v; else s_unpackAlign = v;
}
void glPolygonOffset( GLfloat factor, GLfloat units ) { s_polyFactor = factor; s_polyUnits = units; }
void glReadBuffer( GLenum ) {}
// Читает цель glBindFramebuffer( GL_READ_FRAMEBUFFER ). Кадр копится до показа, поэтому сначала
// отправляем нарисованное и ждём видеокарту: вызов медленный, для скриншотов и проверок.
void glReadPixels( GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void *px )
{
	if ( w < 0 || h < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	if ( ( fmt != GL_RGBA && fmt != GL_RGB && fmt != 0x80E1 ) || type != GL_UNSIGNED_BYTE ) { GlError( GL_INVALID_ENUM ); return; }
	Target t;
	if ( !GetTarget( s_readFbo, t ) ) { GlError( GL_INVALID_FRAMEBUFFER_OPERATION ); return; }
	if ( t.cbFormat != 0xA || t.cbNumber != 0 ) { GlError( GL_INVALID_OPERATION ); return; }	// только 8 бит на канал
	const int comps = fmt == GL_RGB ? 3 : 4;
	const size_t row = ( (size_t)w * comps + s_packAlign - 1 ) / s_packAlign * s_packAlign;
	uint8_t *out = (uint8_t *)px;
	if ( s_boundBuffer[2] )							// PIXEL_PACK_BUFFER: px — смещение в буфере
	{
		Buffer *b = FindBuffer( s_boundBuffer[2] );
		const size_t off = (uintptr_t)px, need = w && h ? row * ( h - 1 ) + (size_t)w * comps : 0;
		if ( !b || !b->data || off + need > b->size ) { GlError( GL_INVALID_OPERATION ); return; }
		if ( !BufferBeforeWrite( b ) ) return;
		out = (uint8_t *)b->data + off;
	}
	if ( !out ) return;
	// пиксели за краем цели не трогаем
	const int s = t.scale, appW = t.w / s, appH = t.h / s;
	const int x0 = x > 0 ? x : 0, y0 = y > 0 ? y : 0;
	const int x1 = (int64_t)x + w < appW ? x + w : appW, y1 = (int64_t)y + h < appH ? y + h : appH;
	if ( x0 >= x1 || y0 >= y1 ) return;
	if ( !FrameRoom( 1024, 0 ) ) return;
	if ( !SubmitAndWait() ) { GlError( GL_OUT_OF_MEMORY ); return; }
	const int n = x1 - x0;
	const size_t srcRow = (size_t)n * s * 4;
	std::vector<uint8_t> line( srcRow * s );		// видеопамять читается медленно: сначала копия строк
	for ( int yy = y0; yy < y1; yy++ )
	{
		// у GL строка 0 внизу; в кадре экрана строка 0 памяти — верх
		const int memY = t.flipY ? appH - 1 - yy : yy;
		for ( int r = 0; r < s; r++ )
			memcpy( &line[srcRow * r], (const uint8_t *)t.color + ( ( (size_t)memY * s + r ) * t.pitch + (size_t)x0 * s ) * 4, srcRow );
		uint8_t *d = out + (size_t)( yy - y ) * row + (size_t)( x0 - x ) * comps;
		for ( int xx = 0; xx < n; xx++, d += comps )
		{
			// при суперсэмплинге — среднее, как на экране
			uint32_t sum[4] = {};
			for ( int r = 0; r < s; r++ )
				for ( int k = 0; k < s; k++ )
				{
					const uint8_t *p = &line[srcRow * r + ( (size_t)xx * s + k ) * 4];
					for ( int j = 0; j < 4; j++ ) sum[j] += p[j];
				}
			const uint32_t div = (uint32_t)( s * s );
			for ( int j = 0; j < 4; j++ ) sum[j] = ( sum[j] + div / 2 ) / div;
			const uint8_t cr = (uint8_t)sum[t.swap ? 2 : 0], cg = (uint8_t)sum[1], cb = (uint8_t)sum[t.swap ? 0 : 2];
			const uint8_t ca = s_readFbo ? (uint8_t)sum[3] : 255;		// у экрана нет альфы
			d[0] = fmt == 0x80E1 ? cb : cr; d[1] = cg; d[2] = fmt == 0x80E1 ? cr : cb;
			if ( comps == 4 ) d[3] = ca;
		}
	}
}
void glRenderbufferStorageMultisample( GLenum, GLsizei, GLenum ifmt, GLsizei w, GLsizei h )
{
		if ( !s_boundRb ) return;
	Texture *&t = s_rbs[s_boundRb];
	if ( !t ) t = new Texture();
	bool depth = ifmt == 0x88F0 || ifmt == 0x81A5 || ifmt == 0x81A6 || ifmt == 0x81A7 || ifmt == 0x8CAC || ifmt == 0x8CAD;
	TexChooseFormat( t, ifmt, depth ? 0x1902 : GL_RGBA, GL_UNSIGNED_BYTE );
	TexAlloc( t, w, h );
}
void glSamplerParameterf( GLuint, GLenum, GLfloat ) {}		// LOD/анизотропия — позже
void glSamplerParameterfv( GLuint, GLenum, const GLfloat * ) {}
void glSamplerParameteri( GLuint smp, GLenum p, GLint v )
{
	SamplerObj &o = s_samplers[smp];
	if ( p == GL_TEXTURE_WRAP_S ) o.wrapS = v; else if ( p == GL_TEXTURE_WRAP_T ) o.wrapT = v;
	else if ( p == GL_TEXTURE_MIN_FILTER ) o.minF = v; else if ( p == GL_TEXTURE_MAG_FILTER ) o.magF = v;
}
void glScissor( GLint x, GLint y, GLsizei w, GLsizei h )
{
	if ( w < 0 || h < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	s_scissor[0] = x; s_scissor[1] = y; s_scissor[2] = w; s_scissor[3] = h;
}
void glShaderBinary( GLsizei n, const GLuint *ids, GLenum, const void *bin, GLsizei len )
{
		for ( GLsizei i = 0; i < n; i++ )
	{
		if ( !s_shaders.count( ids[i] ) ) { GlError( GL_INVALID_VALUE ); continue; }
		Shader *sh = s_shaders[ids[i]];
		sh->valid = ParseSb( sh, (const uint8_t *)bin, (size_t)len );
		if ( !sh->valid )
		{
			GlError( GL_INVALID_VALUE );
			static int s_said;
			if ( s_said++ < 10 ) ps4glLog( "ps4gl: shader %u: bad binary (%d bytes)", ids[i], (int)len );
		}
	}
}
void glShaderSource( GLuint, GLsizei, const GLchar *const *, const GLint * ) { }
void glStencilFunc( GLenum, GLint, GLuint ) {}
void glStencilFuncSeparate( GLenum, GLenum, GLint, GLuint ) {}
void glStencilMask( GLuint ) {}
void glStencilOp( GLenum, GLenum, GLenum ) {}
void glStencilOpSeparate( GLenum, GLenum, GLenum, GLenum ) {}
void glTexImage2D( GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint, GLenum fmt, GLenum type, const void *px )
{
		if ( target != GL_TEXTURE_2D ) { GlError( GL_INVALID_ENUM ); return; }		// кубические текстуры пока не поддержаны
	if ( level < 0 || w < 0 || h < 0 || w > 8192 || h > 8192 ) { GlError( GL_INVALID_VALUE ); return; }
	Texture *t = BoundTex( target );
	if ( t && t->immutableFormat ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( t && level > 0 )
	{
		if ( t->mem && level < t->levels && w == t->mipW[level] && h == t->mipH[level] && ( px || s_boundBuffer[3] ) )
		{
			TexUpload( t, 0, 0, w, h, fmt, type, px, level );
			t->filled |= 1u << level;
		}
		return;
	}
	if ( !t || level != 0 ) return;	// кубы и 3D — позже
	t->compressedFormat = 0;
	TexChooseFormat( t, (GLenum)ifmt, fmt, type );
	if ( !TexAlloc( t, w, h ) ) return;
	if ( px || s_boundBuffer[3] ) TexUpload( t, 0, 0, w, h, fmt, type, px );
}
void glTexImage3D( GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void * ) { }
void glTexParameterfv( GLenum, GLenum, const GLfloat * ) {}
void glTexParameteri( GLenum target, GLenum p, GLint v )
{
	Texture *t = BoundTex( target );
	if ( !t ) return;
	if ( p == GL_TEXTURE_WRAP_S ) t->wrapS = v; else if ( p == GL_TEXTURE_WRAP_T ) t->wrapT = v;
	else if ( p == GL_TEXTURE_MIN_FILTER ) t->minF = v; else if ( p == GL_TEXTURE_MAG_FILTER ) t->magF = v;
}
void glTexSubImage2D( GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void *px )
{
		Texture *t = BoundTex( target );
	if ( !t || !t->mem || t->block != 1 ) { GlError( GL_INVALID_OPERATION ); return; }
	if ( level < 0 || level >= t->levels || x < 0 || y < 0 || w < 0 || h < 0 ||
	     x > t->mipW[level] - w || y > t->mipH[level] - h ) { GlError( GL_INVALID_VALUE ); return; }
	TexUpload( t, x, y, w, h, fmt, type, px, level );
	if ( level > 0 && x == 0 && y == 0 && w == t->mipW[level] && h == t->mipH[level] ) { t->filled |= 1u << level; }
}
void glUniform1f( GLint loc, GLfloat v ) { UniformWrite( loc, &v, 4, false, 0 ); }
void glUniform1i( GLint loc, GLint v ) { UniformWrite( loc, &v, 4, true, v ); }
void glUniform4fv( GLint loc, GLsizei count, const GLfloat *v ) { if ( v && count > 0 ) UniformWrite( loc, v, (size_t)count * 16, false, 0 ); }
GLboolean glUnmapBuffer( GLenum ) { return GL_TRUE; }
void glUseProgram( GLuint id )
{
	if ( id && !s_programs.count( id ) ) { GlError( GL_INVALID_VALUE ); return; }
	if ( id && !s_programs[id]->linked ) { GlError( GL_INVALID_OPERATION ); return; }
	s_curProgram = id;
}
void glGetVertexAttribiv( GLuint i, GLenum pname, GLint *v )
{
	if ( i >= 16 ) { GlError( GL_INVALID_VALUE ); return; }
	const Attrib &a = s_attr[i];
	switch ( pname )
	{
	case GL_VERTEX_ATTRIB_ARRAY_ENABLED: *v = a.enabled; break;
	case GL_VERTEX_ATTRIB_ARRAY_SIZE: *v = a.size; break;
	case GL_VERTEX_ATTRIB_ARRAY_STRIDE: *v = a.stride; break;
	case GL_VERTEX_ATTRIB_ARRAY_TYPE: *v = a.type; break;
	case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: *v = a.norm; break;
	case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: *v = a.buffer; break;
	case GL_CURRENT_VERTEX_ATTRIB:
		for ( int k = 0; k < 4; k++ ) v[k] = (GLint)__builtin_roundf( s_currentAttrib[i].v[k] );
		break;
	default: GlError( GL_INVALID_ENUM );
	}
}
void glGetVertexAttribfv( GLuint i, GLenum pname, GLfloat *v )
{
	if ( i >= 16 ) { GlError( GL_INVALID_VALUE ); return; }
	if ( pname == GL_CURRENT_VERTEX_ATTRIB ) memcpy( v, s_currentAttrib[i].v, sizeof( s_currentAttrib[i].v ) );
	else { GLint value = 0; glGetVertexAttribiv( i, pname, &value ); *v = (GLfloat)value; }
}
void glGetVertexAttribPointerv( GLuint i, GLenum pname, void **v )
{
	if ( i >= 16 ) { GlError( GL_INVALID_VALUE ); return; }
	if ( pname != GL_VERTEX_ATTRIB_ARRAY_POINTER ) { GlError( GL_INVALID_ENUM ); return; }
	*v = (void *)s_attr[i].offset;
}
void glVertexAttrib4f( GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w )
{
	if ( i >= 16 ) { GlError( GL_INVALID_VALUE ); return; }
	s_currentAttrib[i] = { { x, y, z, w } };
}
void glVertexAttrib1f( GLuint i, GLfloat x ) { glVertexAttrib4f( i, x, 0, 0, 1 ); }
void glVertexAttrib1fv( GLuint i, const GLfloat *v ) { glVertexAttrib1f( i, v[0] ); }
void glVertexAttrib2f( GLuint i, GLfloat x, GLfloat y ) { glVertexAttrib4f( i, x, y, 0, 1 ); }
void glVertexAttrib2fv( GLuint i, const GLfloat *v ) { glVertexAttrib2f( i, v[0], v[1] ); }
void glVertexAttrib3f( GLuint i, GLfloat x, GLfloat y, GLfloat z ) { glVertexAttrib4f( i, x, y, z, 1 ); }
void glVertexAttrib3fv( GLuint i, const GLfloat *v ) { glVertexAttrib3f( i, v[0], v[1], v[2] ); }
void glVertexAttrib4fv( GLuint i, const GLfloat *v ) { glVertexAttrib4f( i, v[0], v[1], v[2], v[3] ); }
void glVertexAttribPointer( GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *ptr )
{
		if ( i >= 16 || stride < 0 || ( ( size < 1 || size > 4 ) && size != 0x80E1 ) ) { GlError( GL_INVALID_VALUE ); return; }
	Attrib &a = s_attr[i];
	a.size = size; a.type = type; a.norm = norm; a.stride = stride;
	a.buffer = s_boundBuffer[0]; a.offset = (uintptr_t)ptr;
}
void glViewport( GLint x, GLint y, GLsizei w, GLsizei h )
{
	if ( w < 0 || h < 0 ) { GlError( GL_INVALID_VALUE ); return; }
	s_viewport[0] = x; s_viewport[1] = y; s_viewport[2] = w; s_viewport[3] = h;
}
void glWaitSync( GLsync, GLbitfield, GLuint64 ) {}
void glDrawRangeElementsBaseVertex( GLenum mode, GLuint, GLuint, GLsizei count, GLenum type, const void *idx, GLint base )
{
	DrawCommon( mode, count, true, type, idx, base, 0 );
}

// ---- остальное из OpenGL ES 2 ----
void glDrawElements( GLenum mode, GLsizei count, GLenum type, const void *idx ) { DrawCommon( mode, count, true, type, idx, 0, 0 ); }
GLint glGetAttribLocation( GLuint prog, const GLchar *name )
{
	if ( !name || !s_programs.count( prog ) ) return -1;
	Program *p = s_programs[prog];
	Shader *vs = p->linked && s_shaders.count( p->vs ) ? s_shaders[p->vs] : NULL;
	if ( !vs ) return -1;
	for ( int k = 0; k < p->nAttribs; k++ )
		if ( vs->ins[k] == name ) return p->vsAttribLoc[k];
	return -1;
}
void glUniform2f( GLint loc, GLfloat x, GLfloat y ) { const GLfloat v[2] = { x, y }; UniformWrite( loc, v, 8, false, 0 ); }
void glUniform3f( GLint loc, GLfloat x, GLfloat y, GLfloat z ) { const GLfloat v[3] = { x, y, z }; UniformWrite( loc, v, 12, false, 0 ); }
void glUniform4f( GLint loc, GLfloat x, GLfloat y, GLfloat z, GLfloat w ) { const GLfloat v[4] = { x, y, z, w }; UniformWrite( loc, v, 16, false, 0 ); }
void glUniform2i( GLint loc, GLint x, GLint y ) { const GLint v[2] = { x, y }; UniformWrite( loc, v, 8, false, 0 ); }
void glUniform3i( GLint loc, GLint x, GLint y, GLint z ) { const GLint v[3] = { x, y, z }; UniformWrite( loc, v, 12, false, 0 ); }
void glUniform4i( GLint loc, GLint x, GLint y, GLint z, GLint w ) { const GLint v[4] = { x, y, z, w }; UniformWrite( loc, v, 16, false, 0 ); }
// элементы массива лежат в буфере констант с шагом 16 байт
static void UniformArray( GLint loc, GLsizei count, const void *v, int comps )
{
	if ( !v || loc < 0 ) return;
	for ( GLsizei i = 0; i < count; i++ )
		UniformWrite( loc + i, (const uint8_t *)v + (size_t)i * comps * 4, (size_t)comps * 4, false, 0 );
}
void glUniform1fv( GLint loc, GLsizei count, const GLfloat *v ) { UniformArray( loc, count, v, 1 ); }
void glUniform2fv( GLint loc, GLsizei count, const GLfloat *v ) { UniformArray( loc, count, v, 2 ); }
void glUniform3fv( GLint loc, GLsizei count, const GLfloat *v ) { UniformArray( loc, count, v, 3 ); }
void glUniform1iv( GLint loc, GLsizei count, const GLint *v )
{
	if ( !v || loc < 0 ) return;
	for ( GLsizei i = 0; i < count; i++ ) UniformWrite( loc + i, &v[i], 4, true, v[i] );
}
void glUniform2iv( GLint loc, GLsizei count, const GLint *v ) { UniformArray( loc, count, v, 2 ); }
void glUniform3iv( GLint loc, GLsizei count, const GLint *v ) { UniformArray( loc, count, v, 3 ); }
void glUniform4iv( GLint loc, GLsizei count, const GLint *v ) { UniformArray( loc, count, v, 4 ); }
// матрицы лежат столбцами по 16 байт (и mat2, и mat3)
void glUniformMatrix2fv( GLint loc, GLsizei count, GLboolean, const GLfloat *v )
{
	if ( !v || loc < 0 ) return;
	for ( GLsizei i = 0; i < count; i++ )
		for ( int c = 0; c < 2; c++ ) UniformWrite( loc + i * 2 + c, v + i * 4 + c * 2, 8, false, 0 );
}
void glUniformMatrix3fv( GLint loc, GLsizei count, GLboolean, const GLfloat *v )
{
	if ( !v || loc < 0 ) return;
	for ( GLsizei i = 0; i < count; i++ )
		for ( int c = 0; c < 3; c++ ) UniformWrite( loc + i * 3 + c, v + i * 9 + c * 3, 12, false, 0 );
}
void glUniformMatrix4fv( GLint loc, GLsizei count, GLboolean, const GLfloat *v )
{
	if ( v && count > 0 ) UniformWrite( loc, v, (size_t)count * 64, false, 0 );
}
void glTexParameterf( GLenum target, GLenum p, GLfloat v ) { glTexParameteri( target, p, (GLint)v ); }
void glTexParameteriv( GLenum target, GLenum p, const GLint *v ) { if ( v ) glTexParameteri( target, p, v[0] ); }
void glCullFace( GLenum mode ) { s_cullFace = mode; }
void glBlendFuncSeparate( GLenum srcRgb, GLenum dstRgb, GLenum srcA, GLenum dstA )
{
	s_blendSrc = srcRgb; s_blendDst = dstRgb; s_blendSrcA = srcA; s_blendDstA = dstA;
}
void glBlendEquationSeparate( GLenum rgb, GLenum alpha ) { s_blendEq = rgb; s_blendEqA = alpha; }
void glRenderbufferStorage( GLenum target, GLenum ifmt, GLsizei w, GLsizei h ) { glRenderbufferStorageMultisample( target, 0, ifmt, w, h ); }
// мип-уровни усреднением 2x2 (только RGBA8 со сторонами — степенями двойки)
void glGenerateMipmap( GLenum target )
{
	Texture *t = BoundTex( target );
	if ( !t || !t->mem || t->bpe != 4 || t->block != 1 ) return;
	TexBeforeCpuWrite( t, false );
	for ( int l = 1; l < t->sampleLevels; l++ )
	{
		const uint8_t *src = (const uint8_t *)t->mem + t->mipOff[l - 1];
		uint8_t *dst = (uint8_t *)t->mem + t->mipOff[l];
		const size_t sp = (size_t)t->mipPitch[l - 1] * 4;
		for ( int y = 0; y < t->mipH[l]; y++ )
		{
			uint8_t *d = dst + (size_t)y * t->mipPitch[l] * 4;
			const uint8_t *s0 = src + (size_t)y * 2 * sp, *s1 = s0 + sp;
			for ( int x = 0; x < t->mipW[l]; x++, d += 4, s0 += 8, s1 += 8 )
				for ( int c = 0; c < 4; c++ ) d[c] = (uint8_t)( ( s0[c] + s0[c + 4] + s1[c] + s1[c + 4] + 2 ) >> 2 );
		}
		t->filled |= 1u << l;
	}
}
void glLineWidth( GLfloat ) {}
void glHint( GLenum, GLenum ) {}
void glSampleCoverage( GLfloat, GLboolean ) {}
void glReleaseShaderCompiler( void ) {}
void glValidateProgram( GLuint ) {}
void glStencilMaskSeparate( GLenum, GLuint ) {}

}	// extern "C"

// Таблица имя -> функция для ps4glGetProcAddress
struct GlEntry { const char *name; void *fn; };
static const GlEntry s_glTable[] =
{
#define PS4GL_FN( name ) { #name, (void *)&name },
#include "gen/ps4gl_functions.inc"
PS4GL_FN( glGenQueriesEXT )
PS4GL_FN( glIsQueryEXT )
PS4GL_FN( glDeleteQueriesEXT )
PS4GL_FN( glBeginQueryEXT )
PS4GL_FN( glEndQueryEXT )
PS4GL_FN( glQueryCounterEXT )
PS4GL_FN( glGetQueryObjectivEXT )
PS4GL_FN( glGetQueryObjectuivEXT )
PS4GL_FN( glGetQueryObjecti64vEXT )
PS4GL_FN( glGetQueryObjectui64vEXT )
PS4GL_FN( glTexStorage2DEXT )
PS4GL_FN( glCompressedTexSubImage2D )
PS4GL_FN( glCopyTexSubImage2D )
PS4GL_FN( glCopyTexImage2D )
PS4GL_FN( glGetVertexAttribiv )
PS4GL_FN( glGetVertexAttribfv )
PS4GL_FN( glGetVertexAttribPointerv )
PS4GL_FN( glVertexAttrib4f )
PS4GL_FN( glVertexAttrib1f )
PS4GL_FN( glVertexAttrib1fv )
PS4GL_FN( glVertexAttrib2f )
PS4GL_FN( glVertexAttrib2fv )
PS4GL_FN( glVertexAttrib3f )
PS4GL_FN( glVertexAttrib3fv )
PS4GL_FN( glVertexAttrib4fv )
#undef PS4GL_FN
	{ NULL, NULL }
};

void *ps4glGetProcAddress( const char *name )
{
	// те же VAO под именами расширения GL_OES_vertex_array_object
	if ( !strcmp( name, "glBindVertexArrayOES" ) ) return (void *)&glBindVertexArray;
	if ( !strcmp( name, "glGenVertexArraysOES" ) ) return (void *)&glGenVertexArrays;
	if ( !strcmp( name, "glDeleteVertexArraysOES" ) ) return (void *)&glDeleteVertexArrays;
	if ( !strcmp( name, "glIsVertexArrayOES" ) || !strcmp( name, "glIsVertexArray" ) ) return (void *)&glIsVertexArray;
	for ( const GlEntry *e = s_glTable; e->name; e++ )
		if ( !strcmp( e->name, name ) )
			return e->fn;
	return NULL;
}
