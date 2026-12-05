// ps4_crash.cpp -- when the game crashes on the PS4: the signal, the faulting
// code and data addresses and the call stack (frame pointers: the PS4 build
// keeps them) in the log, then the usual crash. The addresses are logged
// with the run-time address of PS4_InstallCrashHandler (the anchor), so they
// map to the build's revc.elf:
//   elf address = logged address - anchor@run + anchor@elf (nm revc.elf)
//
// The PS4 kernel is FreeBSD 9: its amd64 ucontext/mcontext layout is used
// (the toolchain's headers don't describe it).

#if defined(__FreeBSD__)
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>

#include "ps4_platform.h"

// FreeBSD's signal interface, declared here: the toolchain's signal.h mixes
// FreeBSD's struct sigaction with musl's flag values, signal numbers and
// stack_t, which the PS4 kernel doesn't use
struct FbsdSigaction {
	void (*handler)(int, void*, void*);
	int flags;
	uint32_t mask[4];
};
struct FbsdStack {
	void *sp;
	size_t size;
	int flags;
};
extern "C" int sigaction(int, const FbsdSigaction*, FbsdSigaction*);
extern "C" int sigaltstack(const FbsdStack*, FbsdStack*);
enum { FBSD_SIGILL = 4, FBSD_SIGABRT = 6, FBSD_SIGFPE = 8, FBSD_SIGBUS = 10, FBSD_SIGSEGV = 11 };
enum { FBSD_SA_ONSTACK = 0x0001, FBSD_SA_SIGINFO = 0x0040 };
// struct __siginfo: si_signo, si_errno, si_code, si_pid, si_uid, si_status, si_addr
#define SI_CODE(info) (((const int*)(info))[2])
#define SI_ADDR(info) (*(void* const*)((const char*)(info) + 24))

extern "C" void PS4_InstallCrashHandler(void);
#define ANCHOR ((void*)&PS4_InstallCrashHandler)

// FreeBSD amd64 struct mcontext, as 64-bit slots. The PS4 ucontext (0x500
// bytes) has 48 more bytes after uc_sigmask: mcontext at 0x40 (shadPS4's
// reconstruction of the PS4 ABI, src/core/libraries/kernel/threads/exception.h)
enum { MC_RBP = 9, MC_ADDR = 17, MC_ERR = 19, MC_RIP = 20, MC_RSP = 23 };
#define UC_MCONTEXT_OFFSET 0x40

static char s_altStack[64*1024] __attribute__((aligned(16)));
static char s_altStackGame[64*1024] __attribute__((aligned(16)));
static volatile int s_inHandler;

static void
Out(const char *s)
{
	int fd = PS4_LogFd();
	if(fd >= 0){
		write(fd, s, strlen(s));
#ifdef PS4_GNM
		fsync(fd);
#endif
	}
}

static void
CrashHandler(int sig, void *info, void *ucv)
{
	if(s_inHandler++){
		// a fault while reporting one
		_exit(1);
	}
	char line[256];
	const uint64_t *mc = (const uint64_t*)((const char*)ucv + UC_MCONTEXT_OFFSET);
	uint64_t rip = mc[MC_RIP], rbp = mc[MC_RBP], rsp = mc[MC_RSP];
	snprintf(line, sizeof(line),
		"[crash] signal %d (code %d), data address %p, code %p, rsp %p, error 0x%llx | anchor@run %p, thread %p\n",
		sig, info ? SI_CODE(info) : 0, info ? SI_ADDR(info) : NULL, (void*)rip, (void*)rsp,
		(unsigned long long)mc[MC_ERR], ANCHOR, (void*)pthread_self());
	Out(line);
	// the call stack: [rbp] = caller's rbp, [rbp+8] = return address. Only
	// frames higher up this thread's stack (the stack grows down) are read.
	uint64_t fp = rbp;
	for(int i = 0; i < 24; i++){
		if(fp < rsp || fp > rsp + 8*1024*1024 || (fp & 7))
			break;
		uint64_t next = ((const uint64_t*)fp)[0];
		uint64_t ret = ((const uint64_t*)fp)[1];
		if(ret == 0)
			break;
		snprintf(line, sizeof(line), "[crash]   called from %p\n", (void*)ret);
		Out(line);
		if(next <= fp)
			break;
		fp = next;
	}
	Out("[crash] end\n");
	// back to the default action, and return: the faulting instruction runs
	// again and the system reports the crash as usual
	FbsdSigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	sigaction(sig, &dfl, NULL);
	s_inHandler = 0;
}

extern "C" void
PS4_InstallCrashHandler(void)
{
	FbsdStack ss;
	memset(&ss, 0, sizeof(ss));
	ss.sp = s_altStack;
	ss.size = sizeof(s_altStack);
	int alt = sigaltstack(&ss, NULL);

	FbsdSigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.handler = CrashHandler;
	sa.flags = FBSD_SA_SIGINFO | FBSD_SA_ONSTACK;
	static const int sigs[] = { FBSD_SIGSEGV, FBSD_SIGBUS, FBSD_SIGILL, FBSD_SIGFPE, FBSD_SIGABRT };
	int ok = 0;
	for(int i = 0; i < 5; i++)
		if(sigaction(sigs[i], &sa, NULL) == 0)
			ok++;
	PS4_Log("[crash] handler: %d of 5 signals, alternate stack %d, anchor@run %p", ok, alt, ANCHOR);
}

// the game thread's own alternate stack (they are per thread): a stack
// overflow there can be reported too
extern "C" void
PS4_CrashHandlerThisThread(void)
{
	FbsdStack ss;
	memset(&ss, 0, sizeof(ss));
	ss.sp = s_altStackGame;
	ss.size = sizeof(s_altStackGame);
	PS4_Log("[crash] game thread alternate stack: %d", sigaltstack(&ss, NULL));
}
#else
extern "C" void PS4_InstallCrashHandler(void) {}
extern "C" void PS4_CrashHandlerThisThread(void) {}
#endif
