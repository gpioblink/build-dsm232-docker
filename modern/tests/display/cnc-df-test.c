// SPDX-License-Identifier: GPL-2.0-only
/* Production display-feeder lifetime/IRQ and character frontend. Resource
 * registration, mappings and status registers are modeled; VFS, locks,
 * usercopy, waitqueues and worker scheduling are real Linux. TVE mode bodies
 * are checked against independent ARM snapshots; registers, clock results and
 * firmware replies remain fixtures. No transmitter/firmware instructions run.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/fb.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kthread.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/proc_fs.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include "../../arch/arm/mach-celestial/include/mach/cnc1800l_df.h"
#include "../../arch/arm/mach-celestial/include/mach/df_reg_def_1800l.h"
#undef FBIO_WAITFORVSYNC
#include "../../drivers/video/celestial/cncfb.h"

#define DF_TEST_MAJOR 200
static const char * const expected_nodes[] = {
	"cnc_1800l_df_gfx0", "cnc_1800l_df_gfx1", "cnc_1800l_df_video0",
	"cnc_1800l_df_video1", "cnc_1800l_df_output0", "cnc_1800l_df_output1",
	"cnc_1800l_tvout0", "cnc_1800l_tvout1", "cnc_1800l_df_vidaux",
};
enum df_failure { DF_OK, DF_CLAIM, DF_MAP, DF_IRQ_MAP, DF_IRQ_REQUEST,
	DF_CHRDEV, DF_CLASS, DF_NODE, DF_PROC };
struct df_model {
	enum df_failure failure;
	unsigned int slot, nodes, dispatches, destination, commands, clocks;
	bool claimed[3], mapped[3], irq, chrdev, class, proc, invalid, early_irq, inject_vblank, real_tve, hd2sd_tve;
	u32 memory[3][4096 / 4];
	int callback_error, route;
	bool hold_dispatch;
	struct completion dispatch_held, dispatch_release;
	struct mm_struct *mm;
	void __user *user;
};
static struct df_model *model;
static bool tve_clock_failed[2];
static struct class model_class;
static struct device model_device[9];
static struct resource model_resources[3];
volatile unsigned char *disp_base, *tve0_base, *tve1_base;
static struct file_operations cnc_df_fops;
static int df_proc_write_locked(struct file *, const char *, unsigned long, void *);
irqreturn_t cnc_outif0_irq(int, void *);
int outputmode = TVOUT_MODE_720P60;
void __df_mem_destroy(void);
int __df_mem_initialize(void);
int cncfb_hw_init(struct fb_info *, int, struct cnc_info *);
int cncfb_hw_waitforvsync(struct fb_info *);
#define require(condition) do { if (!(condition)) model->invalid = true; } while (0)

static int df_memory_index(resource_size_t start, resource_size_t size)
{
	if (start == DISP_REG_BASE && size == DISP_REG_SIZE) return 0;
	if (start == TVE0_REG_BASE && size == TVE0_REG_SIZE) return 1;
	if (start == TVE1_REG_BASE && size == TVE1_REG_SIZE) return 2;
	model->invalid = true;
	return 0;
}
static struct resource *df_request_memory(resource_size_t start, resource_size_t size, const char *name)
{
	unsigned int i = df_memory_index(start, size);

	require(!model->claimed[i] && !model->mapped[i]);
	if (model->failure == DF_CLAIM && model->slot == i)
		return NULL;
	model->claimed[i] = true;
	return &model_resources[i];
}
static void __iomem *df_map(resource_size_t start, size_t size)
{
	unsigned int i = df_memory_index(start, size);

	require(model->claimed[i] && !model->mapped[i]);
	if (model->failure == DF_MAP && model->slot == i)
		return NULL;
	model->mapped[i] = true;
	return (void __iomem *)model->memory[i];
}
static void df_unmap(volatile void __iomem *address)
{
	for (unsigned int i = 0; i < 3; i++) {
		if (address != (void __iomem *)model->memory[i])
			continue;
		require(model->mapped[i] && !model->irq && !model->chrdev && !model->nodes && !model->class && !model->proc);
		model->mapped[i] = false;
		return;
	}
	model->invalid = true;
}
static void df_release_memory(resource_size_t start, resource_size_t size)
{
	unsigned int i = df_memory_index(start, size);

	require(model->claimed[i] && !model->mapped[i]);
	model->claimed[i] = false;
}
static u32 DF_Read(unsigned int address)
{
	require(model->mapped[0] && address >= DISP_REG_BASE && address < DISP_REG_BASE + DISP_REG_SIZE);
	if (address == DISP_INT_STA_HOST && model->inject_vblank) {
		u32 value = model->memory[0][(address - DISP_REG_BASE) / 4];

		model->memory[0][(address - DISP_REG_BASE) / 4] |= BIT(3);
		model->inject_vblank = false;
		return value;
	}
	return model->memory[0][(address - DISP_REG_BASE) / 4];
}
static void DF_Write(unsigned int address, u32 value)
{
	require(model->mapped[0] && address >= DISP_REG_BASE && address < DISP_REG_BASE + DISP_REG_SIZE);
	if (address == DISP_INT_STA_HOST)
		model->memory[0][(address - DISP_REG_BASE) / 4] &= ~value;
	else
		model->memory[0][(address - DISP_REG_BASE) / 4] = value;
}
static unsigned int df_irq_map(unsigned int hardware)
{
	require(hardware == 7 && model->mapped[0] && model->mapped[1] && model->mapped[2]);
	return model->failure == DF_IRQ_MAP ? 0 : 1007;
}
static int df_request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags, const char *name, void *data)
{
	require(irq == 1007 && handler == cnc_outif0_irq && !flags && !data && !model->irq);
	require(!(DF_Read(DISP_INT_MSK_HOST) & 0x28));
	/* A handler can execute as soon as request_irq publishes it. */
	if (model->early_irq) {
		model->memory[0][(DISP_INT_STA_HOST - DISP_REG_BASE) / 4] |= BIT(3);
		require(handler(irq, data) == IRQ_HANDLED);
	}
	if (model->failure == DF_IRQ_REQUEST)
		return -EBUSY;
	model->irq = true;
	return 0;
}
static void df_free_irq(unsigned int irq, void *data)
{
	require(irq == 1007 && !data && model->irq && model->mapped[0]);
	require(!(DF_Read(DISP_INT_MSK_HOST) & 0x28));
	model->irq = false;
}
static int df_register_chrdev(unsigned int major, const char *name, const struct file_operations *operations)
{
	int ret;

	require(major == DF_TEST_MAJOR && operations == &cnc_df_fops && model->irq && !model->chrdev);
	if (model->failure == DF_CHRDEV)
		return -EEXIST;
	ret = register_chrdev(major, name, operations);
	if (!ret)
		model->chrdev = true;
	return ret;
}
static void df_unregister_chrdev(unsigned int major, const char *name)
{
	require(major == DF_TEST_MAJOR && model->chrdev && !model->nodes && !model->proc);
	unregister_chrdev(major, name);
	model->chrdev = false;
}
static struct class *df_create_class(const char *name)
{
	require(model->chrdev && !model->class);
	if (model->failure == DF_CLASS)
		return ERR_PTR(-EEXIST);
	model->class = true;
	return &model_class;
}
static void df_destroy_class(const struct class *class)
{
	require(class == &model_class && model->class && !model->nodes && !model->chrdev && !model->proc);
	model->class = false;
}
static struct device *df_create_device(const struct class *class, struct device *parent,
		dev_t number, void *data, const char *format, const char *name)
{
	unsigned int i = model->nodes;

	require(i < ARRAY_SIZE(expected_nodes) && class == &model_class && model->class && !parent && !data);
	require(MAJOR(number) == DF_TEST_MAJOR && MINOR(number) == i && !strcmp(format, "%s"));
	require(i < ARRAY_SIZE(expected_nodes) && !strcmp(name, expected_nodes[i]));
	if (model->failure == DF_NODE && model->slot == i)
		return ERR_PTR(-ENOSPC);
	model->nodes++;
	return &model_device[i];
}
static void df_destroy_device(const struct class *class, dev_t number)
{
	require(model->nodes && class == &model_class && MAJOR(number) == DF_TEST_MAJOR && MINOR(number) == model->nodes - 1);
	model->nodes--;
}
static struct proc_dir_entry *df_create_proc(const char *name, umode_t mode, struct proc_dir_entry *parent,
	void *read, int (*write)(struct file *, const char *, unsigned long, void *), void *data)
{
	require(!strcmp(name, "df18_io") && !read && write == df_proc_write_locked && !data && !parent);
	require(model->nodes == 9 && !model->proc);
	if (model->failure == DF_PROC)
		return NULL;
	model->proc = true;
	return (struct proc_dir_entry *)&model->proc;
}
static void df_remove_proc(const char *name, struct proc_dir_entry *parent)
{
	require(model->proc && !parent && !strcmp(name, "df18_io"));
	model->proc = false;
}
static int df_dispatch(unsigned int cmd, unsigned long arg, unsigned int minor);
static int df_proc_write(struct file *, const char *, unsigned long, void *);
static int Get_Outif_Id(int plane) { return model->route; }
#include "tve-reference/tve-headers.h"
#define clock_gfx_clockena df_gfx_clock
static void df_gfx_clock(CLOCK_ENA enabled) { require(enabled == 1); model->clocks++; }
static int update_gfx_layer(struct fb_info *info, int enabled, struct cnc_info *driver) { return -EOPNOTSUPP; }

#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#define request_mem_region df_request_memory
#define release_mem_region df_release_memory
#define ioremap df_map
#define iounmap df_unmap
#define cnc_irq_map df_irq_map
#define request_irq df_request_irq
#define free_irq df_free_irq
#define register_chrdev df_register_chrdev
#define unregister_chrdev df_unregister_chrdev
#define class_create df_create_class
#define class_destroy df_destroy_class
#define device_create df_create_device
#define device_destroy df_destroy_device
#define cnc_proc_create df_create_proc
#define cnc_proc_remove df_remove_proc
#define cnc_tve_ioctl df_dispatch
#define cnc_df_gfx_ioctl df_dispatch
#define cnc_df_vid_ioctl df_dispatch
#define cnc_df_outif_ioctl df_dispatch
#include "cnc-df-body.h"
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef request_irq
#undef free_irq
#undef register_chrdev
#undef unregister_chrdev

#undef cnc_tve_ioctl
#include "tve-reference/tve-headers.h"
#include "cnc-tve-state.h"
#include "tve-fixture.h"
#include "cnc-tve-first-dac.h"
void __df_calc_video_position(TVOUT_MODE, TVOUT_MODE, df_output_pos *);
static int cnc1800l_video_transaction_begin(void) { return host2videofw_if ? 0 : -ENODEV; }
static void cnc1800l_video_transaction_end(void) {}
#include "cnc-tve-body.h"
#include "tve-scenarios.h"
#include "cnc-tve-sd-reference.h"
void hd2sd_calc_video_position(TVOUT_MODE, TVOUT_MODE, df_output_pos *);
#define TVE_TEST_HD2SD_SIZE 4096
#define __df_calc_video_position hd2sd_calc_video_position
#define cnc_df_put_u32 hd2sd_put_u32
#define cnc_tve_sd_mode hd2sd_sd_mode
#define cnc_tve_ioctl hd2sd_tve_ioctl
#define cnc_tve_ioctl_active hd2sd_tve_ioctl_active
#include "cnc-tve-hd2sd-body.h"
#undef __df_calc_video_position
#undef cnc_df_put_u32
#undef cnc_tve_sd_mode
#undef cnc_tve_ioctl
#undef cnc_tve_ioctl_active

static int df_dispatch(unsigned int cmd, unsigned long arg, unsigned int minor)
{
	lockdep_assert_held(&cnc_df_control_lock);
	model->dispatches++;
	model->destination = minor;
	if (model->real_tve)
		return model->hd2sd_tve ? hd2sd_tve_ioctl(cmd, arg, minor) : cnc_tve_ioctl(cmd, arg, minor);
	if (READ_ONCE(model->hold_dispatch)) {
		complete(&model->dispatch_held);
		wait_for_completion(&model->dispatch_release);
	}
	if (cmd == CSTVE_IOC_GET_MODE)
		return put_user((u32)outputmode, (u32 __user *)arg);
	return model->callback_error;
}
static int df_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	lockdep_assert_held(&cnc_df_control_lock);
	model->commands++;
	return count;
}

static struct platform_device *tve_fixture_device;
static int df_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	for (unsigned int i = 0; i < 10; i++) {
		struct path parent;
		struct dentry *child;
		char name[64];

		snprintf(name, sizeof(name), "/dev/cnc_df_test_%u", i);
		scoped_with_init_fs() {
			child = start_creating_path(AT_FDCWD, name, &parent, 0);
			if (IS_ERR(child))
				return PTR_ERR(child);
			ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
				S_IFCHR | 0600, MKDEV(DF_TEST_MAJOR, i), NULL);
			end_creating_path(&parent, child);
		}
		if (ret)
			return ret;
	}
	tve_fixture_device = platform_device_register_simple("cnc-tve-kunit", -1, NULL, 0);
	return PTR_ERR_OR_ZERO(tve_fixture_device);
}
static void df_suite_exit(struct kunit_suite *suite)
{
	platform_device_unregister(tve_fixture_device);
}
static void df_cleanup(void *unused)
{
	WRITE_ONCE(model->hold_dispatch, false);
	complete_all(&model->dispatch_release);
	cnc_df_exit();
}
static int df_case_init(struct kunit *test)
{
	unsigned long user;

	outputmode = TVOUT_MODE_720P60;
	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model)
		return -ENOMEM;
	init_completion(&model->dispatch_held);
	init_completion(&model->dispatch_release);
	/* Preserve unrelated interrupt enables/status around startup/teardown. */
	model->memory[0][(DISP_INT_MSK_HOST - DISP_REG_BASE) / 4] = BIT(1) | BIT(3) | BIT(5);
	model->memory[0][(DISP_INT_STA_HOST - DISP_REG_BASE) / 4] = BIT(1) | BIT(3) | BIT(5);
	model->route = 0;
	model->callback_error = -EIO;
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user))
		return -ENOMEM;
	model->user = (void __user *)user;
	return kunit_add_action_or_reset(test, df_cleanup, NULL);
}
static void expect_df_released(struct kunit *test)
{
	KUNIT_EXPECT_FALSE(test, model->irq || model->chrdev || model->class || model->nodes || model->proc || model->invalid);
	KUNIT_EXPECT_FALSE(test, cnc_df_is_ready());
	KUNIT_EXPECT_NULL(test, (void *)disp_base);
	KUNIT_EXPECT_NULL(test, (void *)tve0_base);
	KUNIT_EXPECT_NULL(test, (void *)tve1_base);
	for (unsigned int i = 0; i < 3; i++)
		KUNIT_EXPECT_FALSE(test, model->claimed[i] || model->mapped[i]);
}
static void close_df_file(void *file) { filp_close(file, NULL); flush_delayed_fput(); }
static struct file *df_file(struct kunit *test, unsigned int minor)
{
	struct file *file;
	char path[64];

	snprintf(path, sizeof(path), "/dev/cnc_df_test_%u", minor);
	scoped_with_init_fs()
		file = filp_open(path, O_RDWR, 0);
	if (!IS_ERR(file) && kunit_add_action_or_reset(test, close_df_file, file))
		return ERR_PTR(-ENOMEM);
	return file;
}

static void display_ready_after_resources_and_exact_nine_sdk_nodes(struct kunit *test)
{
	model->early_irq = true;
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	KUNIT_EXPECT_TRUE(test, cnc_df_is_ready());
	KUNIT_EXPECT_EQ(test, model->nodes, 9U);
	KUNIT_EXPECT_EQ(test, DF_Read(DISP_INT_MSK_HOST), (u32)(BIT(1) | BIT(3) | BIT(5)));
	KUNIT_EXPECT_EQ(test, DF_Read(DISP_INT_STA_HOST), 0U);
	/* A repeat init must not take down resources already owned by this one. */
	KUNIT_EXPECT_EQ(test, cnc_df_init(), -EBUSY);
	KUNIT_EXPECT_TRUE(test, cnc_df_is_ready());
	cnc_df_exit();
	expect_df_released(test);
	KUNIT_EXPECT_EQ(test, model->memory[0][(DISP_INT_MSK_HOST - DISP_REG_BASE) / 4], 0U);
	cnc_df_exit();
	expect_df_released(test);
}

static void every_display_mapping_failure_is_retryable_without_foreign_release(struct kunit *test)
{
	for (unsigned int fail = DF_CLAIM; fail <= DF_MAP; fail++) {
		for (unsigned int i = 0; i < 3; i++) {
			model->failure = fail;
			model->slot = i;
			KUNIT_EXPECT_EQ(test, cnc_df_init(), fail == DF_CLAIM ? -EBUSY : -ENOMEM);
			expect_df_released(test);
			model->failure = DF_OK;
			KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
			cnc_df_exit();
			expect_df_released(test);
		}
	}
}
static void each_display_registration_failure_unwinds_and_allows_retry(struct kunit *test)
{
	static const struct { enum df_failure stage; int error; } failures[] = {
		{ DF_IRQ_MAP, -ENXIO }, { DF_IRQ_REQUEST, -EBUSY },
		{ DF_CHRDEV, -EEXIST }, { DF_CLASS, -EEXIST }, { DF_PROC, -ENOMEM },
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(failures); i++) {
		model->failure = failures[i].stage;
		KUNIT_EXPECT_EQ(test, cnc_df_init(), failures[i].error);
		expect_df_released(test);
		model->failure = DF_OK;
		KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
		cnc_df_exit();
		expect_df_released(test);
	}
	for (unsigned int i = 0; i < 9; i++) {
		model->failure = DF_NODE;
		model->slot = i;
		KUNIT_EXPECT_EQ(test, cnc_df_init(), -ENOSPC);
		expect_df_released(test);
		model->failure = DF_OK;
		KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
		cnc_df_exit();
		expect_df_released(test);
	}
}
static void character_minors_errors_and_live_mode_survive_repeated_open(struct kunit *test)
{
	struct file *files[9], *invalid, *duplicate;
	u32 value;
	struct inode fake = { .i_rdev = MKDEV(DF_TEST_MAJOR, 255) };
	struct file unused = {};

	KUNIT_EXPECT_EQ(test, cnc_df_open(&fake, &unused), -ENODEV);
	KUNIT_EXPECT_EQ(test, cnc_df_ioctl(&fake, &unused, 0, 0), -ENODEV);
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	for (unsigned int i = 0; i < 9; i++) {
		files[i] = df_file(test, i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(files[i]));
		KUNIT_EXPECT_EQ(test, files[i]->f_op->unlocked_ioctl(files[i], 0, 0), (long)-EIO);
		KUNIT_EXPECT_EQ(test, model->destination, i);
	}
	invalid = df_file(test, 9);
	KUNIT_ASSERT_TRUE(test, IS_ERR(invalid));
	KUNIT_EXPECT_EQ(test, PTR_ERR(invalid), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, files[6]->f_op->unlocked_ioctl(files[6], CSTVE_IOC_GET_MODE, 1), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, files[6]->f_op->unlocked_ioctl(files[6], CSTVE_IOC_GET_MODE, (unsigned long)model->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, model->user, 4), 0UL);
	KUNIT_EXPECT_EQ(test, value, (u32)outputmode);
	df_dev[6].tve_format = TVOUT_MODE_1080P60;
	duplicate = df_file(test, 6);
	KUNIT_ASSERT_FALSE(test, IS_ERR(duplicate));
	KUNIT_EXPECT_EQ(test, df_dev[6].tve_format, (TVOUT_MODE)TVOUT_MODE_1080P60);
	KUNIT_EXPECT_EQ(test, df_proc_write_locked(NULL, "", 0, NULL), 0);
	cnc_df_exit();
	KUNIT_EXPECT_EQ(test, files[6]->f_op->unlocked_ioctl(files[6], 0, 0), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, df_proc_write_locked(NULL, "", 1, NULL), -ENODEV);
	expect_df_released(test);
}

struct df_waiter { wait_queue_entry_t entry; unsigned int wakes; };
static int count_df_wakeup(struct wait_queue_entry *entry, unsigned int mode, int sync, void *key)
{
	struct df_waiter *waiter = container_of(entry, struct df_waiter, entry);

	waiter->wakes++;
	return 1;
}
struct df_waiters { struct df_waiter waits[2]; unsigned int registered; };
static void remove_df_waiters(void *argument)
{
	struct df_waiters *probe = argument;

	for (unsigned int i = 0; i < probe->registered; i++)
		remove_wait_queue(&cncdf_1800_vblank_int[i].wait, &probe->waits[i].entry);
}
static void vblank_snapshot_preserves_new_status_and_binding_keeps_waiters(struct kunit *test)
{
	struct df_waiters *probe = kunit_kzalloc(test, sizeof(*probe), GFP_KERNEL);
	struct fb_info *info = kunit_kzalloc(test, sizeof(*info), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, probe);
	KUNIT_ASSERT_NOT_NULL(test, info);
	KUNIT_EXPECT_EQ(test, cncfb_hw_init(info, 0, NULL), -ENODEV);
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, remove_df_waiters, probe), 0);
	for (unsigned int i = 0; i < 2; i++) {
		init_waitqueue_func_entry(&probe->waits[i].entry, count_df_wakeup);
		add_wait_queue(&cncdf_1800_vblank_int[i].wait, &probe->waits[i].entry);
		probe->registered++;
		WRITE_ONCE(cncdf_1800_vblank_int[i].is_display, 1);
		info->node = i;
		KUNIT_EXPECT_EQ(test, cncfb_hw_init(info, 0, NULL), 0);
		KUNIT_EXPECT_TRUE(test, waitqueue_active(&cncdf_1800_vblank_int[i].wait));
		KUNIT_EXPECT_EQ(test, cncdf_1800_vblank_int[i].is_display, 1);
	}
	KUNIT_EXPECT_EQ(test, cnc_outif0_irq(1007, NULL), (irqreturn_t)IRQ_NONE);
	for (unsigned int i = 0; i < 2; i++)
		KUNIT_EXPECT_EQ(test, probe->waits[i].wakes, 0U);
	/* A new VSYNC arrives after the handler samples an unrelated DF event. */
	model->memory[0][(DISP_INT_STA_HOST - DISP_REG_BASE) / 4] = BIT(1);
	model->inject_vblank = true;
	KUNIT_EXPECT_EQ(test, cnc_outif0_irq(1007, NULL), (irqreturn_t)IRQ_HANDLED);
	KUNIT_EXPECT_EQ(test, DF_Read(DISP_INT_STA_HOST), (u32)BIT(3));
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_EXPECT_EQ(test, probe->waits[i].wakes, 0U);
		KUNIT_EXPECT_EQ(test, cncdf_1800_vblank_int[i].is_display, 1);
	}
	KUNIT_EXPECT_EQ(test, cnc_outif0_irq(1007, NULL), (irqreturn_t)IRQ_HANDLED);
	KUNIT_EXPECT_EQ(test, DF_Read(DISP_INT_STA_HOST), 0U);
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_EXPECT_EQ(test, probe->waits[i].wakes, 1U);
		KUNIT_EXPECT_EQ(test, cncdf_1800_vblank_int[i].is_display, 0);
	}
	model->route = -1;
	KUNIT_EXPECT_EQ(test, cncfb_hw_waitforvsync(info), -EINVAL);
	model->route = 2;
	KUNIT_EXPECT_EQ(test, cncfb_hw_waitforvsync(info), -EINVAL);
	info->node = 4;
	KUNIT_EXPECT_EQ(test, cncfb_hw_init(info, 0, NULL), -EINVAL);
	KUNIT_EXPECT_EQ(test, cncfb_hw_waitforvsync(info), -EINVAL);
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

struct df_worker {
	struct task_struct *task;
	struct file *file;
	unsigned int operation;
	struct completion entered, done;
	long result;
};
static int df_run_worker(void *argument)
{
	struct df_worker *worker = argument;

	allow_signal(SIGUSR1);
	complete(&worker->entered);
	if (worker->operation == 1) {
		cnc_df_exit();
		worker->result = 0;
	} else if (worker->operation == 2) {
		worker->result = wait_event_interruptible(cncdf_1800_vblank_int[0].wait,
			!READ_ONCE(cncdf_1800_vblank_int[0].is_display));
	} else {
		worker->result = worker->file->f_op->unlocked_ioctl(worker->file, 0, 0);
	}
	complete(&worker->done);
	return 0;
}
static void df_stop_worker(void *argument)
{
	struct df_worker *worker = argument;

	WRITE_ONCE(model->hold_dispatch, false);
	complete_all(&model->dispatch_release);
	WRITE_ONCE(cncdf_1800_vblank_int[0].is_display, 0);
	wake_up_all(&cncdf_1800_vblank_int[0].wait);
	kthread_stop(worker->task);
	put_task_struct(worker->task);
}
static void df_start_worker(struct kunit *test, struct df_worker *worker, struct file *file, unsigned int operation)
{
	worker->file = file;
	worker->operation = operation;
	init_completion(&worker->entered);
	init_completion(&worker->done);
	worker->task = kthread_create(df_run_worker, worker, "cnc-df-test");
	KUNIT_ASSERT_FALSE(test, IS_ERR(worker->task));
	get_task_struct(worker->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, df_stop_worker, worker), 0);
	wake_up_process(worker->task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
}
static void teardown_waits_for_an_inflight_character_control(struct kunit *test)
{
	struct file *file;
	struct df_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	file = df_file(test, 6);
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	WRITE_ONCE(model->hold_dispatch, true);
	df_start_worker(test, &workers[0], file, 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->dispatch_held, HZ), 0UL);
	df_start_worker(test, &workers[1], NULL, 1);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	KUNIT_EXPECT_TRUE(test, model->mapped[0] && model->irq);
	WRITE_ONCE(model->hold_dispatch, false);
	complete(&model->dispatch_release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, (long)-EIO);
	expect_df_released(test);
}
static void interrupted_control_lock_returns_without_calling_the_backend(struct kunit *test)
{
	unsigned long completed;
	struct df_worker *worker = kunit_kzalloc(test, sizeof(*worker), GFP_KERNEL);
	struct file *file;

	KUNIT_ASSERT_NOT_NULL(test, worker);
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	file = df_file(test, 6);
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	mutex_lock(&cnc_df_control_lock);
	df_start_worker(test, worker, file, 0);
	send_sig(SIGUSR1, worker->task, 1);
	completed = wait_for_completion_timeout(&worker->done, HZ);
	/* Always release the lock before an assertion can abort the case. */
	mutex_unlock(&cnc_df_control_lock);
	KUNIT_ASSERT_NE(test, completed, 0UL);
	KUNIT_EXPECT_EQ(test, worker->result, (long)-ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, model->dispatches, 0U);
}
static void armed_vblank_wakes_a_real_waiter_on_irq_and_on_teardown(struct kunit *test)
{
	struct df_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);
	struct fb_info *info = kunit_kzalloc(test, sizeof(*info), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	KUNIT_ASSERT_NOT_NULL(test, info);
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	KUNIT_ASSERT_EQ(test, cncfb_hw_waitforvsync(info), 0);
	df_start_worker(test, &workers[0], NULL, 2);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[0].done, 1), 0UL);
	model->memory[0][(DISP_INT_STA_HOST - DISP_REG_BASE) / 4] |= BIT(3);
	KUNIT_EXPECT_EQ(test, cnc_outif0_irq(1007, NULL), (irqreturn_t)IRQ_HANDLED);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 0L);
	KUNIT_ASSERT_EQ(test, cncfb_hw_waitforvsync(info), 0);
	df_start_worker(test, &workers[1], NULL, 2);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	cnc_df_exit();
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[1].result, 0L);
	expect_df_released(test);
}

static struct file *tve_files[2];
static int tve_vfs_invoke(unsigned int command, unsigned long argument, unsigned int minor)
{
	return tve_files[minor - DF_MINOR_TVE0]->f_op->unlocked_ioctl(tve_files[minor - DF_MINOR_TVE0], command, argument);
}
static void begin_real_tve(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_df_init(), 0);
	tve_files[0] = df_file(test, 6);
	tve_files[1] = df_file(test, 7);
	KUNIT_ASSERT_FALSE(test, IS_ERR(tve_files[0]));
	KUNIT_ASSERT_FALSE(test, IS_ERR(tve_files[1]));
	model->real_tve = true;
}

static void arm_sdk_tve_snapshots_match_except_explicit_bounds_geometry_and_pinmux_barrier(struct kunit *test)
{
	struct tve_snapshot *expected = kunit_kmalloc(test, sizeof(*expected), GFP_KERNEL);
	unsigned int compatible = 0, corrected = 0, bounds = 0, geometry = 0, reordered = 0;
	const size_t legacy_offset = offsetof(_HOST_FW_IF_t, video_display_layer) +
		2 * sizeof(_HOST_VIDEO_LAYER_INFO_t) + offsetof(_HOST_VIDEO_LAYER_INFO_t, LayerPosition);

	KUNIT_ASSERT_NOT_NULL(test, expected);
	KUNIT_ASSERT_EQ(test, ARRAY_SIZE(tve_state.host.video_display_layer), 2U);
	KUNIT_ASSERT_LE(test, legacy_offset + sizeof(_VIDEO_RECT_t), sizeof(tve_state.host));
	begin_real_tve(test);
	for (unsigned int id = 0; id < TVE_CASES; id++) {
		const struct firmware *oracle;
		unsigned int output = tve_case_output(id), mode = id < TVE_MODE_CASES ? id % TVE_MODES : TVOUT_MODE_720P60;
		bool setting_mode = id < TVE_MODE_CASES || id >= TVE_MODE_CASES + TVE_PICTURE_CASES;
		bool bad_geometry = setting_mode && (mode == TVOUT_RGB_800X480_60FPS || mode == TVOUT_RGB_1440X900_60FPS);
		bool pinmux_first = setting_mode && id >= TVE_MODES * 2;
		char name[64];
		int ret;

		snprintf(name, sizeof(name), "cnc-tve/%03u.bin", id);
		KUNIT_ASSERT_EQ(test, request_firmware(&oracle, name, &tve_fixture_device->dev), 0);
		KUNIT_ASSERT_EQ(test, oracle->size, sizeof(*expected));
		memcpy(expected, oracle->data, sizeof(*expected));
		release_firmware(oracle);
		KUNIT_ASSERT_EQ(test, expected->magic, (u32)TVE_MAGIC);
		KUNIT_ASSERT_EQ(test, expected->id, id);
		KUNIT_ASSERT_EQ(test, expected->host_size, (u32)sizeof(_HOST_FW_IF_t));
		if (pinmux_first) {
			/* Preserve the independent ARM snapshot except for the explicit
			 * failure barrier: select pins before the first DF update pulse.
			 */
			KUNIT_ASSERT_EQ(test, expected->trace[0].kind, (u32)T_UPDATE_START);
			KUNIT_ASSERT_EQ(test, expected->trace[1].kind, (u32)T_UPDATE_END);
			KUNIT_ASSERT_EQ(test, expected->trace[2].kind, (u32)T_PINMUX);
			struct tve_event pin = expected->trace[2];
			expected->trace[2] = expected->trace[1]; expected->trace[1] = expected->trace[0]; expected->trace[0] = pin;
			reordered++;
		}
		if (setting_mode && !output) {
			_VIDEO_RECT_t overwritten;

			memcpy(&overwritten, (u8 *)&expected->host + legacy_offset, sizeof(overwritten));
			KUNIT_EXPECT_EQ(test, overwritten.x_start, (unsigned short)0);
			KUNIT_EXPECT_EQ(test, overwritten.y_start, (unsigned short)0);
			KUNIT_EXPECT_NE(test, overwritten.x_end, (unsigned short)0xa5a5);
			KUNIT_EXPECT_NE(test, overwritten.y_end, (unsigned short)0xa5a5);
			/* The original third record overwrites unrelated fields inside the
			 * complete interface object. Only this explicit correction is applied.
			 */
			memset((u8 *)&expected->host + legacy_offset, 0xa5, sizeof(overwritten));
			bounds++;
		}
		if (bad_geometry) {
			unsigned short width = mode == TVOUT_RGB_800X480_60FPS ? 800 : 1440;
			unsigned short height = mode == TVOUT_RGB_800X480_60FPS ? 480 : 900;

			for (unsigned int i = 0; i < 2; i++) {
				if (expected->bindings.vid_output[i] != output)
					continue;
				KUNIT_EXPECT_EQ(test, expected->host.video_display_layer[i].LayerPosition.x_end, height);
				KUNIT_EXPECT_EQ(test, expected->host.video_display_layer[i].LayerPosition.y_end, width);
				expected->host.video_display_layer[i].LayerPosition.x_end = width;
				expected->host.video_display_layer[i].LayerPosition.y_end = height;
				expected->published[i] = expected->host.video_display_layer[i].LayerPosition;
			}
			geometry++;
		}
		tve_prepare(id);
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, tve_state.values, sizeof(tve_state.values)), 0UL);
		ret = tve_run(id, model->user, tve_vfs_invoke);
		KUNIT_ASSERT_EQ(test, copy_from_user(tve_state.values, model->user, sizeof(tve_state.values)), 0UL);
		tve_complete(ret);
		KUNIT_EXPECT_EQ_MSG(test, ret, 0, "TVE vector %u", id);
		KUNIT_EXPECT_MEMEQ_MSG(test, &tve_state, expected, sizeof(tve_state), "TVE vector %u", id);
		if ((setting_mode && !output) || bad_geometry || pinmux_first) corrected++;
		else compatible++;
	}
	KUNIT_EXPECT_EQ(test, compatible, 539U);
	KUNIT_EXPECT_EQ(test, corrected, 93U);
	KUNIT_EXPECT_EQ(test, bounds, 60U);
	KUNIT_EXPECT_EQ(test, geometry, 8U);
	KUNIT_EXPECT_EQ(test, reordered, 62U);
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

static void invalid_tve_arguments_never_mutate_the_mode_bindings_or_hardware(struct kunit *test)
{
	static const struct { unsigned int command; unsigned long argument; } invalid[] = {
		{ CSTVE_IOC_SET_MODE, 29 }, { CSTVE_IOC_SET_MODE, ULONG_MAX },
		{ CSTVE_IOC_BIND_GFX, 2 }, { CSTVE_IOC_BIND_GFX, ULONG_MAX },
		{ CSTVE_IOC_BIND_VID, 3 }, { CSTVE_IOC_BIND_VID, ULONG_MAX },
		{ CSTVE_IOC_SET_OUTPUT, 3 }, { CSTVE_IOC_SET_OUTPUT, ULONG_MAX },
		{ CSTVE_IOC_SET_COMP_CHAN, 2 }, { CSDF_IOC_DISP_HD2SD_ENABLE, 2 },
	};
	struct tve_snapshot *before = kunit_kmalloc(test, sizeof(*before), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, before);
	begin_real_tve(test);
	for (unsigned int output = 0; output < 2; output++) {
		for (unsigned int i = 0; i < ARRAY_SIZE(invalid); i++) {
			tve_prepare(0);
			tve_complete(0);
			memcpy(before, &tve_state, sizeof(*before));
			KUNIT_EXPECT_EQ(test, tve_vfs_invoke(invalid[i].command, invalid[i].argument, 6 + output), -EINVAL);
			tve_complete(0);
			KUNIT_EXPECT_MEMEQ(test, before, &tve_state, sizeof(*before));
		}
		tve_prepare(0);
		host2videofw_if = NULL;
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, TVOUT_MODE_1080P60, 6 + output), -ENODEV);
		KUNIT_EXPECT_EQ(test, tve_state.events, 0U);
		KUNIT_EXPECT_EQ(test, df_dev[6 + output].tve_format, (TVOUT_MODE)TVOUT_MODE_720P60);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(0xdeadbeefU, 0, 6 + output), -ENOTTY);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSDF_IOC_DISP_HD2SD_ENABLE, 1, 6 + output), -EOPNOTSUPP);
		KUNIT_EXPECT_EQ(test, __Is_hd2sd, 0);
		KUNIT_EXPECT_EQ(test, cnc_tve_ioctl(CSTVE_IOC_ENABLE, 0, 9), -EINVAL);
	}
}

static void actual_tve_getters_report_real_usercopy_faults_and_binding_roundtrips(struct kunit *test)
{
	static const unsigned int getters[] = { CSTVE_IOC_GET_MODE, CSTVE_IOC_GET_WHILE_LEVEL,
		CSTVE_IOC_GET_BLACK_LEVEL, CSTVE_IOC_GET_SATURATION_LEVEL, CSDF_IOC_GET_BRIGHTNESS,
		CSDF_IOC_GET_SATURATION, CSDF_IOC_GET_CONTRAST, CSDF_IOC_GET_INIT_OUTPUTMODE,
		CSDF_IOC_GET_IDCS_DDR_DIV_VAL, CSTVE_IOC_GET_BIND_INF };
	DF_OUTPUT_CONFIG_t bindings;
	u8 unaligned[8];
	u32 value;

	begin_real_tve(test);
	tve_prepare(0);
	for (unsigned int output = 0; output < 2; output++) {
		for (unsigned int i = 0; i < ARRAY_SIZE(getters); i++)
			KUNIT_EXPECT_EQ(test, tve_vfs_invoke(getters[i], 1, 6 + output), -EFAULT);
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_BIND_GFX, output, 6 + output), 0);
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_BIND_VID, output, 6 + output), 0);
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_OUTPUT, DF_OUTPUT_VGA, 6 + output), 0);
	}
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_BIND_VID, 2, 7), 0);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_BIND_INF, (unsigned long)model->user, 6), 0);
	KUNIT_ASSERT_EQ(test, copy_from_user(&bindings, model->user, sizeof(bindings)), 0UL);
	KUNIT_EXPECT_EQ(test, bindings.gfx_output[0], 0);
	KUNIT_EXPECT_EQ(test, bindings.gfx_output[1], 1);
	KUNIT_EXPECT_EQ(test, bindings.vid_output[2], 1);
	KUNIT_EXPECT_EQ(test, bindings.output_mode[1], (DF_OUTPUT_MODE)DF_OUTPUT_VGA);
	memset(unaligned, 0x6b, sizeof(unaligned));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, unaligned, sizeof(unaligned)), 0UL);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user + 1, 6), 0);
	KUNIT_ASSERT_EQ(test, copy_from_user(unaligned, model->user, sizeof(unaligned)), 0UL);
	memcpy(&value, unaligned + 1, sizeof(value));
	KUNIT_EXPECT_EQ(test, value, (u32)TVOUT_MODE_720P60);
	KUNIT_EXPECT_EQ(test, unaligned[0], (u8)0x6b);
	KUNIT_EXPECT_EQ(test, unaligned[5], (u8)0x6b);
}

static void actual_tve_enable_disable_and_component_controls_keep_the_sdk_sequence(struct kunit *test)
{
	begin_real_tve(test);
	tve_prepare(0);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_ENABLE, 0, 6), 0);
	KUNIT_ASSERT_EQ(test, tve_state.events, 5U);
	KUNIT_EXPECT_EQ(test, tve_state.trace[0].kind, (u32)T_TMS);
	KUNIT_EXPECT_EQ(test, tve_state.trace[0].a, 1U);
	KUNIT_EXPECT_EQ(test, tve_state.trace[1].kind, (u32)T_DELAY_MS);
	KUNIT_EXPECT_EQ(test, tve_state.trace[1].a, 10U);
	KUNIT_EXPECT_EQ(test, tve_state.trace[2].kind, (u32)T_RESET);
	KUNIT_EXPECT_EQ(test, tve_state.trace[2].a, (u32)_do_reset);
	KUNIT_EXPECT_EQ(test, tve_state.trace[3].a, 30U);
	KUNIT_EXPECT_EQ(test, tve_state.trace[4].a, (u32)_do_set);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_DISABLE, 0, 6), 0);
	KUNIT_EXPECT_EQ(test, tve_state.trace[5].kind, (u32)T_TMS);
	KUNIT_EXPECT_EQ(test, tve_state.trace[5].a, 0U);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_COMP_CHAN, CSVOUT_COMP_YVU, 6), 0);
	KUNIT_EXPECT_EQ(test, tve_state.tve[1][4], 8U);
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_COMP_CHAN, CSVOUT_COMP_RGB, 6), 0);
	KUNIT_EXPECT_EQ(test, tve_state.tve[1][4], 0U);
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSDF_IOC_DISP_HD2SD_ENABLE, 0, 6), 0);
	KUNIT_EXPECT_EQ(test, __Is_hd2sd, 0);
}

static void rejected_pinmux_mode_keeps_display_state_and_stops_after_the_pinmux_call(struct kunit *test)
{
	static const int errors[] = {-EBUSY, -EIO, -ENODEV, -EPROBE_DEFER};
	struct tve_snapshot *before = kunit_kmalloc(test, sizeof(*before), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, before);
	begin_real_tve(test);
	for (unsigned int output = 0; output < 2; output++) {
	 for (unsigned int first = 0; first < 2; first++) {
	  for (unsigned int rgb = 0; rgb < 2; rgb++) {
	   for (unsigned int e = 0; e < ARRAY_SIZE(errors); e++) {
		tve_prepare(0); __Is_first = first;
		tve_complete(0); memcpy(before, &tve_state, sizeof(*before));
		tve_pinmux_error = errors[e];
		unsigned int mode = rgb ? TVOUT_RGB_640X480_60FPS : TVOUT_MODE_1080P60;
		int ret = tve_vfs_invoke(CSTVE_IOC_SET_MODE, mode, DF_MINOR_TVE0 + output);
		KUNIT_EXPECT_EQ(test, ret, errors[e]);
		tve_complete(ret);
		before->result = errors[e]; before->events = 1;
		before->trace[0] = (struct tve_event){T_PINMUX, rgb ? _dac1_disp0_rgb : _dac1_tve0_ypbpr, 0, 0};
		KUNIT_EXPECT_MEMEQ(test, &tve_state, before, sizeof(*before));
	   }
	  }
	 }
	}
	tve_pinmux_error = 0;
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, TVOUT_MODE_1080P60, 6), 0);
}

static void rejected_component_pinmux_does_not_change_tve_registers(struct kunit *test)
{
	begin_real_tve(test);
	for (unsigned int output = 0; output < 2; output++) {
	 for (unsigned int component = 0; component < 2; component++) {
		tve_prepare(0); tve_state.tve[1][4] = 0xac;
		tve_pinmux_error = -EIO;
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_COMP_CHAN, component, 6 + output), -EIO);
		KUNIT_EXPECT_EQ(test, tve_state.tve[1][4], 0xacU);
		KUNIT_EXPECT_EQ(test, tve_state.events, 1U);
	 }
	}
	tve_pinmux_error = 0;
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_COMP_CHAN, CSVOUT_COMP_YVU, 6), 0);
}

static void clock_preflight_errors_leave_modes_and_all_hardware_untouched(struct kunit *test)
{
	struct tve_snapshot *before = kunit_kmalloc(test, sizeof(*before), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, before);
	begin_real_tve(test);
	for (unsigned int output = 0; output < 2; output++) {
	 for (unsigned int mode = 0; mode < TVE_MODES; mode++) {
		tve_prepare(0);
		tve_complete(0);
		memcpy(before, &tve_state, sizeof(*before));
		tve_clock_check_error = -EINVAL;
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, mode, 6 + output), -EINVAL);
		tve_complete(0);
		KUNIT_EXPECT_MEMEQ(test, &tve_state, before, sizeof(*before));
	 }
	}
}

static void clock_failures_stop_publication_invalidate_get_mode_and_allow_retry(struct kunit *test)
{
	static const int errors[] = { -EIO, -ENODEV };
	unsigned int vectors = 0;

	begin_real_tve(test);
	for (unsigned int output = 0; output < 2; output++) {
	 for (unsigned int first = 0; first < 2; first++) {
	  for (unsigned int rgb = 0; rgb < 2; rgb++) {
	   for (unsigned int stage = 0; stage < 2; stage++) {
	    for (unsigned int e = 0; e < ARRAY_SIZE(errors); e++) {
		unsigned int mode = rgb ? TVOUT_RGB_800X600_60FPS : TVOUT_MODE_1080P60;
		u32 value = 0xdeadbeef;
		bool published = false;

		tve_prepare(0); __Is_first = first;
		tve_clock_error_output = output;
		if (stage) tve_hdmi_clock_error = errors[e];
		else tve_disp_clock_error = errors[e];
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, mode, 6 + output), errors[e]);
		KUNIT_ASSERT_GT(test, tve_state.events, 0U);
		KUNIT_EXPECT_EQ(test, tve_state.trace[tve_state.events - 1].kind,
			(u32)(stage ? T_HDMI_CLOCK : T_DISP_CLOCK));
		for (unsigned int i = 0; i < tve_state.events; i++) {
			struct tve_event *event = &tve_state.trace[i];
			if (event->kind == T_OUT_FORMAT || event->kind == T_TVE_WRITE ||
			    (event->kind == T_VIDEO_WRITE && event->a == 0x39)) published = true;
		}
		KUNIT_EXPECT_FALSE(test, published);
		KUNIT_EXPECT_EQ(test, df_dev[6 + output].tve_format, (TVOUT_MODE)TVOUT_MODE_720P60);
		KUNIT_EXPECT_EQ(test, outputmode, -1);
		KUNIT_EXPECT_EQ(test, __Is_TV, 1);
		KUNIT_EXPECT_EQ(test, __Is_first, (int)first);
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &value, sizeof(value)), 0UL);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 6 + output), -EIO);
		KUNIT_ASSERT_EQ(test, copy_from_user(&value, model->user, sizeof(value)), 0UL);
		KUNIT_EXPECT_EQ(test, value, 0xdeadbeefU);
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSDF_IOC_GET_INIT_OUTPUTMODE, (unsigned long)model->user, 6 + output), 0);
		KUNIT_ASSERT_EQ(test, copy_from_user(&value, model->user, sizeof(value)), 0UL);
		KUNIT_EXPECT_EQ(test, value, ~0U);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 6 + (output ^ 1)), 0);
		/* A different request must program both clocks and publish its own
		 * geometry, rather than treating partial previous writes as success.
		 */
		tve_disp_clock_error = tve_hdmi_clock_error = 0;
		tve_state.events = 0;
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, TVOUT_MODE_480P, 6 + output), 0);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 6 + output), 0);
		KUNIT_ASSERT_EQ(test, copy_from_user(&value, model->user, sizeof(value)), 0UL);
		KUNIT_EXPECT_EQ(test, value, (u32)TVOUT_MODE_480P);
		KUNIT_EXPECT_EQ(test, __Is_first, 0);
		KUNIT_EXPECT_EQ(test, outputmode, -1);
		KUNIT_EXPECT_EQ(test, tve_state.published[output].x_end, (u16)720);
		KUNIT_EXPECT_EQ(test, tve_state.published[output].y_end, (u16)480);
		KUNIT_EXPECT_FALSE(test, tve_state.invalid);
		vectors++;
	    }
	   }
	  }
	 }
	}
	kunit_info(test, "TVE clock failure/retry vectors: %u\n", vectors);
}

static void clock_hd2sd_enable_commits_only_after_its_secondary_clock_succeeds(struct kunit *test)
{
	unsigned int vector = 0;

	begin_real_tve(test); model->hd2sd_tve = true;
	for (unsigned int mode = 0; mode < TVE_MODES; mode++) {
		tve_prepare(0); df_dev[6].tve_format = mode;
		tve_clock_error_output = 1; tve_disp_clock_error = -EIO;
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSDF_IOC_DISP_HD2SD_ENABLE, 1, 6), -EIO);
		KUNIT_EXPECT_EQ(test, tve_state.events, 1U);
		KUNIT_EXPECT_EQ(test, tve_state.trace[0].kind, (u32)T_DISP_CLOCK);
		KUNIT_EXPECT_EQ(test, __Is_hd2sd, 0);
		KUNIT_EXPECT_EQ(test, df_dev[7].tve_format, (TVOUT_MODE)TVOUT_MODE_720P60);
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 7), -EIO);
		tve_disp_clock_error = 0;
		KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSDF_IOC_DISP_HD2SD_ENABLE, 1, 6), 0);
		KUNIT_EXPECT_EQ(test, __Is_hd2sd, 1);
		KUNIT_EXPECT_EQ(test, df_dev[7].tve_format, sdk_hd2sd_mode(mode));
		KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 7), 0);
		vector++;
	}
	kunit_info(test, "TVE synthetic-buffer HD2SD enable vectors: %u\n", vector);
}

static void clock_hd2sd_mode_failure_retains_completed_primary_and_retries_secondary(struct kunit *test)
{
	begin_real_tve(test); model->hd2sd_tve = true;
	tve_prepare(0); __Is_hd2sd = 1;
	tve_clock_error_output = 1; tve_disp_clock_error = -EIO;
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, TVOUT_MODE_1080P60, 6), -EIO);
	KUNIT_EXPECT_EQ(test, df_dev[6].tve_format, (TVOUT_MODE)TVOUT_MODE_1080P60);
	KUNIT_EXPECT_EQ(test, df_dev[7].tve_format, (TVOUT_MODE)TVOUT_MODE_720P60);
	KUNIT_EXPECT_EQ(test, tve_state.trace[tve_state.events - 1].kind, (u32)T_DISP_CLOCK);
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 6), 0);
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 7), -EIO);
	tve_disp_clock_error = 0;
	KUNIT_ASSERT_EQ(test, tve_vfs_invoke(CSTVE_IOC_SET_MODE, TVOUT_MODE_1080P60, 6), 0);
	KUNIT_EXPECT_EQ(test, df_dev[7].tve_format, (TVOUT_MODE)TVOUT_MODE_480I);
	KUNIT_EXPECT_EQ(test, tve_vfs_invoke(CSTVE_IOC_GET_MODE, (unsigned long)model->user, 7), 0);
}

#if CNC_TVE_POWER_CHECKED
static void tve_output_errors_reach_vfs_and_preserve_the_published_mode(struct kunit *test)
{
 static const int errors[]={-EIO,-ENODEV,-EBUSY,-EPROBE_DEFER};
 struct tve_snapshot *before=kunit_kmalloc(test,sizeof(*before),GFP_KERNEL);unsigned int vectors=0;
 KUNIT_ASSERT_NOT_NULL(test,before);begin_real_tve(test);
 for(unsigned int output=0;output<2;output++)for(unsigned int enabled=0;enabled<2;enabled++)for(unsigned int e=0;e<ARRAY_SIZE(errors);e++) {
  tve_prepare(0);tve_complete(0);memcpy(before,&tve_state,sizeof(*before));
  tve_power_error=errors[e];
  KUNIT_ASSERT_EQ(test,tve_vfs_invoke(enabled?CSTVE_IOC_ENABLE:CSTVE_IOC_DISABLE,0,6+output),errors[e]);
  KUNIT_EXPECT_EQ(test,tve_power_calls,1U);KUNIT_EXPECT_MEMEQ(test,&tve_state,before,sizeof(*before));
  tve_power_error=0;KUNIT_ASSERT_EQ(test,tve_vfs_invoke(enabled?CSTVE_IOC_ENABLE:CSTVE_IOC_DISABLE,0,6+output),0);
  KUNIT_EXPECT_EQ(test,df_dev[6+output].tve_format,(TVOUT_MODE)TVOUT_MODE_720P60);vectors++;
 }
 KUNIT_EXPECT_EQ(test,vectors,16U);
}
static void first_mode_analog_dac_prefix_stops_at_the_first_failure(struct kunit *test)
{
 for(unsigned int variant=0;variant<4;variant++) {
  tve_prepare(0);tve_dac_error=-EIO;
  KUNIT_EXPECT_EQ(test,tve_first_dac[variant](),variant?-EIO:0);
  KUNIT_EXPECT_EQ(test,tve_dac_calls,variant?1U:0U);KUNIT_EXPECT_EQ(test,tve_state.events,0U);
  tve_dac_error=0;tve_dac_calls=0;
  KUNIT_EXPECT_EQ(test,tve_first_dac[variant](),0);
  KUNIT_EXPECT_EQ(test,tve_dac_calls,(variant==3)?2U:(variant?1U:0U));
 }
}

#endif

static struct kunit_case df_cases[] = {
#if CNC_TVE_POWER_CHECKED
	KUNIT_CASE(tve_output_errors_reach_vfs_and_preserve_the_published_mode),
	KUNIT_CASE(first_mode_analog_dac_prefix_stops_at_the_first_failure),
#endif
	KUNIT_CASE(clock_preflight_errors_leave_modes_and_all_hardware_untouched),
	KUNIT_CASE(clock_failures_stop_publication_invalidate_get_mode_and_allow_retry),
	KUNIT_CASE(clock_hd2sd_enable_commits_only_after_its_secondary_clock_succeeds),
	KUNIT_CASE(clock_hd2sd_mode_failure_retains_completed_primary_and_retries_secondary),
	KUNIT_CASE(rejected_pinmux_mode_keeps_display_state_and_stops_after_the_pinmux_call),
	KUNIT_CASE(rejected_component_pinmux_does_not_change_tve_registers),
	KUNIT_CASE(arm_sdk_tve_snapshots_match_except_explicit_bounds_geometry_and_pinmux_barrier),
	KUNIT_CASE(invalid_tve_arguments_never_mutate_the_mode_bindings_or_hardware),
	KUNIT_CASE(actual_tve_getters_report_real_usercopy_faults_and_binding_roundtrips),
	KUNIT_CASE(actual_tve_enable_disable_and_component_controls_keep_the_sdk_sequence),

	KUNIT_CASE(display_ready_after_resources_and_exact_nine_sdk_nodes),
	KUNIT_CASE(every_display_mapping_failure_is_retryable_without_foreign_release),
	KUNIT_CASE(each_display_registration_failure_unwinds_and_allows_retry),
	KUNIT_CASE(character_minors_errors_and_live_mode_survive_repeated_open),
	KUNIT_CASE(vblank_snapshot_preserves_new_status_and_binding_keeps_waiters),
	KUNIT_CASE(teardown_waits_for_an_inflight_character_control),
	KUNIT_CASE(interrupted_control_lock_returns_without_calling_the_backend),
	KUNIT_CASE(armed_vblank_wakes_a_real_waiter_on_irq_and_on_teardown),
	{}
};
static struct kunit_suite df_suite = {
	.name = "cnc1800l-display-feeder", .suite_init = df_suite_init, .suite_exit = df_suite_exit,
	.init = df_case_init, .test_cases = df_cases,
};
kunit_test_suite(df_suite);
MODULE_LICENSE("GPL");
