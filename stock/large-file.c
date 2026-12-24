/* Run the real stock player scanner against sparse files on a scratch volume. */
#define main usb_player_main
#include "usb-media-player.c"
#undef main
#include <assert.h>

int main(void)
{
	char work[] = "/tmp/dsm232-lfs.XXXXXX";
	char name[16];
	const int64_t bytes = INT64_C(2684702939);
	struct tracks tracks = {0};
	struct stat info;

	assert(mkdtemp(work) && !chdir(work));
	for (int i = 0; i < 13; ++i) {
		snprintf(name, sizeof(name), "%02d.mp4", i);
		int fd = open(name, O_CREAT | O_RDWR | O_EXCL, 0600);
		assert(fd >= 0);
		assert(!ftruncate(fd, i == 12 ? bytes : 1));
		assert(!close(fd));
	}
	assert(!scan_tracks(&tracks, ".", 0));
	printf("Discovered %zu of 13 tracks\n", tracks.count);
	fflush(stdout);
	assert(tracks.count == 13);
	qsort(tracks.paths, tracks.count, sizeof(*tracks.paths), compare_tracks);
	assert(!strcmp(tracks.paths[12], "./12.mp4"));
	assert(!lstat(name, &info) && info.st_size == bytes);
	int fd = open(name, O_RDONLY | O_CLOEXEC);
	assert(fd >= 0 && !fstat(fd, &info) && info.st_size == bytes);
	assert(!close(fd));
	free_tracks(&tracks);
	for (int i = 0; i < 13; ++i) {
		snprintf(name, sizeof(name), "%02d.mp4", i);
		assert(!unlink(name));
	}
	assert(!chdir("/") && !rmdir(work));
	puts("PASS: 2684702939-byte sparse MP4 lstat, fstat and USB discovery");
	return 0;
}
