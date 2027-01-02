// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/wait.h>
#include "lsfg_npu_vtcm.h"
#include <sys/mman.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
int hybrid_session(const lsfg_npu_local_config *,int,unsigned,unsigned,unsigned,unsigned,uint8_t *,int);
void fg_log(const char *);

static void session(int sock,const lsfg_npu_local_config *cfg) {
    // This process owns a separate offscreen device. Never load the game's layers.
    unsetenv("VK_INSTANCE_LAYERS");
    unsetenv("VK_ADD_LAYER_PATH");
    unsetenv("VK_LAYER_PATH");
    unsetenv("DECKY_FG_SOCKET");
    unsetenv("VELA_NPU");
    unsetenv("VELA_NPUSR");
    struct pollfd p={.fd=sock,.events=POLLIN};
    if (poll(&p,1,2000)<=0) return;
    unsigned dims[7];
    struct iovec io={dims,sizeof dims};
    int fd;
    char control[CMSG_SPACE(sizeof fd)]={0};
    struct msghdr msg={.msg_iov=&io,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof control};
    if (recvmsg(sock,&msg,MSG_CMSG_CLOEXEC)!=sizeof dims || msg.msg_flags&(MSG_CTRUNC|MSG_TRUNC)) return;
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);
    if (!c || c->cmsg_level!=SOL_SOCKET || c->cmsg_type!=SCM_RIGHTS || c->cmsg_len!=CMSG_LEN(sizeof fd)) return;
    memcpy(&fd,CMSG_DATA(c),sizeof fd);
    unsigned w=dims[0], h=dims[1];
    if (w<640 || h<360 || w>1920 || h>1080 || (w|h)&1) return;
    unsigned fw=dims[2], fh=dims[3];
    int is4=getenv("DECKY_FG_MODEL") && !strcmp(getenv("DECKY_FG_MODEL"),"4");
    lsfg_npu_local_config local=*cfg;
    if (!session_config(&local,dims[5]) || dims[6]>1 || (dims[6] && !is4)) return;
    if (is4 && !dims[6]) {
        local.dll_path=getenv("DECKY_FG_DLL31");
        if (!local.dll_path || access(local.dll_path,R_OK)) return;
        setenv("DECKY_FG_MODEL","3.1",1);
    }
    local.matrix_unit=dims[6] && dims[5]==8 && !getenv("DECKY_FG_NO_HMX");
    if (fw>w || fh>h || !lsfg_npu_vtcm_workers(dims[6] ? LSFG_NPU_MODEL_4 : LSFG_NPU_MODEL_3,
            fw,fh,1,(int64_t)dims[5]<<20)) return;
    struct stat st;
    int direct=dims[4]==1;
    size_t bytes=(size_t)w*h*4*(direct?9:4);
    if (fstat(fd,&st) || st.st_size<bytes) return;
    if (direct) {
        struct dma_buf_sync sync={.flags=DMA_BUF_SYNC_START|DMA_BUF_SYNC_READ};
        if (ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)) return;
        sync.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;
        if (ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)) return;
    } else {
        int seals=fcntl(fd,F_GET_SEALS);
        if (seals<0 || !(seals&F_SEAL_SHRINK) || st.st_size!=bytes) return;
    }
    void *shared=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if (shared==MAP_FAILED) return;
    fg_log(direct?"Tier 1 shared DMA-BUF":"Tier 1 memfd copy");
    if (!hybrid_session(&local,sock,w,h,fw,fh,shared,direct?fd:-1)) fg_log("Hybrid host session failed");
    munmap(shared,bytes);
}

static void serve(int listener,pid_t game,const lsfg_npu_local_config *cfg) {
    int parent=watch_exit(game), child=-1;
    signal(SIGCHLD,SIG_DFL);
    pid_t worker=0;
    while (getppid()==game || worker>0) {
        if (worker>0 && waitpid(worker,NULL,WNOHANG)==worker) {
            worker=0;
            if (child>=0) close(child);
            child=-1;
        }
        int alive=getppid()==game;
        if (!alive && !worker) break;
        int fallback=(alive && parent<0) || (worker>0 && child<0);
        if (!client_ready(listener,alive ? parent : -1,child,fallback ? 250 : -1)) continue;
        int client=accept4(listener,NULL,NULL,SOCK_CLOEXEC);
        if (client<0) break;
        // A scale change can reconnect before the old device finishes teardown.
        for (int i=0;worker>0 && i<100;i++) {
            if (waitpid(worker,NULL,WNOHANG)==worker) worker=0;
            else usleep(10000);
        }
        if (worker<=0 && child>=0) { close(child); child=-1; }
        if (worker<=0 && same_user(client)) {
            worker=fork();
            if (!worker) {
                if (parent>=0) close(parent);
                close(listener);
                session(client,cfg);
                _exit(0);
            }
            child=watch_exit(worker);
        }
        close(client);
    }
    if (child>=0) close(child);
    if (parent>=0) close(parent);
}
