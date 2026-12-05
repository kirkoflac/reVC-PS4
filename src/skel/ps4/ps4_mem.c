/* ps4_mem.c -- malloc & co. on a large direct-memory mspace.
 *
 * The heap SceLibcInternal gives an app is small; the game, librw and
 * OpenAL allocate a few hundred MB. Like ioQuake3-PS4 (hardware verified),
 * malloc/free/... are replaced by an mspace of SceLibcInternal on direct
 * memory, the largest size that can be mapped (trying from 1.25 GB down);
 * flexible memory (a smaller size) only if that fails.
 * Piglet takes its own memory (scePigletSetConfigurationVSH in ps4_gl.cpp).
 */
#include <stdarg.h>
#include <stddef.h>
#include <sys/types.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

/* Fallback heap: Doug Lea's malloc (MIT), as mspaces only, on the same
 * mapped memory. Used when SceLibcInternal's mspace can't be created
 * (e.g. emulators that only stub sceLibcMspace*). */
#define ONLY_MSPACES 1
#define HAVE_MMAP 0
#define HAVE_MORECORE 0
#define USE_LOCKS 1
#define USE_DL_PREFIX 1
#define MALLOC_FAILURE_ACTION errno = ENOMEM
#define LACKS_SYS_MMAN_H 1
#define NO_MALLOC_STATS 1
#include "../../../vendor/dlmalloc/malloc.c"

typedef void *OrbisMspace;

typedef struct OrbisMallocManagedSize {
	unsigned short sz;
	unsigned short ver;
	unsigned int   reserv;
	size_t         maxSysSz;
	size_t         curSysSz;
	size_t         maxUseSz;
	size_t         curUseSz;
} OrbisMallocManagedSize;

OrbisMspace sceLibcMspaceCreate(const char *, void *, size_t, unsigned int);
void       *sceLibcMspaceMalloc(OrbisMspace, size_t);
void       *sceLibcMspaceCalloc(OrbisMspace, size_t, size_t);
void       *sceLibcMspaceRealloc(OrbisMspace, void *, size_t);
void       *sceLibcMspaceMemalign(OrbisMspace, size_t, size_t);
size_t      sceLibcMspaceMallocUsableSize(void *);
int         sceLibcMspacePosixMemalign(OrbisMspace, void **, size_t, size_t);
int         sceLibcMspaceFree(OrbisMspace, void *);
int         sceLibcMspaceMallocStatsFast(OrbisMspace, OrbisMallocManagedSize *);

int sceKernelAllocateDirectMemory(off_t, off_t, size_t, size_t, int, off_t *);
int sceKernelMapNamedDirectMemory(void **, size_t, int, int, off_t, size_t, const char *);
int sceKernelReleaseDirectMemory(off_t, size_t);
size_t sceKernelGetDirectMemorySize(void);
int sceKernelMapNamedSystemFlexibleMemory(void **, size_t, int, int, const char *);
int sceKernelMunmap(void *, size_t);

#define PROT_CPU_RW    0x03
#define MAP_FIXED_PS4  0x10
#define DIRECT_ALIGN   (2ULL * 1024 * 1024)
#define ORBIS_KERNEL_WB_ONION 0

static OrbisMspace s_mspace;
static void       *s_base;
static size_t      s_size;
static int         s_lastError;
static mspace      s_dl;   /* fallback, when s_mspace couldn't be created */

/* The game needs little: 62 MB at most in two minutes of play (measured,
 * ps4/hosttest), the PS3 port runs in 256 MB. A bigger heap starves Piglet
 * and the system dialogs (on hardware, with 640 MB to 1.25 GB:
 * eglGetDisplay gave no display and sceMsgDialogInitialize crashed). */
static const size_t s_trySizes[] = {
#ifdef PS4_GNM
	/* the GNM build runs as a game (~4.5 GB of direct memory); PS4GL_GNM
	 * takes its own 1 GiB video pool after this (ps4glInit(0)). The driver's
	 * own heap (ps4/gnm/src/ps4gl_heap.c) isn't linked: this one is malloc */
	0x40000000ULL, /* 1 GB */
	0x20000000ULL, /* 512 MB */
	0x10000000ULL, /* 256 MB */
#endif
#ifdef REVC_PS4_VULKAN
	0x10000000ULL, /* 256 MB, including RADV's CPU-side allocations */
#endif
	/* the game peaked at ~62 MB (hosttest) and used 40 MB on hardware; the
	 * rest of the direct memory is for Piglet (ps4_gl.cpp) */
	0x08000000ULL, /* 128 MB */
	0x06000000ULL, /* 96 MB */
	0
};
static const size_t s_tryFlexSizes[] = {
	0x08000000ULL, /* 128 MB */
	0x06000000ULL, /* 96 MB */
	0
};
static int s_direct;

/* Direct memory first: the PS4 gives an app ~5 GB of it, and it's what
 * the game should use. Flexible memory is much smaller and Piglet (EGL)
 * and the system dialogs need it: with a 640 MB flexible heap, on
 * hardware, eglInitialize failed and the message dialog crashed. */
static int MapDirect(size_t sz)
{
	off_t phys = 0;
	void *base = NULL;
	int res = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), sz, DIRECT_ALIGN,
		ORBIS_KERNEL_WB_ONION, &phys);
	if (res < 0) { s_lastError = res; return 0; }
	res = sceKernelMapNamedDirectMemory(&base, sz, PROT_CPU_RW, 0, phys, DIRECT_ALIGN, "reVC heap");
	if (res < 0) {
		s_lastError = res;
		sceKernelReleaseDirectMemory(phys, sz);
		return 0;
	}
	s_base = base;
	s_size = sz;
	s_direct = 1;
	return 1;
}

int PS4_MemInit(void)
{
	int i, res;
	if (s_mspace)
		return 0;

	for (i = 0; s_trySizes[i]; i++)
		if (MapDirect(s_trySizes[i]))
			goto mapped;
	/* flexible memory, small: what's left is for Piglet and the system */
	for (i = 0; s_tryFlexSizes[i]; i++) {
		size_t sz = s_tryFlexSizes[i];
		void *base = NULL;
		res = sceKernelMapNamedSystemFlexibleMemory(&base, sz, PROT_CPU_RW, 0, "reVC heap");
		if (res == 0) { s_base = base; s_size = sz; goto mapped; }
		s_lastError = res;
	}
	return s_lastError ? s_lastError : -1;

mapped:
	s_mspace = sceLibcMspaceCreate("reVC mspace", s_base, s_size, 0);
	if (s_mspace)
		return 0;
	s_dl = create_mspace_with_base(s_base, s_size, 1);
	if (s_dl) {
		s_mspace = s_dl;
		return 0;
	}
	return -2;
}

int PS4_MemIsDirect(void) { return s_direct; }

/* What's left for Piglet and the system: the largest free direct memory
 * block and the free flexible memory (log lines). */
int sceKernelAvailableFlexibleMemorySize(size_t *);
int sceKernelAvailableDirectMemorySize(off_t, off_t, size_t, off_t *, size_t *);
void PS4_MemFree(size_t *direct, size_t *flexible)
{
	off_t start = 0;
	size_t d = 0, f = 0;
	if (sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), 0x4000, &start, &d) < 0)
		d = 0;
	if (sceKernelAvailableFlexibleMemorySize(&f) < 0)
		f = 0;
	if (direct) *direct = d;
	if (flexible) *flexible = f;
}
int PS4_MemIsFallback(void) { return s_dl != NULL; }

size_t PS4_MemSize(void) { return s_size; }
int PS4_MemLastError(void) { return s_lastError; }

void PS4_MemStats(size_t *total, size_t *used)
{
	OrbisMallocManagedSize st;
	memset(&st, 0, sizeof(st));
	st.sz = sizeof(st);
	st.ver = 1;
	if (s_dl)
		st.curUseSz = mspace_mallinfo(s_dl).uordblks;
	else if (s_mspace)
		sceLibcMspaceMallocStatsFast(s_mspace, &st);
	if (total) *total = s_size;
	if (used) *used = st.curUseSz;
}

#define ENSURE() do { if (!s_mspace) PS4_MemInit(); } while (0)

void *malloc(size_t size)
{
	ENSURE();
	return s_dl ? mspace_malloc(s_dl, size) : sceLibcMspaceMalloc(s_mspace, size);
}

void free(void *ptr)
{
	if (!ptr || !s_mspace)
		return;
	if (s_dl) mspace_free(s_dl, ptr); else sceLibcMspaceFree(s_mspace, ptr);
}

void *calloc(size_t nelem, size_t size)
{
	ENSURE();
	return s_dl ? mspace_calloc(s_dl, nelem, size) : sceLibcMspaceCalloc(s_mspace, nelem, size);
}

void *realloc(void *ptr, size_t size)
{
	ENSURE();
	return s_dl ? mspace_realloc(s_dl, ptr, size) : sceLibcMspaceRealloc(s_mspace, ptr, size);
}

void *memalign(size_t boundary, size_t size)
{
	ENSURE();
	return s_dl ? mspace_memalign(s_dl, boundary, size) : sceLibcMspaceMemalign(s_mspace, boundary, size);
}

void *aligned_alloc(size_t boundary, size_t size)
{
	ENSURE();
	return s_dl ? mspace_memalign(s_dl, boundary, size) : sceLibcMspaceMemalign(s_mspace, boundary, size);
}

int posix_memalign(void **ptr, size_t boundary, size_t size)
{
	ENSURE();
	if (s_dl) {
		void *p;
		if (boundary < sizeof(void *) || (boundary & (boundary - 1)))
			return EINVAL;
		p = mspace_memalign(s_dl, boundary, size);
		if (!p)
			return ENOMEM;
		*ptr = p;
		return 0;
	}
	return sceLibcMspacePosixMemalign(s_mspace, ptr, boundary, size);
}

void *valloc(size_t size)
{
	ENSURE();
	return s_dl ? mspace_memalign(s_dl, 16384, size) : sceLibcMspaceMemalign(s_mspace, 16384, size);
}

size_t malloc_usable_size(void *ptr)
{
	if (!ptr)
		return 0;
	return s_dl ? mspace_usable_size(ptr) : sceLibcMspaceMallocUsableSize(ptr);
}

char *strdup(const char *s)
{
	size_t len = strlen(s) + 1;
	char *p = (char *)malloc(len);
	if (!p)
		return NULL;
	return (char *)memcpy(p, s, len);
}

char *strndup(const char *s, size_t n)
{
	size_t len;
	char *p;
	if (!s)
		return NULL;
	len = strnlen(s, n);
	p = (char *)malloc(len + 1);
	if (!p)
		return NULL;
	memcpy(p, s, len);
	p[len] = '\0';
	return p;
}

int vasprintf(char **bufp, const char *format, va_list ap)
{
	va_list ap1;
	int bytes;
	va_copy(ap1, ap);
	bytes = vsnprintf(NULL, 0, format, ap1) + 1;
	va_end(ap1);
	*bufp = (char *)malloc(bytes);
	if (!*bufp)
		return -1;
	return vsnprintf(*bufp, bytes, format, ap);
}

int asprintf(char **bufp, const char *format, ...)
{
	va_list ap;
	int rv;
	va_start(ap, format);
	rv = vasprintf(bufp, format, ap);
	va_end(ap);
	return rv;
}
