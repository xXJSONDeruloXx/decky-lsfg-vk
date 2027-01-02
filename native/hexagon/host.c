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
// Let inactive servers sleep until a connection or process exit. Older
// kernels and restricted runtimes retain the bounded polling fallback.
static int watch_exit(pid_t pid) {
#ifdef SYS_pidfd_open
    if (pid>0) return (int)syscall(SYS_pidfd_open,pid,0);
#endif
    return -1;
}

static int client_ready(int listener,int parent,int worker,int timeout) {
    struct pollfd events[]={{listener,POLLIN,0},{parent,POLLIN,0},{worker,POLLIN,0}};
    int n=poll(events,3,timeout);
    return n>0 && (events[0].revents&POLLIN);
}

// The local server copies log_ctx and can outlive the socket handshake.
static const unsigned shared_bytes=4u<<20, dedicated_bytes=8u<<20;
static int session_config(lsfg_npu_local_config *cfg, unsigned mib) {
    const char *max=getenv("DECKY_FG_VTCM");
    if (mib!=4 && !(mib==8 && max && !strcmp(max,"8"))) return 0;
    cfg->log_ctx=(void *)(mib==8 ? &dedicated_bytes : &shared_bytes);
    return 1;
}
#ifdef DECKY_HYBRID
#include "hybrid/service.h"
#else
static void handoff(int sock, const lsfg_npu_local_config *config) {
    if (!same_user(sock)) return;
    unsigned mib;
    struct pollfd wait={.fd=sock,.events=POLLIN};
    lsfg_npu_local_config copy=*config;
    if (poll(&wait,1,500)<=0 || recv(sock,&mib,sizeof mib,0)!=sizeof mib ||
        !session_config(&copy,mib)) return;
    int fd = lsfg_npu_local_connect(&copy);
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
    int parent=watch_exit(game);
    while (getppid() == game || decky_serving()) {
        int alive=getppid()==game;
        if (!client_ready(listener,alive ? parent : -1,-1,alive && parent>=0 ? -1 : 500)) continue;
        int client = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) break;
        handoff(client, config);
        close(client);
    }
    if (parent>=0) close(parent);
}

#endif

int launch_game(char **args, const lsfg_npu_local_config *config, int standby) {
    char path[256];
    struct sockaddr_un addr = {0};
    pid_t game = getpid();
    snprintf(path, sizeof path, "%s/game-%d-XXXXXX", config->params_dir, (int)game);
    if (!mkdtemp(path)) return -1;
    char name[320];
    snprintf(name, sizeof name, "%s/dsp", path);
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0 || !address(&addr, name) || bind(sock, (void *)&addr, sizeof addr) ||
        listen(sock, 4) || setenv(standby ? "DECKY_FG_HYBRID_SOCKET" : "DECKY_FG_SOCKET", name, 1)) goto fail;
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
        if (standby) {
            setenv("DECKY_FG_MODEL","3.1",1);
            const char *dir = getenv("DECKY_FG_STANDBY_DIR");
            if (!dir) _exit(1);
            setenv("DECKY_FG_DIR",dir,1);
            const char *paths[]={"ADSP_LIBRARY_PATH","DSP_LIBRARY_PATH"};
            for (int i=0;i<2;i++) {
                char *path;
                const char *old=getenv(paths[i]);
                if (asprintf(&path,"%s;%s",dir,old ? old : "")<0) _exit(1);
                setenv(paths[i],path,1);
                free(path);
            }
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
#else
int hybrid_connect(void) {
    struct sockaddr_un addr = {0};
#ifdef DECKY_HYBRID
    const char *path = getenv("DECKY_FG_SOCKET");
#else
    const char *path = getenv("DECKY_FG_HYBRID_SOCKET");
#endif
    if (!address(&addr, path)) return -1;
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    if (!connect(sock, (void *)&addr, sizeof addr) && same_user(sock)) return sock;
    close(sock);
    return -1;
}
#ifndef DECKY_HYBRID
lsfg_npu *host_open(void *ctx, uint32_t w, uint32_t h, uint32_t model) {
    if (model != LSFG_NPU_MODEL_3) return NULL;
    (void)ctx;
    unsigned fg_budget_mib(void);
    unsigned mib=fg_budget_mib();
    struct sockaddr_un addr = {0};
    if (!address(&addr, getenv("DECKY_FG_SOCKET"))) return NULL;
    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0) return NULL;
    struct pollfd p = {.fd = sock, .events = POLLIN};
    int fd = -1;
    if (!connect(sock, (void *)&addr, sizeof addr) && same_user(sock) &&
        send(sock,&mib,sizeof mib,MSG_NOSIGNAL)==sizeof mib && poll(&p, 1, 500) > 0) {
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
    return fd < 0 ? NULL : lsfg_npu_open_fd(fd, w, h, model);
}
#endif
#endif
