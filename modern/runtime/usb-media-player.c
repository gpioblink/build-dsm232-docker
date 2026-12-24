/* Own the removable volume, one playback process and the active-low PBC button. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "usb-media-formats.h"
#include "usb-media-screen.h"

#define MEDIA_ROOT "/mnt/dsm232-media"
#define PLAYBACK "/usr/sbin/play-usb-ts"
#define BUTTON_LINE 9
#define DEBOUNCE_MS 60
#define STOP_TIMEOUT_MS 5000
#define HEARTBEAT_TIMEOUT_MS 45000

struct tracks {
	char **paths;
	size_t count;
	size_t capacity;
};

struct button {
	int fd;
	int stable;
	int candidate;
	bool armed;
	uint64_t candidate_ms, down_ms, deadline;
	unsigned clicks;
	bool held;
};

struct selection {
	size_t index;
	bool failed;
};

enum track_event { TRACK_ENDED, TRACK_FAILED, NEXT_PRESSED };

static void update_selection(struct selection *selection, size_t count,
			     enum track_event event)
{
	if (event == NEXT_PRESSED)
		selection->index = (selection->index + 1) % count;
	selection->failed = event == TRACK_FAILED;
}

struct volume {
	char path[PATH_MAX];
	dev_t device;
	uint64_t sequence;
	bool fat;
};

static volatile sig_atomic_t stopping;

static void stop_player(int signo)
{
	(void)signo;
	stopping = 1;
}

static uint64_t now_ms(void)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void wait_ms(long milliseconds)
{
	const struct timespec interval = {
		.tv_sec = milliseconds / 1000,
		.tv_nsec = milliseconds % 1000 * 1000000,
	};
	nanosleep(&interval, NULL);
}

static pid_t start_log(const char *directory)
{
	const struct sigaction ignore_pipe = {.sa_handler = SIG_IGN};
	int channel[2];

	if (sigaction(SIGPIPE, &ignore_pipe, NULL) || pipe2(channel, O_CLOEXEC | O_NONBLOCK))
		return -1;
	pid_t logger = fork();
	if (logger == 0) {
		if (dup2(channel[0], STDIN_FILENO) >= 0)
			execl("/rescue/busybox", "busybox", "svlogd", directory, (char *)NULL);
		_exit(127);
	}
	close(channel[0]);
	if (logger > 0) {
		/* A slow or failed logger must never stall either playback process. */
		dup2(channel[1], STDOUT_FILENO);
		dup2(channel[1], STDERR_FILENO);
	}
	close(channel[1]);
	return logger;
}

static void reap_logger(pid_t *logger)
{
	if (*logger > 0 && waitpid(*logger, NULL, WNOHANG) == *logger)
		*logger = -1;
}

static void stop_log(pid_t logger)
{
	if (logger <= 0)
		return;
	fflush(stdout);
	fflush(stderr);
	close(STDOUT_FILENO);
	close(STDERR_FILENO);
	/* Closing the writers lets svlogd drain the remaining bytes and exit. */
	for (unsigned int attempt = 0; attempt < 20 && logger > 0; attempt++) {
		reap_logger(&logger);
		if (logger > 0)
			wait_ms(50);
	}
	if (logger > 0) {
		kill(logger, SIGKILL);
		while (waitpid(logger, NULL, 0) < 0 && errno == EINTR)
			;
	}
}

static void free_tracks(struct tracks *tracks)
{
	for (size_t i = 0; i < tracks->count; i++)
		free(tracks->paths[i]);
	free(tracks->paths);
	*tracks = (struct tracks){0};
}

static int remember_track(struct tracks *tracks, const char *path)
{
	if (tracks->count == tracks->capacity) {
		size_t capacity = tracks->capacity ? 2 * tracks->capacity : 16;
		char **paths = reallocarray(tracks->paths, capacity, sizeof(*paths));

		if (!paths)
			return -1;
		tracks->paths = paths;
		tracks->capacity = capacity;
	}
	char *copy = strdup(path);
	if (!copy)
		return -1;
	tracks->paths[tracks->count++] = copy;
	return 0;
}

static int scan_tracks(struct tracks *tracks, const char *path, unsigned int depth)
{
	DIR *directory = opendir(path);
	struct dirent *entry;
	int result = 0;

	if (!directory)
		return -1;
	while ((entry = readdir(directory)) != NULL && !stopping) {
		char file[PATH_MAX];
		struct stat stat_info;

		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") ||
		    !strcmp(entry->d_name, "cameo_factory"))
			continue;
		int length = snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(file) || lstat(file, &stat_info))
			continue;
		if (S_ISDIR(stat_info.st_mode) && depth < 32)
			result = scan_tracks(tracks, file, depth + 1);
		else if (S_ISREG(stat_info.st_mode) && stat_info.st_size > 0 && usb_media_supported(entry->d_name))
			result = remember_track(tracks, file);
		if (result)
			break;
	}
	closedir(directory);
	return result;
}

static int compare_tracks(const void *left, const void *right)
{
	return strcmp(*(char *const *)left, *(char *const *)right);
}

static bool usb_block_device(const char *name)
{
	char class_path[PATH_MAX], physical[PATH_MAX], link_path[PATH_MAX], subsystem[PATH_MAX];
	int length = snprintf(class_path, sizeof(class_path), "/sys/class/block/%s", name);

	if (length < 0 || (size_t)length >= sizeof(class_path) || !realpath(class_path, physical))
		return false;
	for (char *last; (last = strrchr(physical, '/')); *last = '\0') {
		length = snprintf(link_path, sizeof(link_path), "%s/subsystem", physical);
		if (length < 0 || (size_t)length >= sizeof(link_path) || !realpath(link_path, subsystem))
			continue;
		if (!strcmp(subsystem, "/sys/bus/usb"))
			return true;
	}
	return false;
}

static bool inspect_volume(struct volume *volume)
{
	int fd = open(volume->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	struct stat info;
	bool success = false;

	if (fd < 0)
		return false;
	if (!fstat(fd, &info) && S_ISBLK(info.st_mode) &&
	    !ioctl(fd, BLKGETDISKSEQ, &volume->sequence)) {
		volume->device = info.st_rdev;
		success = true;
	}
	close(fd);
	return success;
}

static bool same_volume(const struct volume *volume)
{
	struct volume current = *volume;
	return inspect_volume(&current) && current.device == volume->device &&
	       current.sequence == volume->sequence;
}

static bool readonly_mount(struct volume *volume)
{
	unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC;
	volume->fat = !mount(volume->path, MEDIA_ROOT, "vfat", flags, "utf8=1,umask=0077");
	return volume->fat || !mount(volume->path, MEDIA_ROOT, "ext4", flags, "noload");
}

static bool mount_tracks(struct volume *volume, struct tracks *tracks)
{
	struct dirent **entries;
	int count = scandir("/sys/class/block", &entries, NULL, alphasort);
	bool found = false;
	struct volume fallback = {0};

	if (count < 0)
		return false;
	for (int i = 0; i < count; i++) {
		const char *name = entries[i]->d_name;

		if (!found && !stopping && name[0] != '.' && usb_block_device(name)) {
			snprintf(volume->path, sizeof(volume->path), "/dev/%s", name);
			if (inspect_volume(volume) && readonly_mount(volume)) {
				bool scanned = !scan_tracks(tracks, MEDIA_ROOT, 0) && same_volume(volume);
				if (scanned && tracks->count) {
					qsort(tracks->paths, tracks->count, sizeof(*tracks->paths), compare_tracks);
					found = true;
				} else {
					if (scanned && volume->fat && !fallback.fat)
						fallback = *volume;
					free_tracks(tracks);
					umount2(MEDIA_ROOT, MNT_DETACH);
				}
			}
		}
		free(entries[i]);
	}
	free(entries);
	/* A settings-only drive can still bootstrap a wireless remote. */
	if (!found && fallback.fat && same_volume(&fallback) && readonly_mount(&fallback)) {
		*volume = fallback;
		found = true;
	}
	return found;
}

static int open_gpio(unsigned line, bool output)
{
	struct dirent *entry;
	DIR *directory = opendir("/dev");
	int fd = -1;

	if (!directory)
		return -1;
	while (fd < 0 && (entry = readdir(directory))) {
		char path[PATH_MAX];
		struct gpiochip_info chip;
		struct gpio_v2_line_request request = {
			.offsets = { line },
			.consumer = "dsm232-media",
			.config.flags = output ? GPIO_V2_LINE_FLAG_OUTPUT :
				GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW,
			.num_lines = 1,
		};
		if (strncmp(entry->d_name, "gpiochip", 8))
			continue;
		snprintf(path, sizeof(path), "/dev/%s", entry->d_name);
		int device = open(path, O_RDONLY | O_CLOEXEC);
		if (device < 0)
			continue;
		if (!ioctl(device, GPIO_GET_CHIPINFO_IOCTL, &chip) &&
		    !strncmp(chip.label, "cnc1800l-gpio", sizeof(chip.label)) &&
		    chip.lines > line && !ioctl(device, GPIO_V2_GET_LINE_IOCTL, &request))
			fd = request.fd;
		if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC)) {
			close(fd);
			fd = -1;
		}
		close(device);
	}
	closedir(directory);
	return fd;
}

static bool button_clicked(struct button *button, int active, uint64_t now)
{
	if (active != button->candidate) {
		button->candidate = active;
		button->candidate_ms = now;
	}
	if (active == button->stable || now - button->candidate_ms < DEBOUNCE_MS)
		return false;
	button->stable = active;
	if (active)
		return false;
	bool clicked = button->armed;
	button->armed = true;
	return clicked;
}

enum gesture { NONE, SINGLE, LONG_PRESS, DOUBLE_PRESS, TRIPLE_PRESS };

static enum gesture gesture(struct button *b, int active, uint64_t now)
{
	int previous = b->stable;
	bool released = button_clicked(b, active, now);

	if (b->stable == 1 && previous != 1) {
		b->down_ms = now;
		b->held = false;
	}
	if (b->armed && b->stable == 1 && !b->held && now - b->down_ms >= 900) {
		b->held = true;
		b->clicks = 0;
		return LONG_PRESS;
	}
	if (released && !b->held) {
		b->deadline = now + 380;
		if (++b->clicks >= 3) {
			b->clicks = 0;
			return TRIPLE_PRESS;
		}
	}
	if (!active && !b->stable && b->clicks && now >= b->deadline) {
		unsigned n = b->clicks;
		b->clicks = 0;
		return n == 1 ? SINGLE : DOUBLE_PRESS;
	}
	return NONE;
}

static enum gesture poll_button(struct button *button, uint64_t now)
{
	struct gpio_v2_line_values value = {.mask = 1};

	if (button->fd < 0)
		return false;
	if (ioctl(button->fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &value)) {
		if (errno != EINTR) {
			perror("read PBC button");
			close(button->fd);
			button->fd = -1;
		}
		return false;
	}
	return gesture(button, !!(value.bits & 1), now);
}

static pid_t start_track(const char *path, int *heartbeat_fd)
{
	int channel[2];
	pid_t child;

	if (pipe2(channel, O_CLOEXEC | O_NONBLOCK))
		return -1;

	child = fork();
	if (child == 0) {
		char descriptor[16];

		close(channel[0]);
		if (fcntl(channel[1], F_SETFD, 0))
			_exit(127);
		snprintf(descriptor, sizeof(descriptor), "%d", channel[1]);
		setenv("LD_LIBRARY_PATH", "/usr/lib:/lib", 1);
		setenv("LD_PRELOAD", "/usr/lib/libcnc-hdmi-compat.so", 1);
		execl(PLAYBACK, PLAYBACK, path, descriptor, (char *)NULL);
		perror(PLAYBACK);
		_exit(127);
	}
	close(channel[1]);
	if (child < 0)
		close(channel[0]);
	else
		*heartbeat_fd = channel[0];
	return child;
}

#define FIFO "/run/media.cmd"
#define STATUS "/run/media.json"
#define PAUSE_FILE "/run/media.pause"

struct controls {
	char actions[4][12];
	char led[8];
	const char *persistence;
	bool paused, stopped, display;
	struct selection sel;
};

static bool valid_action(const char *name)
{
	static const char *const actions[] = {
		"next", "prev", "restart", "stop", "play", "pause", "toggle", "display"
	};
	for (unsigned i = 0; i < sizeof(actions)/sizeof(*actions); i++)
		if (!strcmp(name, actions[i]))
			return true;
	return false;
}

/* Return true if the old SDK worker needs to be replaced. */
static bool command(struct controls *c, size_t count, const char *line)
{
	if (!strncmp(line, "config ", 7)) {
		char a[4][12] = {{0}}, led[8] = {0}, extra;
		if (sscanf(line + 7, "%11s %11s %11s %11s %7s %c",
			   a[0], a[1], a[2], a[3], led, &extra) != 5 ||
		    (strcmp(led, "on") && strcmp(led, "off") && strcmp(led, "auto")))
			return false;
		for (unsigned i = 0; i < 4; i++)
			if (!valid_action(a[i]))
				return false;
		memcpy(c->actions, a, sizeof(a));
		memcpy(c->led, led, sizeof(led));
		return false;
	}
	if (!strcmp(line, "display")) {
		c->display = true;
		return false;
	}
	if (!count)
		return false;
	if (!strcmp(line, "toggle"))
		line = c->paused || c->stopped || c->sel.failed ? "play" : "pause";
	if (!strcmp(line, "pause")) {
		c->paused = !c->stopped && !c->sel.failed;
		return false;
	}
	if (!strcmp(line, "play") && !c->stopped && !c->sel.failed) {
		c->paused = false;
		return false;
	}
	if (!strncmp(line, "select ", 7)) {
		char *end;
		unsigned long index = strtoul(line + 7, &end, 10);
		if (line[7] < '0' || line[7] > '9' || *end || index >= count)
			return false;
		c->sel.index = index;
	} else if (!strcmp(line, "next")) {
		update_selection(&c->sel, count, NEXT_PRESSED);
	} else if (!strcmp(line, "prev")) {
		c->sel.index = (c->sel.index + count - 1) % count;
	} else if (strcmp(line, "restart") && strcmp(line, "stop") && strcmp(line, "play")) {
		return false;
	}
	c->sel.failed = c->paused = false;
	c->stopped = !strcmp(line, "stop");
	return true;
}

#include "usb-media-store.h"

static void json_name(FILE *out, const char *path)
{
	fputc('"', out);
	for (const unsigned char *s = (const unsigned char *)path; *s; s++) {
		if (*s < 32 || *s == '"' || *s == '\\')
			fprintf(out, "\\u%04x", *s);
		else
			fputc(*s, out);
	}
	fputc('"', out);
}

static void publish(const struct controls *c, const struct tracks *tracks)
{
	const char *state = c->sel.failed ? "error" : c->stopped || !tracks->count ? "stopped" :
			    c->paused ? "paused" : "playing";
	FILE *out = fopen(STATUS ".tmp", "w");
	if (!out)
		return;
	fprintf(out, "{\"state\":\"%s\",\"index\":%zu,\"led\":\"%s\",\"persistence\":\"%s\",\"actions\":[",
		state, c->sel.index, c->led, c->persistence);
	for (unsigned i = 0; i < 4; i++)
		fprintf(out, "%s\"%s\"", i ? "," : "", c->actions[i]);
	fputs("],\"tracks\":[", out);
	for (size_t i = 0; i < tracks->count; i++) {
		if (i)
			fputc(',', out);
		json_name(out, tracks->paths[i] + sizeof(MEDIA_ROOT));
	}
	fputs("]}\n", out);
	bool failed = ferror(out);
	if (!fclose(out) && !failed)
		rename(STATUS ".tmp", STATUS);
}

struct light {
	int fd, value;
	uint64_t next, until;
	unsigned long long reads;
	bool sampled;
};

static void update_led(struct light *led, const char *mode, const struct volume *vol, uint64_t now)
{
	if (now < led->next || led->fd < 0)
		return;
	led->next = now + 80;
	bool on = !strcmp(mode, "on");
	if (!strcmp(mode, "auto") && vol) {
		char path[PATH_MAX + 32];
		snprintf(path, sizeof(path), "/sys/class/block/%s/stat", vol->path + 5);
		FILE *f = fopen(path, "r");
		unsigned long long reads;
		if (f && fscanf(f, "%llu", &reads) == 1) {
			if (led->sampled && reads != led->reads)
				led->until = now + 180;
			led->sampled = true;
			led->reads = reads;
		}
		if (f)
			fclose(f);
		on = now < led->until;
	} else {
		led->sampled = false;
		led->until = 0;
	}
	if (led->value != on) {
		struct gpio_v2_line_values value = {.mask = 1, .bits = on};
		if (!ioctl(led->fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &value))
			led->value = on;
	}
}

static void update_card(bool ready, bool *request, uint64_t now)
{
	static uint64_t check, until;
	static struct stat previous;
	static bool visible;
	struct stat file;
	if (!ready) {
		visible = false;
		return;
	}
	if (!*request && now < check)
		return;
	check = now + 250;
	if (stat(SCREEN, &file)) {
		previous.st_ino = 0;
		until = 0;
	} else if (*request || file.st_ino != previous.st_ino ||
		   file.st_mtim.tv_sec != previous.st_mtim.tv_sec ||
		   file.st_mtim.tv_nsec != previous.st_mtim.tv_nsec) {
		until = now + 20000;
		previous = file;
		visible = false;
	}
	*request = false;
	if (visible != (now < until)) {
		if (show_card(now < until)) {
			visible = now < until;
			printf("HDMI network card %s\n", visible ? "visible" : "hidden");
		} else {
			fprintf(stderr, "HDMI network card failed\n");
			check = now + 2000;
		}
	}
}

/* Limit work per tick even if a writer sends garbage. */
static bool read_command(int fd, char line[128])
{
	static unsigned n;
	char ch;
	for (unsigned i = 0; i < 128 && read(fd, &ch, 1) == 1; i++) {
		if (ch == '\n') {
			bool valid = n && n < 128;
			if (valid)
				line[n] = 0;
			n = 0;
			return valid;
		}
		if (!ch)
			n = 128;
		else if (n < 128)
			line[n++] = ch;
	}
	return false;
}

static void supervise(int fifo, pid_t *logger)
{
	struct controls c = {.actions = {"next", "display", "prev", "toggle"}, .led = "auto",
			     .persistence = "untested"};
	struct tracks tracks = {0};
	struct volume volume = {0};
	struct button button = {.fd = open_gpio(BUTTON_LINE, false), .stable = -1, .candidate = -1};
	struct light led = {.fd = open_gpio(2, true), .value = -1};
	uint64_t device_check = 0, button_check = 0, retry_at = 0, last_heartbeat = 0, stopping_at = 0;
	bool ready = false, dirty = true, removed = false, idle = false, killed = false;
	pid_t child = -1;
	int heartbeat_fd = -1;
	char line[128];

	printf("GPIO2 LED %s\n", led.fd < 0 ? "unavailable" : "ready");
	unlink(PAUSE_FILE);
	unlink("/run/force-ap");
	unlink("/run/boot-ready");
	unlink("/run/wifi.boot");
	if (button.fd >= 0) {
		printf("PBC button ready (GPIO9)\n");
		/* Leave the usual gesture recognizer unarmed until first release. */
		for (unsigned i = 0; i < 5; i++) {
			if (i)
				wait_ms(20);
			poll_button(&button, now_ms());
		}
		if (button.stable == 1 && button.candidate == 1) {
			mark("/run/force-ap");
			printf("PBC held during startup, requesting temporary AP\n");
		}
	}
	bool mounted = false, boot = true;
	uint64_t boot_timeout = now_ms() + 6000, wifi_check = 0;
	while (!stopping || child > 0) {
		reap_logger(logger);
		uint64_t now = now_ms();
		bool replace = false;
		if (!stopping && !removed && now >= device_check) {
			device_check = now + 500;
			if (!mounted) {
				if (mount_tracks(&volume, &tracks)) {
					mounted = true;
					restore_settings(&c, &volume, boot);
					printf("Found %zu track(s) on %s\n", tracks.count, volume.path);
					replace = dirty = true;
				}
			} else if (!same_volume(&volume)) {
				removed = replace = true;
			}
		}
		if (boot && (mounted || now >= boot_timeout)) {
			if (mark("/run/boot-ready"))
				boot = false;
		}
		const struct volume *active = mounted && !removed ? &volume : NULL;
		if (now >= wifi_check) {
			save_wifi(active);
			wifi_check = now + 100;
		}
		if (button.fd < 0 && now >= button_check) {
			button = (struct button){.fd = open_gpio(BUTTON_LINE, false), .stable = -1, .candidate = -1};
			if (button.fd >= 0)
				printf("PBC button ready (GPIO9)\n");
			button_check = now + 1000;
		}
		enum gesture pressed = poll_button(&button, now);
		if (pressed) {
			printf("PBC gesture %d\n", pressed);
			replace |= command(&c, tracks.count, c.actions[pressed - 1]);
			dirty = true;
		}
		if (fifo >= 0 && read_command(fifo, line)) {
			if (!strncmp(line, "config ", 7)) {
				char data[STORE_LIMIT];
				snprintf(data, sizeof(data), "%s\n", line);
				if (restore_buttons(&c, data))
					save_buttons(&c, active);
			} else {
				replace |= command(&c, tracks.count, line);
			}
			dirty = true;
		}
		if (dirty) {
			if (c.paused) {
				int fd = open(PAUSE_FILE, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
				if (fd >= 0)
					close(fd);
				else
					c.paused = false;
			} else {
				unlink(PAUSE_FILE);
			}
			publish(&c, &tracks);
			dirty = false;
		}
		update_led(&led, c.led, active, now);
		if (replace)
			retry_at = now;
		if (child > 0) {
			int status;
			char activity[64];
			ssize_t n = read(heartbeat_fd, activity, sizeof(activity));
			if (n > 0) {
				last_heartbeat = now;
				if (memchr(activity, 'H', n))
					c.display = true;
				if (memchr(activity, 'R', n))
					ready = true;
			}
			pid_t reaped = waitpid(child, &status, WNOHANG);
			if (reaped == child || (reaped < 0 && errno != EINTR)) {
				close(heartbeat_fd);
				if (!stopping_at && !replace && !idle && (reaped != child ||
				    !WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
					fprintf(stderr, "Playback failed on track %zu\n", c.sel.index + 1);
					update_selection(&c.sel, tracks.count, TRACK_FAILED);
					c.paused = false;
					dirty = true;
				}
				child = -1;
				retry_at = now + (idle && !stopping_at ? 2000 : 250);
				stopping_at = 0;
				killed = ready = false;
			} else if (!stopping_at && (replace || removed || stopping ||
				   now - last_heartbeat >= HEARTBEAT_TIMEOUT_MS)) {
				if (!replace && !removed && !stopping && !idle) {
					fprintf(stderr, "Playback worker stopped responding\n");
					update_selection(&c.sel, tracks.count, TRACK_FAILED);
					c.paused = false;
					dirty = true;
				}
				kill(child, SIGTERM);
				stopping_at = now;
			} else if (stopping_at && !killed && now - stopping_at >= STOP_TIMEOUT_MS) {
				fprintf(stderr, "Playback process did not stop in time\n");
				kill(child, SIGKILL);
				killed = true;
			}
		} else if (removed) {
			free_tracks(&tracks);
			if (umount2(MEDIA_ROOT, MNT_DETACH))
				perror("unmount USB media");
			c.sel = (struct selection){0};
			c.paused = c.stopped = removed = mounted = false;
			c.persistence = "untested";
			dirty = true;
		} else if (!stopping && now >= retry_at) {
			idle = !tracks.count || c.stopped || c.sel.failed;
			if (!idle)
				printf("Playing track %zu/%zu\n", c.sel.index + 1, tracks.count);
			child = start_track(idle ? "--idle" : tracks.paths[c.sel.index], &heartbeat_fd);
			last_heartbeat = now;
			if (child < 0) {
				perror("start playback process");
				retry_at = now + 2000;
			}
		}
		update_card(ready && !stopping_at, &c.display, now);
		wait_ms(20);
	}
	if (mounted) {
		free_tracks(&tracks);
		umount2(MEDIA_ROOT, MNT_DETACH);
	}
	if (button.fd >= 0)
		close(button.fd);
	if (led.fd >= 0)
		close(led.fd);
	unlink(PAUSE_FILE);
}

int main(int argc, char **argv)
{
	const struct sigaction action = {.sa_handler = stop_player};
	const struct rlimit no_core = {0, 0};

	if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
	    setrlimit(RLIMIT_CORE, &no_core)) {
		perror("initialize USB media player");
		return 1;
	}
	pid_t logger = argc == 2 ? start_log(argv[1]) : -1;
	if ((mkdir(MEDIA_ROOT, 0755) && errno != EEXIST) ||
	    (mkdir("/run", 0755) && errno != EEXIST)) {
		perror("create media directories");
		stop_log(logger);
		return 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("Waiting for a USB drive containing MPEG-TS (.ts) or MP4 (.mp4) files\n");
	int fifo = -1;
	struct stat info;
	if ((!mkfifo(FIFO, 0600) || errno == EEXIST) && !lstat(FIFO, &info) && S_ISFIFO(info.st_mode))
		fifo = open(FIFO, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (fifo < 0)
		perror(FIFO);
	supervise(fifo, &logger);
	if (fifo >= 0)
		close(fifo);
	stop_log(logger);
	return 0;
}
