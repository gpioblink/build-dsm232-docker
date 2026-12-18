// SPDX-License-Identifier: GPL-2.0-only
/* Actual legacy driver and Linux APIs. Only register storage, lookup/mapping
 * and explicit fault injection are fixtures; no board boot is simulated.
 */
#include <kunit/test.h>
#include <linux/cdev.h>
#include <linux/cnc1800l-gpio.h>
#include <linux/cnc1800l-pinmux.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/mfd/syscon.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/proc_fs.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#define CONFIG_MACH_CELESTIAL_CNC1800L 1
#define CONFIG_CELESTIAL_LEGACY_MEDIA 1
#include "cnc-pinmux-types.h"
#include "cnc-pinmux-compat.h"
#include "cnc-pinmux-status.h"
#include "cnc-pinmux-proc.h"

enum failure { OK, LOOKUP, REGION, CDEV_ALLOC, CDEV_ADD, CLASS, NODE, PROC };
struct pinmux_model {
	u32 registers[0x100 / 4], gpio[0x100 / 4];
	u16 fpc[0x400 / 2];
	struct regmap *map;
	struct class *class;
	struct cdev *cdev, *held_cdev;
	struct vfsmount *proc_mount;
	struct device *gpio_device;
	void *allocation;
	void __user *user;
	struct resource *mmio;
	dev_t number;
	enum failure failure;
	bool region, active_cdev, node, proc, invalid, hold, early_open;
	bool gpio_added, fail_gpio_alloc, refuse_dvio_input;
	int early_result, reads, writes, lookups, fail_read, fail_write;
	unsigned int gpio_writes, resets, reset_values[4], delays;
};
static struct pinmux_model *model;
#define VA_FPC_BASE ((unsigned long)model->fpc)
#define VA_GPIO_BASE ((unsigned long)model->gpio)

static u32 gpio_read(const void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->gpio;
	if (offset >= sizeof(model->gpio) || offset % 4) { model->invalid = true; return 0; }
	return model->gpio[offset / 4];
}
static void gpio_write(u32 value, void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->gpio;
	if (offset >= sizeof(model->gpio) || offset % 4) { model->invalid = true; return; }
	model->gpio_writes++;
	if (offset == 0x38 && model->refuse_dvio_input) value &= ~BIT(10);
	model->gpio[offset / 4] = value;
}
static __maybe_unused void *native_allocate(size_t size, gfp_t flags)
{
	return model->fail_gpio_alloc ? NULL : kzalloc(size, flags);
}
#undef readl
#undef writel
#undef kzalloc
#define readl gpio_read
#define writel gpio_write
#define kzalloc native_allocate
#include "cnc-pinmux-native.h"
#undef readl
#undef writel
#undef kzalloc
static struct cnc_gpio native;

static int bus_read(void *context, unsigned int reg, unsigned int *value)
{
	model->reads++;
	if (model->fail_read && model->reads == model->fail_read) return -EIO;
	if (reg >= sizeof(model->registers) || reg % 4) { model->invalid = true; return -EINVAL; }
	*value = model->registers[reg / 4] & 0xffff;
	return 0;
}
static int bus_write(void *context, unsigned int reg, unsigned int value)
{
	model->writes++;
	if (model->fail_write && model->writes == model->fail_write) return -EIO;
	if (reg >= sizeof(model->registers) || reg % 4) { model->invalid = true; return -EINVAL; }
	/* The syscon is a halfword bus. Preserve the adjacent upper halfword. */
	model->registers[reg / 4] = (model->registers[reg / 4] & 0xffff0000) | (value & 0xffff);
	return 0;
}
static const struct regmap_bus bus = { .reg_read = bus_read, .reg_write = bus_write };
static const struct regmap_config map_config = {
	.reg_bits = 32, .val_bits = 16, .reg_stride = 2, .max_register = 0xfe,
};
static __maybe_unused struct regmap *lookup_map(const char *name)
{
	model->lookups++;
	if (strcmp(name, "celestial,cnc1800l-pinmux-syscon")) model->invalid = true;
	return model->failure == LOOKUP ? ERR_PTR(-EPROBE_DEFER) : model->map;
}
static __maybe_unused struct resource *reserve_mmio(resource_size_t start, resource_size_t size, const char *name)
{
	model->mmio = request_mem_region(start, size, name);
	return model->mmio;
}
static void release_mmio(resource_size_t start, resource_size_t size)
{
	if (!model->mmio) { model->invalid = true; return; }
	release_mem_region(start, size); model->mmio = NULL;
}
static __maybe_unused void __iomem *map_mmio(resource_size_t start, unsigned long size)
{
	if (start != 0xb2110000 || size != 0x100) { model->invalid = true; return NULL; }
	return (void __iomem *)model->registers;
}
static __maybe_unused void unmap_mmio(volatile void __iomem *address)
{
	if (address != (void __iomem *)model->registers) model->invalid = true;
}
static int reserve_dynamic(dev_t *number, unsigned int first, unsigned int count, const char *name)
{
	int ret = model->failure == REGION ? -EBUSY : alloc_chrdev_region(number, first, count, name);
	if (!ret) { model->region = true; model->number = *number; }
	return ret;
}
static int reserve_fixed(dev_t number, unsigned int count, const char *name)
{
	int ret = model->failure == REGION ? -EBUSY : register_chrdev_region(number, count, name);
	if (!ret) { model->region = true; model->number = number; }
	return ret;
}
static void unreserve(dev_t number, unsigned int count)
{
	if (!model->region || number != model->number || count != 16) { model->invalid = true; return; }
	unregister_chrdev_region(number, count); model->region = false;
}
static __maybe_unused void *allocate(size_t bytes, gfp_t flags)
{
	model->allocation = kmalloc(bytes, flags);
	return model->allocation;
}
static void deallocate(const void *address)
{
	if (address != model->allocation) { model->invalid = true; return; }
	kfree(address); model->allocation = NULL;
}
static struct cdev *allocate_cdev(void)
{
	return model->failure == CDEV_ALLOC ? NULL : cdev_alloc();
}
static int add_cdev(struct cdev *cdev, dev_t number, unsigned int count)
{
	int ret;
	if (number != model->number || count != 1) { model->invalid = true; return -EINVAL; }
	if (model->failure == CDEV_ADD) return -ENOSPC;
	ret = cdev_add(cdev, number, count);
	if (!ret) {
		model->cdev = cdev; model->active_cdev = true;
		if (model->hold) { kobject_get(&cdev->kobj); model->held_cdev = cdev; }
	}
	return ret;
}
static void delete_cdev(struct cdev *cdev)
{
	if (!model->active_cdev || cdev != model->cdev) { model->invalid = true; return; }
	cdev_del(cdev); model->active_cdev = false; model->cdev = NULL;
}
static struct class *create_class(const char *name)
{
	struct class *class = model->failure == CLASS ? ERR_PTR(-ENOMEM) : class_create(name);
	if (!IS_ERR(class)) model->class = class;
	return class;
}
static void destroy_class(const struct class *class)
{
	if (class != model->class) { model->invalid = true; return; }
	class_destroy(class); model->class = NULL;
}
static int make_node(const char *name, dev_t number)
{
	struct path parent;
	struct dentry *child;
	int ret;
	scoped_with_init_fs() {
		child = start_creating_path(AT_FDCWD, name, &parent, 0);
		if (IS_ERR(child)) return PTR_ERR(child);
		ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child, S_IFCHR | 0600, number, NULL);
		end_creating_path(&parent, child);
	}
	return ret;
}
static struct file *open_node(const char *name)
{
	struct file *file;
	scoped_with_init_fs() file = filp_open(name, O_RDWR, 0);
	return file;
}
static struct device *create_device(const struct class *class, struct device *parent,
	dev_t number, void *data, const char *format, ...)
{
	struct device *device;
	/* Avoid dereferencing the old driver's unchecked ERR_PTR during the
	 * before-fix run; mark the invalid call and preserve its error.
	 */
	if (IS_ERR(class)) { model->invalid = true; return ERR_CAST(class); }
	if (model->failure == NODE) return ERR_PTR(-ENOMEM);
	device = device_create(class, parent, number, data, "pinmux");
	if (!IS_ERR(device)) model->node = true;
	if (!IS_ERR(device) && model->early_open) {
		struct file *file;
		if (make_node("/dev/pinmux-early", number)) { model->invalid = true; return device; }
		file = open_node("/dev/pinmux-early"); model->early_result = PTR_ERR_OR_ZERO(file);
		if (!IS_ERR(file)) { filp_close(file, NULL); flush_delayed_fput(); }
	}
	return device;
}
static void destroy_device(const struct class *class, dev_t number)
{
	if (!model->node) { model->invalid = true; return; }
	device_destroy(class, number); model->node = false;
}
static struct proc_dir_entry *create_proc(const char *name, umode_t mode,
	struct proc_dir_entry *parent, cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	struct proc_dir_entry *entry = model->failure == PROC ? NULL : cnc_proc_create(name, mode, parent, read, write, data);
	if (entry) model->proc = true;
	return entry;
}
static void remove_proc(const char *name, struct proc_dir_entry *parent)
{
	cnc_proc_remove(name, parent); model->proc = false;
}

#undef request_mem_region
#define request_mem_region reserve_mmio
#undef release_mem_region
#define release_mem_region release_mmio
#undef ioremap
#define ioremap map_mmio
#undef iounmap
#define iounmap unmap_mmio
#define syscon_regmap_lookup_by_compatible lookup_map
#define alloc_chrdev_region reserve_dynamic
#define register_chrdev_region reserve_fixed
#define unregister_chrdev_region unreserve
#undef kmalloc
#define kmalloc allocate
#define kfree deallocate
#define cdev_alloc allocate_cdev
#define cdev_add add_cdev
#define cdev_del delete_cdev
#undef class_create
#define class_create create_class
#define class_destroy destroy_class
#define device_create create_device
#define device_destroy destroy_device
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
/* Bus ownership has its own full pinctrl integration suite. This suite
 * retains its standalone regmap fixture and full legacy/DVIO coverage.
 */
static int standalone_apply(struct regmap *map, const struct cnc_pinmux_update *updates,
			    unsigned int count)
{
	for (unsigned int i = 0; i < count; i++) {
		int ret = regmap_update_bits(map, updates[i].reg, updates[i].mask, updates[i].value);
		if (ret) return ret;
	}
	return 0;
}
#define cnc1800l_pinmux_update regmap_update_bits
#define cnc1800l_pinmux_apply standalone_apply
#include "cnc-pinmux-body.h"
#undef cnc1800l_pinmux_update
#undef cnc1800l_pinmux_apply
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef syscon_regmap_lookup_by_compatible
#undef alloc_chrdev_region
#undef register_chrdev_region
#undef unregister_chrdev_region
#undef kmalloc
#undef kfree
#undef cdev_alloc
#undef cdev_add
#undef cdev_del
#undef class_create
#undef class_destroy
#undef device_create
#undef device_destroy
#undef cnc_proc_create
#undef cnc_proc_remove

static int video_reset(unsigned int value)
{
	if (model->resets < ARRAY_SIZE(model->reset_values)) model->reset_values[model->resets] = value;
	model->resets++;
	return 0;
}
static void video_delay(unsigned int delay)
{
	if (delay != 10) model->invalid = true;
	model->delays++;
}
#define clock_vib_reset video_reset
#undef udelay
#define udelay video_delay
#include "cnc-pinmux-video.h"
#undef clock_vib_reset
#undef udelay

static u16 *sdk_pinmux_base, *sdk_fpc_base, *sdk_rc_base;
static u32 *sdk_gpio_base;
static void sdk_gpio_configure_status_bit(unsigned int bit, const char *command, char mux) { }
#include "cnc-pinmux-sdk.h"
#include "cnc-pinmux-sdk-gpio.h"

static void emergency_cleanup(void)
{
	if (model->proc) remove_proc("pinmux", NULL);
	if (model->node) destroy_device(model->class, model->number);
	if (model->active_cdev) delete_cdev(model->cdev);
	if (model->class) destroy_class(model->class);
	if (model->allocation) deallocate(model->allocation);
	if (model->region) unreserve(model->number, 16);
	if (model->mmio) release_mmio(0xb2110000, 0x100);
	if (model->held_cdev) { kobject_put(&model->held_cdev->kobj); model->held_cdev = NULL; }
}
static void cleanup(void *unused)
{
	cnc18xx_pinmux_exit();
	emergency_cleanup();
	#include "cnc-pinmux-unbind.h"
	if (model->proc_mount) kern_unmount(model->proc_mount);
	if (model->map) regmap_exit(model->map);
	WRITE_ONCE(cnc_soc_gpio, NULL);
	if (model->gpio_added) gpiochip_remove(&native.chip);
	if (model->gpio_device) root_device_unregister(model->gpio_device);
}
static int case_init(struct kunit *test)
{
	struct file_system_type *type;
	unsigned long user;
	int ret;
	wait_for_initramfs();
	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL);
	if (ret) return ret;
	model->gpio_device = root_device_register("cnc-pinmux-gpio-kunit");
	if (IS_ERR(model->gpio_device)) { ret = PTR_ERR(model->gpio_device); model->gpio_device = NULL; return ret; }
	memset(&native, 0, sizeof(native));
	native.base = (void __iomem *)model->gpio; raw_spin_lock_init(&native.lock);
	native.chip.label = "cnc-pinmux-gpio-kunit"; native.chip.parent = model->gpio_device;
	native.chip.owner = THIS_MODULE; native.chip.base = -1; native.chip.ngpio = 64;
	native.chip.request = cnc_gpio_request; native.chip.free = cnc_gpio_free;
	native.chip.get_direction = cnc_get_direction; native.chip.direction_input = cnc_input;
	native.chip.direction_output = cnc_output; native.chip.get = cnc_get; native.chip.set = cnc_set;
	ret = gpiochip_add_data(&native.chip, &native);
	if (ret) return ret;
	model->gpio_added = true; WRITE_ONCE(cnc_soc_gpio, &native);
	model->map = regmap_init(NULL, &bus, model, &map_config);
	if (IS_ERR(model->map)) { ret = PTR_ERR(model->map); model->map = NULL; return ret; }
	type = get_fs_type("proc");
	if (!type) return -ENODEV;
	model->proc_mount = kern_mount(type); put_filesystem(type);
	if (IS_ERR(model->proc_mount)) { ret = PTR_ERR(model->proc_mount); model->proc_mount = NULL; return ret; }
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user)) return -ENOMEM;
	model->user = (void __user *)user;
	pinmux_major = 0; pinmux_nr_devs = PINMUX_NR_DEVS;
	gpio_status1 = gpio_status2 = gpio_pinmux_status1 = gpio_pinmux_status2 = 0;
	return 0;
}
static void expect_empty(struct kunit *test)
{
	KUNIT_EXPECT_FALSE(test, model->region || model->active_cdev || model->node || model->proc);
	KUNIT_EXPECT_NULL(test, model->class);
	KUNIT_EXPECT_NULL(test, model->allocation);
	KUNIT_EXPECT_NULL(test, model->mmio);
	KUNIT_EXPECT_FALSE(test, model->invalid);
	KUNIT_EXPECT_EQ(test, pinmux_update_rc_status(), -ENODEV);
	KUNIT_EXPECT_EQ(test, pinmux_update_fpc_status(), -ENODEV);
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -ENODEV);
}
static struct file *open_proc(void)
{
	struct path root = { .mnt = model->proc_mount, .dentry = model->proc_mount->mnt_root };
	return file_open_root(&root, "pinmux", O_RDWR, 0);
}
static ssize_t write_proc(struct file *file, const char *command)
{
	loff_t position = 0;
	size_t count = strlen(command);
	if (copy_to_user(model->user, command, count)) return -EFAULT;
	return file->f_op->write(file, model->user, count, &position);
}
static void close_file(void *file) { filp_close(file, NULL); flush_delayed_fput(); }
static void bind_backend(void)
{
	#include "cnc-pinmux-bind.h"
}

static void published_character_and_proc_interfaces_work(struct kunit *test)
{
	struct file *file;
	loff_t position = 0;
	ssize_t bytes;
	KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), 0);
	KUNIT_ASSERT_EQ(test, make_node("/dev/pinmux-open", MKDEV(pinmux_major, 0)), 0);
	file = open_node("/dev/pinmux-open");
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(file), "character open: %d", PTR_ERR_OR_ZERO(file));
	close_file(file);
	file = open_proc(); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_EXPECT_EQ(test, write_proc(file, "WW_SDIO 1 1\n"), (ssize_t)12);
	KUNIT_EXPECT_EQ(test, model->registers[0x24 / 4] & 1U, 1U);
	bytes = file->f_op->read(file, model->user, PAGE_SIZE, &position);
	KUNIT_EXPECT_GT(test, bytes, (ssize_t)0);
	KUNIT_EXPECT_LT(test, bytes, (ssize_t)PAGE_SIZE);
	model->reads = 0; model->fail_read = 1;
	KUNIT_EXPECT_EQ(test, write_proc(file, "WW_SDIO 1 0"), (ssize_t)-EIO);
	KUNIT_EXPECT_EQ(test, model->registers[0x24 / 4] & 1U, 1U);
	model->fail_read = 0;
	{
		static const char * const commands[] = {"WW_I2C 10 1", "WW_UAR 1 1", "WW_DIS 2 1", "WW_SPI 1 1",
			"WW_SMI 1 1", "WW_TS1 e 1", "WW_ETH 1 1", "WW_DVI 2 1", "WW_SDIO 1 0"};
		for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++)
			KUNIT_EXPECT_EQ(test, write_proc(file, commands[i]), (ssize_t)strlen(commands[i]));
	}
	close_file(file);
	cnc18xx_pinmux_exit(); expect_empty(test);
}
static void registration_errors_unwind_and_retry(struct kunit *test)
{
	static const int errors[] = {0, -EPROBE_DEFER, -EBUSY, -ENOMEM, -ENOSPC, -ENOMEM, -ENOMEM, -ENOMEM};
	for (int failure = LOOKUP; failure <= PROC; failure++) {
		model->failure = failure;
		KUNIT_EXPECT_EQ_MSG(test, cnc18xx_pinmux_init(), errors[failure], "stage %d", failure);
		expect_empty(test);
		/* Before-fix failures can leave real registrations behind. Never
		 * conceal them from assertions, then retire them to test later cases.
		 */
		emergency_cleanup(); model->invalid = false; model->failure = OK;
		KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), 0);
		cnc18xx_pinmux_exit(); expect_empty(test); emergency_cleanup(); model->invalid = false;
	}
	kunit_info(test, "Pinmux registration failure stages: 7\n");
}
static void malformed_proc_commands_have_no_register_effect(struct kunit *test)
{
	static const char * const commands[] = {"", "WW_I2C", "WW_SDIO", "WW_I2C 0 1", "WW_I2C 11 1",
		"WW_UAR 1 2", "WW_SPI 2 1", "WW_SDIO 1", "WW_SDIO 1 1 junk", "WW_SDIOX 1 1", "WW_UNKNOWN 1 1",
		"WW_SDIO 100000001 1", "WW_SDIO 1 100000001", "WW_SDIO -1 1", "WW_I2C 1x 1"};
	struct file *file;
	KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), 0);
	file = open_proc(); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++) {
		u32 before[ARRAY_SIZE(model->registers)];
		memcpy(before, model->registers, sizeof(before));
		KUNIT_EXPECT_EQ_MSG(test, write_proc(file, commands[i]), (ssize_t)-EINVAL, "%s", commands[i]);
		KUNIT_EXPECT_MEMEQ(test, model->registers, before, sizeof(before));
	}
	close_file(file); cnc18xx_pinmux_exit();
}
static void shared_regmap_errors_propagate(struct kunit *test)
{
	bind_backend();
	model->reads = model->writes = 0; model->fail_read = 1;
	KUNIT_EXPECT_EQ(test, pinmux_enable_i2c(_i2c_0), -EIO);
	KUNIT_EXPECT_EQ(test, model->writes, 0);
	model->fail_read = 0; model->reads = model->writes = 0; model->fail_write = 1;
	model->registers[1] = 0;
	KUNIT_EXPECT_EQ(test, pinmux_enable_i2c(_i2c_0), -EIO);
	KUNIT_EXPECT_EQ(test, model->registers[1], 0U);
	model->fail_write = 0;
	KUNIT_EXPECT_EQ(test, pinmux_enable_i2c(_i2c_0), 0);
	KUNIT_EXPECT_EQ(test, model->registers[1], 1U);
	/* The UART fields now share one update, so a failed write leaves no
	 * earlier selector change. Full batch rollback has its own real-provider suite.
	 */
	model->reads = model->writes = 0; model->fail_write = 1;
	model->registers[0x08 / 4] = 0;
	KUNIT_EXPECT_EQ(test, pinmux_enable_uart(_uart_audio), -EIO);
	KUNIT_EXPECT_EQ(test, model->registers[0x08 / 4], 0U);
	KUNIT_EXPECT_EQ(test, model->reads, 1);
	KUNIT_EXPECT_EQ(test, model->writes, 1);
	model->fail_write = 0;
}
static void invalid_arguments_do_not_touch_hardware(struct kunit *test)
{
	static const int bits[] = {-1, 0, 17, 32};
	pinmux_major = -1;
	KUNIT_EXPECT_EQ(test, cnc18xx_pinmux_init(), -EINVAL);
	pinmux_major = 0; pinmux_nr_devs = 0;
	KUNIT_EXPECT_EQ(test, cnc18xx_pinmux_init(), -EINVAL);
	pinmux_nr_devs = PINMUX_NR_DEVS;
	bind_backend();
	for (unsigned int i = 0; i < ARRAY_SIZE(bits); i++) {
		KUNIT_EXPECT_EQ(test, pinmux_set_status_bit(PINMUX_I2C, bits[i], 1), -EINVAL);
		KUNIT_EXPECT_EQ(test, pinmux_get_status_bit(PINMUX_I2C, bits[i]), -EINVAL);
	}
	KUNIT_EXPECT_EQ(test, pinmux_set_status_bit(100, 1, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio((GPIO_ID)64), -EINVAL);
	KUNIT_EXPECT_EQ(test, pinmux_enable_i2c((I2C_ID)2), -EINVAL);
	KUNIT_EXPECT_EQ(test, pinmux_enable_uart((UART_ID)5), -EINVAL);
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode((DAC1_MODE)5), -EINVAL);
	KUNIT_EXPECT_EQ(test, pinmux_set_xportmode((XPORT_MODE)2), -EINVAL);
	KUNIT_EXPECT_EQ(test, model->reads + model->writes, 0);
}
static void opens_during_publication_are_rejected(struct kunit *test)
{
	model->early_open = true;
	KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), 0);
	KUNIT_EXPECT_EQ(test, model->early_result, -ENODEV);
	cnc18xx_pinmux_exit(); expect_empty(test);
}
static void retained_cdev_reference_survives_rollback(struct kunit *test)
{
	model->hold = true; model->failure = PROC;
	KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), -ENOMEM);
	expect_empty(test);
	KUNIT_ASSERT_NOT_NULL(test, model->held_cdev);
	KUNIT_EXPECT_PTR_EQ(test, model->held_cdev->ops, &pinmux_fops);
	KUNIT_EXPECT_EQ(test, kref_read(&model->held_cdev->kobj.kref), 1U);
	kobject_put(&model->held_cdev->kobj); model->held_cdev = NULL;
}
static void sdio_gpio_selection_clears_the_documented_enable_bit(struct kunit *test)
{
	bind_backend();
	for (unsigned int pin = 32; pin <= 39; pin++) {
		for (u32 bits = 0; bits < 4; bits++) {
			u32 before = 0xa5a50000 | bits;
			model->registers[0x24 / 4] = before;
			KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(pin), 0);
			KUNIT_EXPECT_EQ(test, model->registers[0x24 / 4], before & ~1U);
		}
	}
}
static void peripheral_names_set_and_clear_gpio_bookkeeping(struct kunit *test)
{
	bind_backend();
	KUNIT_EXPECT_EQ(test, pinmux_enable_uart(_uart_0), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(18, 1), 1);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(19, 1), 1);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(18), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(18, 1), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(19, 1), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_uart(_uart_2), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(3, 1), 1);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(6, 1), 1);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(3), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(3, 1), 0);
	KUNIT_EXPECT_EQ(test, gpio_get_status_bit(6, 1), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_ttlout(), 0);
	for (unsigned int pin = 40; pin < 64; pin++) KUNIT_EXPECT_EQ(test, gpio_get_status_bit(pin, 1), 1);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(40), 0);
	for (unsigned int pin = 40; pin < 64; pin++) KUNIT_EXPECT_EQ(test, gpio_get_status_bit(pin, 1), 0);
}
static void free_gpio(void *desc) { gpiochip_free_own_desc(desc); }
static struct gpio_desc *claim_gpio(struct kunit *test, unsigned int pin, enum gpiod_flags flags)
{
	struct gpio_desc *desc = gpiochip_request_own_desc(&native.chip, pin, "native-test-consumer", 0, flags);
	if (!IS_ERR(desc) && kunit_add_action_or_reset(test, free_gpio, desc)) return ERR_PTR(-ENOMEM);
	return desc;
}
static void expect_gpio_busy(struct kunit *test, unsigned int pin)
{
	struct gpio_desc *desc = gpiochip_request_own_desc(&native.chip, pin, "native-contender", 0, GPIOD_ASIS);
	if (IS_ERR(desc)) KUNIT_EXPECT_EQ(test, PTR_ERR(desc), (long)-EBUSY);
	else { KUNIT_FAIL(test, "GPIO%u ownership was bypassed", pin); gpiochip_free_own_desc(desc); }
}
static void all_dvio_pins_are_free(struct kunit *test)
{
	for (unsigned int pin = 40; pin < 64; pin++) {
		struct gpio_desc *desc = claim_gpio(test, pin, GPIOD_ASIS);
		KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
		kunit_release_action(test, free_gpio, desc);
	}
}
static void vib_preserves_wifi_gpio10_and_changes_only_dvio_directions(struct kunit *test)
{
	struct gpio_desc *wifi;
	u32 before[ARRAY_SIZE(model->gpio)];
	bind_backend();
	wifi = claim_gpio(test, 10, GPIOD_OUT_HIGH);
	KUNIT_ASSERT_FALSE(test, IS_ERR(wifi));
	memcpy(before, model->gpio, sizeof(before));
	KUNIT_ASSERT_EQ(test, pinmux_enable_vib(), 0);
	before[0x38 / 4] |= 0xffffff00U;
	KUNIT_EXPECT_MEMEQ(test, model->gpio, before, sizeof(before));
	KUNIT_EXPECT_EQ(test, gpiod_get_direction(wifi), 0);
	KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 2U);
	expect_gpio_busy(test, 42);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(40), 0);
	all_dvio_pins_are_free(test);
	kunit_release_action(test, free_gpio, wifi);
}
static void every_dvio_owner_blocks_vib_without_register_changes(struct kunit *test)
{
	bind_backend();
	for (unsigned int pin = 40; pin < 64; pin++) {
		struct gpio_desc *owner = claim_gpio(test, pin, GPIOD_OUT_LOW);
		u32 before[ARRAY_SIZE(model->gpio)];
		KUNIT_ASSERT_FALSE(test, IS_ERR(owner));
		memcpy(before, model->gpio, sizeof(before));
		KUNIT_EXPECT_EQ_MSG(test, pinmux_enable_vib(), -EBUSY, "owner GPIO%u", pin);
		KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 0U);
		KUNIT_EXPECT_MEMEQ(test, model->gpio, before, sizeof(before));
		KUNIT_EXPECT_EQ(test, gpio_pinmux_status2, 0U);
		kunit_release_action(test, free_gpio, owner);
		all_dvio_pins_are_free(test);
	}
}
static void sdk_gpio_and_dvio_modes_share_descriptor_exclusion(struct kunit *test)
{
	struct irq_data irq = { .hwirq = 42, .chip_data = &native.chip };
	bind_backend();
	KUNIT_ASSERT_EQ(test, gpio_hw_request(42), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -EBUSY);
	KUNIT_EXPECT_EQ(test, pinmux_enable_ttlout(), -EBUSY);
	KUNIT_EXPECT_EQ(test, pinmux_set_status_bit(PINMUX_DVIO, 2, 1), -EBUSY);
	KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 0U);
	gpio_hw_free(42);
	KUNIT_ASSERT_EQ(test, cnc_input(&native.chip, 42), 0);
	KUNIT_ASSERT_EQ(test, cnc_gpio_irq_request_resources(&irq), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -EBUSY);
	cnc_gpio_irq_release_resources(&irq);
	KUNIT_ASSERT_EQ(test, pinmux_enable_vib(), 0);
	KUNIT_EXPECT_EQ(test, cnc_gpio_irq_request_resources(&irq), -EBUSY);
	expect_gpio_busy(test, 40); expect_gpio_busy(test, 63);
	KUNIT_EXPECT_EQ(test, gpio_hw_request(42), -EBUSY);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(40), 0);
	KUNIT_EXPECT_EQ(test, gpio_hw_request(42), 0);
	gpio_hw_free(42);
	KUNIT_ASSERT_EQ(test, cnc_gpio_irq_request_resources(&irq), 0);
	cnc_gpio_irq_release_resources(&irq);
}
static void dvio_modes_retain_ownership_until_disabled_through_proc(struct kunit *test)
{
	struct file *file;
	KUNIT_ASSERT_EQ(test, cnc18xx_pinmux_init(), 0);
	model->refuse_dvio_input = true;
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -EIO);
	KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 2U);
	expect_gpio_busy(test, 42);
	model->refuse_dvio_input = false;
	KUNIT_ASSERT_EQ(test, pinmux_enable_vib(), 0);
	expect_gpio_busy(test, 42);
	KUNIT_EXPECT_EQ(test, pinmux_enable_ttlout(), 0); expect_gpio_busy(test, 42);
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), 0); expect_gpio_busy(test, 42);
	file = open_proc(); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_file, file), 0);
	KUNIT_EXPECT_EQ(test, write_proc(file, "WW_DVI 1 1"), (ssize_t)10); expect_gpio_busy(test, 42);
	KUNIT_EXPECT_EQ(test, write_proc(file, "WW_DVI 2 0"), (ssize_t)10); expect_gpio_busy(test, 42);
	KUNIT_EXPECT_EQ(test, write_proc(file, "WW_DVI 1 0"), (ssize_t)10);
	all_dvio_pins_are_free(test);
	kunit_release_action(test, close_file, file);
	cnc18xx_pinmux_exit(); expect_empty(test);
}
static void dvio_failures_release_new_claims_and_retain_active_claims(struct kunit *test)
{
	bind_backend();
	model->fail_gpio_alloc = true;
	KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -ENOMEM);
	model->fail_gpio_alloc = false;
	all_dvio_pins_are_free(test);
	for (unsigned int failure = 0; failure < 3; failure++) {
		u32 before[ARRAY_SIZE(model->gpio)];
		model->reads = model->writes = 0;
		model->fail_read = failure < 2 ? failure + 1 : 0;
		model->fail_write = failure == 2 ? 1 : 0;
		memcpy(before, model->gpio, sizeof(before));
		KUNIT_EXPECT_EQ(test, pinmux_enable_vib(), -EIO);
		KUNIT_EXPECT_MEMEQ(test, model->gpio, before, sizeof(before));
		KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 0U);
		model->fail_read = model->fail_write = 0;
		all_dvio_pins_are_free(test);
	}
	KUNIT_ASSERT_EQ(test, pinmux_enable_vib(), 0);
	model->reads = model->writes = 0; model->fail_write = 1;
	KUNIT_EXPECT_EQ(test, pinmux_enable_ttlout(), -EIO);
	KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 2U);
	expect_gpio_busy(test, 42);
	model->fail_write = 0;
	KUNIT_EXPECT_EQ(test, pinmux_enable_ttlout(), 0);
	model->reads = model->writes = 0; model->fail_write = 1;
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(40), -EIO);
	KUNIT_EXPECT_EQ(test, model->registers[0x1c / 4], 1U); expect_gpio_busy(test, 42);
	model->fail_write = 0;
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(40), 0); all_dvio_pins_are_free(test);
}
static void video_vib_ioctl_reports_errors_without_resetting_video(struct kunit *test)
{
	struct gpio_desc *owner;
	bind_backend();
	model->registers[0x04 / 4] = 1; /* Native I2C0's selected route. */
	owner = claim_gpio(test, 42, GPIOD_OUT_LOW);
	KUNIT_ASSERT_FALSE(test, IS_ERR(owner));
	KUNIT_EXPECT_EQ(test, video_vib_ioctl(1), -EBUSY);
	KUNIT_EXPECT_EQ(test, model->resets, 0U);
	KUNIT_EXPECT_EQ(test, video_vib_ioctl(2), -EINVAL);
	KUNIT_EXPECT_EQ(test, model->resets, 0U);
	kunit_release_action(test, free_gpio, owner);
	model->reads = 0; model->fail_read = 1;
	KUNIT_EXPECT_EQ(test, video_vib_ioctl(1), -EIO); KUNIT_EXPECT_EQ(test, model->resets, 0U);
	model->fail_read = 0; model->reads = model->writes = 0; model->fail_write = 1;
	KUNIT_EXPECT_EQ(test, video_vib_ioctl(1), -EIO); KUNIT_EXPECT_EQ(test, model->resets, 0U);
	model->fail_write = 0;
	KUNIT_ASSERT_EQ(test, video_vib_ioctl(1), 0);
	KUNIT_EXPECT_EQ(test, model->resets, 2U);
	KUNIT_EXPECT_EQ(test, model->reset_values[0], 0U); KUNIT_EXPECT_EQ(test, model->reset_values[1], 1U);
	KUNIT_EXPECT_EQ(test, model->delays, 1U);
	/* Preserve the saved zero-argument reset path as well. */
	KUNIT_EXPECT_EQ(test, video_vib_ioctl(0), 0);
	KUNIT_EXPECT_EQ(test, model->resets, 4U); KUNIT_EXPECT_EQ(test, model->delays, 2U);
}
struct dvio_race { wait_queue_head_t start; atomic_t ready, bad; struct completion done[2]; };
static int toggle_dvio(void *context)
{
	struct dvio_race *race = context;
	atomic_inc(&race->ready); wake_up_all(&race->start);
	wait_event(race->start, atomic_read(&race->ready) == 2 || kthread_should_stop());
	for (unsigned int i = 0; i < 256 && !kthread_should_stop(); i++) {
		int ret = pinmux_enable_vib();
		if (!ret) {
			usleep_range(50, 100);
			if (pinmux_enable_gpio(40)) atomic_inc(&race->bad);
		} else if (ret != -EBUSY) atomic_inc(&race->bad);
		cond_resched();
	}
	complete(&race->done[0]); return 0;
}
static int claim_dvio_gpio(void *context)
{
    struct dvio_race *race = context;
    struct irq_data irq = { .hwirq = 42, .chip_data = &native.chip };
    atomic_inc(&race->ready); wake_up_all(&race->start);
    wait_event(race->start, atomic_read(&race->ready) == 2 || kthread_should_stop());
    for (unsigned int i = 0; i < 256 && !kthread_should_stop(); i++) {
        struct gpio_desc *desc = NULL;
        unsigned int value;
        int ret;
        if (i & 1)
            ret = cnc_gpio_irq_request_resources(&irq);
        else {
            desc = gpiochip_request_own_desc(&native.chip, 42, "concurrent-consumer", 0, GPIOD_ASIS);
            ret = PTR_ERR_OR_ZERO(desc);
        }
        if (!ret) {
            usleep_range(50, 100);
            if (regmap_read(model->map, 0x1c, &value) || (value & 3)) atomic_inc(&race->bad);
            if (i & 1) cnc_gpio_irq_release_resources(&irq);
            else gpiochip_free_own_desc(desc);
        } else if (ret != -EBUSY) atomic_inc(&race->bad);
        cond_resched();
    }
    complete(&race->done[1]); return 0;
}

static void stop_thread(void *context)
{
	struct task_struct *task = context;
	kthread_stop(task); put_task_struct(task);
}
static void concurrent_gpio_requests_never_observe_active_dvio(struct kunit *test)
{
	struct dvio_race *race = kunit_kzalloc(test, sizeof(*race), GFP_KERNEL);
	struct task_struct *task;
	KUNIT_ASSERT_NOT_NULL(test, race); bind_backend();
	KUNIT_ASSERT_EQ(test, cnc_input(&native.chip, 42), 0);
	init_waitqueue_head(&race->start); init_completion(&race->done[0]); init_completion(&race->done[1]);
	for (unsigned int i = 0; i < 2; i++) {
		task = kthread_create(i ? claim_dvio_gpio : toggle_dvio, race, "cnc-dvio-race-%u", i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(task)); get_task_struct(task);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_thread, task), 0);
		wake_up_process(task);
	}
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&race->done[0], 5 * HZ), 0UL);
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&race->done[1], 5 * HZ), 0UL);
	KUNIT_EXPECT_EQ(test, atomic_read(&race->bad), 0);
}

static void saved_sdk_helpers_match_registers(struct kunit *test)
{
	u32 reference[ARRAY_SIZE(model->registers)], gpio_reference[ARRAY_SIZE(model->gpio)];
	unsigned int cases = 0, corrected = 0;
	bool correct_sdio = false, correct_vib = false;
	static const u32 seeds[] = {0, 0xffff, 0x5aa5, 0xa55a};
	bind_backend();
#define COMPARE(actual, original) do { \
	for (unsigned int r = 0; r < ARRAY_SIZE(reference); r++) \
		model->registers[r] = 0xfeed0000U | ((seeds[s] ^ r) & 0xffff); \
	for (unsigned int r = 0; r < ARRAY_SIZE(gpio_reference); r++) model->gpio[r] = seeds[s] ^ r; \
	memcpy(reference, model->registers, sizeof(reference)); \
	memcpy(gpio_reference, model->gpio, sizeof(gpio_reference)); \
	u32 sdio_before = reference[0x24 / 4]; \
	u32 gpio_a_before = gpio_reference[0x24 / 4]; \
	sdk_pinmux_base = (u16 *)reference; sdk_gpio_base = gpio_reference; \
	sdk_fpc_base = sdk_rc_base = model->fpc; \
	KUNIT_EXPECT_EQ(test, (actual), (original)); \
	if (correct_sdio) { \
		if (reference[0x24 / 4] != (sdio_before & ~1U)) corrected++; \
		reference[0x24 / 4] = sdio_before & ~1U; \
	} \
	if (correct_vib) { \
		u32 old_a = gpio_reference[0x24 / 4], old_b = gpio_reference[0x38 / 4]; \
		gpio_reference[0x24 / 4] = gpio_a_before; \
		for (unsigned int pin = 40; pin < 64; pin++) \
			KUNIT_EXPECT_EQ(test, sdk_gpio_hw_set_direct(pin, SDK_GPIO_READ), 0); \
		if (old_a != gpio_reference[0x24 / 4] || old_b != gpio_reference[0x38 / 4]) corrected++; \
	} \
	KUNIT_EXPECT_MEMEQ(test, model->registers, reference, sizeof(reference)); \
	KUNIT_EXPECT_MEMEQ(test, model->gpio, gpio_reference, sizeof(gpio_reference)); cases++; \
} while (0)
	for (unsigned int s = 0; s < ARRAY_SIZE(seeds); s++) {
		for (int pin = 0; pin < 64; pin++) {
			correct_sdio = pin >= 32 && pin <= 39;
			COMPARE(pinmux_enable_gpio(pin), sdk_pinmux_enable_gpio(pin));
		}
		correct_sdio = false;
		for (int id = 0; id < 2; id++) COMPARE(pinmux_enable_i2c(id), sdk_pinmux_enable_i2c(id));
		for (int id = 0; id < 5; id++) COMPARE(pinmux_enable_uart(id), sdk_pinmux_enable_uart(id));
		COMPARE(pinmux_enable_irda(), sdk_pinmux_enable_irda());
		COMPARE(pinmux_enable_spi(), sdk_pinmux_enable_spi());
		COMPARE(pinmux_enable_smi(), sdk_pinmux_enable_smi());
		correct_vib = true;
		COMPARE(pinmux_enable_vib(), sdk_pinmux_enable_vib());
		correct_vib = false;
		COMPARE(pinmux_enable_ttlout(), sdk_pinmux_enable_ttlout());
		COMPARE(pinmux_enable_ethernet(), sdk_pinmux_enable_ethernet());
		COMPARE(pinmux_enable_booting(), sdk_pinmux_enable_booting());
		for (int id = 0; id < 5; id++) COMPARE(pinmux_set_dac1mode(id), sdk_pinmux_set_dac1mode(id));
		for (int id = 0; id < 2; id++) COMPARE(pinmux_set_xportmode(id), sdk_pinmux_set_xportmode(id));
		for (int mode = PINMUX_I2C; mode <= PINMUX_SDIO; mode++) {
			for (int bit = 1; bit <= 16; bit++) {
				bool valid = mode == PINMUX_I2C || mode == PINMUX_VGA || mode == PINMUX_UART ||
					(mode == PINMUX_DISP ? bit <= 5 : mode == PINMUX_TS ? bit == 14 :
					 mode == PINMUX_DVIO ? bit <= 2 : bit == 1);
				if (valid) for (int value = 0; value < 2; value++) {
					if (mode == PINMUX_DISP && !value) continue;
					COMPARE(pinmux_set_status_bit(mode, bit, value), sdk_pinmux_set_status_bit(mode, bit, value));
				}
				if (mode != PINMUX_VGA && mode != PINMUX_SDIO)
					COMPARE(pinmux_get_status_bit(mode, bit), sdk_pinmux_get_status_bit(mode, bit));
			}
			if (mode != PINMUX_VGA) COMPARE(pinmux_scan_status_bit(mode), sdk_pinmux_scan_status_bit(mode));
		}
		for (int value = 0; value < 2; value++) {
			model->fpc[RC_CTL_H >> 1] = value << 15;
			COMPARE(pinmux_update_rc_status(), sdk_pinmux_update_rc_status());
		}
		for (int value = 0; value < 4; value++) {
			model->fpc[FPC_LED_CNTL_H >> 1] = (value & 1) << 15;
			model->fpc[FPC_KEYSCAN_CNTL_L >> 1] = value >> 1;
			COMPARE(pinmux_update_fpc_status(), sdk_pinmux_update_fpc_status());
		}
	}
#undef COMPARE
	KUNIT_EXPECT_GT(test, model->reads, 0);
	kunit_info(test, "Pinmux SDK reference cases: %u\n", cases);
	kunit_info(test, "Pinmux SDK corrected cases: %u\n", corrected);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(published_character_and_proc_interfaces_work),
	KUNIT_CASE(registration_errors_unwind_and_retry),
	KUNIT_CASE(malformed_proc_commands_have_no_register_effect),
	KUNIT_CASE(shared_regmap_errors_propagate),
	KUNIT_CASE(invalid_arguments_do_not_touch_hardware),
	KUNIT_CASE(opens_during_publication_are_rejected),
	KUNIT_CASE(retained_cdev_reference_survives_rollback),
	KUNIT_CASE(saved_sdk_helpers_match_registers),
	KUNIT_CASE(sdio_gpio_selection_clears_the_documented_enable_bit),
	KUNIT_CASE(peripheral_names_set_and_clear_gpio_bookkeeping),
	KUNIT_CASE(vib_preserves_wifi_gpio10_and_changes_only_dvio_directions),
	KUNIT_CASE(every_dvio_owner_blocks_vib_without_register_changes),
	KUNIT_CASE(sdk_gpio_and_dvio_modes_share_descriptor_exclusion),
	KUNIT_CASE(dvio_modes_retain_ownership_until_disabled_through_proc),
	KUNIT_CASE(dvio_failures_release_new_claims_and_retain_active_claims),
	KUNIT_CASE(video_vib_ioctl_reports_errors_without_resetting_video),
	KUNIT_CASE_SLOW(concurrent_gpio_requests_never_observe_active_dvio),
	{}
};
static struct kunit_suite suite = { .name = "cnc1800l-pinmux", .init = case_init, .test_cases = cases };
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
