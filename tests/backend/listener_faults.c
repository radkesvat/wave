#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

// Loaded only by the listener lifecycle fixture. The test removes the worker
// marker after its Save reply, then exercises the same node again.
int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*entry)(void*), void* arg)
{
    if (access("fail-listener-worker", F_OK) == 0) {
        return EAGAIN;
    }
    // The dedicated pool starts two base threads before its accept thread.
    static atomic_uint calls;
    if (access("fail-listener-accept-worker", F_OK) == 0 && atomic_fetch_add(&calls, 1) == 2) {
        return EAGAIN;
    }
    int (*create)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*) = dlsym(RTLD_NEXT, "pthread_create");
    return create(thread, attr, entry, arg);
}

int accept4(int fd, struct sockaddr* address, socklen_t* length, int flags)
{
    const char* port = getenv("WAVE_TEST_LISTENER_FAULT_PORT");
    if (port && access("fail-listener-accept", F_OK) == 0) {
        struct sockaddr_in bound;
        socklen_t size = sizeof(bound);
        if (getsockname(fd, (struct sockaddr*)&bound, &size) == 0 && bound.sin_family == AF_INET &&
            ntohs(bound.sin_port) == atoi(port) && unlink("fail-listener-accept") == 0) {
            errno = EINVAL;
            return -1;
        }
    }
    int (*accept_next)(int, struct sockaddr*, socklen_t*, int) = dlsym(RTLD_NEXT, "accept4");
    return accept_next(fd, address, length, flags);
}
