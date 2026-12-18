// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux fbdev and VT interfaces, not a CNC1800L/HDMI emulator.
 * The production fb_ops table is used verbatim. Board-control callbacks
 * return unsupported; the tests exercise only its real I/O memory helpers.
 */
#include <kunit/test.h>
#include <linux/fb.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/kd.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vt.h>

static int cncfb_check_var(struct fb_var_screeninfo *var, struct fb_info *info) { return -EOPNOTSUPP; }
static int cncfb_set_par(struct fb_info *info) { return -EOPNOTSUPP; }
static int cncfb_setcolreg(unsigned int reg, unsigned int red, unsigned int green,
	unsigned int blue, unsigned int transp, struct fb_info *info) { return -EOPNOTSUPP; }
static int cncfb_pan_display(struct fb_var_screeninfo *var, struct fb_info *info) { return -EOPNOTSUPP; }
static int cncfb_blank(int blank, struct fb_info *info) { return -EOPNOTSUPP; }
static int cncfb_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg) { return -EOPNOTSUPP; }

#include "cnc-fb-ops-slice.h"

struct display_test {
	struct fb_info *info;
	struct file *file;
	void *memory;
	void __user *user;
};

static void close_file(void *file)
{
	filp_close(file, NULL);
	/* Finish this KUnit kthread's deferred file release before fb teardown.
	 * No locks are held here and no unmount depends on this test thread.
	 */
	flush_delayed_fput();
}
static void free_memory(void *memory) { free_pages((unsigned long)memory, 1); }
static void release_framebuffer(void *info) { framebuffer_release(info); }
static void unregister_test_framebuffer(void *info) { unregister_framebuffer(info); }

static struct file *open_fixture(const char *path)
{
	struct file *file;

	wait_for_initramfs();
	scoped_with_init_fs()
		file = filp_open(path, O_RDWR | O_NOCTTY, 0);
	return file;
}

static int display_init(struct kunit *test)
{
	struct display_test *context;
	unsigned long user;
	int ret;

	context = kunit_kzalloc(test, sizeof(*context), GFP_KERNEL);
	if (!context)
		return -ENOMEM;
	context->memory = (void *)__get_free_pages(GFP_KERNEL | __GFP_ZERO, 1);
	if (!context->memory)
		return -ENOMEM;
	ret = kunit_add_action_or_reset(test, free_memory, context->memory);
	if (ret)
		return ret;
	context->info = framebuffer_alloc(0, NULL);
	if (!context->info)
		return -ENOMEM;
	ret = kunit_add_action_or_reset(test, release_framebuffer, context->info);
	if (ret)
		return ret;
	context->info->screen_base = (void __iomem *)context->memory;
	context->info->screen_size = PAGE_SIZE;
	context->info->fix = (struct fb_fix_screeninfo){
		.id = "cnc-test-memory", .smem_start = virt_to_phys(context->memory),
		.smem_len = PAGE_SIZE, .type = FB_TYPE_PACKED_PIXELS,
		.visual = FB_VISUAL_TRUECOLOR, .line_length = 64,
		.mmio_start = virt_to_phys(context->memory + PAGE_SIZE), .mmio_len = PAGE_SIZE,
	};
	context->info->var = (struct fb_var_screeninfo){
		.xres = 16, .yres = 16, .xres_virtual = 16, .yres_virtual = 16,
		.bits_per_pixel = 32, .red = {16, 8, 0}, .green = {8, 8, 0},
		.blue = {0, 8, 0}, .transp = {24, 8, 0},
	};
	context->info->fbops = &cncfb_ops;
	ret = register_framebuffer(context->info);
	if (ret)
		return ret;
	ret = kunit_add_action_or_reset(test, unregister_test_framebuffer, context->info);
	if (ret)
		return ret;
	if (context->info->node != 0)
		return -EBUSY;
	context->file = open_fixture("/dev/fb0");
	if (IS_ERR(context->file))
		return PTR_ERR(context->file);
	ret = kunit_add_action_or_reset(test, close_file, context->file);
	if (ret)
		return ret;
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user))
		return -ENOMEM;
	context->user = (void __user *)user;
	test->priv = context;
	return 0;
}

static void framebuffer_info_ioctls(struct kunit *test)
{
	struct display_test *context = test->priv;
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;

	KUNIT_EXPECT_EQ(test, vfs_ioctl(context->file, FBIOGET_FSCREENINFO, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&fix, context->user, sizeof(fix)), 0UL);
	KUNIT_EXPECT_EQ(test, fix.smem_start, context->info->fix.smem_start);
	KUNIT_EXPECT_EQ(test, fix.smem_len, (u32)PAGE_SIZE);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(context->file, FBIOGET_VSCREENINFO, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&var, context->user, sizeof(var)), 0UL);
	KUNIT_EXPECT_EQ(test, var.bits_per_pixel, 32U);
	KUNIT_EXPECT_EQ(test, var.transp.offset, 24U);
}

static void framebuffer_read_write_and_bounds(struct kunit *test)
{
	struct display_test *context = test->priv;
	static const char payload[] = "CNC framebuffer I/O";
	char actual[sizeof(payload)] = {};
	loff_t position = 0;

	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, payload, sizeof(payload)), 0UL);
	KUNIT_EXPECT_EQ(test, vfs_write(context->file, context->user, sizeof(payload), &position), (ssize_t)sizeof(payload));
	KUNIT_EXPECT_MEMEQ(test, context->memory, payload, sizeof(payload));
	position = 0;
	KUNIT_EXPECT_EQ(test, vfs_read(context->file, context->user, sizeof(actual), &position), (ssize_t)sizeof(actual));
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, context->user, sizeof(actual)), 0UL);
	KUNIT_EXPECT_STREQ(test, actual, payload);
	position = PAGE_SIZE - 3;
	KUNIT_EXPECT_EQ(test, vfs_write(context->file, context->user, sizeof(payload), &position), (ssize_t)3);
	KUNIT_EXPECT_EQ(test, position, (loff_t)PAGE_SIZE);
	KUNIT_EXPECT_EQ(test, vfs_read(context->file, context->user, 1, &position), (ssize_t)0);
	position = PAGE_SIZE + 1;
	KUNIT_EXPECT_EQ(test, vfs_write(context->file, context->user, 1, &position), (ssize_t)-EFBIG);
	position = 0;
	KUNIT_EXPECT_EQ(test, vfs_write(context->file, NULL, 1, &position), (ssize_t)-EFAULT);
}

static void framebuffer_maps_pixels_and_mmio(struct kunit *test)
{
	struct display_test *context = test->priv;
	unsigned long pixels, mmio;
	u32 value, expected = 0x1234abcd;

	pixels = kunit_vm_mmap(test, context->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, 0);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR_VALUE(pixels), "fb mmap: %ld", (long)pixels);
	KUNIT_ASSERT_EQ(test, copy_to_user((void __user *)pixels, &expected, sizeof(expected)), 0UL);
	KUNIT_EXPECT_EQ(test, *(u32 *)context->memory, expected);
	mmio = kunit_vm_mmap(test, context->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, PAGE_SIZE);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR_VALUE(mmio), "mmio mmap: %ld", (long)mmio);
	*(u32 *)(context->memory + PAGE_SIZE) = expected;
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, (void __user *)mmio, sizeof(value)), 0UL);
	KUNIT_EXPECT_EQ(test, value, expected);
}

static void framebuffer_mapping_rejects_invalid_ranges(struct kunit *test)
{
	struct display_test *context = test->priv;
	unsigned long address;

	address = kunit_vm_mmap(test, context->file, 0, PAGE_SIZE * 2, PROT_READ, MAP_SHARED, 0);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-EINVAL);
	address = kunit_vm_mmap(test, context->file, 0, PAGE_SIZE, PROT_READ, MAP_SHARED, PAGE_SIZE * 2);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-EINVAL);
	context->info->var.accel_flags = FB_ACCELF_TEXT;
	address = kunit_vm_mmap(test, context->file, 0, PAGE_SIZE, PROT_READ, MAP_SHARED, PAGE_SIZE);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-EINVAL);
}

static void restore_text_mode(void *file) { vfs_ioctl(file, KDSETMODE, KD_TEXT); }

static void directfb_vt_queries_and_graphics_mode(struct kunit *test)
{
	struct display_test *context = test->priv;
	struct file *tty = open_fixture("/dev/tty0");
	struct vt_stat state;
	int value;

	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(tty), "tty0 open: %ld", PTR_ERR(tty));
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_file, tty), 0);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, VT_GETSTATE, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&state, context->user, sizeof(state)), 0UL);
	KUNIT_EXPECT_GT(test, state.v_active, (u16)0);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, VT_OPENQRY, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, context->user, sizeof(value)), 0UL);
	KUNIT_EXPECT_GT(test, value, 0);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, KDSETMODE, KD_GRAPHICS), 0L);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, restore_text_mode, tty), 0);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, KDGETMODE, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, context->user, sizeof(value)), 0UL);
	KUNIT_EXPECT_EQ(test, value, KD_GRAPHICS);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, KDSETMODE, KD_TEXT), 0L);
	KUNIT_EXPECT_EQ(test, vfs_ioctl(tty, KDGETMODE, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, context->user, sizeof(value)), 0UL);
	KUNIT_EXPECT_EQ(test, value, KD_TEXT);
}

static struct kunit_case display_cases[] = {
	KUNIT_CASE(framebuffer_info_ioctls),
	KUNIT_CASE(framebuffer_read_write_and_bounds),
	KUNIT_CASE(framebuffer_maps_pixels_and_mmio),
	KUNIT_CASE(framebuffer_mapping_rejects_invalid_ranges),
	KUNIT_CASE(directfb_vt_queries_and_graphics_mode),
	{}
};
static struct kunit_suite display_suite = {
	.name = "cnc1800l-display-userspace",
	.init = display_init,
	.test_cases = display_cases,
};
kunit_test_suite(display_suite);
MODULE_LICENSE("GPL");
