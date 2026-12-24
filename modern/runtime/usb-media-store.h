/* USB settings are data only. Never move a Wi-Fi key to another drive when
 * the user changes button mappings. Both files are independent transactions. */
#define BUTTON_SETTINGS "GPLAY.CFG"
#define WIFI_SETTINGS "GPLAY.NET"
#define BUTTON_MAGIC "DSM232 PLAYER GPIO 1\n"
#define WIFI_MAGIC "DSM232 PLAYER WIFI 1\n"
#define STORE_LIMIT 320

static bool mark(const char *name)
{
	int fd = open(name, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	return fd >= 0 && !close(fd);
}

static bool wifi_record(const char *text)
{
	if (!strcmp(text, "ap\n\n\nopen\n"))
		return true;
	if (strncmp(text, "sta\n", 4))
		return false;
	const char *hex = "0123456789abcdefABCDEF";
	const char *ssid = text + 4;
	size_t n = strspn(ssid, hex);
	if (!n || n > 64 || (n & 1) || ssid[n] != '\n')
		return false;
	const char *key = ssid + n + 1;
	n = strspn(key, hex);
	if (n > 128 || (n & 1) || key[n] != '\n')
		return false;
	const char *security = key + n + 1;
	return (!strcmp(security, "open\n") && !n) ||
	       (!strcmp(security, "wpa2\n") && n >= 16) ||
	       (!strcmp(security, "wep\n") && (n == 10 || n == 20 || n == 26 || n == 52));
}

static void button_record(char *text, const struct controls *c)
{
	snprintf(text, STORE_LIMIT, "config %s %s %s %s %s\n",
		 c->actions[0], c->actions[1], c->actions[2], c->actions[3], c->led);
}

static bool restore_buttons(struct controls *c, const char *text)
{
	struct controls next = *c;
	char canonical[STORE_LIMIT];
	if (strncmp(text, "config ", 7))
		return false;
	command(&next, 0, text);
	button_record(canonical, &next);
	if (strcmp(text, canonical))
		return false;
	*c = next;
	return true;
}

/* Return 1 for a complete regular record, 0 for absent and -1 for unsafe. */
static int read_record(int dir, const char *name, const char *magic, char *out)
{
	int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT ? 0 : -1;
	struct stat info;
	size_t prefix = strlen(magic);
	char data[STORE_LIMIT];
	int result = -1;
	if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
	    info.st_size > (off_t)prefix && info.st_size < STORE_LIMIT &&
	    read(fd, data, sizeof(data)) == info.st_size &&
	    !memcmp(data, magic, prefix) && !memchr(data, 0, info.st_size)) {
		data[info.st_size] = 0;
		strcpy(out, data + prefix);
		result = 1;
	}
	close(fd);
	return result;
}

static bool safe_replace(int dir, const char *name, const char *magic, const char *text)
{
	char old[STORE_LIMIT], data[STORE_LIMIT], tmp[16];
	int len = snprintf(data, sizeof(data), "%s%s", magic, text);
	if (len <= 0 || len >= STORE_LIMIT || read_record(dir, name, magic, old) < 0)
		return false;
	int fd = -1;
	for (unsigned i = 0; i < 16; i++) {
		snprintf(tmp, sizeof(tmp), "GP%06X.TMP", (unsigned)(now_ms() + i) & 0xffffff);
		fd = openat(dir, tmp, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600);
		if (fd >= 0 || errno != EEXIST)
			break;
	}
	if (fd < 0)
		return false;
	bool ok = write(fd, data, len) == len && !fsync(fd);
	if (close(fd) || !ok || renameat(dir, tmp, dir, name)) {
		unlinkat(dir, tmp, 0);
		return false;
	}
	return !fsync(dir) && read_record(dir, name, magic, old) == 1 && !strcmp(text, old);
}

static bool persist(const struct volume *volume, const char *name, const char *magic, const char *text)
{
	if (!volume || !volume->fat || !same_volume(volume))
		return false;
	int dir = open(MEDIA_ROOT, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir < 0)
		return false;
	struct stat info;
	char old[STORE_LIMIT];
	int previous = read_record(dir, name, magic, old);
	bool ok = false;
	if (previous >= 0 && !fstat(dir, &info) && info.st_dev == volume->device) {
		const unsigned long flags = MS_REMOUNT | MS_NODEV | MS_NOSUID | MS_NOEXEC;
		if (previous == 1 && !strcmp(old, text)) {
			ok = true;
		} else if (!mount(NULL, MEDIA_ROOT, NULL, flags, NULL)) {
			ok = safe_replace(dir, name, magic, text);
			if (syncfs(dir))
				ok = false;
			if (mount(NULL, MEDIA_ROOT, NULL, flags | MS_RDONLY, NULL)) {
				perror("restore read-only media mount");
				/* Stop using an unexpectedly writable volume. On exit
				 * the supervisor closes the worker and unmounts it. */
				stopping = 1;
				ok = false;
			}
		}
	}
	close(dir);
	return ok;
}

static void restore_settings(struct controls *c, const struct volume *volume, bool at_boot)
{
	if (!volume->fat)
		return;
	int dir = open(MEDIA_ROOT, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir < 0)
		return;
	char data[STORE_LIMIT];
	if (read_record(dir, BUTTON_SETTINGS, BUTTON_MAGIC, data) == 1 && restore_buttons(c, data))
		c->persistence = "saved";
	if (at_boot && read_record(dir, WIFI_SETTINGS, WIFI_MAGIC, data) == 1 && wifi_record(data)) {
		int fd = open("/run/wifi.boot", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (fd >= 0) {
			ssize_t n = write(fd, data, strlen(data));
			if (close(fd) || n != (ssize_t)strlen(data))
				unlink("/run/wifi.boot");
		}
	}
	close(dir);
}

static void save_wifi(const struct volume *volume)
{
	char data[STORE_LIMIT];
	int result = read_record(AT_FDCWD, "/run/wifi.save", "", data);
	if (!result)
		return;
	bool ok = result == 1 && wifi_record(data) && persist(volume, WIFI_SETTINGS, WIFI_MAGIC, data);
	unlink("/run/wifi.save");
	mark(ok ? "/run/wifi.saved" : "/run/wifi.unsaved");
	printf("Wi-Fi settings %s\n", ok ? "saved on USB" : "not saved");
}

static void save_buttons(struct controls *c, const struct volume *volume)
{
	char data[STORE_LIMIT];
	button_record(data, c);
	bool ok = persist(volume, BUTTON_SETTINGS, BUTTON_MAGIC, data);
	c->persistence = ok ? "saved" : "unsaved";
	unlink(ok ? "/run/gpio.unsaved" : "/run/gpio.saved");
	mark(ok ? "/run/gpio.saved" : "/run/gpio.unsaved");
	printf("Button and LED settings %s\n", ok ? "saved on USB" : "not saved");
}
