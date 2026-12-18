/* Test the actual mode adapter against explicit process/netdev substitutes. */
#include <assert.h>
#include <stdarg.h>
#include <sys/types.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <net/if.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static FILE *fixture_fopen(const char *, const char *);
static int fixture_kill(pid_t, int);
static unsigned int fixture_index(const char *);
static int fixture_socket(int, int, int);
static int fixture_ioctl(int, unsigned long, ...);
static int fixture_close(int);
static int fixture_sleep(useconds_t);
#define fopen fixture_fopen
#define kill fixture_kill
#define if_nametoindex fixture_index
#define socket fixture_socket
#define ioctl fixture_ioctl
#define close fixture_close
#define usleep fixture_sleep
#include "wifi-mode.c"
#undef fopen

static const char *const names[] = { "wpa_supplicant", "hostapd", "udhcpc", "udhcpd" };
static const char *pid_text[4], *comm[4];
static int live[4], signals[4], polls[4], sleeps, ioctls, renames;
static int n0, n1, fail_socket, fail_ioctl, fail_kill, fail_file;
static unsigned long requests[3];
static short flags;

static FILE *fixture_fopen(const char *path, const char *mode)
{
	char expected[96], text[96];
	int i;
	(void)mode;
	for (i = 0; i < 4; i++) {
		snprintf(expected, sizeof(expected), "/var/run/%s.pid", names[i]);
		if (!strcmp(path, expected)) {
			if (fail_file) { errno = EACCES; return NULL; }
			if (!pid_text[i]) { errno = ENOENT; return NULL; }
			return fmemopen((void *)pid_text[i], strlen(pid_text[i]), "r");
		}
		snprintf(expected, sizeof(expected), "/proc/%d/comm", 100 + i);
		if (!strcmp(path, expected)) {
			if (!comm[i]) { errno = ENOENT; return NULL; }
			snprintf(text, sizeof(text), "%s\n", comm[i]);
			FILE *file = tmpfile();
			assert(file);
			fputs(text, file); rewind(file);
			return file;
		}
	}
	assert(!"unexpected file access");
	return NULL;
}

static int fixture_kill(pid_t pid, int signal)
{
	int i = pid - 100;
	assert(i >= 0 && i < 4);
	if (fail_kill) { errno = EPERM; return -1; }
	if (signal == SIGTERM) { signals[i]++; return 0; }
	assert(!signal);
	polls[i]++;
	if (live[i] > 0) { live[i]--; return 0; }
	if (live[i] < 0) return 0;
	errno = ESRCH;
	return -1;
}

static unsigned int fixture_index(const char *name)
{
	if (!strcmp(name, "wlan0")) return n0 ? 17 : 0;
	assert(!strcmp(name, "wlan1"));
	return n1 ? 17 : 0;
}

static int fixture_socket(int domain, int type, int protocol)
{
	assert(domain == AF_INET && type == SOCK_DGRAM && !protocol);
	if (fail_socket) { errno = EMFILE; return -1; }
	return 42;
}

static int fixture_ioctl(int fd, unsigned long request, ...)
{
	va_list args;
	struct ifreq *ifr;
	assert(fd == 42 && ioctls < 3);
	requests[ioctls++] = request;
	if (ioctls == fail_ioctl) { errno = EIO; return -1; }
	va_start(args, request); ifr = va_arg(args, struct ifreq *); va_end(args);
	assert(!strcmp(ifr->ifr_name, n0 ? "wlan0" : "wlan1"));
	if (request == SIOCGIFFLAGS) ifr->ifr_flags = flags;
	else if (request == SIOCSIFFLAGS) flags = ifr->ifr_flags;
	else {
		assert(request == SIOCSIFNAME && !(flags & IFF_UP));
		assert(!strcmp(ifr->ifr_newname, n0 ? "wlan1" : "wlan0"));
		int swap = n0; n0 = n1; n1 = swap; renames++;
	}
	return 0;
}

static int fixture_close(int fd) { assert(fd == 42); errno = EBADF; return 0; }
static int fixture_sleep(useconds_t us) { assert(us == 100000); sleeps++; return 0; }
static void reset(void)
{
	memset(pid_text, 0, sizeof(pid_text)); memset(comm, 0, sizeof(comm));
	memset(live, 0, sizeof(live)); memset(signals, 0, sizeof(signals));
	memset(polls, 0, sizeof(polls)); memset(requests, 0, sizeof(requests));
	sleeps = ioctls = renames = fail_socket = fail_ioctl = fail_kill = fail_file = 0;
	n0 = 1; n1 = 0; flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
}

int main(void)
{
	int cases = 0, i;
	reset(); assert(!cnc_wifi_select_mode(0));
	assert(n0 && !n1 && !renames && ioctls == 2);
	assert(flags == (IFF_BROADCAST | IFF_MULTICAST)); cases++;
	reset(); assert(!cnc_wifi_select_mode(1));
	assert(!n0 && n1 && renames == 1 && ioctls == 3); cases++;
	reset(); n0 = 0; n1 = 1; assert(!cnc_wifi_select_mode(0));
	assert(n0 && !n1 && renames == 1); cases++;
	reset(); n0 = 0; n1 = 1; assert(!cnc_wifi_select_mode(1));
	assert(!n0 && n1 && !renames); cases++;
	reset(); n0 = 0; assert(cnc_wifi_select_mode(0) == -1 && errno == ENODEV);
	assert(!ioctls); cases++;
	reset(); n1 = 1; assert(cnc_wifi_select_mode(0) == -1 && errno == EEXIST);
	assert(!ioctls); cases++;
	reset(); fail_socket = 1; assert(cnc_wifi_select_mode(1) == -1 && errno == EMFILE);
	assert(!ioctls); cases++;
	for (i = 1; i <= 3; i++) {
		reset(); fail_ioctl = i;
		assert(cnc_wifi_select_mode(1) == -1 && errno == EIO);
		assert(ioctls == i && !renames && n0); cases++;
	}
	reset(); pid_text[0] = "100\n"; comm[0] = names[0]; live[0] = 2;
	assert(!cnc_wifi_select_mode(1));
	assert(signals[0] == 1 && polls[0] == 3 && sleeps == 2 && renames == 1); cases++;
	reset(); pid_text[0] = "100\n";
	assert(!cnc_wifi_select_mode(1) && !signals[0]); cases++;
	reset(); pid_text[0] = "100\n"; comm[0] = "unrelated";
	assert(cnc_wifi_select_mode(1) == -1 && errno == ESTALE);
	assert(!signals[0] && !ioctls); cases++;
	const char *invalid[] = { "0\n", "1", "-10", "abc", "100 bad", "99999999999999999999999999999999999999" };
	for (i = 0; i < 6; i++) {
		reset(); pid_text[0] = invalid[i];
		assert(cnc_wifi_select_mode(1) == -1 && errno == EINVAL);
		assert(!signals[0] && !ioctls); cases++;
	}
	reset(); pid_text[0] = "100\n"; comm[0] = names[0]; live[0] = -1;
	assert(cnc_wifi_select_mode(1) == -1 && errno == EBUSY);
	assert(signals[0] == 1 && polls[0] == 30 && sleeps == 30 && !ioctls); cases++;
	reset(); pid_text[0] = "100\n"; comm[0] = names[0]; fail_kill = 1;
	assert(cnc_wifi_select_mode(1) == -1 && errno == EPERM && !ioctls); cases++;
	reset(); fail_file = 1;
	assert(cnc_wifi_select_mode(1) == -1 && errno == EACCES && !ioctls); cases++;
	reset();
	const char *pids[] = { "100", "101", "102", "103" };
	for (i = 0; i < 4; i++) { pid_text[i] = pids[i]; comm[i] = names[i]; }
	assert(!cnc_wifi_select_mode(1));
	for (i = 0; i < 4; i++) assert(signals[i] == 1 && polls[i] == 1);
	cases++;
	reset(); pid_text[1]="101\n"; comm[1]="hostapd"; pid_text[3]="103\n"; comm[3]="udhcpd";
	assert(!cnc_wifi_stop_ap()&&signals[1]==1&&signals[3]==1&&!signals[0]&&!signals[2]&&!ioctls); cases++;
	reset(); pid_text[1]="101\n"; comm[1]="unrelated"; pid_text[3]="103\n"; comm[3]="udhcpd";
	assert(cnc_wifi_stop_ap()==-1&&errno==ESTALE&&!signals[1]&&signals[3]==1&&!ioctls); cases++;
	reset(); assert(!cnc_wifi_stop_ap()&&!ioctls); cases++;
	reset(); pid_text[2]="102\n";comm[2]="udhcpc";
	assert(!cnc_wifi_stop_dhcp()&&signals[2]==1&&!signals[0]&&!signals[1]&&!signals[3]&&!ioctls);cases++;
	reset();pid_text[2]="102\n";comm[2]="unrelated";
	assert(cnc_wifi_stop_dhcp()==-1&&errno==ESTALE&&!signals[2]&&!ioctls);cases++;
	reset();assert(!cnc_wifi_stop_dhcp()&&!ioctls);cases++;
	printf("%d\n", cases);
	return 0;
}
