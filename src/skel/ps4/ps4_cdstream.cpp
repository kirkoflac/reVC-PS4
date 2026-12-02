// ps4_cdstream.cpp -- CdStream (the .img streaming reads) for the PS4.
//
// As in reVC-PS3: one reader thread takes the queued reads (oldest first)
// while the game goes on; a channel says STREAM_READING until its read is
// done, and CdStreamSync waits for it. Only pthread mutexes and condition
// variables (libkernel's): no semaphores, no signals.

#include "common.h"
#include "crossplatform.h"

#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>

#include "CdStream.h"
#include "rwcore.h"

#include "ps4_platform.h"

#ifdef FLUSHABLE_STREAMING
bool flushStream[MAX_CDCHANNELS];
#endif

struct CdChannel
{
	int32 nStatus;
	bool busy;		// queued or being read (the buffer is the thread's)
	void *buffer;
	int32 img;
	uint32 sector, sectors;
	uint32 seq;		// order of the requests (the oldest first)
};

static char gCdImageNames[MAX_CDIMAGES+1][64];
static int gImgFd[MAX_CDIMAGES];
static bool gImgOpen[MAX_CDIMAGES];
static int32 gNumImages;
static int32 gNumChannels;
static CdChannel *gChannels;
static int32 lastPosnRead;

static bool gCdThreadOn;
static pthread_t gCdThread;
static pthread_mutex_t gCdMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gCdWork = PTHREAD_COND_INITIALIZER;
static pthread_cond_t gCdDone = PTHREAD_COND_INITIALIZER;
static bool gCdQuit;
static uint32 gCdSeq;
static uint32 gCdErrors;

static int32
ReadSectors(int32 img, void *buffer, uint32 sector, uint32 sectors)
{
	size_t bytes = (size_t)sectors * CDSTREAM_SECTOR_SIZE;
	off_t pos = (off_t)sector * CDSTREAM_SECTOR_SIZE;
	uint8 *dst = (uint8*)buffer;
	size_t done = 0;
	while(done < bytes){
		ssize_t n = pread(gImgFd[img], dst + done, bytes - done, pos + done);
		if(n <= 0)
			break;
		done += n;
	}
	// a short read at the end of the image is fine (the last file)
	if(done == 0){
		if(++gCdErrors <= 20)
			PS4_Log("[cd] read error: image %d sector %u, %u sectors", img, sector, sectors);
		return STREAM_ERROR;
	}
	return STREAM_NONE;
}

static void*
CdThreadMain(void *)
{
	pthread_mutex_lock(&gCdMutex);
	while(!gCdQuit){
		CdChannel *ch = nil;
		for(int32 i = 0; i < gNumChannels; i++)
			if(gChannels[i].busy && (ch == nil || (int32)(gChannels[i].seq - ch->seq) < 0))
				ch = &gChannels[i];
		if(ch == nil){
			pthread_cond_wait(&gCdWork, &gCdMutex);
			continue;
		}
		int32 img = ch->img;
		void *buffer = ch->buffer;
		uint32 sector = ch->sector, sectors = ch->sectors;
		pthread_mutex_unlock(&gCdMutex);
		int32 status = ReadSectors(img, buffer, sector, sectors);
		pthread_mutex_lock(&gCdMutex);
		ch->nStatus = status;
		ch->busy = false;
		pthread_cond_broadcast(&gCdDone);
	}
	pthread_mutex_unlock(&gCdMutex);
	return nil;
}

static void
CdThreadStart(void)
{
	gCdQuit = false;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128*1024);
	int ret = pthread_create(&gCdThread, &attr, CdThreadMain, nil);
	pthread_attr_destroy(&attr);
	if(ret != 0){
		PS4_Log("[cd] reader thread not created (%d): reads on the game thread", ret);
		return;
	}
	gCdThreadOn = true;
}

static void
CdThreadStop(void)
{
	if(!gCdThreadOn)
		return;
	pthread_mutex_lock(&gCdMutex);
	gCdQuit = true;
	pthread_cond_signal(&gCdWork);
	pthread_mutex_unlock(&gCdMutex);
	pthread_join(gCdThread, nil);
	gCdThreadOn = false;
}

void
CdStreamInitThread(void)
{
}

void
CdStreamInit(int32 numChannels)
{
	gNumImages = 0;
	gNumChannels = numChannels;
	gChannels = (CdChannel*)calloc(numChannels, sizeof(CdChannel));
	CdThreadStart();
}

uint32
GetGTA3ImgSize(void)
{
	if(!gImgOpen[0])
		return 0;
	off_t size = lseek(gImgFd[0], 0, SEEK_END);
	return size < 0 ? 0 : (uint32)size;
}

void
CdStreamShutdown(void)
{
	CdStreamRemoveImages();
	CdThreadStop();
	free(gChannels);
	gChannels = nil;
}

int32
CdStreamRead(int32 channel, void *buffer, uint32 offset, uint32 size)
{
	ASSERT(channel < gNumChannels);
	lastPosnRead = size + offset;

	int32 img = _GET_INDEX(offset);
	CdChannel *ch = &gChannels[channel];
	if(img >= MAX_CDIMAGES || !gImgOpen[img]){
		ch->nStatus = STREAM_ERROR;
		return STREAM_SUCCESS;
	}

	if(gCdThreadOn){
		pthread_mutex_lock(&gCdMutex);
		if(ch->busy){
			// still reading the last one: as the PC's CdStream, the same
			// request is taken as done, another one isn't taken
			bool same = ch->img == img && ch->sector == _GET_OFFSET(offset) && ch->sectors >= size;
			pthread_mutex_unlock(&gCdMutex);
			return same ? STREAM_SUCCESS : STREAM_NONE;
		}
		ch->buffer = buffer;
		ch->img = img;
		ch->sector = _GET_OFFSET(offset);
		ch->sectors = size;
		ch->seq = gCdSeq++;
		ch->nStatus = STREAM_NONE;
		ch->busy = true;
		pthread_cond_signal(&gCdWork);
		pthread_mutex_unlock(&gCdMutex);
		return STREAM_SUCCESS;
	}
	ch->nStatus = ReadSectors(img, buffer, _GET_OFFSET(offset), size);
	return STREAM_SUCCESS;
}

int32
CdStreamGetStatus(int32 channel)
{
	CdChannel *ch = &gChannels[channel];
	int32 status;
	pthread_mutex_lock(&gCdMutex);
	if(ch->busy)
		status = STREAM_READING;
	else{
		status = ch->nStatus;
		ch->nStatus = STREAM_NONE;
	}
	pthread_mutex_unlock(&gCdMutex);
	return status;
}

int32
CdStreamGetLastPosn(void)
{
	return lastPosnRead;
}

int32
CdStreamSync(int32 channel)
{
#ifdef FLUSHABLE_STREAMING
	flushStream[channel] = false;
#endif
	int32 status;
	pthread_mutex_lock(&gCdMutex);
	while(gChannels[channel].busy)
		pthread_cond_wait(&gCdDone, &gCdMutex);
	status = gChannels[channel].nStatus;
	pthread_mutex_unlock(&gCdMutex);
	return status;
}

void
AddToQueue(Queue *queue, int32 item)
{
	queue->items[queue->tail] = item;
	queue->tail = (queue->tail + 1) % queue->size;
}

int32
GetFirstInQueue(Queue *queue)
{
	if(queue->head == queue->tail)
		return -1;
	return queue->items[queue->head];
}

void
RemoveFirstInQueue(Queue *queue)
{
	if(queue->head == queue->tail)
		return;
	queue->head = (queue->head + 1) % queue->size;
}

bool
CdStreamAddImage(char const *path)
{
	ASSERT(gNumImages < MAX_CDIMAGES);
	if(gNumImages >= MAX_CDIMAGES)
		return false;

	int fd = -1;
	char *real = casepath(path);
	fd = open(real ? real : path, O_RDONLY);
	if(fd < 0){
		PS4_Log("[cd] can't open image %s%s%s", path, real ? " -> " : "", real ? real : "");
		free(real);
		return false;
	}
	free(real);
	gImgFd[gNumImages] = fd;
	gImgOpen[gNumImages] = true;
	snprintf(gCdImageNames[gNumImages], sizeof(gCdImageNames[0]), "%s", path);
	PS4_Log("[cd] image %d: %s", gNumImages, path);
	gNumImages++;
	return true;
}

char*
CdStreamGetImageName(int32 cd)
{
	ASSERT(cd < MAX_CDIMAGES);
	if(gImgOpen[cd])
		return gCdImageNames[cd];
	return nil;
}

void
CdStreamRemoveImages(void)
{
	// no read of the thread left on a file being closed
	for(int32 c = 0; c < gNumChannels; c++)
		CdStreamSync(c);
	for(int32 i = 0; i < gNumImages; i++){
		if(gImgOpen[i])
			close(gImgFd[i]);
		gImgOpen[i] = false;
	}
	gNumImages = 0;
}

int32
CdStreamGetNumImages(void)
{
	return gNumImages;
}
