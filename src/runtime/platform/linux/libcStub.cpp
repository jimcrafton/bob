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
BOB_STUB(exit)
BOB_STUB(fstat)
BOB_STUB(lseek)
BOB_STUB(madvise)
BOB_STUB(mmap)
BOB_STUB(mremap)
BOB_STUB(munmap)
BOB_STUB(open)
BOB_STUB(read)
BOB_STUB(signal)
BOB_STUB(write)

}
