/* openal-soft config.h for the PS4 (OpenOrbis) build of reVC-PS4.
 * Hand-written: only the PS4 backend (and the null/loopback ones). */

/* Define if we have the posix_memalign function */
#define HAVE_POSIX_MEMALIGN

/* SSE/SSE2 are baseline on x86-64 (the PS4's Jaguar cores have up to AVX) */
#define HAVE_SSE
#define HAVE_SSE2

/* Define if we have SSE intrinsics */
#define HAVE_SSE_INTRINSICS

/* Define if we have cpuid.h / GCC's __get_cpuid() */
#define HAVE_CPUID_H
#define HAVE_GCC_GET_CPUID

/* The PS4 backend (alc/backends/ps4.cpp) */
#define HAVE_PS4
