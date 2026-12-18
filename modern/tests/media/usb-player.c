/* The USB player policies and discovery paths run without a board or SDK. */
#define main usb_player_main
#include "../../runtime/usb-media-player.c"
#undef main
#include "../../runtime/play-usb-ts-end.h"
#include "../../runtime/play-usb-ts-output.h"

#include <assert.h>

static void write_sample(const char *path, bool populated)
{
	int fd = open(path, O_CREAT | O_WRONLY | O_EXCL, 0600);

	assert(fd >= 0);
	if (populated)
		assert(write(fd, "x", 1) == 1);
	assert(!close(fd));
}

static void assert_discovery(void)
{
	char work[] = "/tmp/dsm232-media-fixture.XXXXXX";
	char path[PATH_MAX];
	struct tracks tracks = {0};

	assert(mkdtemp(work));
	assert(!chdir(work));
	write_sample("02.ts", true);
	write_sample("01 different.TS", true);
	write_sample("03.MP4", true);
	write_sample("unsupported.mov", true);
	write_sample("empty.ts", false);
	assert(!symlink("02.ts", "alias.ts"));
	assert(!mkdir("nested", 0700));
	assert(!mkdir("cameo_factory", 0700));
	write_sample("nested/日本語.ts", true);
	write_sample("cameo_factory/ignore.ts", true);
	assert(!scan_tracks(&tracks, ".", 0));
	qsort(tracks.paths, tracks.count, sizeof(*tracks.paths), compare_tracks);
	assert(tracks.count == 4);
	assert(!strcmp(tracks.paths[0], "./01 different.TS"));
	assert(!strcmp(tracks.paths[1], "./02.ts"));
	assert(!strcmp(tracks.paths[2], "./03.MP4"));
	assert(!strcmp(tracks.paths[3], "./nested/日本語.ts"));
	free_tracks(&tracks);
	assert(!tracks.paths && !tracks.count);

	assert(!unlink("cameo_factory/ignore.ts"));
	assert(!rmdir("cameo_factory"));
	assert(!unlink("nested/日本語.ts"));
	assert(!rmdir("nested"));
	assert(!unlink("alias.ts"));
	assert(!unlink("empty.ts"));
	assert(!unlink("unsupported.mov"));
	assert(!unlink("03.MP4"));
	assert(!unlink("01 different.TS"));
	assert(!unlink("02.ts"));
	assert(!chdir("/"));
	assert(realpath(work, path));
	assert(!rmdir(path));
}

static void assert_click_policy(void)
{
	struct button button = {.stable = -1, .candidate = -1};
	struct selection selected = {0};

	/* A held button at start, bounce, and holding a press never select a track. */
	assert(!button_clicked(&button, 1, 0));
	assert(!button_clicked(&button, 1, 60));
	assert(!button_clicked(&button, 0, 80));
	assert(!button_clicked(&button, 0, 140));
	assert(!button_clicked(&button, 1, 160));
	assert(!button_clicked(&button, 0, 180));
	assert(!button_clicked(&button, 1, 200));
	assert(!button_clicked(&button, 1, 260));
	assert(!button_clicked(&button, 1, 1200));
	assert(!button_clicked(&button, 0, 1220));
	assert(!button_clicked(&button, 0, 1279));
	assert(button_clicked(&button, 0, 1280));
	assert(!button_clicked(&button, 0, 1340));

	update_selection(&selected, 3, TRACK_ENDED);
	assert(selected.index == 0 && !selected.failed);
	update_selection(&selected, 3, TRACK_FAILED);
	assert(selected.index == 0 && selected.failed);
	update_selection(&selected, 3, NEXT_PRESSED);
	assert(selected.index == 1 && !selected.failed);
	update_selection(&selected, 3, TRACK_ENDED);
	assert(selected.index == 1 && !selected.failed);
	update_selection(&selected, 3, NEXT_PRESSED);
	update_selection(&selected, 3, NEXT_PRESSED);
	assert(selected.index == 0);
}

static void assert_playback_policy(void)
{
	struct media_progress progress = {0};

	assert(media_progress_sample(&progress, 0, 0, 11988, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 500, 600, 11988, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 11700, 11766, 11988, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 14199, 11766, 11988, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 14200, 11766, 11988, true) == MEDIA_NEAR_END);

	progress = (struct media_progress){0};
	assert(media_progress_sample(&progress, 0, 3000, 0, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 29999, 3000, 0, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 30000, 3000, 0, true) == MEDIA_STALLED);

	progress = (struct media_progress){0};
	assert(media_progress_sample(&progress, 500, 600, 0, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 24000, 25000, 0, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 45000, 45000, 0, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 24000000, 24000000, 24000200, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 24002499, 24000100, 24000200, true) == MEDIA_PROGRESS);
	assert(media_progress_sample(&progress, 24004999, 24000100, 24000200, true) == MEDIA_NEAR_END);
}

static void set_checksum(uint8_t *block)
{
    unsigned int sum = 0;
    for (size_t i = 0; i < 127; i++)
        sum += block[i];
    block[127] = (uint8_t)(0U - sum);
}

static void assert_hdmi_capabilities(void)
{
    uint8_t edid[256] = {0, 255, 255, 255, 255, 255, 255, 0};
    uint8_t *cea = edid + 128;

    edid[126] = 1;
    set_checksum(edid);
    cea[0] = 2;
    cea[1] = 3;
    cea[2] = 4;
    set_checksum(cea);
    assert(edid_pcm48_stereo(edid, sizeof(edid)) == PCM48_ABSENT);
    assert(edid_pcm48_stereo(edid, 128) == PCM48_UNKNOWN);

    cea[3] = 0x40;
    set_checksum(cea);
    assert(edid_pcm48_stereo(edid, sizeof(edid)) == PCM48_STEREO);
    cea[3] = 0;
    cea[2] = 8;
    cea[4] = 0x23;
    cea[5] = 0x09;
    cea[6] = 0x04;
    cea[7] = 0x01;
    set_checksum(cea);
    assert(edid_pcm48_stereo(edid, sizeof(edid)) == PCM48_STEREO);
    cea[6] = 0;
    set_checksum(cea);
    assert(edid_pcm48_stereo(edid, sizeof(edid)) == PCM48_ABSENT);
    cea[4] = 0x24;
    set_checksum(cea);
    assert(edid_pcm48_stereo(edid, sizeof(edid)) == PCM48_UNKNOWN);

    assert(media_is_16_9(1920, 1080, 1, 1));
    assert(media_is_16_9(1440, 1080, 4, 3));
    assert(!media_is_16_9(1440, 1080, 1, 1));
    assert(!media_is_16_9(1920, 1080, 0, 0));

}

static bool has_mount_parent(const char *rootfs)
{
	struct stat status;
	int fd = open(rootfs, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd < 0)
		return false;
	int result = fstatat(fd, "mnt", &status, AT_SYMLINK_NOFOLLOW);
	close(fd);
	return result == 0 && S_ISDIR(status.st_mode);
}

int main(int argc, char **argv)
{
	if (argc > 2) {
		fprintf(stderr, "Usage: %s [ROOTFS]\n", argv[0]);
		return EXIT_FAILURE;
	}
	if (argc == 2) {
		if (!has_mount_parent(argv[1])) {
			fprintf(stderr, "USB media rootfs needs a real /mnt directory: %s\n", argv[1]);
			return EXIT_FAILURE;
		}
		puts("PASS: assembled USB media rootfs has a mount parent");
	}
	assert_discovery();
	assert_click_policy();
	assert_playback_policy();
	assert_hdmi_capabilities();
	puts("PASS: USB discovery, GPIO9, track policy, EOF, EDID and source DAR");
	return 0;
}
