// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux watchdog/misc/VFS/usercopy/proc/resource APIs. MMIO and failure
 * injection below are model devices, never physical host/DSM232 registers. */
#include <kunit/test.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/list.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/watchdog.h>
#include "cnc-watchdog-compat.h"
#include "cnc-watchdog-proc.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "cnc-watchdog-sdk.h"
#pragma GCC diagnostic pop

enum failure { NONE, CLAIM, MAP, RESTART, PROC, DEVICE };
struct model {
	struct resource memory_root;
	u32 registers[0x100 / 4];
	struct { unsigned int offset, width, value; } writes[256];
	unsigned int reads, nwrites, delays, nfiles;
	struct file *files[16];
	struct vfsmount *proc_mount;
	void __user *user;
	bool claimed, mapped, restart, proc, device, invalid;
	int early_open, early_proc;
	enum failure failure;
};
static struct model *m;
static int wdt_proc_write(struct file *, const char *, unsigned long, void *);
static int cnc18xx_restart(struct notifier_block *, unsigned long, void *);
static struct file *open_node(void)
{
	struct file *file;
	scoped_with_init_fs() file = filp_open("/dev/watchdog", O_RDWR, 0);
	return file;
}
static struct resource *claim(resource_size_t start, resource_size_t size, const char *name)
{
	if (m->failure == CLAIM) return NULL;
	struct resource *r = __request_region(&m->memory_root, start, size, name, 0);
	m->claimed = !!r;
	return r;
}
static void release(resource_size_t start, resource_size_t size)
{
	if (!m->claimed || m->mapped) m->invalid = true;
	__release_region(&m->memory_root, start, size); m->claimed = false;
}
static void __iomem *map(resource_size_t start, size_t size)
{
	if (!m->claimed || start != 0x801e1000 || size != 0x100) m->invalid = true;
	if (m->failure == MAP) return NULL;
	m->mapped = true; return m->registers;
}
static void unmap(volatile void __iomem *p)
{
	if (!m->mapped || p != m->registers || m->restart || m->proc || m->device) m->invalid = true;
	m->mapped = false;
}
static unsigned long address(const volatile void __iomem *p, unsigned int width)
{
	unsigned long offset = (unsigned long)p - (unsigned long)m->registers;
	if (!m->mapped || offset + width > sizeof(m->registers) || (offset & (width - 1))) m->invalid = true;
	return offset;
}
static u32 read_register(const volatile void __iomem *p)
{
	unsigned long offset = address(p, 4); m->reads++;
	return offset < sizeof(m->registers) ? READ_ONCE(m->registers[offset / 4]) : 0;
}
static void write_register(unsigned int value, volatile void __iomem *p, unsigned int width)
{
	unsigned long offset = address(p, width);
	if (offset >= sizeof(m->registers)) return;
	if (m->nwrites < ARRAY_SIZE(m->writes)) m->writes[m->nwrites] = (typeof(m->writes[0])){offset, width, value};
	m->nwrites++;
	if (width == 2) WRITE_ONCE(*(u16 *)p, value); else WRITE_ONCE(*(u32 *)p, value);
}
static void write32(u32 value, volatile void __iomem *p) { write_register(value, p, 4); }
static void write16(u16 value, volatile void __iomem *p) { write_register(value, p, 2); }
static void delay(unsigned long milliseconds) { m->delays += milliseconds; }
static int register_restart(struct notifier_block *nb)
{
	if (m->failure == RESTART) return -ENOMEM;
	int ret = register_restart_handler(nb); if (!ret) m->restart = true; return ret;
}
static void unregister_restart(struct notifier_block *nb) { unregister_restart_handler(nb); m->restart = false; }
static struct proc_dir_entry *create_proc(const char *name, umode_t mode, struct proc_dir_entry *parent,
	cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	if (m->failure == PROC) return NULL;
	struct proc_dir_entry *p = cnc_proc_create(name, mode, parent, read, write, data);
	if (p) { m->proc = true; m->early_proc = wdt_proc_write(NULL, "en", 2, NULL); }
	return p;
}
static void remove_proc(const char *name, struct proc_dir_entry *parent) { cnc_proc_remove(name, parent); m->proc = false; }
static int register_device(struct watchdog_device *wdd)
{
	if (m->failure == DEVICE) return -ENOMEM;
	int ret = watchdog_register_device(wdd);
	if (!ret) {
		m->device = true;
		unsigned int before = m->nwrites;
		struct file *file = open_node();
		m->early_open = IS_ERR(file) ? PTR_ERR(file) : 0;
		if (!IS_ERR(file)) { filp_close(file, NULL); flush_delayed_fput(); }
		if (m->nwrites != before) m->invalid = true;
	}
	return ret;
}
static void unregister_device(struct watchdog_device *wdd) { watchdog_unregister_device(wdd); m->device = false; }
#undef request_mem_region
#undef release_mem_region
#undef readl
#undef writel
#undef writew
#undef mdelay
#undef ioremap
#undef iounmap
#define request_mem_region claim
#define release_mem_region release
#define ioremap map
#define iounmap unmap
#define readl read_register
#define writel write32
#define writew write16
#define mdelay delay
#define register_restart_handler register_restart
#define unregister_restart_handler unregister_restart
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#define watchdog_register_device register_device
#define watchdog_unregister_device unregister_device
#include "cnc-watchdog-body.h"
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef readl
#undef writel
#undef writew
#undef mdelay
#undef register_restart_handler
#undef unregister_restart_handler
#undef cnc_proc_create
#undef cnc_proc_remove
#undef watchdog_register_device
#undef watchdog_unregister_device

static struct file *tracked(struct kunit *test, struct file *file)
{
	KUNIT_ASSERT_FALSE(test, IS_ERR_OR_NULL(file));
	KUNIT_ASSERT_LT(test, m->nfiles, (unsigned int)ARRAY_SIZE(m->files));
	m->files[m->nfiles++] = file;
	return file;
}
static void close_file(struct file *file)
{
	for (unsigned int i = 0; i < m->nfiles; i++)
		if (m->files[i] == file) { m->files[i] = NULL; filp_close(file, NULL); flush_delayed_fput(); return; }
	m->invalid = true;
}
static void cleanup(void *unused)
{
	for (unsigned int i = 0; i < m->nfiles; i++) if (m->files[i]) { filp_close(m->files[i], NULL); flush_delayed_fput(); }
	cnc18xx_wdt_exit();
	if (m->proc_mount) kern_unmount(m->proc_mount);
}
static int init_case(struct kunit *test)
{
	wait_for_initramfs();
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	m->memory_root = (struct resource){.name="watchdog-model", .start=0, .end=UINT_MAX, .flags=IORESOURCE_MEM};
	margin = 40; nowayout = false;
	int ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->user = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	return IS_ERR_OR_NULL(m->user) ? -ENOMEM : 0;
}
static long ioctl_call(struct file *file, unsigned int command, unsigned long argument)
{
	return file->f_op->unlocked_ioctl(file, command, argument);
}
static long ioctl_value(struct file *file, unsigned int command, int *value)
{
	if (copy_to_user(m->user, value, sizeof(*value))) return -EFAULT;
	long ret = ioctl_call(file, command, (unsigned long)m->user);
	if (copy_from_user(value, m->user, sizeof(*value))) return -EFAULT;
	return ret;
}
static ssize_t write_file(struct file *file, const void *bytes, size_t count)
{
	loff_t pos = 0;
	if (copy_to_user(m->user, bytes, count)) return -EFAULT;
	return file->f_op->write(file, m->user, count, &pos);
}
static void magic_close(struct kunit *test, struct file *file)
{
	KUNIT_EXPECT_EQ(test, write_file(file, "V", 1), (ssize_t)1); close_file(file);
}
static struct file *proc_file(struct kunit *test)
{
	if (!m->proc_mount) {
		struct file_system_type *type = get_fs_type("proc"); KUNIT_ASSERT_NOT_NULL(test, type);
		m->proc_mount = kern_mount(type); put_filesystem(type); KUNIT_ASSERT_FALSE(test, IS_ERR(m->proc_mount));
	}
	struct path root = {.mnt=m->proc_mount, .dentry=m->proc_mount->mnt_root};
	return tracked(test, file_open_root(&root, "wdt_io", O_WRONLY, 0));
}
static ssize_t command(struct file *file, const char *text) { return write_file(file, text, strlen(text)); }

static void real_core_excludes_second_open_and_pins_duplicate_file(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0);
	KUNIT_EXPECT_EQ(test, m->early_open, -ENODEV); KUNIT_EXPECT_EQ(test, m->early_proc, -ENODEV);
	struct file *file = tracked(test, open_node()), *second = open_node();
	KUNIT_EXPECT_TRUE(test, IS_ERR(second)); if (IS_ERR(second)) KUNIT_EXPECT_EQ(test, PTR_ERR(second), -EBUSY);
	else close_file(tracked(test, second));
	int seconds = 2; KUNIT_ASSERT_EQ(test, ioctl_value(file, WDIOC_SETTIMEOUT, &seconds), 0L);
	KUNIT_EXPECT_EQ(test, seconds, 2); KUNIT_EXPECT_EQ(test, m->registers[WDT_TORR / 4], 0xbU);
	KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0x1fU); KUNIT_EXPECT_EQ(test, m->registers[WDT_CRR / 4], 0x76U);
	m->registers[WDT_CCVR / 4] = 0;
	KUNIT_ASSERT_EQ(test, ioctl_value(file, WDIOC_GETTIMEOUT, &seconds), 0L); KUNIT_EXPECT_EQ(test, seconds, 2);
	struct file *dup = get_file(file); KUNIT_EXPECT_EQ(test, write_file(file, "V", 1), (ssize_t)1);
	filp_close(dup, NULL); flush_delayed_fput(); KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0x1fU);
	close_file(file); KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void timeouts_round_up_and_keep_six_sdk_codes(struct kunit *test)
{
	const int intervals[] = {1, 2, 5, 10, 20, 40};
	u32 sdk_registers[0x100 / 4] = {0}; sdk_wdt_base = sdk_registers;
	struct file sdk_file = {.f_mode = 0}; KUNIT_ASSERT_EQ(test, sdk_cnc18xx_wdt_open(NULL, &sdk_file), 0);
	KUNIT_EXPECT_EQ(test, sdk_registers[sdk_WDT_TORR], 0xfU);
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); struct file *file = tracked(test, open_node());
	for (int requested = 1; requested <= 40; requested++) {
		int seconds = requested, i = 0; while (intervals[i] < requested) i++;
		KUNIT_ASSERT_EQ(test, ioctl_value(file, WDIOC_SETTIMEOUT, &seconds), 0L);
		KUNIT_EXPECT_EQ(test, seconds, intervals[i]); KUNIT_EXPECT_EQ(test, m->registers[WDT_TORR / 4], (u32)(0xa + i));
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(intervals); i++) {
		int seconds = intervals[i]; KUNIT_ASSERT_EQ(test, ioctl_value(file, WDIOC_SETTIMEOUT, &seconds), 0L);
		KUNIT_ASSERT_EQ(test, put_user(intervals[i], (int __user *)m->user), 0);
		KUNIT_ASSERT_EQ(test, sdk_cnc18xx_wdt_ioctl(NULL, NULL, WDIOC_SETTIMEOUT, (unsigned long)m->user), 0);
		KUNIT_EXPECT_EQ(test, m->registers[WDT_TORR / 4], sdk_registers[sdk_WDT_TORR]);
	}
	for (int invalid = -1; invalid <= 41; invalid += 1) if (invalid <= 0 || invalid == 41) {
		unsigned int writes = m->nwrites; int seconds = invalid;
		KUNIT_EXPECT_EQ(test, ioctl_value(file, WDIOC_SETTIMEOUT, &seconds), (long)-EINVAL);
		KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	}
	magic_close(test, file); KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "SDK watchdog timeout comparisons: 6\n");
}
static void nowayout_blocks_magic_close_and_disable(struct kunit *test)
{
	nowayout = true; KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0);
	struct file *file = tracked(test, open_node()); magic_close(test, file);
	KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0x1fU);
	file = tracked(test, open_node()); int option = WDIOS_DISABLECARD;
	KUNIT_EXPECT_EQ(test, ioctl_value(file, WDIOC_SETOPTIONS, &option), (long)-EBUSY);
	struct file *proc = proc_file(test);
	KUNIT_EXPECT_EQ(test, command(proc, "dis"), (ssize_t)-EBUSY);
	KUNIT_EXPECT_EQ(test, command(proc, "wl 00 0"), (ssize_t)-EBUSY);
	KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0x1fU); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void registration_failures_unwind_and_retry(struct kunit *test)
{
	for (enum failure stage = CLAIM; stage <= DEVICE; stage++) {
		m->failure = stage; KUNIT_EXPECT_LT(test, cnc18xx_wdt_init(), 0);
		KUNIT_EXPECT_FALSE(test, m->claimed || m->mapped || m->restart || m->proc || m->device);
		KUNIT_EXPECT_FALSE(test, wdt_ready); KUNIT_EXPECT_PTR_EQ(test, wdt_base, NULL);
		m->failure = NONE; KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0);
		KUNIT_EXPECT_EQ(test, m->early_open, -ENODEV); KUNIT_EXPECT_EQ(test, m->early_proc, -ENODEV);
		struct file *file = tracked(test, open_node()); magic_close(test, file);
		cnc18xx_wdt_exit(); KUNIT_EXPECT_FALSE(test, m->claimed || m->mapped || m->restart || m->proc || m->device);
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void real_ioctl_usercopy_faults_and_status(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); struct file *file = tracked(test, open_node());
	const unsigned int commands[] = {WDIOC_GETSUPPORT, WDIOC_GETSTATUS, WDIOC_GETBOOTSTATUS, WDIOC_GETTIMEOUT, WDIOC_SETTIMEOUT, WDIOC_SETOPTIONS};
	unsigned int writes = m->nwrites;
	for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++) KUNIT_EXPECT_EQ(test, ioctl_call(file, commands[i], 1), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, m->nwrites, writes); KUNIT_EXPECT_EQ(test, ioctl_call(file, 0xffffffff, 0), (long)-ENOTTY);
	loff_t pos = 0; KUNIT_EXPECT_EQ(test, file->f_op->write(file, (const char __user *)1, 1, &pos), (ssize_t)-EFAULT);
	struct watchdog_info info; KUNIT_ASSERT_EQ(test, ioctl_call(file, WDIOC_GETSUPPORT, (unsigned long)m->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&info, m->user, sizeof(info)), 0UL); KUNIT_EXPECT_STREQ(test, info.identity, "Orion Watchdog");
	m->registers[WDT_STAT / 4] = 1; int value = 0;
	KUNIT_ASSERT_EQ(test, ioctl_value(file, WDIOC_GETSTATUS, &value), 0L); KUNIT_EXPECT_EQ(test, value & 1, 1);
	KUNIT_EXPECT_EQ(test, ioctl_call(file, WDIOC_KEEPALIVE, 0), 0L);
	magic_close(test, file); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void proc_commands_are_bounded_and_exclude_armed_core(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); struct file *proc = proc_file(test);
	const char *bad[] = {"", "rl 100", "rl 3", "rl ffffffff", "wl 4 10000", "wl 4 9", "fe 0", "fe 10", "en 1", "rl 0 trailing", "unknown"};
	unsigned int writes = m->nwrites;
	for (unsigned int i = 0; i < ARRAY_SIZE(bad); i++) KUNIT_EXPECT_EQ(test, command(proc, bad[i]), (ssize_t)-EINVAL);
	char long_line[65]; memset(long_line, 'a', sizeof(long_line));
	KUNIT_EXPECT_EQ(test, write_file(proc, long_line, sizeof(long_line)), (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, write_file(proc, "en\0x", 4), (ssize_t)-EINVAL); KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	KUNIT_EXPECT_EQ(test, command(proc, "fe b"), (ssize_t)4); KUNIT_EXPECT_EQ(test, cnc_wdt.timeout, 2U);
	KUNIT_EXPECT_EQ(test, command(proc, "en"), (ssize_t)2); KUNIT_EXPECT_EQ(test, command(proc, "dis"), (ssize_t)3);
	struct file *file = tracked(test, open_node());
	KUNIT_EXPECT_EQ(test, command(proc, "rl fc"), (ssize_t)5); KUNIT_EXPECT_EQ(test, command(proc, "st"), (ssize_t)2);
	KUNIT_EXPECT_EQ(test, command(proc, "rm"), (ssize_t)2); KUNIT_EXPECT_EQ(test, command(proc, "fe f"), (ssize_t)-EBUSY);
	KUNIT_EXPECT_EQ(test, command(proc, "clear"), (ssize_t)-EBUSY); KUNIT_EXPECT_EQ(test, command(proc, "rl 14"), (ssize_t)-EBUSY); KUNIT_EXPECT_EQ(test, command(proc, "dis"), (ssize_t)-EBUSY);
	magic_close(test, file); KUNIT_EXPECT_EQ(test, command(proc, "clear"), (ssize_t)5); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void held_files_do_not_touch_removed_or_republished_hardware(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0);
	struct file *old = tracked(test, open_node()), *proc = proc_file(test);
	cnc18xx_wdt_exit(); unsigned int writes = m->nwrites;
	int seconds = 0; KUNIT_EXPECT_EQ(test, ioctl_value(old, WDIOC_GETTIMEOUT, &seconds), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, write_file(old, "V", 1), (ssize_t)-ENODEV);
	KUNIT_EXPECT_LT(test, command(proc, "en"), (ssize_t)0); KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); struct file *next = tracked(test, open_node());
	close_file(old); KUNIT_EXPECT_EQ(test, m->registers[WDT_CR / 4], 0x1fU);
	magic_close(test, next); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void restart_keeps_atomic_bsp_halfword_sequence(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); unsigned long flags;
	unsigned int before = m->nwrites;
	local_irq_save(flags); int ret = cnc18xx_restart(NULL, 0, NULL); local_irq_restore(flags);
	KUNIT_EXPECT_EQ(test, ret, NOTIFY_DONE); KUNIT_EXPECT_EQ(test, m->nwrites - before, 5U);
	const unsigned int offsets[] = {4, 6, 8, 10, 0};
	for (unsigned int i = 0; i < 5; i++) {
		KUNIT_EXPECT_EQ(test, m->writes[before + i].offset, offsets[i]);
		KUNIT_EXPECT_EQ(test, m->writes[before + i].width, 2U);
		KUNIT_EXPECT_EQ(test, m->writes[before + i].value, i == 4 ? 1U : 0U);
	}
	KUNIT_EXPECT_EQ(test, m->delays, 1000U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void invalid_module_timeout_never_publishes_resources(struct kunit *test)
{
	for (int value = -1; value <= 41; value++) if (value <= 0 || value == 41) {
		margin = value; KUNIT_EXPECT_EQ(test, cnc18xx_wdt_init(), -EINVAL);
		KUNIT_EXPECT_FALSE(test, m->claimed || m->mapped || m->restart || m->proc || m->device);
	}
	margin = 3; KUNIT_ASSERT_EQ(test, cnc18xx_wdt_init(), 0); KUNIT_EXPECT_EQ(test, cnc_wdt.timeout, 5U);
	KUNIT_EXPECT_EQ(test, cnc18xx_wdt_init(), -EBUSY); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(real_core_excludes_second_open_and_pins_duplicate_file),
	KUNIT_CASE(timeouts_round_up_and_keep_six_sdk_codes),
	KUNIT_CASE(nowayout_blocks_magic_close_and_disable),
	KUNIT_CASE(registration_failures_unwind_and_retry),
	KUNIT_CASE(real_ioctl_usercopy_faults_and_status),
	KUNIT_CASE(proc_commands_are_bounded_and_exclude_armed_core),
	KUNIT_CASE(held_files_do_not_touch_removed_or_republished_hardware),
	KUNIT_CASE(restart_keeps_atomic_bsp_halfword_sequence),
	KUNIT_CASE(invalid_module_timeout_never_publishes_resources), {}};
static struct kunit_suite suite = {.name="cnc1800l-watchdog", .init=init_case, .test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
