// ps4_intro.cpp -- the intro video at start-up (gamefiles/intro.mpg in the
// PKG), before the game loads. MPEG-1 video + MP2 audio, decoded on the CPU
// with pl_mpeg (MIT, vendor/pl_mpeg): no system video library, so nothing
// beyond what the game itself loads. The picture is drawn with a small YUV
// shader to the screen, the sound goes to its own sceAudioOut port (closed
// before the game opens its own).
//
// CROSS, CIRCLE or OPTIONS skips it. It isn't played when
// /data/reVC/nointro.txt exists, or when the last start crashed while it was
// playing (a marker file, as the audio start-up).

#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>

#ifdef __FreeBSD__
#include <orbis/Pigletv2VSH.h>
#else
#include <GLES2/gl2.h>
#endif
#include <orbis/AudioOut.h>
#include <orbis/Pad.h>

#include "../../../vendor/pl_mpeg/pl_mpeg.h"	// implementation: ps4_plmpeg.c

#include "ps4_platform.h"

#ifndef PS4_BUNDLE_DIR
#define PS4_BUNDLE_DIR "/app0/gamefiles"
#endif

extern "C" uint64_t sceKernelGetProcessTime(void);
extern "C" const char *g_PS4_BUILD;

#define INTRO_FILE PS4_BUNDLE_DIR "/intro.mpg"
#define INTRO_OFF PS4_DATA_DIR "/nointro.txt"
#define INTRO_MARKER PS4_DATA_DIR "/intro_crashed.txt"

// --- sound: a ring of interleaved float stereo, fed by the decoder, played
// by a thread in blocks of AUDIO_GRAIN frames (sceAudioOutOutput blocks for
// one block, which paces it)

enum { AUDIO_GRAIN = 256, AUDIO_RATE = 48000, RING_FRAMES = AUDIO_RATE*2 };
static float s_ring[RING_FRAMES*2];
static uint32_t s_ringRead, s_ringWrite;	// in frames, wrap around RING_FRAMES
static pthread_mutex_t s_ringMutex = PTHREAD_MUTEX_INITIALIZER;
static volatile bool s_audioStop;
static volatile uint64_t s_framesPlayed;	// what went to the port: the clock
static int32_t s_port = -1;

static uint32_t
RingFill(void)
{
	return (s_ringWrite - s_ringRead + RING_FRAMES) % RING_FRAMES;
}

static void
RingPush(const float *interleaved, uint32_t frames)
{
	pthread_mutex_lock(&s_ringMutex);
	for(uint32_t i = 0; i < frames && RingFill() < RING_FRAMES-1; i++){
		s_ring[s_ringWrite*2] = interleaved[i*2];
		s_ring[s_ringWrite*2+1] = interleaved[i*2+1];
		s_ringWrite = (s_ringWrite+1) % RING_FRAMES;
	}
	pthread_mutex_unlock(&s_ringMutex);
}

static void*
AudioThread(void*)
{
	static float block[AUDIO_GRAIN*2];
	while(!s_audioStop){
		pthread_mutex_lock(&s_ringMutex);
		uint32_t n = RingFill();
		if(n > AUDIO_GRAIN) n = AUDIO_GRAIN;
		for(uint32_t i = 0; i < n; i++){
			block[i*2] = s_ring[s_ringRead*2];
			block[i*2+1] = s_ring[s_ringRead*2+1];
			s_ringRead = (s_ringRead+1) % RING_FRAMES;
		}
		pthread_mutex_unlock(&s_ringMutex);
		// silence for what's missing (the decoder is behind, or the end)
		for(uint32_t i = n; i < AUDIO_GRAIN; i++)
			block[i*2] = block[i*2+1] = 0.0f;
		sceAudioOutOutput(s_port, block);
		s_framesPlayed += AUDIO_GRAIN;
	}
	return NULL;
}

// --- picture

static const char *s_vs =
	"attribute vec2 a_pos;\n"
	"uniform vec2 u_scale;\n"
	"uniform vec2 u_texScale;\n"
	"varying vec2 v_tex;\n"
	"void main()\n"
	"{\n"
	"	v_tex = vec2(a_pos.x*0.5 + 0.5, 0.5 - a_pos.y*0.5) * u_texScale;\n"
	"	gl_Position = vec4(a_pos*u_scale, 0.0, 1.0);\n"
	"}\n";
// BT.601, video range (what ffmpeg's mpeg1video writes)
static const char *s_fs =
	"precision mediump float;\n"
	"varying vec2 v_tex;\n"
	"uniform sampler2D u_y;\n"
	"uniform sampler2D u_cb;\n"
	"uniform sampler2D u_cr;\n"
	"void main()\n"
	"{\n"
	"	float y = (texture2D(u_y, v_tex).r - 0.0625) * 1.164;\n"
	"	float cb = texture2D(u_cb, v_tex).r - 0.5;\n"
	"	float cr = texture2D(u_cr, v_tex).r - 0.5;\n"
	"	gl_FragColor = vec4(y + 1.596*cr, y - 0.391*cb - 0.813*cr, y + 2.018*cb, 1.0);\n"
	"}\n";

static GLuint
Compile(GLenum type, const char *src)
{
	GLuint sh = glCreateShader(type);
	glShaderSource(sh, 1, &src, NULL);
	glCompileShader(sh);
	GLint ok = 0;
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if(!ok){
		char log[512] = "";
		glGetShaderInfoLog(sh, sizeof(log), NULL, log);
		PS4_Log("[intro] shader error: %s", log);
		glDeleteShader(sh);
		return 0;
	}
	return sh;
}

static bool
FileExists(const char *path)
{
	FILE *f = fopen(path, "rb");
	if(f == NULL)
		return false;
	fclose(f);
	return true;
}

// a marker of this build (as sampman_oal.cpp's audio marker): set while the
// intro plays, so a crash in it skips it at the next start
static bool
MarkerSet(void)
{
	char line[512], build[512];
	FILE *f = fopen(INTRO_MARKER, "rb");
	if(f == NULL)
		return false;
	build[0] = '\0';
	if(fgets(line, sizeof(line), f) == NULL || fgets(build, sizeof(build), f) == NULL)
		build[0] = '\0';
	fclose(f);
	build[strcspn(build, "\r\n")] = '\0';
	return strcmp(build, g_PS4_BUILD) == 0;
}

static void
Marker(bool set)
{
	if(!set){
		remove(INTRO_MARKER);
		return;
	}
	FILE *f = fopen(INTRO_MARKER, "wb");
	if(f){
		fputs("reVC crashed while playing the intro: this build skips it now. Delete this file to see it again.\n", f);
		fprintf(f, "%s\n", g_PS4_BUILD);
		fclose(f);
	}
}

static void
UploadPlane(GLuint tex, const plm_plane_t *p, bool first)
{
	glBindTexture(GL_TEXTURE_2D, tex);
	if(first)
		glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, p->width, p->height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, p->data);
	else
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p->width, p->height, GL_LUMINANCE, GL_UNSIGNED_BYTE, p->data);
}

extern "C" void
PS4_PlayIntro(void)
{
	if(FileExists(INTRO_OFF)){
		PS4_Log("[intro] off (%s)", INTRO_OFF);
		return;
	}
	if(MarkerSet()){
		PS4_Log("[intro] the last start crashed during the intro: skipped (%s)", INTRO_MARKER);
		return;
	}
	plm_t *plm = plm_create_with_filename(INTRO_FILE);
	if(plm == NULL){
		PS4_Log("[intro] %s not found", INTRO_FILE);
		return;
	}
	Marker(true);
	plm_set_audio_enabled(plm, 1);
	plm_set_loop(plm, 0);
	int w = plm_get_width(plm), h = plm_get_height(plm);
	double fps = plm_get_framerate(plm);
	int rate = plm_get_samplerate(plm);
	bool haveAudio = plm_get_num_audio_streams(plm) > 0 && rate == AUDIO_RATE;
	PS4_Log("[intro] %s: %dx%d, %.2f fps, %.1f s, audio %d Hz%s", INTRO_FILE, w, h, fps,
		plm_get_duration(plm), rate, haveAudio ? "" : " (not played)");
	if(w <= 0 || h <= 0 || fps <= 0.0){
		plm_destroy(plm);
		Marker(false);
		return;
	}
	if(haveAudio)
		plm_set_audio_lead_time(plm, (double)AUDIO_GRAIN*4 / AUDIO_RATE);

	// GL
	GLuint vs = Compile(GL_VERTEX_SHADER, s_vs);
	GLuint fs = vs ? Compile(GL_FRAGMENT_SHADER, s_fs) : 0;
	if(fs == 0){
		if(vs) glDeleteShader(vs);
		plm_destroy(plm);
		Marker(false);
		return;
	}
	GLuint prog = glCreateProgram();
	glBindAttribLocation(prog, 0, "a_pos");
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glLinkProgram(prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	GLint linked = 0;
	glGetProgramiv(prog, GL_LINK_STATUS, &linked);
	if(!linked){
		PS4_Log("[intro] link error");
		glDeleteProgram(prog);
		plm_destroy(plm);
		Marker(false);
		return;
	}
	GLuint tex[3];
	glGenTextures(3, tex);
	for(int i = 0; i < 3; i++){
		glBindTexture(GL_TEXTURE_2D, tex[i]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	static const float quad[] = { -1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,  1.0f, 1.0f };
	GLuint vbo;
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glUseProgram(prog);
	glUniform1i(glGetUniformLocation(prog, "u_y"), 0);
	glUniform1i(glGetUniformLocation(prog, "u_cb"), 1);
	glUniform1i(glGetUniformLocation(prog, "u_cr"), 2);
	// the picture fills the 16:9 screen keeping its shape
	float sx = 1.0f, sy = 1.0f;
	float aspect = (float)w / h;
	if(aspect > 16.0f/9.0f) sy = (16.0f/9.0f) / aspect;
	else sx = aspect / (16.0f/9.0f);
	glUniform2f(glGetUniformLocation(prog, "u_scale"), sx, sy);
	GLint texScaleLoc = glGetUniformLocation(prog, "u_texScale");
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glEnableVertexAttribArray(0);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glViewport(0, 0, 1920, 1080);

	// sound
	pthread_t audioThread;
	bool audioRunning = false;
	if(haveAudio){
		int32_t r = sceAudioOutInit();
		s_port = sceAudioOutOpen(0xFF, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_GRAIN, AUDIO_RATE,
			ORBIS_AUDIO_OUT_PARAM_FORMAT_FLOAT_STEREO);
		PS4_Log("[intro] sceAudioOutInit 0x%08x, sceAudioOutOpen 0x%08x", (unsigned)r, (unsigned)s_port);
		if(s_port >= 0){
			s_audioStop = false;
			s_framesPlayed = 0;
			s_ringRead = s_ringWrite = 0;
			pthread_attr_t attr;
			pthread_attr_init(&attr);
			pthread_attr_setstacksize(&attr, 64*1024);
			audioRunning = pthread_create(&audioThread, &attr, AudioThread, NULL) == 0;
			pthread_attr_destroy(&attr);
		}
		if(!audioRunning)
			haveAudio = false;
	}

	// play: the clock is the sound that went out (or the time without it);
	// frames are decoded when due, the sound kept a quarter second ahead
	uint64_t start = sceKernelGetProcessTime();
	PS4_PadRead();
	uint32_t prevButtons = PS4_PadButtons();
	bool first = true, skipped = false;
	int shown = 0, dropped = 0;
	plm_frame_t *frame = NULL;
	double nextFrameTime = 0.0;
	for(;;){
		double now = haveAudio ? (double)s_framesPlayed / AUDIO_RATE
		                       : (sceKernelGetProcessTime() - start) / 1e6;
		if(haveAudio)
			while(RingFill() < AUDIO_RATE/4){
				plm_samples_t *s = plm_decode_audio(plm);
				if(s == NULL) break;
				RingPush(s->interleaved, s->count);
			}
		int decoded = 0;
		while(nextFrameTime <= now){
			plm_frame_t *f = plm_decode_video(plm);
			if(f == NULL) break;
			frame = f;
			decoded++;
			nextFrameTime = f->time + 1.0/fps;
		}
		bool newFrame = decoded > 0;
		if(decoded > 1)
			dropped += decoded-1;	// decoding fell behind: only the last is shown
		if(newFrame){
			UploadPlane(tex[0], &frame->y, first);
			glActiveTexture(GL_TEXTURE1);
			UploadPlane(tex[1], &frame->cb, first);
			glActiveTexture(GL_TEXTURE2);
			UploadPlane(tex[2], &frame->cr, first);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, tex[0]);
			if(first){
				// the planes are macroblock-sized: show only the picture
				glUniform2f(texScaleLoc, (float)frame->width / frame->y.width,
					(float)frame->height / frame->y.height);
				first = false;
			}
			glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
			PS4GL_SwapBuffers();
			shown++;
		}
		PS4_PadRead();
		uint32_t b = PS4_PadButtons();
		uint32_t pressed = b & ~prevButtons;
		prevButtons = b;
		if(pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_OPTIONS)){
			skipped = true;
			break;
		}
		if(plm_has_ended(plm) && (!haveAudio || RingFill() == 0))
			break;
		// safety: never longer than the video and 5 seconds
		if((sceKernelGetProcessTime() - start) / 1e6 > plm_get_duration(plm) + 5.0)
			break;
		if(!newFrame)
			usleep(2000);
	}
	PS4_Log("[intro] %s after %.1f s: %d frames shown, %d dropped", skipped ? "skipped" : "ended",
		(sceKernelGetProcessTime() - start) / 1e6, shown, dropped);

	if(audioRunning){
		s_audioStop = true;
		pthread_join(audioThread, NULL);
		sceAudioOutClose(s_port);
		s_port = -1;
	}
	plm_destroy(plm);

	// leave GL as librw expects to find it
	glClear(GL_COLOR_BUFFER_BIT);
	PS4GL_SwapBuffers();
	glDisableVertexAttribArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDeleteBuffers(1, &vbo);
	glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteTextures(3, tex);
	glUseProgram(0);
	glDeleteProgram(prog);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	Marker(false);
}
