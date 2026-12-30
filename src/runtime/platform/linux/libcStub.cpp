// Built into a libc.so.6 that programs are linked against, on any system, in place of the real one, which
// the dynamic linker loads when the program runs. Only the names and versions (libc.map) matter: nothing here
// is ever called. As kernel32.def is on Windows.
#define BOB_STUB(name) \
    void name() {}

extern "C" {

BOB_STUB(__errno_location)
BOB_STUB(__libc_start_main)
BOB_STUB(_exit)
BOB_STUB(clock_gettime)
BOB_STUB(close)
BOB_STUB(dlerror)
BOB_STUB(dlopen)
BOB_STUB(dlsym)
BOB_STUB(exit)
BOB_STUB(fstat)
BOB_STUB(getpriority)
BOB_STUB(lseek)
BOB_STUB(madvise)
BOB_STUB(mmap)
BOB_STUB(mremap)
BOB_STUB(munmap)
BOB_STUB(open)
BOB_STUB(pthread_attr_destroy)
BOB_STUB(pthread_attr_init)
BOB_STUB(pthread_attr_setaffinity_np)
BOB_STUB(pthread_attr_setstacksize)
BOB_STUB(pthread_cond_broadcast)
BOB_STUB(pthread_cond_clockwait)
BOB_STUB(pthread_cond_destroy)
BOB_STUB(pthread_cond_init)
BOB_STUB(pthread_cond_signal)
BOB_STUB(pthread_cond_wait)
BOB_STUB(pthread_create)
BOB_STUB(pthread_detach)
BOB_STUB(pthread_join)
BOB_STUB(pthread_key_create)
BOB_STUB(pthread_mutex_destroy)
BOB_STUB(pthread_mutex_init)
BOB_STUB(pthread_mutex_lock)
BOB_STUB(pthread_mutex_unlock)
BOB_STUB(pthread_self)
BOB_STUB(pthread_setname_np)
BOB_STUB(pthread_setspecific)
BOB_STUB(read)
BOB_STUB(sched_getaffinity)
BOB_STUB(sched_setscheduler)
BOB_STUB(setpriority)
BOB_STUB(signal)
BOB_STUB(write)

}
