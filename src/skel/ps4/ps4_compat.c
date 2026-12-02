/* ps4_compat.c -- bits of libc the toolchain's doesn't have. */
#include <pthread.h>
#include <stdlib.h>

/* __cxa_thread_atexit_impl: libc++abi calls it for thread_local objects with
 * destructors (OpenAL Soft has some). The destructors of a thread run when
 * it exits (pthread key destructor), the last registered first. */
struct ThreadDtor {
	void (*dtor)(void *);
	void *obj;
	struct ThreadDtor *next;
};

static pthread_key_t s_dtorKey;
static pthread_once_t s_dtorOnce = PTHREAD_ONCE_INIT;

static void
RunDtors(void *p)
{
	struct ThreadDtor *d = (struct ThreadDtor *)p;
	while(d){
		struct ThreadDtor *next = d->next;
		d->dtor(d->obj);
		free(d);
		d = next;
	}
}

static void
MakeKey(void)
{
	pthread_key_create(&s_dtorKey, RunDtors);
}

int
__cxa_thread_atexit_impl(void (*dtor)(void *), void *obj, void *dso)
{
	(void)dso;
	pthread_once(&s_dtorOnce, MakeKey);
	struct ThreadDtor *d = (struct ThreadDtor *)malloc(sizeof(*d));
	if(d == NULL)
		return -1;
	d->dtor = dtor;
	d->obj = obj;
	d->next = (struct ThreadDtor *)pthread_getspecific(s_dtorKey);
	pthread_setspecific(s_dtorKey, d);
	return 0;
}
