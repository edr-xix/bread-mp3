#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>

__asm__(".symver old_libc_start_main,__libc_start_main@GLIBC_2.4");

int old_libc_start_main(int (*main)(int, char **, char **), int argc, char **ubp_av,
                        void (*init)(void), void (*fini)(void), void (*rtld_fini)(void),
                        void (*stack_end));

int __wrap___libc_start_main(int (*main)(int, char **, char **), int argc, char **ubp_av,
                             void (*init)(void), void (*fini)(void), void (*rtld_fini)(void),
                             void (*stack_end)) {
    return old_libc_start_main(main, argc, ubp_av, init, fini, rtld_fini, stack_end);
}

static void *get_libpthread(void) {
    static void *h = NULL;
    if (!h) h = dlopen("libpthread.so.0", RTLD_LAZY | RTLD_GLOBAL);
    return h;
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*start_routine)(void *), void *arg) {
    typedef int (*fn_t)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(get_libpthread(), "pthread_create");
    return real_fn ? real_fn(thread, attr, start_routine, arg) : -1;
}

int __wrap_pthread_join(pthread_t thread, void **retval) {
    typedef int (*fn_t)(pthread_t, void **);
    static fn_t real_fn = NULL;
    if (!real_fn) real_fn = (fn_t)dlsym(get_libpthread(), "pthread_join");
    return real_fn ? real_fn(thread, retval) : -1;
}

int __xstat(int ver, const char *path, struct stat *buf);
int __fxstat(int ver, int fd, struct stat *buf);

int stat(const char *path, struct stat *buf) {
    return __xstat(3, path, buf);
}

int fstat(int fd, struct stat *buf) {
    return __fxstat(3, fd, buf);
}
