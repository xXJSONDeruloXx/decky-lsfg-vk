// SPDX-License-Identifier: GPL-3.0-or-later
// Steam Runtime can submit DMA buffers but cannot establish the Armada DSP
// session. Keep the upstream service on the host, as the launching user.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "lsfg_npu_local.h"
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/syscall.h>
#include <unistd.h>

extern int decky_serving(void);

static int address(struct sockaddr_un *addr, const char *path) {
    if (!path || strlen(path) >= sizeof addr->sun_path) return 0;
    addr->sun_family = AF_UNIX;
    strcpy(addr->sun_path, path);
    return 1;
}

static int same_user(int sock) {
    struct ucred peer;
    socklen_t n = sizeof peer;
    return !getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &n) && peer.uid == geteuid();
}

#ifdef PROBE
#ifdef DECKY_HYBRID
#include "hybrid/service.h"
#else
static void handoff(int sock, const lsfg_npu_local_config *config) {
    if (!same_user(sock)) return;
    int fd = lsfg_npu_local_connect(config);
    if (fd < 0) return;
    char control[CMSG_SPACE(sizeof(int))] = {0};
    struct iovec iov = {.iov_base = "H", .iov_len = 1};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = control, .msg_controllen = sizeof control};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    sendmsg(sock, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    close(fd);
}

static void serve(int listener, pid_t game, const lsfg_npu_local_config *config) {
    struct pollfd p = {.fd = listener, .events = POLLIN};
    while (getppid() == game || decky_serving()) {
        if (poll(&p, 1, 500) <= 0) continue;
        int client = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) break;
        handoff(client, config);
        close(client);
    }
}

#endif

int launch_game(char **args, const lsfg_npu_local_config *config) {
    char path[256];
    struct sockaddr_un addr = {0};
    pid_t game = getpid();
    snprintf(path, sizeof path, "%s/game-%d-XXXXXX", config->params_dir, (int)game);
    if (!mkdtemp(path)) return -1;
    char name[320];
    snprintf(name, sizeof name, "%s/dsp", path);
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0 || !address(&addr, name) || bind(sock, (void *)&addr, sizeof addr) ||
        listen(sock, 4) || setenv("DECKY_FG_SOCKET", name, 1)) goto fail;
    pid_t pid = fork();
    if (pid < 0) goto fail;
    if (pid == 0) {
        // No inherited Steam pipes, preload dependencies or game descriptors
        // should be held open by the helper after the game exits.
        if (sock != 3 && dup2(sock, 3) < 0) _exit(1);
        if (syscall(SYS_close_range, 4u, ~0u, 0u) < 0) _exit(1);
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            for (int i = 0; i <= 2; ++i) dup2(nullfd, i);
            if (nullfd > 3) close(nullfd);
        }
        serve(3, game, config);
        close(3);
        unlink(name);
        rmdir(path);
        _exit(0);
    }
    close(sock);
    execvp(args[0], args);
    perror("Decky Hexagon game launch");
    return 127;
fail:
    if (sock >= 0) close(sock);
    unlink(name);
    rmdir(path);
    return -1;
}
#elif defined(DECKY_HYBRID)
int hybrid_connect(void) {
    struct sockaddr_un addr = {0};
    if (!address(&addr, getenv("DECKY_FG_SOCKET"))) return -1;
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    if (!connect(sock, (void *)&addr, sizeof addr) && same_user(sock)) return sock;
    close(sock);
    return -1;
}
#else
lsfg_npu *host_open(void *ctx, uint32_t w, uint32_t h) {
    (void)ctx;
    struct sockaddr_un addr = {0};
    if (!address(&addr, getenv("DECKY_FG_SOCKET"))) return NULL;
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0) return NULL;
    struct pollfd p = {.fd = sock, .events = POLLIN};
    int fd = -1;
    if (!connect(sock, (void *)&addr, sizeof addr) && same_user(sock) && poll(&p, 1, 500) > 0) {
        char control[CMSG_SPACE(sizeof(int))] = {0}, tag;
        struct iovec iov = {.iov_base = &tag, .iov_len = 1};
        struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
                             .msg_control = control, .msg_controllen = sizeof control};
        if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) == 1) {
            struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
            if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
                c->cmsg_len == CMSG_LEN(sizeof fd)) memcpy(&fd, CMSG_DATA(c), sizeof fd);
        }
    }
    close(sock);
    return fd < 0 ? NULL : lsfg_npu_open_fd(fd, w, h);
}
#endif
