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
	uint64_t candidate_ms;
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

static bool readonly_mount(const char *device)
{
	unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC;
	return !mount(device, MEDIA_ROOT, "vfat", flags, "utf8=1") ||
	       !mount(device, MEDIA_ROOT, "ext4", flags, "noload");
}

static bool mount_tracks(struct volume *volume, struct tracks *tracks)
{
	struct dirent **entries;
	int count = scandir("/sys/class/block", &entries, NULL, alphasort);
	bool found = false;

	if (count < 0)
		return false;
	for (int i = 0; i < count; i++) {
		const char *name = entries[i]->d_name;

		if (!found && !stopping && name[0] != '.' && usb_block_device(name)) {
			snprintf(volume->path, sizeof(volume->path), "/dev/%s", name);
			if (inspect_volume(volume) && readonly_mount(volume->path)) {
				if (!scan_tracks(tracks, MEDIA_ROOT, 0) && tracks->count &&
				    same_volume(volume)) {
					qsort(tracks->paths, tracks->count, sizeof(*tracks->paths), compare_tracks);
					found = true;
				} else {
					free_tracks(tracks);
					umount2(MEDIA_ROOT, MNT_DETACH);
				}
			}
		}
		free(entries[i]);
	}
	free(entries);
	return found;
}

static int open_button(void)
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
			.offsets = { BUTTON_LINE },
			.consumer = "dsm232-media-button",
			.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW,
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
		    chip.lines > BUTTON_LINE && !ioctl(device, GPIO_V2_GET_LINE_IOCTL, &request))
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

static bool poll_button(struct button *button, uint64_t now)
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
	return button_clicked(button, !!(value.bits & 1), now);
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

static void play_volume(const struct volume *volume, const struct tracks *tracks,
			struct button *button, pid_t *logger)
{
	pid_t child = -1;
	bool present = true, killed = false, timed_out = false;
	struct selection selection = {0};
	int heartbeat_fd = -1;
	uint64_t device_check = 0, stopping_at = 0, last_heartbeat = 0;
	uint64_t retry_at = now_ms(), button_check = 0;

	while ((present && !stopping) || child > 0) {
		reap_logger(logger);
		uint64_t now = now_ms();
		if (present && now >= device_check) {
			present = same_volume(volume);
			device_check = now + 500;
		}
		if (button->fd < 0 && now >= button_check) {
			*button = (struct button){.fd = open_button(), .stable = -1, .candidate = -1};
			button_check = now + 1000;
		}
		bool clicked = poll_button(button, now);
		if (clicked) {
			update_selection(&selection, tracks->count, NEXT_PRESSED);
			retry_at = now;
			timed_out = false;
			printf("PBC selected track %zu/%zu\n", selection.index + 1, tracks->count);
		}

		if (child > 0) {
			int status;
			char activity[64];

			if (read(heartbeat_fd, activity, sizeof(activity)) > 0)
				last_heartbeat = now;
			pid_t reaped = waitpid(child, &status, WNOHANG);

			if (reaped == child || (reaped < 0 && errno != EINTR)) {
				close(heartbeat_fd);
				heartbeat_fd = -1;
				if (timed_out || (!stopping_at && !clicked && (reaped != child ||
				    !WIFEXITED(status) || WEXITSTATUS(status) != 0))) {
					fprintf(stderr, "Playback failed on track %zu; press PBC to try the next track\n",
						selection.index + 1);
					update_selection(&selection, tracks->count, TRACK_FAILED);
				} else {
					update_selection(&selection, tracks->count, TRACK_ENDED);
					retry_at = now + 250;
				}
				child = -1;
				stopping_at = 0;
				killed = false;
				timed_out = false;
			} else if (!stopping_at && (clicked || !present || stopping)) {
				kill(child, SIGTERM);
				stopping_at = now;
			} else if (!stopping_at && now - last_heartbeat >= HEARTBEAT_TIMEOUT_MS) {
				fprintf(stderr, "Playback worker stopped responding\n");
				kill(child, SIGTERM);
				stopping_at = now;
				timed_out = true;
			} else if (stopping_at && !killed && now - stopping_at >= STOP_TIMEOUT_MS) {
				fprintf(stderr, "Playback process did not stop in time\n");
				kill(child, SIGKILL);
				killed = true;
			}
		} else if (present && !stopping && !selection.failed && now >= retry_at) {
			printf("Playing track %zu/%zu\n", selection.index + 1, tracks->count);
			child = start_track(tracks->paths[selection.index], &heartbeat_fd);
			last_heartbeat = now;
			if (child < 0) {
				perror("start playback process");
				update_selection(&selection, tracks->count, TRACK_FAILED);
			}
		}
		wait_ms(20);
	}
}

int main(int argc, char **argv)
{
	const struct sigaction action = {.sa_handler = stop_player};
	const struct rlimit no_core = {0, 0};
	struct button button = {.fd = -1, .stable = -1, .candidate = -1};

	if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
	    setrlimit(RLIMIT_CORE, &no_core)) {
		perror("initialize USB media player");
		return 1;
	}
	pid_t logger = argc == 2 ? start_log(argv[1]) : -1;
	if (mkdir(MEDIA_ROOT, 0755) && errno != EEXIST) {
		perror(MEDIA_ROOT);
		stop_log(logger);
		return 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("Waiting for a USB drive containing MPEG-TS (.ts) or MP4 (.mp4) files\n");
	while (!stopping) {
		reap_logger(&logger);
		struct tracks tracks = {0};
		struct volume volume;

		if (button.fd < 0) {
			button = (struct button){.fd = open_button(), .stable = -1, .candidate = -1};
			if (button.fd >= 0)
				printf("PBC button ready (GPIO9)\n");
		}
		if (!mount_tracks(&volume, &tracks)) {
			poll_button(&button, now_ms());
			wait_ms(500);
			continue;
		}
		printf("Found %zu track(s) on %s\n", tracks.count, volume.path);
		play_volume(&volume, &tracks, &button, &logger);
		free_tracks(&tracks);
		if (umount2(MEDIA_ROOT, MNT_DETACH)) {
			perror("unmount USB media");
			break;
		}
	}
	if (button.fd >= 0)
		close(button.fd);
	stop_log(logger);
	return 0;
}
