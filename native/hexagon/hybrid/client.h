// SPDX-License-Identifier: GPL-3.0-or-later
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <linux/memfd.h>
int hybrid_connect(void);
static int channel = -1;
static size_t frame_bytes;
static unsigned char *shared;
static struct timespec opening;
static int next_fd=-1, direct;
static unsigned char *base,*destination;
void hybrid_buffer(void *mapped,int fd) {
    base=mapped;
    next_fd=fd;
}

void fg_close(void) {
    if (channel >= 0) close(channel);
    if (shared && !direct) munmap(shared,4*frame_bytes);
    channel = -1;
    shared = NULL;
}

int fg_open(unsigned w, unsigned h, unsigned fw, unsigned fh) {
    fg_close();
    int fd=next_fd;
    next_fd=-1;
    direct=fd>=0;
    channel = hybrid_connect();
    if (channel < 0) goto fail;
    frame_bytes = (size_t)w*h*4;
    if (!direct) {
        fd = syscall(SYS_memfd_create,"hybrid",MFD_CLOEXEC|MFD_ALLOW_SEALING);
        if (fd < 0 || ftruncate(fd,4*frame_bytes) ||
            fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)) goto fail;
        void *p = mmap(NULL,4*frame_bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (p == MAP_FAILED) goto fail;
        shared = p;
    } else shared=base;
    unsigned dims[] = {w,h,fw,fh,direct,fg_budget_mib(),session_l4};
    struct iovec io = {dims,sizeof dims};
    char control[CMSG_SPACE(sizeof fd)] = {0};
    struct msghdr msg = {.msg_iov=&io,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof control};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level=SOL_SOCKET;
    c->cmsg_type=SCM_RIGHTS;
    c->cmsg_len=CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(c),&fd,sizeof fd);
    if (sendmsg(channel,&msg,MSG_NOSIGNAL)!=sizeof dims) goto fail;
    close(fd);
    clock_gettime(CLOCK_MONOTONIC,&opening);
    return 1;
fail:
    if (fd>=0) close(fd);
    fg_close();
    return 0;
}

int fg_ready(void) {
    int ready;
    int n = recv(channel,&ready,sizeof ready,MSG_DONTWAIT);
    if (n==sizeof ready && ready==1) return 1;
    if (n>=0 || errno!=EAGAIN) return -1;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    return now.tv_sec-opening.tv_sec<15 ? 0 : -1;
}

int fg_batch(const void *input, int bgra, int want) {
    int request[]={want,bgra,0,1}, result;
    if (want<0 || want>3) return -1;
    if (direct) {
        request[2]=((const unsigned char *)input-base)/frame_bytes;
        request[3]=(destination-base)/frame_bytes;
    } else memcpy(shared,input,frame_bytes);
    struct pollfd wait={.fd=channel,.events=POLLIN};
    if (send(channel,request,sizeof request,MSG_NOSIGNAL)!=sizeof request ||
        poll(&wait,1,500)<=0 || recv(channel,&result,sizeof result,0)!=sizeof result ||
        result<0 || result>want) return -1;
    return result;
}

void fg_output(void *output, int bgra, int i) {
    (void)bgra;
    if (!direct) memcpy(output,shared+(1+i)*frame_bytes,frame_bytes);
}
