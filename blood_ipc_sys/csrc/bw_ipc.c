/* Sockets, files, daemon ownership and detached launches over libc. Every function returns 0 or a positive
 * errno, and hands results back through out-parameters. Paths arrive as (bytes, length)
 * and are copied, so nothing is kept after a call. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* A NUL-terminated copy, or NULL with *err set. Interior NULs are refused. */
static char *copy_path(const uint8_t *p, size_t len, int32_t *err) {
    if (len == 0 || memchr(p, 0, len)) { *err = EINVAL; return NULL; }
    char *s = malloc(len + 1);
    if (!s) { *err = ENOMEM; return NULL; }
    memcpy(s, p, len);
    s[len] = 0;
    return s;
}

static int32_t fill_addr(const uint8_t *path, size_t len, struct sockaddr_un *addr) {
    if (len == 0 || memchr(path, 0, len)) return EINVAL;
    if (len >= sizeof addr->sun_path) return ENAMETOOLONG;
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path, path, len);
    return 0;
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Waits for `events`. *revents is 0 when the time runs out. */
int32_t bw_poll(int32_t fd, int32_t events, int32_t timeout_ms, int32_t *revents) {
    int64_t end = now_ms() + timeout_ms;
    *revents = 0;
    for (;;) {
        int64_t left = end - now_ms();
        struct pollfd p = { .fd = fd, .events = (short)events };
        int n = poll(&p, 1, left > 0 ? (int)left : 0);
        if (n >= 0) {
            if (n > 0) *revents = p.revents;
            return 0;
        }
        if (errno != EINTR) return errno;
    }
}

/* Waits for any of `n` descriptors, each with its own events, or for ever with a negative timeout.
 * Every revents is 0 when the time runs out. A negative descriptor is passed over. */
int32_t bw_poll_many(const int32_t *fds, size_t n, const int32_t *events, int32_t *revents, int32_t timeout_ms) {
    enum { MOST = 32 };
    if (n > MOST) return EINVAL;
    struct pollfd p[MOST];
    for (size_t i = 0; i < n; i++) {
        p[i] = (struct pollfd){ .fd = fds[i], .events = (short)events[i] };
        revents[i] = 0;
    }
    int64_t end = now_ms() + timeout_ms;
    for (;;) {
        int64_t left = end - now_ms();
        int got = poll(p, (nfds_t)n, timeout_ms < 0 ? -1 : left > 0 ? (int)left : 0);
        if (got >= 0) {
            for (size_t i = 0; i < n && got > 0; i++) revents[i] = p[i].revents;
            return 0;
        }
        if (errno != EINTR) return errno;
    }
}

int32_t bw_connect(const uint8_t *path, size_t len, int32_t timeout_ms, int32_t *out_fd) {
    *out_fd = -1;
    struct sockaddr_un addr;
    int32_t err = fill_addr(path, len, &addr);
    if (err) return err;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return errno;
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        err = errno;
        /* EAGAIN here is a full backlog, which poll cannot wait for: it is a failure. */
        if (err == EINPROGRESS || err == EINTR) {
            int32_t got = 0;
            err = bw_poll(fd, POLLOUT, timeout_ms, &got);
            if (!err && !got) err = ETIMEDOUT;
            if (!err) {
                int so = 0;
                socklen_t n = sizeof so;
                err = getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &n) != 0 ? errno : so;
            }
        }
        if (err) { close(fd); return err; }
    }
    *out_fd = fd;
    return 0;
}

/* Binds and listens with mode 0600. Never unlinks: whoever owns the path decides that. */
int32_t bw_listen(const uint8_t *path, size_t len, int32_t backlog, int32_t *out_fd) {
    *out_fd = -1;
    struct sockaddr_un addr;
    int32_t err = fill_addr(path, len, &addr);
    if (err) return err;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return errno;
    /* fchmod before bind sets the mode of the socket file, with no window at a wider one. */
    if (fchmod(fd, 0600) != 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, backlog) != 0) {
        err = errno;
        close(fd);
        return err;
    }
    *out_fd = fd;
    return 0;
}

int32_t bw_accept(int32_t listener, int32_t *out_fd) {
    int fd;
    do fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC); while (fd < 0 && errno == EINTR);
    *out_fd = fd;
    return fd < 0 ? errno : 0;
}

int32_t bw_recv(int32_t fd, uint8_t *buf, size_t cap, uint64_t *out_n) {
    ssize_t n;
    do n = recv(fd, buf, cap, 0); while (n < 0 && errno == EINTR);
    *out_n = n < 0 ? 0 : (uint64_t)n;
    return n < 0 ? errno : 0;
}

int32_t bw_send(int32_t fd, const uint8_t *buf, size_t len, uint64_t *out_n) {
    ssize_t n;
    do n = send(fd, buf, len, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
    *out_n = n < 0 ? 0 : (uint64_t)n;
    return n < 0 ? errno : 0;
}

/* The descriptor is gone whatever close returns, so it must not be retried. */
int32_t bw_close(int32_t fd) { return close(fd) == 0 ? 0 : errno; }

/* Nanoseconds since the epoch. A time outside 1677..2262 does not fit and is held at the limit. */
static int64_t to_ns(struct timespec t) {
    int64_t ns;
    if (__builtin_mul_overflow((int64_t)t.tv_sec, INT64_C(1000000000), &ns) ||
        __builtin_add_overflow(ns, (int64_t)t.tv_nsec, &ns))
        return t.tv_sec < 0 ? INT64_MIN : INT64_MAX;
    return ns;
}

/* out: dev, ino, mtime ns, ctime ns, size, mode. */
static void put_stat(const struct stat *st, int64_t *out) {
    out[0] = (int64_t)st->st_dev;
    out[1] = (int64_t)st->st_ino;
    out[2] = to_ns(st->st_mtim);
    out[3] = to_ns(st->st_ctim);
    out[4] = (int64_t)st->st_size;
    out[5] = (int64_t)st->st_mode;
}

/* `out` is as in put_stat. *exists is 0, with no error, for a missing path. */
int32_t bw_stat(const uint8_t *path, size_t len, int32_t *exists, int64_t *out) {
    int32_t err = 0;
    *exists = 0;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    struct stat st;
    err = stat(p, &st) == 0 ? 0 : errno;
    free(p);
    if (err == ENOENT || err == ENOTDIR) return 0;
    if (err) return err;
    *exists = 1;
    put_stat(&st, out);
    return 0;
}

/* Opens `path` for reading only if what was opened is a regular file: EISDIR for a directory and
 * EINVAL for anything else. O_NONBLOCK keeps a pipe from holding the open. */
int32_t bw_open_regular(const uint8_t *path, size_t len, int32_t *out_fd, int64_t *out) {
    int32_t err = 0;
    *out_fd = -1;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    int fd;
    do fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY); while (fd < 0 && errno == EINTR);
    if (fd < 0) err = errno;
    free(p);
    if (err) return err;
    struct stat st;
    if (fstat(fd, &st) != 0) err = errno;
    else if (S_ISDIR(st.st_mode)) err = EISDIR;
    else if (!S_ISREG(st.st_mode)) err = EINVAL;
    if (err) { close(fd); return err; }
    put_stat(&st, out);
    *out_fd = fd;
    return 0;
}

int32_t bw_read(int32_t fd, uint8_t *buf, size_t cap, uint64_t *out_n) {
    ssize_t n;
    do n = read(fd, buf, cap); while (n < 0 && errno == EINTR);
    *out_n = n < 0 ? 0 : (uint64_t)n;
    return n < 0 ? errno : 0;
}

/* The home directory the user database gives the effective user, without a NUL. */
int32_t bw_passwd_home(uint8_t *buf, size_t cap, uint64_t *out_n) {
    *out_n = 0;
    for (size_t size = 1024; size <= 1048576; size *= 4) {
        char *text = malloc(size);
        if (!text) return ENOMEM;
        struct passwd pw, *found = NULL;
        int err;
        do err = getpwuid_r(geteuid(), &pw, text, size, &found); while (err == EINTR);
        if (err == ERANGE) { free(text); continue; }
        if (!err && (!found || !pw.pw_dir)) err = ENOENT;
        if (!err) {
            size_t n = strlen(pw.pw_dir);
            if (n > cap) err = ENAMETOOLONG;
            else { memcpy(buf, pw.pw_dir, n); *out_n = n; }
        }
        free(text);
        return err;
    }
    return ERANGE;
}

/* 0 when `path` is a regular file this process may execute. */
int32_t bw_check_executable(const uint8_t *path, size_t len) {
    int32_t err = 0;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    struct stat st;
    if (stat(p, &st) != 0) err = errno;
    else if (!S_ISREG(st.st_mode)) err = EACCES;
    else if (faccessat(AT_FDCWD, p, X_OK, AT_EACCESS) != 0) err = errno;
    free(p);
    return err;
}

/* `args` holds `argc` NUL-terminated strings one after another. An empty `cwd` inherits ours.
 * The child gets a new session, an empty signal mask, default handlers, /dev/null on 0..2 and
 * nothing above; `input`, unless negative, takes the place of descriptor 0 and stays the caller's.
 * posix_spawn reports a failed exec or chdir here, and never tries a shell. */
int32_t bw_spawn_detached(const uint8_t *path, size_t path_len, const uint8_t *args, size_t args_len,
                          int32_t argc, const uint8_t *cwd, size_t cwd_len, int32_t input, int32_t *out_pid) {
    *out_pid = -1;
    if (argc < 1 || args_len == 0 || args[args_len - 1] != 0) return EINVAL;
    int32_t err = 0;
    char *dir = NULL;
    char *file = copy_path(path, path_len, &err);
    char **argv = calloc((size_t)argc + 1, sizeof *argv);
    char *text = malloc(args_len);
    if (cwd_len) dir = copy_path(cwd, cwd_len, &err);
    if (!err && (!argv || !text)) err = ENOMEM;
    if (err) goto done;
    memcpy(text, args, args_len);
    int32_t n = 0;
    for (size_t at = 0; at < args_len; at += strlen(text + at) + 1) {
        if (n == argc) { err = EINVAL; goto done; }
        argv[n++] = text + at;
    }
    if (n != argc) { err = EINVAL; goto done; }

    posix_spawnattr_t attr;
    posix_spawn_file_actions_t act;
    if ((err = posix_spawnattr_init(&attr))) goto done;
    if ((err = posix_spawn_file_actions_init(&act))) { posix_spawnattr_destroy(&attr); goto done; }
    sigset_t none, every;
    sigemptyset(&none);
    sigfillset(&every);
    if (!err) err = posix_spawnattr_setsigmask(&attr, &none);
    if (!err) err = posix_spawnattr_setsigdefault(&attr, &every);
    if (!err) err = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    /* dup2 also clears close-on-exec, even for the same number. */
    if (!err && input >= 0) err = posix_spawn_file_actions_adddup2(&act, input, 0);
    if (!err && input < 0) err = posix_spawn_file_actions_addopen(&act, 0, "/dev/null", O_RDONLY, 0);
    if (!err) err = posix_spawn_file_actions_addopen(&act, 1, "/dev/null", O_WRONLY, 0);
    if (!err) err = posix_spawn_file_actions_addopen(&act, 2, "/dev/null", O_WRONLY, 0);
    if (!err && dir) err = posix_spawn_file_actions_addchdir_np(&act, dir);
    if (!err) err = posix_spawn_file_actions_addclosefrom_np(&act, 3);
    pid_t pid = -1;
    if (!err) err = posix_spawn(&pid, file, &act, &attr, argv, environ);
    if (!err) *out_pid = pid;
    posix_spawn_file_actions_destroy(&act);
    posix_spawnattr_destroy(&attr);
done:
    free(file);
    free(dir);
    free(argv);
    free(text);
    return err;
}

/* Reaps one finished child without waiting. *pid is 0 when none is ready or none exist.
 * *status is the exit code, or 128 plus the signal that ended it. */
int32_t bw_reap(int32_t *pid, int32_t *status) {
    int st = 0;
    pid_t got;
    *status = 0;
    do got = waitpid(-1, &st, WNOHANG); while (got < 0 && errno == EINTR);
    *pid = got > 0 ? got : 0;
    if (got < 0) return errno == ECHILD ? 0 : errno;
    if (got > 0) *status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    return 0;
}

/* A private file in memory holding `len` bytes, read from the start: a child's standard input that
 * nobody has to feed. */
int32_t bw_bytes_fd(const uint8_t *bytes, size_t len, int32_t *out_fd) {
    *out_fd = -1;
    int fd = memfd_create("bloodwalker-input", MFD_CLOEXEC);
    if (fd < 0) return errno;
    int32_t err = 0;
    for (size_t at = 0; !err && at < len;) {
        ssize_t n = write(fd, bytes + at, len - at);
        if (n > 0) at += (size_t)n;
        else if (n == 0) err = EIO;
        else if (errno != EINTR) err = errno;
    }
    if (!err && lseek(fd, 0, SEEK_SET) != 0) err = errno;
    if (err) { close(fd); return err; }
    *out_fd = fd;
    return 0;
}

/* The path of the running program, without a NUL. */
int32_t bw_self_exe(uint8_t *buf, size_t cap, uint64_t *out_n) {
    *out_n = 0;
    ssize_t n = readlink("/proc/self/exe", (char *)buf, cap);
    if (n < 0) return errno;
    if ((size_t)n == cap) return ENAMETOOLONG;
    *out_n = (uint64_t)n;
    return 0;
}

/* 0 when `path` is an absolute directory of this user's that no one else may write to. */
int32_t bw_check_runtime_dir(const uint8_t *path, size_t len) {
    int32_t err = 0;
    if (len == 0 || path[0] != '/') return EINVAL;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    struct stat st;
    if (stat(p, &st) != 0) err = errno;
    else if (!S_ISDIR(st.st_mode)) err = ENOTDIR;
    else if (st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) err = EPERM;
    free(p);
    return err;
}

/* Takes the lock file at `path`, made with mode 0600 when missing, for as long as *out_fd stays
 * open. EWOULDBLOCK when another process has it. The file is never removed: a lock on a file that
 * has lost its name would protect nothing. */
int32_t bw_lock(const uint8_t *path, size_t len, int32_t *out_fd) {
    int32_t err = 0;
    *out_fd = -1;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    int fd;
    do fd = open(p, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600); while (fd < 0 && errno == EINTR);
    if (fd < 0) err = errno;
    free(p);
    if (err) return err;
    struct stat st;
    if (fstat(fd, &st) != 0) err = errno;
    else if (!S_ISREG(st.st_mode)) err = EINVAL;
    else if (st.st_uid != geteuid()) err = EPERM;
    while (!err && flock(fd, LOCK_EX | LOCK_NB) != 0) if (errno != EINTR) err = errno;
    if (err) { close(fd); return err; }
    *out_fd = fd;
    return 0;
}

/* Clears the way for a socket at `path`, for whoever holds the lock. Only a socket of this user's
 * that nobody answers is removed: ELOOP for a symbolic link, ENOTSOCK for anything else that is not
 * a socket, EPERM for another user's and EADDRINUSE for one that is alive. */
int32_t bw_clear_socket(const uint8_t *path, size_t len) {
    struct sockaddr_un addr;
    int32_t err = fill_addr(path, len, &addr);
    if (err) return err;
    struct stat st;
    if (lstat(addr.sun_path, &st) != 0) return errno == ENOENT ? 0 : errno;
    if (S_ISLNK(st.st_mode)) return ELOOP;
    if (!S_ISSOCK(st.st_mode)) return ENOTSOCK;
    if (st.st_uid != geteuid()) return EPERM;
    int32_t fd = -1;
    err = bw_connect(path, len, 100, &fd);
    if (!err) close(fd);
    if (err != ECONNREFUSED) return EADDRINUSE;
    return unlink(addr.sun_path) == 0 || errno == ENOENT ? 0 : errno;
}

/* Which socket is at `path`, as device and inode. */
int32_t bw_socket_id(const uint8_t *path, size_t len, int64_t *out) {
    struct sockaddr_un addr;
    int32_t err = fill_addr(path, len, &addr);
    if (err) return err;
    struct stat st;
    if (lstat(addr.sun_path, &st) != 0) return errno;
    if (!S_ISSOCK(st.st_mode)) return ENOTSOCK;
    out[0] = (int64_t)st.st_dev;
    out[1] = (int64_t)st.st_ino;
    return 0;
}

/* Removes the socket at `path` if it is still the one `bw_socket_id` named. */
int32_t bw_unlink_socket(const uint8_t *path, size_t len, int64_t dev, int64_t ino) {
    int64_t now[2] = { 0, 0 };
    int32_t err = bw_socket_id(path, len, now);
    if (err) return err;
    if (now[0] != dev || now[1] != ino) return ESTALE;
    struct sockaddr_un addr;
    err = fill_addr(path, len, &addr);
    if (err) return err;
    return unlink(addr.sun_path) == 0 ? 0 : errno;
}

/* 0 when the process that connected runs as this user. */
int32_t bw_check_peer(int32_t fd) {
    struct ucred who;
    socklen_t n = sizeof who;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n) != 0) return errno;
    return n == sizeof who && who.uid == geteuid() ? 0 : EPERM;
}

/* Holds back SIGTERM, SIGINT and SIGCHLD, to be read from *out_fd instead. Threads started later
 * hold them back too, so this comes before any. */
int32_t bw_signals(int32_t *out_fd) {
    *out_fd = -1;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGCHLD);
    int32_t err = pthread_sigmask(SIG_BLOCK, &set, NULL);
    if (err) return err;
    int fd = signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC);
    if (fd < 0) return errno;
    *out_fd = fd;
    return 0;
}

/* The next signal that has arrived, or 0. */
int32_t bw_next_signal(int32_t fd, int32_t *out_signal) {
    struct signalfd_siginfo info;
    ssize_t n;
    *out_signal = 0;
    do n = read(fd, &info, sizeof info); while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    if (n != (ssize_t)sizeof info) return EIO;
    *out_signal = (int32_t)info.ssi_signo;
    return 0;
}

int32_t bw_event(int32_t *out_fd) {
    *out_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    return *out_fd < 0 ? errno : 0;
}

/* Makes the eventfd readable. EAGAIN means that it is, many times over. */
int32_t bw_event_raise(int32_t fd) {
    const uint64_t one = 1;
    ssize_t n;
    do n = write(fd, &one, sizeof one); while (n < 0 && errno == EINTR);
    return n < 0 && errno != EAGAIN ? errno : 0;
}

int32_t bw_watch(int32_t *out_fd) {
    *out_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    return *out_fd < 0 ? errno : 0;
}

/* Tells of files that appear, change, move or go in the directory `path`, and of its own end. */
int32_t bw_watch_dir(int32_t fd, const uint8_t *path, size_t len, int32_t *out_id) {
    int32_t err = 0;
    *out_id = -1;
    char *p = copy_path(path, len, &err);
    if (!p) return err;
    *out_id = inotify_add_watch(fd, p, IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE |
                                           IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
    if (*out_id < 0) err = errno;
    free(p);
    return err;
}

int32_t bw_unwatch(int32_t fd, int32_t id) { return inotify_rm_watch(fd, id) == 0 ? 0 : errno; }

/* Memory of this process that is in RAM, in KiB. */
int32_t bw_resident_kib(uint64_t *out) {
    *out = 0;
    int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    char text[128];
    ssize_t n;
    do n = read(fd, text, sizeof text - 1); while (n < 0 && errno == EINTR);
    int32_t err = n < 0 ? errno : 0;
    close(fd);
    if (err) return err;
    text[n] = 0;
    char *resident = strchr(text, ' ');
    if (!resident) return EIO;
    *out = strtoull(resident, NULL, 10) * ((uint64_t)sysconf(_SC_PAGESIZE) / 1024);
    return 0;
}

/* What the Blood runtime sets M_TRIM_THRESHOLD to when it starts. */
#define RUNTIME_TRIM_THRESHOLD 0x4020000

/* Asks glibc to return freed heap and arena pages to the kernel. malloc_trim leaves out what is free
 * at the top of a thread's arena, which may be tens of MiB after pictures were decoded there. That
 * goes back only when its thread frees a block of 64 KiB or more with the top over the threshold, so
 * lower it for a moment and free one. The runtime's own is far too high for that, but spares busy
 * threads from asking for the same pages again and again. */
void bw_trim_memory(void) {
    (void)mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    void *volatile block = malloc(128 * 1024);
    free(block);
    (void)malloc_trim(0);
    (void)mallopt(M_TRIM_THRESHOLD, RUNTIME_TRIM_THRESHOLD);
}
