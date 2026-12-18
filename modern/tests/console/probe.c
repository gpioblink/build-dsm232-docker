/* Native test observer; tty/session/child state comes from the real UML kernel. */
#define _GNU_SOURCE
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int register_arm(void)
{
    int fd=open("/proc/sys/fs/binfmt_misc/register",O_WRONLY);
    if(fd<0)return 1;
    const unsigned char magic[20]={0x7f,'E','L','F',1,1,1,0,0,0,0,0,0,0,0,0,0,0,40,0};
    const unsigned char mask[20]={255,255,255,255,255,255,255,0,0,0,0,0,0,0,0,0,0,0,255,255};
    char text[512],*p=text;p+=sprintf(p,":dsm232-arm:M::");
    for(int i=0;i<20;i++)p+=sprintf(p,"\\x%02x",magic[i]);
    *p++=':';
    for(int i=0;i<20;i++)p+=sprintf(p,"\\x%02x",mask[i]);
    p+=sprintf(p,":/arm-exec:");
    int ok=write(fd,text,p-text)==p-text;close(fd);return !ok;
}
static int tty_check(void)
{
    int fd=open("/dev/tty",O_RDWR);
    if(fd<0){perror("open controlling tty");return 1;}
    pid_t sid=getsid(0),pgid=getpgrp(),tsid=tcgetsid(fd),foreground=tcgetpgrp(fd);
    close(fd);
    if(sid!=tsid||pgid!=foreground||sid<=1){fprintf(stderr,"bad session/foreground tty\n");return 1;}
    printf("DSM_CONSOLE_CTTY_OK sid=%ld foreground=%ld shell=%ld\n",(long)sid,(long)foreground,(long)getppid());
    return 0;
}
static int shell_count(void)
{
    DIR *dir=opendir("/proc");if(!dir)return 1;
    struct dirent *entry;int count=0;
    while((entry=readdir(dir))){
        char *end;long pid=strtol(entry->d_name,&end,10);if(*end||pid<=0)continue;
        char path[80],buf[8192];snprintf(path,sizeof(path),"/proc/%ld/cmdline",pid);
        int fd=open(path,O_RDONLY);if(fd<0)continue;
        ssize_t len=read(fd,buf,sizeof(buf)-1);close(fd);if(len<=0)continue;buf[len]=0;
        for(char *arg=buf;arg<buf+len;arg+=strlen(arg)+1){
            if(strcmp(arg,"/rescue/busybox"))continue;
            char *next=arg+strlen(arg)+1;
            if(next<buf+len&&!strcmp(next,"sh")){
                next+=strlen(next)+1;
                if(next<buf+len&&!strcmp(next,"-i"))count++;
            }
        }
    }
    closedir(dir);printf("DSM_CONSOLE_SHELLS %d\n",count);return count!=1;
}
static int orphan_check(void)
{
    int fds[2];if(pipe(fds))return 1;
    pid_t child=fork();if(child<0)return 1;
    if(!child){
        close(fds[0]);pid_t grandchild=fork();if(grandchild<0)_exit(2);
        if(grandchild)_exit(0);
        for(int i=0;i<200&&getppid()!=1;i++)usleep(10000);
        if(getppid()!=1)_exit(3);
        pid_t self=getpid();if(write(fds[1],&self,sizeof(self))!=(ssize_t)sizeof(self))_exit(4);
        close(fds[1]);_exit(42);
    }
    close(fds[1]);pid_t grandchild=0;
    ssize_t len=read(fds[0],&grandchild,sizeof(grandchild));close(fds[0]);waitpid(child,NULL,0);
    if(len!=(ssize_t)sizeof(grandchild)||grandchild<=1)return 1;
    for(int i=0;i<500;i++){
        if(kill(grandchild,0)<0&&errno==ESRCH){puts("DSM_CONSOLE_ORPHAN_REAPED");return 0;}
        usleep(10000);
    }
    fprintf(stderr,"init did not reap orphan\n");return 1;
}
int main(int argc,char **argv)
{
    if(argc!=2)return 1;
    if(!strcmp(argv[1],"register"))return register_arm();
    if(!strcmp(argv[1],"tty"))return tty_check();
    if(!strcmp(argv[1],"shells"))return shell_count();
    if(!strcmp(argv[1],"orphan"))return orphan_check();
    if(!strcmp(argv[1],"wrapper")){
        pid_t child=fork();if(child<0)return 1;
        if(!child){execl("/usr/sbin/run-gcluster","/usr/sbin/run-gcluster",NULL);_exit(127);}
        int status;if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=23)return 1;
        puts("DSM_CONSOLE_WRAPPER_EXIT_23");return 0;
    }
    if(!strcmp(argv[1],"job")){
        if(tty_check())return 1;
        puts("DSM_CONSOLE_LONG_JOB_STARTED");fflush(stdout);
        execl("/rescue/busybox","/rescue/busybox","sleep","60",NULL);
        perror("exec ARM sleep");return 1;
    }
    return 1;
}
