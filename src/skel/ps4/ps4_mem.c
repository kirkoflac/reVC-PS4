/* ps4_mem.c -- malloc & co. on a large flexible-memory mspace.
 *
 * The heap SceLibcInternal gives an app is small; the game, librw and
 * OpenAL allocate a few hundred MB. Like ioQuake3-PS4 (hardware verified),
 * malloc/free/... are replaced by an mspace of SceLibcInternal on flexible
 * memory, the largest size that can be mapped (trying from 1.25 GB down).
 * Piglet takes its own memory (scePigletSetConfigurationVSH in ps4_gl.cpp).
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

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

int sceKernelReserveVirtualRange(void **, size_t, int, size_t);
int sceKernelMapNamedSystemFlexibleMemory(void **, size_t, int, int, const char *);
int sceKernelMunmap(void *, size_t);

#define PROT_CPU_RW    0x03
#define MAP_FIXED_PS4  0x10
#define MEM_ALIGN      (16ULL * 1024)

static OrbisMspace s_mspace;
static void       *s_base;
static size_t      s_size;
static int         s_lastError;

static const size_t s_trySizes[] = {
	0x50000000ULL, /* 1.25 GB */
	0x40000000ULL, /* 1 GB */
	0x30000000ULL, /* 768 MB */
	0x28000000ULL, /* 640 MB */
	0x20000000ULL, /* 512 MB */
	0x18000000ULL, /* 384 MB */
	0x10000000ULL, /* 256 MB */
	0
};

int PS4_MemInit(void)
{
	int i, res;
	if (s_mspace)
		return 0;

	for (i = 0; s_trySizes[i]; i++) {
		size_t sz = s_trySizes[i];
		void *base = NULL;
		res = sceKernelReserveVirtualRange(&base, sz, 0, MEM_ALIGN);
		if (res < 0) { s_lastError = res; continue; }
		res = sceKernelMapNamedSystemFlexibleMemory(&base, sz, PROT_CPU_RW, MAP_FIXED_PS4, "reVC heap");
		if (res == 0) { s_base = base; s_size = sz; goto mapped; }
		s_lastError = res;
		sceKernelMunmap(base, sz);
	}
	/* without a reserved range: the kernel picks the address */
	for (i = 0; s_trySizes[i]; i++) {
		size_t sz = s_trySizes[i];
		void *base = NULL;
		res = sceKernelMapNamedSystemFlexibleMemory(&base, sz, PROT_CPU_RW, 0, "reVC heap");
		if (res == 0) { s_base = base; s_size = sz; goto mapped; }
		s_lastError = res;
	}
	return s_lastError ? s_lastError : -1;

mapped:
	s_mspace = sceLibcMspaceCreate("reVC mspace", s_base, s_size, 0);
	return s_mspace ? 0 : -2;
}

size_t PS4_MemSize(void) { return s_size; }
int PS4_MemLastError(void) { return s_lastError; }

void PS4_MemStats(size_t *total, size_t *used)
{
	OrbisMallocManagedSize st;
	memset(&st, 0, sizeof(st));
	st.sz = sizeof(st);
	st.ver = 1;
	if (s_mspace)
		sceLibcMspaceMallocStatsFast(s_mspace, &st);
	if (total) *total = s_size;
	if (used) *used = st.curUseSz;
}

#define ENSURE() do { if (!s_mspace) PS4_MemInit(); } while (0)

void *malloc(size_t size)
{
	ENSURE();
	return sceLibcMspaceMalloc(s_mspace, size);
}

void free(void *ptr)
{
	if (!ptr || !s_mspace)
		return;
	sceLibcMspaceFree(s_mspace, ptr);
}

void *calloc(size_t nelem, size_t size)
{
	ENSURE();
	return sceLibcMspaceCalloc(s_mspace, nelem, size);
}

void *realloc(void *ptr, size_t size)
{
	ENSURE();
	return sceLibcMspaceRealloc(s_mspace, ptr, size);
}

void *memalign(size_t boundary, size_t size)
{
	ENSURE();
	return sceLibcMspaceMemalign(s_mspace, boundary, size);
}

void *aligned_alloc(size_t boundary, size_t size)
{
	ENSURE();
	return sceLibcMspaceMemalign(s_mspace, boundary, size);
}

int posix_memalign(void **ptr, size_t boundary, size_t size)
{
	ENSURE();
	return sceLibcMspacePosixMemalign(s_mspace, ptr, boundary, size);
}

void *valloc(size_t size)
{
	ENSURE();
	return sceLibcMspaceMemalign(s_mspace, 16384, size);
}

size_t malloc_usable_size(void *ptr)
{
	if (!ptr)
		return 0;
	return sceLibcMspaceMallocUsableSize(ptr);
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
