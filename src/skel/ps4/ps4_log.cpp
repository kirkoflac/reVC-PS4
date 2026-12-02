// ps4_log.cpp -- the log: <game folder>/revc.log (or /data/reVC/revc.log when
// the game files weren't found), the previous one kept as revc.old.log.
// Everything the game, librw and OpenAL print (stdout and stderr) goes there.
// An empty file "nolog.txt" in the folder turns it off.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>

#include "ps4_platform.h"

static bool s_logOpen;
static pthread_mutex_t s_logMutex = PTHREAD_MUTEX_INITIALIZER;

extern "C" void
PS4_LogOpen(const char *dir)
{
	char path[512], old[512], off[512];
	if(s_logOpen)
		return;
	PS4_MakeDirs(dir);
	snprintf(off, sizeof(off), "%s/nolog.txt", dir);
	FILE *f = fopen(off, "rb");
	if(f){
		fclose(f);
		return;
	}
	snprintf(path, sizeof(path), "%s/revc.log", dir);
	snprintf(old, sizeof(old), "%s/revc.old.log", dir);
	remove(old);
	rename(path, old);
	// truncate, then both streams in append mode (O_APPEND: their writes
	// can't overwrite each other)
	f = fopen(path, "wb");
	if(f == NULL)
		return;
	fclose(f);
	if(freopen(path, "ab", stdout) == NULL)
		return;
	freopen(path, "ab", stderr);
	setvbuf(stdout, NULL, _IOLBF, 4096);
	setvbuf(stderr, NULL, _IONBF, 0);
	s_logOpen = true;
}

extern "C" void
PS4_Log(const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	pthread_mutex_lock(&s_logMutex);
	fputs(buf, stdout);
	fputc('\n', stdout);
	pthread_mutex_unlock(&s_logMutex);
}

extern "C" void
PS4_LogFlush(void)
{
	fflush(stdout);
	fflush(stderr);
}
