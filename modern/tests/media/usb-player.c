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

static void attr_fixture(int dir, const char *name, const char *value)
{
	int fd = openat(dir, name, O_WRONLY | O_TRUNC | O_CREAT, 0600);
	assert(fd >= 0);
	assert(write(fd, value, strlen(value)) == (ssize_t)strlen(value));
	assert(!close(fd));
}

static bool mount_fixture(const char *text, unsigned number)
{
	FILE *mounts = fmemopen((void *)text, strlen(text), "r");
	assert(mounts);
	bool unused = nand_unused(mounts, number);
	assert(!fclose(mounts));
	return unused;
}

static void assert_nand_guards(void)
{
	char path[] = "/tmp/dsm232-mtd-test.XXXXXX";
	assert(mkdtemp(path));
	int root = open(path, O_DIRECTORY | O_RDONLY);
	assert(root >= 0);
	assert(filesystem_mtd(path) == -1);
	assert(!mkdirat(root, "mtd17", 0700));
	int part = openat(root, "mtd17", O_DIRECTORY | O_RDONLY);
	assert(part >= 0);
	attr_fixture(part, "name", "filesystem\n");
	assert(filesystem_mtd(path) == -1);
	attr_fixture(part, "offset", "71303168\n");
	attr_fixture(part, "type", "nand\n");
	attr_fixture(part, "size", "59244544\n");
	attr_fixture(part, "erasesize", "131072\n");
	assert(!symlinkat("mtd17", root, "mtd17ro"));
	assert(filesystem_mtd(path) == 17);
	assert(!symlinkat("mtd17", root, "mtd14"));
	assert(filesystem_mtd(path) == -1);
	assert(!unlinkat(root, "mtd14", 0));
	assert(!unlinkat(root, "mtd17ro", 0));
	const char *names[] = {"offset", "size", "erasesize", "name", "type"};
	const char *values[] = {"71303168\n", "59244544\n", "131072\n", "filesystem\n", "nand\n"};
	for (unsigned i = 0; i < 5; i++) {
		attr_fixture(part, names[i], "1\n");
		assert(filesystem_mtd(path) == -1);
		attr_fixture(part, names[i], values[i]);
		assert(filesystem_mtd(path) == 17);
	}
	for (unsigned i = 0; i < 5; i++)
		assert(!unlinkat(part, names[i], 0));
	assert(!close(part));
	assert(!unlinkat(root, "mtd17", AT_REMOVEDIR));
	assert(!close(root));
	assert(!rmdir(path));

	const char *used = "11 1 0:12 / /run rw - tmpfs tmpfs rw\n"
			   "13 11 31:17 / /run/other ro - jffs2 mtd:filesystem ro\n";
	assert(!mount_fixture(used, 17));
	assert(mount_fixture(used, 14));
	assert(!mount_fixture("12 11 0:5 / " NAND_MOUNT " rw - tmpfs tmpfs rw\n", 17));
	assert(!mount_fixture("not mountinfo\n", 17));
	assert(!mount_fixture("", 17));
	assert(!wifi_record(""));
	assert(!wifi_record("sta\n\n\n\n"));
}

static void assert_store(void)
{
	char work[] = "/tmp/dsm232-store-test.XXXXXX";
	char data[STORE_LIMIT];
	const char *wifi = "sta\n74657374\n3132333435363738\nwpa2\n";
	const char *buttons = "config next prev pause toggle on\n";
	struct controls c = {0};

	assert(wifi_record(wifi));
	assert(wifi_record("ap\n\n\nopen\n"));
	assert(wifi_record("sta\n74657374\n\nopen\n"));
	assert(wifi_record("sta\n74657374\n3132333435\nwep\n"));
	assert(!wifi_record("ap\n\n3132\nopen\n"));
	assert(!wifi_record("sta\n74657374\n3132\nopen\n"));
	assert(!wifi_record("sta\n74657374\n3132\nwpa2\n"));
	assert(!wifi_record("sta\n74657374\n3132\nwep\n"));
	assert(!wifi_record("sta\n74657374\n\nopen\nextra\n"));
	assert(!wifi_record("sta\nzz\n\nopen\n"));
	assert(!wifi_record("sta\n123\n\nopen\n"));
	assert(!wifi_record("sta\n\n\nopen\n"));
	assert(!wifi_record("sta\n74657374\n\nopen"));
	assert(!persist_buttons(NULL, buttons));
	assert(!persist_buttons(&(struct volume){0}, buttons));

	assert(mkdtemp(work));
	int dir = open(work, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
	assert(dir >= 0);
	assert(!read_record(dir, WIFI_SETTINGS, WIFI_MAGIC, data));
	assert(safe_replace(dir, WIFI_SETTINGS, WIFI_MAGIC, wifi));
	assert(safe_replace(dir, BUTTON_SETTINGS, BUTTON_MAGIC, buttons));
	assert(read_record(dir, BUTTON_SETTINGS, BUTTON_MAGIC, data) == 1);
	assert(!strcmp(data, buttons) && restore_buttons(&c, data));
	assert(!restore_buttons(&c, "config next stop bad toggle on\n"));
	assert(!restore_buttons(&c, "config next prev pause toggle on\nplay\n"));
	assert(!restore_buttons(&c, "next\n"));
	assert(!strcmp(c.actions[1], "prev") && !strcmp(c.led, "on"));
	assert(!safe_replace(dir, WIFI_SETTINGS, BUTTON_MAGIC, buttons));
	assert(read_record(dir, WIFI_SETTINGS, WIFI_MAGIC, data) == 1 && !strcmp(data, wifi));
	assert(safe_replace(dir, WIFI_SETTINGS, WIFI_MAGIC, "ap\n\n\nopen\n"));
	assert(read_record(dir, WIFI_SETTINGS, WIFI_MAGIC, data) == 1 && !strcmp(data, "ap\n\n\nopen\n"));
	assert(!symlinkat(WIFI_SETTINGS, dir, "link"));
	assert(!safe_replace(dir, "link", WIFI_MAGIC, wifi));
	assert(!unlinkat(dir, "link", 0));
	assert(!unlinkat(dir, BUTTON_SETTINGS, 0));
	assert(!unlinkat(dir, WIFI_SETTINGS, 0));
	/* A pre-existing unrelated file with the same name must survive. */
	int fd = openat(dir, WIFI_SETTINGS, O_CREAT | O_EXCL | O_WRONLY, 0600);
	assert(fd >= 0 && write(fd, "personal", 8) == 8 && !close(fd));
	assert(!safe_replace(dir, WIFI_SETTINGS, WIFI_MAGIC, wifi));
	assert(read_record(dir, WIFI_SETTINGS, "", data) == 1 && !strcmp(data, "personal"));
	assert(!unlinkat(dir, WIFI_SETTINGS, 0));
	assert(!close(dir));
	assert(!rmdir(work));
}

static void assert_remote_policy(void)
{
	struct controls c = {0};
	assert(!command(&c, 0, "config next display prev toggle auto"));
	assert(!strcmp(c.actions[1], "display") && !strcmp(c.led, "auto"));
	assert(!command(&c, 0, "config pause prev toggle play off"));
	assert(!command(&c, 0, "config bad prev toggle play on"));
	assert(!command(&c, 0, "config next display prev toggle invalid"));
	assert(!strcmp(c.actions[0], "pause") && !strcmp(c.led, "off"));
	assert(!command(&c, 0, "display") && c.display);
	assert(!command(&c, 0, "prev"));
	assert(command(&c, 4, "prev") && c.sel.index == 3);
	assert(command(&c, 4, "next") && c.sel.index == 0);
	assert(command(&c, 4, "select 2") && c.sel.index == 2);
	assert(!command(&c, 4, "select 4") && c.sel.index == 2);
	assert(!command(&c, 4, "select 3a") && c.sel.index == 2);
	assert(!command(&c, 4, "toggle") && c.paused);
	assert(!command(&c, 4, "play") && !c.paused);
	assert(!command(&c, 4, "pause") && c.paused);
	assert(command(&c, 4, "restart") && !c.paused && c.sel.index == 2);
	assert(command(&c, 4, "stop") && c.stopped);
	assert(command(&c, 4, "toggle") && !c.stopped);

	/* Hold on startup must not trigger the long press. */
	struct button b = {.stable = -1, .candidate = -1};
	assert(!gesture(&b, 1, 0));
	assert(!gesture(&b, 1, 60));
	assert(!gesture(&b, 1, 1500));
	assert(!gesture(&b, 0, 1600));
	assert(!gesture(&b, 0, 1660));
	assert(!gesture(&b, 1, 1800));
	assert(!gesture(&b, 1, 1860));
	assert(!gesture(&b, 1, 2759));
	assert(gesture(&b, 1, 2760) == LONG_PRESS);
	assert(!gesture(&b, 1, 5200));
	assert(!gesture(&b, 0, 5300));
	assert(!gesture(&b, 0, 5360));
	assert(!gesture(&b, 0, 6000));
	for (unsigned n = 1; n <= 3; n++) {
		uint64_t t = 6000 + n * 2000;
		for (unsigned i = 0; i < n; i++, t += 240) {
			assert(!gesture(&b, 1, t));
			assert(!gesture(&b, 1, t + 60));
			assert(!gesture(&b, 0, t + 120));
			assert(gesture(&b, 0, t + 180) == (i == 2 ? TRIPLE_PRESS : NONE));
		}
		assert(!gesture(&b, 0, t + 319));
		assert(gesture(&b, 0, t + 320) == (n == 1 ? SINGLE : n == 2 ? DOUBLE_PRESS : NONE));
		assert(!gesture(&b, 0, t + 600));
	}

	FILE *stream = tmpfile();
	assert(stream);
	json_name(stream, "test/日本語\n\"\\");
	rewind(stream);
	char name[128];
	assert(fgets(name, sizeof(name), stream));
	assert(!strcmp(name, "\"test/日本語\\u000a\\u0022\\u005c\""));
	rewind(stream);
	fputs("Wi-Fi\nhttp://192.168.8.1/\n", stream);
	rewind(stream);
	uint32_t *image = calloc(320 * 180, sizeof(uint32_t));
	assert(image);
	draw_card(image, 320, 320, 180, stream);
	bool white = false, teal = false;
	for (int i = 0; i < 320 * 180; i++) {
		white |= image[i] == 0xffffffff;
		teal |= image[i] == 0xff51e2cc;
	}
	assert(white && teal && !image[0]);
	free(image);
	fclose(stream);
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
	assert_remote_policy();
	assert_store();
	assert_nand_guards();
	assert_playback_policy();
	assert_hdmi_capabilities();
	puts("PASS: USB discovery, GPIO9, track policy, EOF, EDID and source DAR");
	return 0;
}
