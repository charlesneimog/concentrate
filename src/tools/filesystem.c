#define _GNU_SOURCE
#include "filesystem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <time.h>

#define OUTPUT_LIMIT 12000
static long long milliseconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* No shell; fail closed if the read-only sandbox is unavailable. */
static struct json_object *run(const char *const args[], char err[160]) {
    int p[2];
    if (pipe(p)) { snprintf(err,160,"pipe: %s",strerror(errno)); return NULL; }
    const char *argv[64] = {"/usr/bin/bwrap", "--ro-bind", "/", "/", "--dev", "/dev", "--proc", "/proc", "--unshare-net", "--unshare-pid", "--die-with-parent", "--", NULL};
    size_t i=12;
    for (size_t j=0; args[j] && i<62; j++) argv[i++]=args[j];
    argv[i]=NULL;
    pid_t pid=fork();
    if (!pid) {
        setpgid(0,0);
        close(p[0]); dup2(p[1],STDOUT_FILENO); dup2(p[1],STDERR_FILENO); close(p[1]);
        int fd=open("/dev/null",O_RDONLY); if(fd>=0){dup2(fd,STDIN_FILENO);close(fd);}
        close_range(3, ~0U, 0);
        char *const env[]={"PATH=/usr/bin:/bin","LANG=C.UTF-8",NULL};
        execve(argv[0],(char *const *)argv,env); _exit(127);
    }
    close(p[1]);
    if(pid<0){close(p[0]);snprintf(err,160,"fork failed");return NULL;}
    setpgid(pid,pid);
    char buf[OUTPUT_LIMIT+1]={0}; size_t n=0; int truncated=0, timed=0;
    long long deadline=milliseconds()+10000;
    while(n<OUTPUT_LIMIT){
        long long left=deadline-milliseconds(); if(left<=0){timed=1;break;}
        struct pollfd f={.fd=p[0],.events=POLLIN}; int r=poll(&f,1,(int)left);
        if(r<0 && errno==EINTR)continue;
        if(r<=0){timed=1;break;}
        ssize_t k=read(p[0],buf+n,OUTPUT_LIMIT-n); if(k<0 && errno==EINTR)continue; if(k<=0)break; n+=(size_t)k;
    }
    if(n==OUTPUT_LIMIT)truncated=1;
    if(truncated||timed){kill(-pid,SIGKILL);kill(pid,SIGKILL);}
    close(p[0]); int status=0; while(waitpid(pid,&status,0)<0 && errno==EINTR){}
    if(timed){snprintf(err,160,"Tool timed out");return NULL;}
    if(!truncated && (!WIFEXITED(status) || (WEXITSTATUS(status)!=0 && !(WEXITSTATUS(status)==1 && !strcmp(args[0],"/usr/bin/rg"))))){snprintf(err,160,"Tool failed: %.*s",120,buf);return NULL;}
    /* JSON text must be UTF-8; replace invalid bytes conservatively. */
    for(size_t j=0;j<n;j++)if(!buf[j])buf[j]='?';
    while(n && ((unsigned char)buf[n-1]&0xc0)==0x80 && truncated)n--;
    struct json_object *o=json_object_new_object();
    json_object_object_add(o,"text",json_object_new_string_len(buf,n));
    json_object_object_add(o,"truncated",json_object_new_boolean(truncated));
    return o;
}

struct json_object *filesystem_execute(const char *tool,const char *path,const char *pattern,int start,int end,int depth,char err[160]) {
    char d[16], range[64];
    snprintf(d,sizeof d,"%d",depth);
    if(!strcmp(tool,"tree")){const char *a[]={"/usr/bin/tree","-a","-L",d,"-I",".git|node_modules|build|.cache","--",path,NULL};return run(a,err);}
    if(!strcmp(tool,"ls")){const char *a[]={"/usr/bin/ls","-lah","--",path,NULL};return run(a,err);}
    if(!strcmp(tool,"stat")){const char *a[]={"/usr/bin/stat","--",path,NULL};return run(a,err);}
    if((!strcmp(tool,"find") && (path[0]=='-' || !strcmp(path,"!") || !strcmp(path,"("))) ||
       (!strcmp(tool,"clang_tidy") && (path[0]=='-' || path[0]=='@'))){snprintf(err,160,"Invalid path");return NULL;}
    if(!strcmp(tool,"find")){const char *a[]={"/usr/bin/find",path,"-maxdepth",d,"-name",pattern,"-print",NULL};return run(a,err);}
    if(!strcmp(tool,"rg")){const char *a[]={"/usr/bin/rg","--no-config","--color=never","-n","--max-count","30","--max-columns","500","--",pattern,path,NULL};return run(a,err);}
    if(!strcmp(tool,"cat")){
        struct stat st; if(stat(path,&st)||!S_ISREG(st.st_mode)){snprintf(err,160,"Not a regular file");return NULL;}
        snprintf(range,sizeof range,"%d,%dp;%dq",start,end,end);
        const char *a[]={"/usr/bin/sed","-n",range,"--",path,NULL};return run(a,err);
    }
    if(!strcmp(tool,"clang_tidy")){const char *a[]={"/usr/bin/clang-tidy",path,"--", "-fsyntax-only",NULL};return run(a,err);}
    snprintf(err,160,"Unknown filesystem tool");return NULL;
}
