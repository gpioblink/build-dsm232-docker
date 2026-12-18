// SPDX-License-Identifier: GPL-2.0-only
/* Whole native driver, real Linux resource/VFS/proc/IRQ ownership. Register
 * backing, firmware replies and clock operations are explicit fixtures. */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs_struct.h>
#include <linux/hardirq.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/irqdomain.h>
#include <linux/kthread.h>
#include <linux/limits.h>
#include <linux/list.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include "cnc-video-control-board.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h"
#include "../../drivers/celestial/video/video_reg_def_cnc1800l.h"
#include "../../drivers/celestial/video/cnc1800l_video.h"
#include "cnc-video-control-layout.h"
#include "../../arch/arm/mach-celestial/include/mach/cnc1800l_df.h"
#include "cnc-video-control-compat.h"
#include "cnc-video-resource-compat.h"
#include "cnc-video-resource-proc.h"

enum failure {NONE, CLAIM0, MAP0, CLAIM1, MAP1, CLAIM2, MAP2, PLATFORM,
	IRQ_MAP, IRQ_REQUEST, CHARACTER, CLASS, NODE, PROC};
struct resource_model {
	enum failure failure;
	void *buffers[3]; bool claimed[3], mapped[3], irq, character, proc, invalid;
	struct resource memory_root;
	struct class *class; struct device *device; struct platform_device *platform;
	struct fwnode_handle *fwnode; struct irq_domain *domain; unsigned int virq;
	struct firmware fw[3]; bool fw_live[3];
	unsigned int requests, releases, reads, writes, resource_calls, irq_frees, delays;
	bool early_character, early_proc, early_irq, hold_copy, hold_read, hold_feeder;
	int early_character_result, early_proc_result;
	struct completion entered, allowed;
	struct mm_struct *mm; void __user *user;
	struct vfsmount *proc_mount;
};
static struct resource_model *m;
static unsigned int nodes;
static irqreturn_t resource_video_irq(int irq, void *data);
static struct file *open_video_node(void);
#define require(c) do { if (!(c)) m->invalid = true; } while (0)
static int memory_index(resource_size_t start, resource_size_t size)
{
	if (start == CSM_VIDEO_REG_BASE && size == CSM_VIDEO_REG_SIZE) return 0;
	if (start == VIDEO_STUFF_REGION && size == VIDEO_STUFF_SIZE) return 1;
	if (start == RISC_INT_ADDR_BASE && size == RISC_INT_ADDR_SIZE) return 2;
	m->invalid = true; return 0;
}
static struct resource *claim_memory(resource_size_t start, resource_size_t size, const char *name)
{
	unsigned int i = memory_index(start, size); m->resource_calls++;
	require(!m->claimed[i]); if (m->failure == CLAIM0 + 2 * i) return NULL;
	struct resource *r = __request_region(&m->memory_root, start, size, name, 0);
	if (r) m->claimed[i] = true;
	return r;
}
static void release_memory(resource_size_t start, resource_size_t size)
{
	unsigned int i = memory_index(start, size);
	require(m->claimed[i] && !m->mapped[i]); __release_region(&m->memory_root, start, size); m->claimed[i] = false;
}
static void __iomem *map_memory(resource_size_t start, size_t size)
{
	unsigned int i = memory_index(start, size); require(m->claimed[i] && !m->mapped[i]);
	if (m->failure == MAP0 + 2 * i) return NULL;
	m->mapped[i] = true; return m->buffers[i];
}
static void unmap_memory(volatile void __iomem *pointer)
{
	for (unsigned int i = 0; i < 3; i++) if (pointer == m->buffers[i]) {
		require(m->mapped[i] && !m->irq && !m->character && !m->class && !m->device && !m->proc && !m->platform);
		m->mapped[i] = false; return;
	}
	m->invalid = true;
}
static int buffer_index(const volatile void *p, size_t size)
{
	const size_t lengths[] = {CSM_VIDEO_REG_SIZE, VIDEO_STUFF_SIZE, RISC_INT_ADDR_SIZE};
	for (unsigned int i = 0; i < 3; i++) if ((unsigned long)p >= (unsigned long)m->buffers[i] &&
	    (unsigned long)p + size <= (unsigned long)m->buffers[i] + lengths[i]) {
		require(m->mapped[i]); return i;
	}
	m->invalid = true; return -1;
}
static void hold(bool flag)
{
	if (!flag) return;
	require(!in_atomic() && !irqs_disabled()); complete(&m->entered);
	if (!wait_for_completion_timeout(&m->allowed, 3 * HZ)) m->invalid = true;
}
static u32 memory_read(const volatile void __iomem *p)
{
	int i = buffer_index(p, 4); m->reads++; if (i < 0) return 0;
	if (i == 0 && p == m->buffers[0] + 4) hold(m->hold_read);
	if (i == 0 && p == m->buffers[0] + 0x3d * 4) return 0x1004e; /* MCU stop reply */
	return READ_ONCE(*(u32 *)p);
}
static void memory_write(u32 value, volatile void __iomem *p)
{
	int i = buffer_index(p, 4); m->writes++; if (i < 0) return;
	WRITE_ONCE(*(u32 *)p, value);
	if (i == 0 && p == m->buffers[0] + HOST_CMD_REG * 4) *(u32 *)p &= ~BIT(31);
}
static void memory_set(volatile void __iomem *p, int value, size_t size)
{
	if (buffer_index(p, size) >= 0) memset((void *)p, value, size);
}
static void memory_copy(volatile void __iomem *p, const void *source, size_t size)
{
	if (buffer_index(p, size) >= 0) memcpy((void *)p, source, size);
}
static int observed_put(u32 value, u32 __user *p) { hold(m->hold_copy); return put_user(value, p); }
static int firmware_request(const struct firmware **fw, const char *name, struct device *dev)
{
	static const char *const names[] = {"video_fw_text.bin", "video_fw_data.bin", "video_fw_coda.bin"};
	m->requests++; require(m->platform && dev == &m->platform->dev && m->mapped[0] && m->mapped[1]);
	for (unsigned int i = 0; i < 3; i++) if (!strcmp(name, names[i])) {
		require(!m->fw_live[i]); m->fw_live[i] = true; *fw = &m->fw[i]; return 0;
	}
	m->invalid = true; return -ENOENT;
}
static void firmware_release(const struct firmware *fw)
{
	if (!fw) return;
	for (unsigned int i = 0; i < 3; i++) if (fw == &m->fw[i]) {
		require(m->fw_live[i]); m->fw_live[i] = false; m->releases++; return;
	}
	m->invalid = true;
}
static struct platform_device *register_platform(const char *name, int id, const struct resource *res, unsigned int count)
{
	if (m->failure == PLATFORM) return ERR_PTR(-ENOMEM);
	struct platform_device *p = platform_device_register_simple(name, id, res, count);
	if (!IS_ERR(p)) m->platform = p;
	return p;
}
static void unregister_platform(struct platform_device *p)
{
	require(p && p == m->platform); platform_device_unregister(p); m->platform = NULL;
}
static struct class *create_class(const char *name)
{
	if (m->failure == CLASS) return ERR_PTR(-ENOMEM);
	struct class *c = class_create(name); if (!IS_ERR(c)) m->class = c; return c;
}
static void destroy_class(const struct class *c)
{
	require(c && c == m->class && !m->device); class_destroy(c); m->class = NULL;
}
static struct device *create_device(const struct class *class, struct device *parent, dev_t number, void *data, const char *name)
{
	if (m->failure == NODE) return ERR_PTR(-ENOSPC);
	struct device *dev = device_create(class, parent, number, data, "%s", name);
	if (!IS_ERR(dev)) m->device = dev;
	return dev;
}
static void destroy_device(const struct class *class, dev_t number)
{
	require(m->device && class == m->class); device_destroy(class, number); m->device = NULL;
}
static void chip_noop(struct irq_data *data) {}
static int chip_request(struct irq_data *data) { return m->failure == IRQ_REQUEST ? -EBUSY : 0; }
static struct irq_chip chip = {.name = "video-resource-fixture", .irq_ack = chip_noop, .irq_mask = chip_noop,
	.irq_unmask = chip_noop, .irq_request_resources = chip_request};
static int domain_map(struct irq_domain *d, unsigned int virq, irq_hw_number_t hwirq)
{
	irq_set_chip_and_handler(virq, &chip, handle_level_irq); return 0;
}
static const struct irq_domain_ops domain_ops = {.map = domain_map, .xlate = irq_domain_xlate_onecell};
static unsigned int map_irq(unsigned int hardware)
{
	require(hardware == 20); return m->failure == IRQ_MAP ? 0 : m->virq;
}
static void send_irq(void)
{
	unsigned long flags;
	((u32 *)m->buffers[0])[VID_INT_TYPE_REG] = 1;
	((u32 *)m->buffers[2])[VID_HOST_INT] = 1;
	local_irq_save(flags); irq_enter_rcu(); generic_handle_irq(m->virq); irq_exit_rcu(); local_irq_restore(flags);
}
static int register_irq(unsigned int irq, irq_handler_t handler, unsigned long flags, const char *name, void *data)
{
	require(irq == m->virq && handler == resource_video_irq && m->mapped[0] && m->mapped[1] && m->mapped[2]);
	int ret = request_irq(irq, handler, flags, name, data);
	if (!ret) { m->irq = true; if (m->early_irq) send_irq(); }
	return ret;
}
static void release_irq(unsigned int irq, void *data)
{
	require(m->irq && irq == m->virq); free_irq(irq, data); m->irq = false; m->irq_frees++;
}
static int register_character(unsigned int major, const char *name, const struct file_operations *ops)
{
	if (m->failure == CHARACTER) return -EBUSY;
	int ret = register_chrdev(major, name, ops);
	if (ret >= 0) {
		m->character = true;
		if (m->early_character) {
			struct file *f = open_video_node(); m->early_character_result = IS_ERR(f) ? PTR_ERR(f) : 0;
			if (!IS_ERR(f)) { filp_close(f, NULL); flush_delayed_fput(); }
		}
	}
	return ret;
}
static void unregister_character(unsigned int major, const char *name)
{
	require(m->character); unregister_chrdev(major, name); m->character = false;
}
static struct proc_dir_entry *create_proc(const char *name, umode_t mode, struct proc_dir_entry *parent,
	cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	if (m->failure == PROC) return NULL;
	struct proc_dir_entry *entry = cnc_proc_create(name, mode, parent, read, write, data);
	if (entry) { m->proc = true; if (m->early_proc) m->early_proc_result = write(NULL, "rl 0", 4, data); }
	return entry;
}
static void remove_proc(const char *name, struct proc_dir_entry *parent)
{
	require(m->proc); cnc_proc_remove(name, parent); m->proc = false;
}
static void clock_stub(CLOCK_ENA enable) {}
static void reset_stub(CLOCK_RESET reset) {}
static int vib_stub(void) { return 0; }
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef memset_io
#undef memcpy_toio
#define request_mem_region claim_memory
#define release_mem_region release_memory
#define ioremap map_memory
#define iounmap unmap_memory
#undef readl
#undef writel
#define readl memory_read
#define writel memory_write
#define memset_io memory_set
#define memcpy_toio memory_copy
#define request_firmware firmware_request
#define release_firmware firmware_release
#define platform_device_register_simple register_platform
#define platform_device_unregister unregister_platform
#define class_create create_class
#define class_destroy destroy_class
#define device_create create_device
#define device_destroy destroy_device
#define cnc_irq_map map_irq
#define request_irq register_irq
#define free_irq release_irq
#define register_chrdev register_character
#define unregister_chrdev unregister_character
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#undef udelay
#undef mdelay
#define udelay(v) (m->delays += (v))
#define mdelay(v) (m->delays += (v) * 1000)
#undef put_user
#define put_user(v,p) observed_put(v,(u32 __user *)(p))
#define clock_video_clockena clock_stub
#define clock_vib_clockena clock_stub
#define clock_coda_reset reset_stub
#define clock_vib_reset reset_stub
#define pinmux_enable_i2c resource_i2c
#define pinmux_enable_vib vib_stub
#define csm_vid_irq resource_video_irq
#define host2videofw_if resource_host
#define __video_read resource_video_read
#define __video_write resource_video_write
#define csm_video_lock resource_video_lock
#define notify_lock resource_notify_lock
#define notify_queue resource_notify_queue
#define cnc1800l_video_transaction_begin resource_begin
#define cnc1800l_video_transaction_end resource_end
static int resource_begin(void);
static void resource_end(void);
static unsigned int resource_video_read(unsigned int);
static unsigned int resource_video_write(unsigned int, unsigned int);
#include "cnc-video-resource-body.h"
int resource_i2c(I2C_ID id) { return 0; }
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef readl
#undef writel
#undef memset_io
#undef memcpy_toio
#undef put_user
#define put_user(x,p) __put_user(x,p)
#undef request_firmware
#undef release_firmware
#undef request_irq
#undef free_irq
#undef register_chrdev
#undef unregister_chrdev

/* The actual feeder admission wrapper calls the actual video lock/API.
 * Its mode-programming delegate is a fixture; complete mode bodies and original
 * ARM comparisons are exercised separately by test-display. */
#include "cnc-video-feeder-state.h"
static int cnc_tve_ioctl_active(unsigned int cmd, unsigned long arg, unsigned int minor)
{
	hold(m->hold_feeder);
	require(host2videofw_if != NULL); __video_write(__video_read(0x39), 0x39);
	writew(17, (void __iomem *)&host2videofw_if->video_display_layer[0].LayerPosition.x_start);
	return arg == ARRAY_SIZE(tve_2_df) - 1 ? -EIO : 0;
}
#include "cnc-video-feeder-wrapper.h"

static struct file *open_video_node(void)
{
	struct path parent; struct dentry *child; struct file *file; int ret; char name[64];
	snprintf(name, sizeof(name), "/dev/video-resource-%u", nodes++);
	scoped_with_init_fs() {
		child = start_creating_path(AT_FDCWD, name, &parent, 0); if (IS_ERR(child)) return ERR_CAST(child);
		ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child, S_IFCHR | 0600, MKDEV(VIDEO_MAJOR, 0), NULL);
		end_creating_path(&parent, child);
	}
	if (ret) return ERR_PTR(ret);
	scoped_with_init_fs() file = filp_open(name, O_RDWR, 0);
	return file;
}
struct handle { struct file *file; };
static void close_handle(void *arg)
{
	struct handle *h = arg; if (IS_ERR_OR_NULL(h->file)) return;
	filp_close(h->file, NULL); h->file = NULL; flush_delayed_fput();
}
static struct handle *managed(struct kunit *test, struct file *file)
{
	struct handle *h = kunit_kzalloc(test, sizeof(*h), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, h); h->file = file; KUNIT_ASSERT_FALSE(test, IS_ERR_OR_NULL(file));
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_handle, h), 0); return h;
}
static bool empty(void)
{
	return !m->claimed[0] && !m->claimed[1] && !m->claimed[2] && !m->mapped[0] && !m->mapped[1] && !m->mapped[2] &&
		!m->irq && !m->character && !m->class && !m->device && !m->platform && !m->proc &&
		!m->fw_live[0] && !m->fw_live[1] && !m->fw_live[2];
}
static void cleanup(void *unused)
{
	if (m->character) csm_video_exit();
	if (m->proc_mount && !IS_ERR(m->proc_mount)) kern_unmount(m->proc_mount);
	if (m->virq) irq_dispose_mapping(m->virq);
	if (m->domain) irq_domain_remove(m->domain);
	if (m->fwnode) irq_domain_free_fwnode(m->fwnode);
	if (m->mm) mmput(m->mm);
	for (unsigned int i = 0; i < 3; i++) vfree(m->buffers[i]);
}
static int init_case(struct kunit *test)
{
	int ret; wait_for_initramfs(); m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->memory_root = (struct resource){.name = "video-test-memory", .start = 0, .end = RESOURCE_SIZE_MAX, .flags = IORESOURCE_MEM};
	m->buffers[0] = vzalloc(CSM_VIDEO_REG_SIZE); m->buffers[1] = vzalloc(VIDEO_STUFF_SIZE); m->buffers[2] = vzalloc(RISC_INT_ADDR_SIZE);
	if (!m->buffers[0] || !m->buffers[1] || !m->buffers[2]) return -ENOMEM;
	for (unsigned int i = 0; i < 3; i++) { m->fw[i].size = i ? 4 : 0x8000; m->fw[i].data = kunit_kzalloc(test, m->fw[i].size, GFP_KERNEL); if (!m->fw[i].data) return -ENOMEM; }
	m->fwnode = irq_domain_alloc_named_fwnode("video-resource-domain"); if (!m->fwnode) return -ENOMEM;
	m->domain = irq_domain_create_linear(m->fwnode, 32, &domain_ops, m); if (!m->domain) return -ENOMEM;
	m->virq = irq_create_mapping(m->domain, 20); if (!m->virq) return -ENOMEM;
	m->user = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (IS_ERR_OR_NULL(m->user)) return -ENOMEM;
	m->mm = current->mm; mmget(m->mm); init_completion(&m->entered); init_completion(&m->allowed);
	return 0;
}
static struct file *proc_file(struct kunit *test)
{
	if (!m->proc_mount) { struct file_system_type *t = get_fs_type("proc"); KUNIT_ASSERT_NOT_NULL(test, t);
		m->proc_mount = kern_mount(t); put_filesystem(t); KUNIT_ASSERT_FALSE(test, IS_ERR(m->proc_mount)); }
	struct path root = {.mnt = m->proc_mount, .dentry = m->proc_mount->mnt_root};
	return file_open_root(&root, "video_io", O_WRONLY, 0);
}
static ssize_t command(struct file *f, const char *text, size_t bytes)
{
	loff_t pos = 0; if (copy_to_user(m->user, text, bytes)) return -EFAULT;
	return f->f_op->write(f, m->user, bytes, &pos);
}
static void thirteen_registration_failures_unwind_and_retry(struct kunit *test)
{
	static const int errors[] = {0,-EBUSY,-ENOMEM,-EBUSY,-ENOMEM,-EBUSY,-ENOMEM,-ENOMEM,-ENXIO,-EBUSY,-EBUSY,-ENOMEM,-ENOSPC,-ENOMEM};
	for (unsigned int stage = CLAIM0; stage <= PROC; stage++) {
		m->failure = stage; KUNIT_ASSERT_EQ_MSG(test, csm_video_init(), errors[stage], "stage %u", stage);
		KUNIT_ASSERT_TRUE_MSG(test, empty(), "stage %u resources", stage); KUNIT_ASSERT_FALSE(test, m->invalid);
		m->failure = NONE; KUNIT_ASSERT_EQ(test, csm_video_init(), 0); csm_video_exit();
		KUNIT_EXPECT_TRUE(test, empty()); KUNIT_EXPECT_PTR_EQ(test, host2videofw_if, NULL);
	}
	kunit_info(test, "Video resource failure stages: 13\n");
}
static void publication_rejects_early_character_proc_and_reinit(struct kunit *test)
{
	m->early_character = m->early_proc = true; KUNIT_ASSERT_EQ(test, csm_video_init(), 0);
	KUNIT_EXPECT_EQ(test, m->early_character_result, -ENODEV); KUNIT_EXPECT_EQ(test, m->early_proc_result, -ENODEV);
	KUNIT_EXPECT_EQ(test, m->requests, 0U); unsigned int calls = m->resource_calls;
	KUNIT_EXPECT_EQ(test, csm_video_init(), -EBUSY); KUNIT_EXPECT_EQ(test, m->resource_calls, calls);
	struct handle *h = managed(test, open_video_node()); KUNIT_EXPECT_EQ(test, m->requests, 3U);
	close_handle(h); KUNIT_EXPECT_EQ(test, m->releases, 3U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void immediate_irq_and_teardown_keep_maps_valid(struct kunit *test)
{
	m->early_irq = true; KUNIT_ASSERT_EQ(test, csm_video_init(), 0);
	KUNIT_EXPECT_EQ(test, ((u32 *)m->buffers[2])[VID_HOST_INT], 0U);
	csm_video_exit(); KUNIT_EXPECT_EQ(test, m->irq_frees, 1U); KUNIT_EXPECT_TRUE(test, empty());
	KUNIT_EXPECT_PTR_EQ(test, irq_to_desc(m->virq)->action, NULL); KUNIT_EXPECT_PTR_EQ(test, host2videofw_if, NULL); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void held_files_drain_without_reusing_or_touching_stopped_backend(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); struct handle *a = managed(test, open_video_node());
	struct handle *b = managed(test, get_file(a->file)); struct handle *c = managed(test, open_video_node());
	KUNIT_EXPECT_EQ(test, process_num, 2U); csm_video_exit(); KUNIT_EXPECT_TRUE(test, empty());
	KUNIT_EXPECT_EQ(test, m->releases, 3U); unsigned int io = m->reads + m->writes;
	KUNIT_EXPECT_EQ(test, csm_video_ioctl(NULL, a->file, CSVID_IOC_GET_VIDEO_NUM, (unsigned long)m->user), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_ioctl(NULL, a->file, CSVID_IOC_RELOAD_FIRMWARE, 0), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_poll(a->file, NULL), (unsigned int)(POLLERR | POLLHUP));
	KUNIT_EXPECT_EQ(test, csm_video_init(), -EBUSY); close_handle(a); close_handle(b);
	KUNIT_EXPECT_EQ(test, csm_video_init(), -EBUSY); close_handle(c);
	KUNIT_EXPECT_EQ(test, m->reads + m->writes, io); KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void proc_parser_bounds_offsets_and_stopped_files(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); struct handle *h = managed(test, proc_file(test));
	char oversized[128], edge[32];
	memset(oversized, ' ', sizeof(oversized)); memcpy(oversized, "rl 1", 4);
	KUNIT_EXPECT_EQ(test, command(h->file, oversized, sizeof(oversized)), (ssize_t)-EINVAL);
	snprintf(edge, sizeof(edge), "rl %zx", CSM_VIDEO_REG_SIZE / sizeof(u32) - 1);
	KUNIT_EXPECT_EQ(test, command(h->file, edge, strlen(edge)), (ssize_t)strlen(edge));
	static const char *bad[] = {"rl", "", " \t\n", "rl -1", "rl 100000", "rl 1 extra", "xx 1"};
	for (unsigned int i = 0; i < ARRAY_SIZE(bad); i++) KUNIT_EXPECT_EQ(test, command(h->file, bad[i], strlen(bad[i])), (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, command(h->file, "rl 0\0x", 6), (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, command(h->file, "rl 1", 4), (ssize_t)4);
	csm_video_exit(); unsigned int reads = m->reads;
	KUNIT_EXPECT_LT(test, command(h->file, "rl 1", 4), (ssize_t)0); KUNIT_EXPECT_EQ(test, m->reads, reads);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
struct worker { struct task_struct *task; struct completion started, done; struct file *file; int action; long ret; };
static int work(void *arg)
{
	struct worker *w = arg; kthread_use_mm(m->mm); complete(&w->started);
	if (w->action == 0) w->ret = csm_video_ioctl(NULL, w->file, CSVID_IOC_GET_VIDEO_NUM, (unsigned long)m->user);
	if (w->action == 1) { csm_video_exit(); w->ret = 0; }
	if (w->action == 2) w->ret = command(w->file, "rl 1", 4);
	if (w->action == 3) w->ret = cnc_tve_ioctl(CSTVE_IOC_SET_MODE, 1, DF_MINOR_TVE0);
	if (w->action == 4) { w->file = open_video_node(); w->ret = IS_ERR(w->file) ? PTR_ERR(w->file) : 0; }
	if (w->action == 5) w->ret = csm_video_ioctl(NULL, w->file, CSVID_IOC_RELOAD_FIRMWARE, 0);
	kthread_unuse_mm(m->mm); complete(&w->done); return 0;
}
static void stop_worker(void *arg)
{
	struct worker *w = arg; complete_all(&m->allowed); kthread_stop(w->task); put_task_struct(w->task);
	if (w->action == 4 && !IS_ERR_OR_NULL(w->file)) { filp_close(w->file, NULL); w->file = NULL; flush_delayed_fput(); }
}
static struct worker *worker(struct kunit *test, struct file *file, int action)
{
	struct worker *w = kunit_kzalloc(test, sizeof(*w), GFP_KERNEL); KUNIT_ASSERT_NOT_NULL(test, w);
	init_completion(&w->started); init_completion(&w->done); w->file = file; w->action = action;
	w->task = kthread_create(work, w, "video-lifecycle"); KUNIT_ASSERT_FALSE(test, IS_ERR(w->task)); get_task_struct(w->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_worker, w), 0); wake_up_process(w->task); return w;
}
static void blocked(struct kunit *test, struct worker *w)
{
	unsigned long deadline = jiffies + HZ, inactive = 0;
	do { if (completion_done(&w->done)) break; inactive = wait_task_inactive(w->task, TASK_UNINTERRUPTIBLE); if (inactive) break; cond_resched(); } while (time_before(jiffies, deadline));
	KUNIT_EXPECT_NE(test, inactive, 0UL); KUNIT_EXPECT_FALSE(test, completion_done(&w->done));
}
static void shutdown_waits_for_usercopy(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); struct handle *h = managed(test, open_video_node()); m->hold_copy = true;
	struct worker *io = worker(test, h->file, 0); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->entered, HZ), 0UL);
	struct worker *exit = worker(test, NULL, 1); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->started, HZ), 0UL); blocked(test, exit);
	KUNIT_EXPECT_TRUE(test, m->mapped[0] && m->mapped[1]); complete_all(&m->allowed);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&io->done, 4 * HZ), 0UL); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->done, 4 * HZ), 0UL);
	m->hold_copy = false; KUNIT_EXPECT_EQ(test, io->ret, 0L); KUNIT_EXPECT_TRUE(test, empty()); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void proc_rundown_and_shutdown_do_not_deadlock(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); struct handle *h = managed(test, proc_file(test)); m->hold_read = true;
	struct worker *io = worker(test, h->file, 2); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->entered, HZ), 0UL);
	struct worker *exit = worker(test, NULL, 1); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->started, HZ), 0UL); blocked(test, exit);
	complete_all(&m->allowed); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&io->done, 4 * HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->done, 4 * HZ), 0UL); m->hold_read = false;
	KUNIT_EXPECT_EQ(test, io->ret, 4L); KUNIT_EXPECT_TRUE(test, empty()); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void feeder_transaction_pins_host_and_registers_until_end(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); m->hold_feeder = true;
	struct worker *io = worker(test, NULL, 3); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->entered, HZ), 0UL);
	struct worker *exit = worker(test, NULL, 1); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->started, HZ), 0UL); blocked(test, exit);
	KUNIT_EXPECT_NOT_NULL(test, host2videofw_if); KUNIT_EXPECT_TRUE(test, m->mapped[0] && m->mapped[1]);
	complete_all(&m->allowed); KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&io->done, 4 * HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&exit->done, 4 * HZ), 0UL); m->hold_feeder = false;
	KUNIT_EXPECT_EQ(test, io->ret, 0L); KUNIT_EXPECT_TRUE(test, empty()); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void feeder_transaction_excludes_first_open_initialization(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); m->hold_feeder = true;
	struct worker *mode = worker(test, NULL, 3);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->entered, HZ), 0UL);
	struct worker *opening = worker(test, NULL, 4);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&opening->started, HZ), 0UL); blocked(test, opening);
	KUNIT_EXPECT_EQ(test, m->requests, 0U);
	complete_all(&m->allowed);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&mode->done, 4 * HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&opening->done, 4 * HZ), 0UL); m->hold_feeder = false;
	KUNIT_EXPECT_EQ(test, mode->ret, 0L); KUNIT_EXPECT_EQ(test, opening->ret, 0L);
	KUNIT_EXPECT_EQ(test, process_num, 1U); KUNIT_EXPECT_EQ(test, m->requests, 3U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void feeder_transaction_excludes_firmware_reload(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0); struct handle *h = managed(test, open_video_node()); m->hold_feeder = true;
	struct worker *mode = worker(test, NULL, 3);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->entered, HZ), 0UL);
	unsigned int writes = m->writes;
	struct worker *reload = worker(test, h->file, 5);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&reload->started, HZ), 0UL); blocked(test, reload);
	KUNIT_EXPECT_EQ(test, m->writes, writes);
	complete_all(&m->allowed);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&mode->done, 4 * HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&reload->done, 4 * HZ), 0UL); m->hold_feeder = false;
	KUNIT_EXPECT_EQ(test, mode->ret, 0L); KUNIT_EXPECT_EQ(test, reload->ret, 0L);
	KUNIT_EXPECT_EQ(test, m->requests, 3U); KUNIT_EXPECT_GT(test, m->writes, writes); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void feeder_error_and_validation_paths_release_admission(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, cnc_tve_ioctl(CSTVE_IOC_SET_MODE, 1, DF_MINOR_TVE0), -ENODEV);
	KUNIT_ASSERT_EQ(test, csm_video_init(), 0);
	KUNIT_EXPECT_EQ(test, cnc_tve_ioctl(CSTVE_IOC_SET_MODE, ARRAY_SIZE(tve_2_df), DF_MINOR_TVE0), -EINVAL);
	KUNIT_EXPECT_EQ(test, cnc_tve_ioctl(CSTVE_IOC_SET_MODE, 1, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, cnc_tve_ioctl(CSTVE_IOC_SET_MODE, ARRAY_SIZE(tve_2_df) - 1, DF_MINOR_TVE0), -EIO);
	KUNIT_EXPECT_TRUE(test, mutex_trylock(&video_lifecycle_lock)); mutex_unlock(&video_lifecycle_lock);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void absent_backend_rejects_open_controls_proc_poll_and_feeder(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, csm_video_open(NULL, NULL), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_ioctl(NULL, NULL, CSVID_IOC_GET_VIDEO_NUM, (unsigned long)m->user), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_ioctl(NULL, NULL, CSVID_IOC_RELOAD_FIRMWARE, 0), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_proc_write(NULL, "rl 0", 4, NULL), -ENODEV);
	KUNIT_EXPECT_EQ(test, csm_video_poll(NULL, NULL), (unsigned int)(POLLERR | POLLHUP));
	KUNIT_EXPECT_EQ(test, cnc1800l_video_transaction_begin(), -ENODEV);
	KUNIT_EXPECT_EQ(test, m->reads | m->writes | m->requests, 0U);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(thirteen_registration_failures_unwind_and_retry),
	KUNIT_CASE(publication_rejects_early_character_proc_and_reinit),
	KUNIT_CASE(immediate_irq_and_teardown_keep_maps_valid),
	KUNIT_CASE(held_files_drain_without_reusing_or_touching_stopped_backend),
	KUNIT_CASE(proc_parser_bounds_offsets_and_stopped_files),
	KUNIT_CASE(shutdown_waits_for_usercopy),
	KUNIT_CASE(proc_rundown_and_shutdown_do_not_deadlock),
	KUNIT_CASE(feeder_transaction_pins_host_and_registers_until_end),
	KUNIT_CASE(feeder_error_and_validation_paths_release_admission),
	KUNIT_CASE(feeder_transaction_excludes_first_open_initialization),
	KUNIT_CASE(feeder_transaction_excludes_firmware_reload),
	KUNIT_CASE(absent_backend_rejects_open_controls_proc_poll_and_feeder), {}
};
static struct kunit_suite suite = {.name = "cnc1800l-video-resources", .init = init_case, .test_cases = cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
