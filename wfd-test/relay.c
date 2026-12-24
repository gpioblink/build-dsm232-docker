/* DSM-260 local clear display test. No network, shell, MTD or key handling.
 * SDK service/nethd_control/netHDcontrol.c:1049,1215,1792,2666. */
#define _GNU_SOURCE
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <errno.h>

enum { FROM_WFD, FROM_AV, UI, TO_AV, TO_WFD, N };
static const char *paths[N] = { "wfd_to_nethd_pipe", "avdp_to_nethd_pipe", "simplegui_pipe",
    "nethd_to_avdp_pipe", "nethd_to_wfd_pipe" };
static int fd[N];

static void put(int dst, const char *msg) {
    size_t n = strlen(msg);
    if (write(fd[dst],msg,n) != (ssize_t)n) { perror(paths[dst]); exit(2); }
}
static void line(int src, char *s) {
    char op[8], field[64], val[80] = "";
    int n;
    if (src == UI || !*s) return;
    n = sscanf(s,"%7s %63s %79s",op,field,val);
    if (n < 2 || (strcmp(op,"set") && strcmp(op,"get"))) return;
    if (strcasestr(field,"hdcp") || strcasestr(field,"ksv")) {
        if (strcmp(field,"hdcp_server_start") || n != 3 || strcmp(val,"0")) {
            fputs("Protected session unsupported, stopping relay.\n",stderr);
            exit(3);
        }
    }
    if (!strcmp(field,"numAudioChannels") || !strcmp(field,"update_cvbs")) return;
    fprintf(stderr,"%s %s %s\n",src == FROM_WFD ? "wfd" : "av",op,field);
    put(src == FROM_WFD ? TO_AV : TO_WFD, s);
}
int main(int argc,char **argv) {
    static char lines[3][2048];
    size_t used[3] = {0,0,0};
    struct pollfd pollfd[3];
    int i;
    int hpd = argc == 2 && !strcmp(argv[1],"--plugged");
    if (argc > 1 && !hpd) return 1;
    umask(077);
    for (i=0;i<N;i++) {
        struct stat st;
        if (mkfifo(paths[i],0600) && errno != EEXIST) {perror(paths[i]); return 1;}
        if (lstat(paths[i],&st) || !S_ISFIFO(st.st_mode)) {fprintf(stderr,"Unsafe path %s\n",paths[i]);return 1;}
        fd[i]=open(paths[i],O_RDWR|O_NONBLOCK|O_NOFOLLOW);
        if (fd[i]<0 || fstat(fd[i],&st) || !S_ISFIFO(st.st_mode)) {perror(paths[i]);return 1;}
        if (i<3) {pollfd[i].fd=fd[i];pollfd[i].events=POLLIN;}
    }
    put(TO_AV,"set controlMsgs 6\n");
    if(hpd) put(TO_WFD,"PLUGGED VALUE=1 \nDATAFLOW VALUE=START \ncommand,cavmhpd,plugged\n");
    fputs("Relay ready\n",stderr);
    for (;;) {
        if (poll(pollfd,3,-1)<0) {if(errno==EINTR) continue; perror("poll");return 1;}
        for(i=0;i<3;i++) if(pollfd[i].revents & POLLIN) {
            char b[512]; ssize_t j,n=read(fd[i],b,sizeof b);
            if(n<0) {if(errno==EAGAIN || errno==EINTR)continue;perror("read");return 1;}
            if(i==UI)continue;
            for(j=0;j<n;j++) {
                char c=b[j];
                if(c=='\r')continue;
                if(c=='\n'||!c) {
                    if(used[i]) {
                        lines[i][used[i]++]='\n'; lines[i][used[i]]=0;
                        line(i,lines[i]); used[i]=0;
                    }
                } else if(used[i]<sizeof lines[i]-2) lines[i][used[i]++]=c;
                else { fputs("Line too long\n",stderr);return 1; }
            }
        }
    }
}
