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
static FILE *s_logFile;   // the log lines (stdout and stderr are redirected too)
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
	// the log's own stream: doesn't depend on stdout's redirection working
	s_logFile = fopen(path, "ab");
	if(s_logFile == NULL)
		return;
	setvbuf(s_logFile, NULL, _IOLBF, 4096);
	s_logOpen = true;
	// what the game, librw and OpenAL print
	if(freopen(path, "ab", stdout))
		setvbuf(stdout, NULL, _IOLBF, 4096);
	if(freopen(path, "ab", stderr))
		setvbuf(stderr, NULL, _IONBF, 0);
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
	FILE *out = s_logFile ? s_logFile : stdout;
	fputs(buf, out);
	fputc('\n', out);
	if(out != stdout)
		fflush(out);
	pthread_mutex_unlock(&s_logMutex);
}

// printf-like, for code that ends its lines with \n (librw): one log line
extern "C" int
PS4_Printf(const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	size_t len = strlen(buf);
	while(len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
		buf[--len] = '\0';
	if(len > 0)
		PS4_Log("%s", buf);
	return n;
}

extern "C" int
PS4_LogFd(void)
{
	return s_logFile ? fileno(s_logFile) : -1;
}

extern "C" void
PS4_LogFlush(void)
{
	if(s_logFile)
		fflush(s_logFile);
	fflush(stdout);
	fflush(stderr);
}
