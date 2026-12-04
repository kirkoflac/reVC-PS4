#include <pthread.h>
#include <sched.h>

// OpenOrbis callers use a four-byte pthread_once_t. The firmware uses a
// larger FreeBSD object. Keep the operation inside the caller's allocation.
extern "C" int __wrap_pthread_once(pthread_once_t* once, void (*initialize)())
{
    static_assert(sizeof(pthread_once_t) == sizeof(int), "unexpected pthread_once_t ABI");
    int expected = PTHREAD_ONCE_INIT;
    if (__atomic_compare_exchange_n(once, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        initialize();
        __atomic_store_n(once, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(once, __ATOMIC_ACQUIRE) != 2)
            sched_yield();
    }
    return 0;
}
