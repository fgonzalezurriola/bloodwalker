/* What a Wayland client needs of the kernel: messages that carry descriptors, shared memory and
 * timers. Every function returns 0, a positive errno or one of the BW_WL_ codes below, and hands
 * results back through out-parameters. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

enum {
    BW_WL_TRUNCATED = 20001, /* the kernel dropped descriptors that did not fit */
    BW_WL_BAD_CONTROL = 20002, /* ancillary data that is not a whole list of descriptors */
};

/* The most descriptors one message brings, as in libwayland. */
#define MAX_FDS 28

static void close_all(const int32_t *fds, size_t n) {
    for (size_t i = 0; i < n; i++) close(fds[i]);
}

/* Reads once without waiting. *out_n is 0 with no error when the peer has closed. Descriptors
 * arrive close-on-exec and belong to the caller; on any error none is left open. */
int32_t bw_wl_recvmsg(int32_t fd, uint8_t *buf, size_t cap, int32_t *fds, size_t fd_cap, uint64_t *out_n,
                      uint64_t *out_fds) {
    *out_n = 0;
    *out_fds = 0;
    if (cap == 0) return EINVAL;
    size_t want = fd_cap < MAX_FDS ? fd_cap : MAX_FDS;
    union {
        struct cmsghdr align;
        uint8_t bytes[CMSG_SPACE(MAX_FDS * sizeof(int))];
    } control;
    memset(&control, 0, sizeof control);
    struct iovec iov = { .iov_base = buf, .iov_len = cap };
    /* CMSG_LEN and not CMSG_SPACE: the padding would let one descriptor too many through. */
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = CMSG_LEN(want * sizeof(int)) };
    ssize_t n;
    do n = recvmsg(fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC); while (n < 0 && errno == EINTR);
    if (n < 0) return errno;

    int32_t err = (msg.msg_flags & MSG_CTRUNC) ? BW_WL_TRUNCATED : 0;
    size_t got = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len < CMSG_LEN(0)) {
            if (!err) err = BW_WL_BAD_CONTROL;
            continue;
        }
        size_t bytes = (size_t)c->cmsg_len - CMSG_LEN(0);
        if (bytes % sizeof(int) != 0 && !err) err = BW_WL_BAD_CONTROL;
        for (size_t at = 0; at + sizeof(int) <= bytes; at += sizeof(int)) {
            int one;
            memcpy(&one, CMSG_DATA(c) + at, sizeof one);
            if (got < want) {
                fds[got++] = one;
            } else {
                close(one);
                if (!err) err = BW_WL_BAD_CONTROL;
            }
        }
    }
    if (err) {
        close_all(fds, got);
        return err;
    }
    *out_n = (uint64_t)n;
    *out_fds = got;
    return 0;
}

/* Writes once without waiting or raising SIGPIPE. `pass`, unless negative, goes with the first
 * byte. The caller keeps `pass` open until *out_n is positive: on EAGAIN, EINTR or any other
 * error it was not sent. After a short write the rest goes without it. */
int32_t bw_wl_sendmsg(int32_t fd, const uint8_t *buf, size_t len, int32_t pass, uint64_t *out_n) {
    *out_n = 0;
    if (len == 0) return EINVAL;
    union {
        struct cmsghdr align;
        uint8_t bytes[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof control);
    /* sendmsg does not write through iov_base; the type is shared with recvmsg. */
    struct iovec iov = { .iov_base = (void *)(uintptr_t)buf, .iov_len = len };
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (pass >= 0) {
        msg.msg_control = &control;
        msg.msg_controllen = sizeof control.bytes;
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        int one = pass;
        memcpy(CMSG_DATA(c), &one, sizeof one);
    }
    ssize_t n = sendmsg(fd, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0) return errno;
    *out_n = (uint64_t)n;
    return 0;
}

/* Two connected stream sockets, so that tests can stand in for a compositor. */
int32_t bw_wl_socketpair(int32_t *a, int32_t *b) {
    int two[2] = { -1, -1 };
    *a = -1;
    *b = -1;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, two) != 0) return errno;
    *a = two[0];
    *b = two[1];
    return 0;
}

/* The descriptor is gone whatever close returns, so it must not be retried. */
int32_t bw_wl_close(int32_t fd) { return close(fd) == 0 ? 0 : errno; }

/* An anonymous file holding `len` bytes: a keymap, for the same stand-in. */
int32_t bw_wl_memfd(const uint8_t *bytes, size_t len, int32_t *out_fd) {
    *out_fd = -1;
    int fd = memfd_create("bloodwalker-data", MFD_CLOEXEC);
    if (fd < 0) return errno;
    size_t at = 0;
    while (at < len) {
        ssize_t n = write(fd, bytes + at, len - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            int32_t err = n < 0 ? errno : EIO;
            close(fd);
            return err;
        }
        at += (size_t)n;
    }
    *out_fd = fd;
    return 0;
}

/* Shared pixels. The mapping and its descriptor live and end together. */
struct shm {
    uint32_t *px;
    size_t count; /* pixels */
    int fd;
};

/* Maps w * h pixels of four bytes. On failure nothing is left behind and *out is 0. */
int32_t bw_shm_create(uint32_t w, uint32_t h, uint64_t *out) {
    *out = 0;
    size_t count, bytes;
    if (w == 0 || h == 0) return EINVAL;
    if (__builtin_mul_overflow((size_t)w, (size_t)h, &count) || __builtin_mul_overflow(count, sizeof(uint32_t), &bytes) ||
        bytes > INT32_MAX)
        return EOVERFLOW;
    struct shm *s = malloc(sizeof *s);
    if (!s) return ENOMEM;
    int32_t err = 0;
    void *px = MAP_FAILED;
    s->fd = memfd_create("bloodwalker-shm", MFD_CLOEXEC);
    if (s->fd < 0 || ftruncate(s->fd, (off_t)bytes) != 0) err = errno;
    if (!err) {
        px = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0);
        if (px == MAP_FAILED) err = errno;
    }
    if (err) {
        if (s->fd >= 0) close(s->fd);
        free(s);
        return err;
    }
    s->px = px;
    s->count = count;
    *out = (uint64_t)(uintptr_t)s;
    return 0;
}

/* Another descriptor of the same memory, for the caller to send and close. */
int32_t bw_shm_dup_fd(uint64_t handle, int32_t *out_fd) {
    const struct shm *s = (const struct shm *)(uintptr_t)handle;
    *out_fd = fcntl(s->fd, F_DUPFD_CLOEXEC, 3);
    return *out_fd < 0 ? errno : 0;
}

/* Replaces the first `count` pixels. More than there are is EINVAL, and copies none. */
int32_t bw_shm_copy_u32(uint64_t handle, const uint32_t *pixels, size_t count) {
    struct shm *s = (struct shm *)(uintptr_t)handle;
    if (count > s->count) return EINVAL;
    if (count) memcpy(s->px, pixels, count * sizeof *pixels);
    return 0;
}

int32_t bw_shm_destroy(uint64_t handle) {
    struct shm *s = (struct shm *)(uintptr_t)handle;
    int32_t err = munmap(s->px, s->count * sizeof *s->px) == 0 ? 0 : errno;
    close(s->fd);
    free(s);
    return err;
}

int32_t bw_timer_create(int32_t *out_fd) {
    *out_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    return *out_fd < 0 ? errno : 0;
}

static struct timespec to_timespec(uint64_t ns) {
    return (struct timespec){ .tv_sec = (time_t)(ns / 1000000000u), .tv_nsec = (long)(ns % 1000000000u) };
}

/* First after `first_ns`, then every `every_ns`. A `first_ns` of 0 stops the timer. Either way
 * expirations not yet read are forgotten. */
int32_t bw_timer_set(int32_t fd, uint64_t first_ns, uint64_t every_ns) {
    struct itimerspec t = { .it_value = to_timespec(first_ns), .it_interval = to_timespec(every_ns) };
    return timerfd_settime(fd, 0, &t, NULL) == 0 ? 0 : errno;
}

/* Expirations since the last read; 0 when there are none. */
int32_t bw_timer_drain(int32_t fd, uint64_t *out) {
    uint64_t count = 0;
    ssize_t n;
    *out = 0;
    do n = read(fd, &count, sizeof count); while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    if (n != (ssize_t)sizeof count) return EIO;
    *out = count;
    return 0;
}
