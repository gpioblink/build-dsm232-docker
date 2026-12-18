// SPDX-License-Identifier: GPL-2.0-only
/* Full legacy frontend and native pin accessors, real Linux registration,
 * VFS/usercopy and gpiolib. MMIO and deliberate resource failures are fixtures.
 */
#include <kunit/test.h>
#include <linux/cdev.h>
#include <linux/cnc1800l-gpio.h>
#include <linux/device.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/initrd.h>
#include <linux/list.h>
#include <linux/mman.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "../../drivers/celestial/peripheral/cnc-gpio-events.h"
#include "cnc-gpio-compat-types.h"
#include "cnc-gpio-sdk.h"
#include "cnc-gpio-status.h"
#include "cnc-gpio-proc.h"

#define CONFIG_MACH_CELESTIAL_CNC1800L 1
#define CONFIG_CELESTIAL_LEGACY_MEDIA 1
#define CONFIG_GPIO_INTERRUPT_SUPPORT 1
#define CONFIG_CELESTIAL_MEM_SIZE 256
#define VA_GPIO_BASE 0xf0000000U /* Diagnostic-only synthetic marker. */

enum failure { OK, REGION, CLASS, ALLOCATION, CDEV_ALLOC, CDEV, NODE, PROC };
struct gpio_model {
	u32 registers[0x100 / 4], inputs[2];
	struct platform_device *provider;
	struct class *class;
	struct cdev *cdevs[64];
	struct cdev *held_cdev;
	bool active_cdev[64], active_node[64], allocated, region, proc[2], native_added;
	bool invalid, early_open, hold_cdev;
	enum failure failure;
	int index, early_result;
	dev_t base;
	u32 attempted_cdev_alloc, attempted_cdev, attempted_node;
	void *allocation;
	void __user *user;
};
static struct gpio_model *model;

static u32 model_readl(const void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->registers;
	if (offset >= sizeof(model->registers) || offset % 4) { model->invalid = true; return 0; }
	if (offset == 0x60 || offset == 0x64) {
		unsigned int bank = (offset - 0x60) / 4, reg = bank ? 0x34 : 0x20;
		u32 input = model->registers[(reg + 4) / 4];
		return (model->inputs[bank] & input) | (model->registers[reg / 4] & ~input);
	}
	return model->registers[offset / 4];
}
static void model_writel(u32 value, void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->registers;
	if (offset >= sizeof(model->registers) || offset % 4) { model->invalid = true; return; }
	model->registers[offset / 4] = value;
}
#undef readl
#undef writel
#define readl model_readl
#define writel model_writel
#include "cnc-gpio-native.h"
#undef readl
#undef writel
static struct cnc_gpio native;
unsigned int cnc_gpio_irq_map(unsigned int pin) { return 0; }

static int make_node(const char *name, dev_t number)
{
	struct path parent;
	struct dentry *child;
	int ret;
	scoped_with_init_fs() {
		child = start_creating_path(AT_FDCWD, name, &parent, 0);
		if (IS_ERR(child)) return PTR_ERR(child);
		ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
			S_IFCHR | 0600, number, NULL);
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
static int reserve_dynamic(dev_t *dev, unsigned int first, unsigned int count, const char *name)
{
	int ret;
	if (model->failure == REGION) return -EBUSY;
	ret = alloc_chrdev_region(dev, first, count, name);
	if (!ret) { model->region = true; model->base = *dev; }
	return ret;
}
static int reserve_fixed(dev_t dev, unsigned int count, const char *name)
{
	int ret;
	if (model->failure == REGION) return -EBUSY;
	ret = register_chrdev_region(dev, count, name);
	if (!ret) { model->region = true; model->base = dev; }
	return ret;
}
static void unreserve(dev_t dev, unsigned int count)
{
	if (!model->region || dev != model->base) { model->invalid = true; return; }
	unregister_chrdev_region(dev, count); model->region = false;
}
static struct class *create_class(const char *name)
{
	struct class *class;
	if (model->failure == CLASS) return ERR_PTR(-ENOMEM);
	class = class_create(name);
	if (!IS_ERR(class)) { model->class = class; model->attempted_cdev_alloc = 0; }
	return class;
}
static void destroy_class(const struct class *class)
{
	if (class != model->class) { model->invalid = true; return; }
	class_destroy(class); model->class = NULL;
}
static void *allocate(size_t size, gfp_t flags)
{
	if (model->failure == ALLOCATION) return NULL;
	model->allocation = kzalloc(size, flags);
	model->allocated = !!model->allocation;
	return model->allocation;
}
static void deallocate(const void *pointer)
{
	if (pointer != model->allocation) { model->invalid = true; return; }
	kfree(pointer); model->allocation = NULL; model->allocated = false;
}
static struct cdev *allocate_cdev(void)
{
	unsigned int pin = model->attempted_cdev_alloc++;
	if (model->failure == CDEV_ALLOC && pin == model->index) return NULL;
	return cdev_alloc();
}
static int add_cdev(struct cdev *cdev, dev_t dev, unsigned int count)
{
	unsigned int pin = MINOR(dev);
	int ret;
	if (pin >= 64 || count != 1) { model->invalid = true; return -EINVAL; }
	model->attempted_cdev++;
	model->cdevs[pin] = cdev;
	if (model->failure == CDEV && pin == model->index) return -ENOSPC;
	ret = cdev_add(cdev, dev, count);
	if (!ret) model->active_cdev[pin] = true;
	if (!ret && !pin && model->hold_cdev) {
		kobject_get(&cdev->kobj);
		model->held_cdev = cdev;
	}
	return ret;
}
static void delete_cdev(struct cdev *cdev)
{
	for (unsigned int pin = 0; pin < 64; pin++) {
		if (model->cdevs[pin] != cdev) continue;
		if (!model->active_cdev[pin]) { model->invalid = true; return; }
		cdev_del(cdev); model->active_cdev[pin] = false; return;
	}
	model->invalid = true;
}
static struct device *create_device(const struct class *class, struct device *parent,
	dev_t dev, void *data, const char *format, ...)
{
	struct device *device;
	unsigned int pin = MINOR(dev);
	char name[80];
	va_list args;
	if (pin >= 64) { model->invalid = true; return ERR_PTR(-EINVAL); }
	model->attempted_node++;
	if (model->failure == NODE && pin == model->index) return ERR_PTR(-ENOMEM);
	va_start(args, format); vsnprintf(name, sizeof(name), format, args); va_end(args);
	device = device_create(class, parent, dev, data, "%s", name);
	if (!IS_ERR(device)) model->active_node[pin] = true;
	if (!IS_ERR(device) && model->early_open && pin == 7) {
		struct file *file;
		int ret = make_node("/dev/gpio-publishing-7", dev);
		if (ret) { model->invalid = true; return device; }
		file = open_node("/dev/gpio-publishing-7");
		model->early_result = PTR_ERR_OR_ZERO(file);
		if (!IS_ERR(file)) { filp_close(file, NULL); flush_delayed_fput(); }
	}
	return device;
}
static void destroy_device(const struct class *class, dev_t dev)
{
	unsigned int pin = MINOR(dev);
	if (pin >= 64 || !model->active_node[pin]) { model->invalid = true; return; }
	device_destroy(class, dev); model->active_node[pin] = false;
}
static struct proc_dir_entry *create_proc(const char *name, umode_t mode,
	struct proc_dir_entry *parent, cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	unsigned int index = !strcmp(name, "systemconfig");
	struct proc_dir_entry *entry;
	if (model->failure == PROC && model->index == index) return NULL;
	entry = cnc_proc_create(name, mode, parent, read, write, data);
	if (entry) model->proc[index] = true;
	return entry;
}
static void remove_proc(const char *name, struct proc_dir_entry *parent)
{
	unsigned int index = !strcmp(name, "systemconfig");
	cnc_proc_remove(name, parent); model->proc[index] = false;
}

#define alloc_chrdev_region reserve_dynamic
#define register_chrdev_region reserve_fixed
#define unregister_chrdev_region unreserve
#undef class_create
#define class_create create_class
#define class_destroy destroy_class
#undef kzalloc
#define kzalloc allocate
#define kfree deallocate
#define cdev_alloc allocate_cdev
#define cdev_add add_cdev
#define cdev_del delete_cdev
#define device_create create_device
#define device_destroy destroy_device
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#include "cnc-gpio-complete.h"
#undef alloc_chrdev_region
#undef register_chrdev_region
#undef unregister_chrdev_region
#undef class_create
#undef class_destroy
#undef kzalloc
#undef kfree
#undef cdev_alloc
#undef cdev_add
#undef cdev_del
#undef device_create
#undef device_destroy
#undef cnc_proc_create
#undef cnc_proc_remove

/* Emergency fixture teardown makes pre-fix failures reviewable without
 * leaking Linux registrations into later cases. Assertions run before this.
 */
static void emergency_cleanup(void)
{
	for (unsigned int i = 0; i < 2; i++) if (model->proc[i]) remove_proc(i ? "systemconfig" : "gpio", NULL);
	for (unsigned int pin = 0; pin < 64; pin++) {
		if (model->active_node[pin]) destroy_device(model->class, model->base + pin);
		if (model->active_cdev[pin]) delete_cdev(model->cdevs[pin]);
	}
	if (model->allocation) deallocate(model->allocation);
	if (model->class) destroy_class(model->class);
	if (model->region) unreserve(model->base, 64);
	if (model->held_cdev) { kobject_put(&model->held_cdev->kobj); model->held_cdev = NULL; }
	gpio_devices = NULL; cnc18xx_gpio_class = NULL;
	gpio_proc_entry = system_config_proc_entry = NULL;
	gpio_ready = gpio_region_registered = false;
	gpio_registered_lines = 0;
}
static void cleanup(void *unused)
{
	emergency_cleanup();
	WRITE_ONCE(cnc_soc_gpio, NULL);
	if (model->native_added) gpiochip_remove(&native.chip);
	if (model->provider) platform_device_unregister(model->provider);
}
static int case_init(struct kunit *test)
{
	unsigned long user;
	int ret;
	wait_for_initramfs();
	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL);
	if (ret) return ret;
	model->provider = platform_device_register_simple("cnc-gpio-kunit", -1, NULL, 0);
	if (IS_ERR(model->provider)) { ret = PTR_ERR(model->provider); model->provider = NULL; return ret; }
	memset(&native, 0, sizeof(native));
	native.base = (void __iomem *)model->registers;
	raw_spin_lock_init(&native.lock);
	native.chip.request = cnc_gpio_request;
	native.chip.free = cnc_gpio_free;
	native.chip.label = "cnc-gpio-kunit"; native.chip.parent = &model->provider->dev;
	native.chip.owner = THIS_MODULE; native.chip.base = -1; native.chip.ngpio = 64;
	native.chip.get_direction = cnc_get_direction; native.chip.direction_input = cnc_input;
	native.chip.direction_output = cnc_output; native.chip.get = cnc_get; native.chip.set = cnc_set;
	model->registers[0x24 / 4] = model->registers[0x38 / 4] = ~0U;
	ret = gpiochip_add_data(&native.chip, &native);
	if (ret) return ret;
	model->native_added = true; WRITE_ONCE(cnc_soc_gpio, &native);
	gpio_major = 0; gpio_nr_devs = 64;
	gpio_status1 = gpio_status2 = gpio_pinmux_status1 = gpio_pinmux_status2 = 0;
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user)) return -ENOMEM;
	model->user = (void __user *)user;
	return 0;
}
static void expect_empty(struct kunit *test)
{
	KUNIT_EXPECT_NULL(test, gpio_devices);
	KUNIT_EXPECT_NULL(test, cnc18xx_gpio_class);
	KUNIT_EXPECT_FALSE(test, gpio_ready || gpio_region_registered);
	KUNIT_EXPECT_EQ(test, gpio_registered_lines, 0U);
	KUNIT_EXPECT_FALSE(test, model->allocated || model->region || model->class || model->proc[0] || model->proc[1]);
	for (unsigned int pin = 0; pin < 64; pin++) {
		KUNIT_EXPECT_FALSE_MSG(test, model->active_cdev[pin], "cdev %u remains", pin);
		KUNIT_EXPECT_FALSE_MSG(test, model->active_node[pin], "node %u remains", pin);
	}
	KUNIT_EXPECT_FALSE(test, model->invalid);
}
static void close_file(void *file) { filp_close(file, NULL); flush_delayed_fput(); }
static void free_descriptor(void *desc) { gpiochip_free_own_desc(desc); }
static void expect_open_error(struct kunit *test, const char *path, int error)
{
	struct file *file = open_node(path);
	if (IS_ERR(file)) KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)error);
	else { KUNIT_FAIL(test, "open unexpectedly succeeded: %s", path); close_file(file); }
}
static struct file *managed_open(struct kunit *test, const char *path)
{
	struct file *file = open_node(path);
	if (!IS_ERR(file) && kunit_add_action_or_reset(test, close_file, file)) return ERR_PTR(-ENOMEM);
	return file;
}
static void native_claim_blocks_legacy_open_and_auxiliary_paths(struct kunit *test)
{
	struct gpio_desc *desc;
	struct file *file;
	struct gpio_cmd command = { .gpio = 10, .value = 1 };
	gpio_intr_param interrupt = { .enable = 1, .gpio_index = 10 };
	u32 registers[ARRAY_SIZE(model->registers)];

	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_ASSERT_EQ(test, make_node("/dev/native-owner", MKDEV(gpio_major, 10)), 0);
	KUNIT_ASSERT_EQ(test, make_node("/dev/native-other", MKDEV(gpio_major, 2)), 0);
	desc = gpiochip_request_own_desc(&native.chip, 10, "mmc-pwrseq-fixture", 0, GPIOD_OUT_LOW);
	KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, free_descriptor, desc), 0);
	memcpy(registers, model->registers, sizeof(registers));
	expect_open_error(test, "/dev/native-owner", -EBUSY);
	file = managed_open(test, "/dev/native-other");
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &command, sizeof(command)), 0UL);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_WRITE_GPIO, (unsigned long)model->user), (long)-EBUSY);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_READ_GPIO, (unsigned long)model->user), (long)-EBUSY);
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "wwgpio a 1", 10, NULL), -EBUSY);
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "rrgpio a", 8, NULL), -EBUSY);
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &interrupt, sizeof(interrupt)), 0UL);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_ENA_GPIO_INTR, (unsigned long)model->user), (long)-EINVAL);
	KUNIT_EXPECT_MEMEQ(test, model->registers, registers, sizeof(registers));
	kunit_release_action(test, close_file, file);
	kunit_release_action(test, free_descriptor, desc);
	file = managed_open(test, "/dev/native-owner");
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	kunit_release_action(test, close_file, file);
	cnc_gpio_exit(); expect_empty(test);
}
static void legacy_open_blocks_native_claim_until_close(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	for (unsigned int pin = 0; pin < 64; pin++) {
		struct gpio_desc *desc;
		struct file *file;
		char path[48];
		loff_t pos = 0;
		snprintf(path, sizeof(path), "/dev/legacy-owner-%u", pin);
		KUNIT_ASSERT_EQ(test, make_node(path, MKDEV(gpio_major, pin)), 0);
		file = managed_open(test, path);
		KUNIT_ASSERT_FALSE(test, IS_ERR(file));
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, "0", 1), 0UL);
		KUNIT_EXPECT_EQ(test, file->f_op->write(file, model->user, 1, &pos), (ssize_t)1);
		expect_open_error(test, path, -EBUSY);
		desc = gpiochip_request_own_desc(&native.chip, pin, "native-contender", 0, GPIOD_ASIS);
		if (IS_ERR(desc)) KUNIT_EXPECT_EQ(test, PTR_ERR(desc), (long)-EBUSY);
		else { KUNIT_FAIL(test, "native claim of legacy pin %u succeeded", pin); gpiochip_free_own_desc(desc); }
		kunit_release_action(test, close_file, file);
		desc = gpiochip_request_own_desc(&native.chip, pin, "native-after-close", 0, GPIOD_ASIS);
		KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
		gpiochip_free_own_desc(desc);
	}
	cnc_gpio_exit(); expect_empty(test);
}
static void temporary_cross_pin_commands_release_their_claims(struct kunit *test)
{
	struct gpio_cmd command = { .gpio = 42, .value = 1 };
	struct gpio_desc *desc;
	struct file *file;
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_ASSERT_EQ(test, make_node("/dev/cross-pin", MKDEV(gpio_major, 2)), 0);
	file = managed_open(test, "/dev/cross-pin");
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &command, sizeof(command)), 0UL);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_WRITE_GPIO, (unsigned long)model->user), 0L);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_READ_GPIO, (unsigned long)model->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&command, model->user, sizeof(command)), 0UL);
	KUNIT_EXPECT_EQ(test, command.value, 1);
	desc = gpiochip_request_own_desc(&native.chip, 42, "after-cross-pin", 0, GPIOD_ASIS);
	KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
	gpiochip_free_own_desc(desc);
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "wwgpio 2a 0", 11, NULL), 11);
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "rrgpio 2a", 9, NULL), 9);
	desc = gpiochip_request_own_desc(&native.chip, 42, "after-proc", 0, GPIOD_ASIS);
	KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
	gpiochip_free_own_desc(desc);
	/* An already-open legacy target must also reject another file's command. */
	{
		loff_t pos = 0;
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, "0", 1), 0UL);
		KUNIT_EXPECT_EQ(test, file->f_op->write(file, model->user, 1, &pos), (ssize_t)1);
		KUNIT_EXPECT_EQ(test, gpio_get_status_bit(2, 1), 0);
		KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "wwgpio 2 1", 10, NULL), -EBUSY);
	}
	command.gpio = 2;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &command, sizeof(command)), 0UL);
	KUNIT_ASSERT_EQ(test, make_node("/dev/cross-other", MKDEV(gpio_major, 3)), 0);
	{
		struct file *other = managed_open(test, "/dev/cross-other");
		KUNIT_ASSERT_FALSE(test, IS_ERR(other));
		KUNIT_EXPECT_EQ(test, other->f_op->unlocked_ioctl(other, CMD_WRITE_GPIO, (unsigned long)model->user), (long)-EBUSY);
		kunit_release_action(test, close_file, other);
	}
	kunit_release_action(test, close_file, file);
	cnc_gpio_exit(); expect_empty(test);
}
static void legacy_direction_tracks_gpiolib_irq_ownership(struct kunit *test)
{
	struct file *file;
	gpio_intr_param interrupt = { .enable = 1, .gpio_index = 10 };
	int ret;
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_ASSERT_EQ(test, make_node("/dev/irq-owner", MKDEV(gpio_major, 10)), 0);
	file = managed_open(test, "/dev/irq-owner");
	KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_SET_DIRECTION, 1), 0L);
	ret = gpiochip_lock_as_irq(&native.chip, 10);
	KUNIT_EXPECT_EQ(test, ret, -EIO);
	if (!ret) gpiochip_unlock_as_irq(&native.chip, 10);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_SET_DIRECTION, 0), 0L);
	KUNIT_ASSERT_EQ(test, gpiochip_lock_as_irq(&native.chip, 10), 0);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_SET_DIRECTION, 1), (long)-EIO);
	KUNIT_EXPECT_EQ(test, cnc_get_direction(&native.chip, 10), 1);
	gpiochip_unlock_as_irq(&native.chip, 10);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_SET_DIRECTION, 1), 0L);
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &interrupt, sizeof(interrupt)), 0UL);
	/* Missing IRQ mapper is explicit; configuring an IRQ still prepares input. */
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, CMD_ENA_GPIO_INTR, (unsigned long)model->user), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, cnc_get_direction(&native.chip, 10), 1);
	kunit_release_action(test, close_file, file);
	cnc_gpio_exit(); expect_empty(test);
}
static void sdk_irq_disable_ignores_unspecified_type_bits(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_EXPECT_EQ(test, (u32)CMD_ENA_GPIO_INTR, SDK_GPIO_IRQ_IOCTL);
	for (unsigned int pin = 0; pin < 64; pin++) {
		struct file *file;
		char path[48];
		snprintf(path, sizeof(path), "/dev/sdk-irq-%u", pin);
		KUNIT_ASSERT_EQ(test, make_node(path, MKDEV(gpio_major, pin)), 0);
		file = managed_open(test, path);
		KUNIT_ASSERT_FALSE(test, IS_ERR(file));
		for (unsigned int step = 0; step < 4; step++) {
			KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &sdk_gpio_irq_words[pin][step], sizeof(u32)), 0UL);
			KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, SDK_GPIO_IRQ_IOCTL,
				(unsigned long)model->user), step % 2 ? 0L : (long)-ENODEV);
			KUNIT_EXPECT_FALSE(test, gpio_devices[pin].events.requested);
		}
		{
			u32 invalid = sdk_gpio_irq_words[pin][1] | 1U;
			KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &invalid, sizeof(invalid)), 0UL);
			KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, SDK_GPIO_IRQ_IOCTL,
				(unsigned long)model->user), (long)-EINVAL);
		}
		kunit_release_action(test, close_file, file);
	}
	cnc_gpio_exit(); expect_empty(test);
}
static void sdk_direction_and_ascii_io_work_through_vfs_on_all_pins(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_EXPECT_EQ(test, (unsigned int)CMD_SET_DIRECTION, SDK_GPIO_DIRECTION_IOCTL);
	for (unsigned int pin = 0; pin < 64; pin++) {
		struct file *file;
		char path[40], byte;
		loff_t pos = 0;
		snprintf(path, sizeof(path), "/dev/gpio%u", pin);
		KUNIT_ASSERT_EQ(test, make_node(path, MKDEV(gpio_major, pin)), 0);
		file = open_node(path);
		KUNIT_ASSERT_FALSE(test, IS_ERR(file));
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_file, file), 0);
		KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, SDK_GPIO_DIRECTION_IOCTL, 0), 0L);
		model->inputs[pin / 32] = (pin & 1) ? BIT(pin % 32) : 0;
		KUNIT_EXPECT_EQ(test, file->f_op->read(file, model->user, 1, &pos), (ssize_t)1);
		KUNIT_ASSERT_EQ(test, copy_from_user(&byte, model->user, 1), 0UL);
		KUNIT_EXPECT_EQ(test, byte, (char)('0' + (pin & 1)));
		KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, SDK_GPIO_DIRECTION_IOCTL, 1), 0L);
		KUNIT_EXPECT_EQ(test, copy_to_user(model->user, "01", 2), 0UL);
		KUNIT_EXPECT_EQ(test, file->f_op->write(file, model->user, 2, &pos), (ssize_t)2);
		KUNIT_EXPECT_EQ(test, gpio_hw_read(pin), 1);
		kunit_release_action(test, close_file, file);
	}
	cnc_gpio_exit(); expect_empty(test);
}
static void node_failure_is_not_reported_as_success(struct kunit *test)
{
	model->failure = NODE; model->index = 7;
	KUNIT_EXPECT_EQ(test, cnc_gpio_init(), -ENOMEM);
	expect_empty(test);
}
static void each_registration_failure_rolls_back_and_allows_retry(struct kunit *test)
{
	static const int errors[] = {0, -EBUSY, -ENOMEM, -ENOMEM, -ENOMEM, -ENOSPC, -ENOMEM, -ENOMEM};
	unsigned int vectors = 0;
	for (int fail = REGION; fail <= PROC; fail++) {
		unsigned int count = fail >= CDEV_ALLOC && fail <= NODE ? 64 : fail == PROC ? 2 : 1;
		for (unsigned int index = 0; index < count; index++) {
			model->attempted_cdev = model->attempted_node = 0;
			model->attempted_cdev_alloc = 0;
			model->failure = fail; model->index = index;
			KUNIT_EXPECT_EQ_MSG(test, cnc_gpio_init(), errors[fail], "kind %d index %u", fail, index);
			KUNIT_EXPECT_EQ(test, model->attempted_cdev_alloc, fail < CDEV_ALLOC ? 0U : fail <= NODE ? index + 1 : 64U);
			KUNIT_EXPECT_EQ(test, model->attempted_cdev, fail < CDEV_ALLOC ? 0U : fail == CDEV_ALLOC ? index : fail <= NODE ? index + 1 : 64U);
			KUNIT_EXPECT_EQ(test, model->attempted_node, fail < CDEV_ALLOC ? 0U : fail <= CDEV ? index : fail == NODE ? index + 1 : 64U);
			expect_empty(test);
			KUNIT_ASSERT_FALSE(test, model->allocated || model->region || model->class || model->invalid);
			model->failure = OK;
			KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
			cnc_gpio_exit(); expect_empty(test);
			vectors++;
		}
	}
	kunit_info(test, "GPIO registration failure vectors: %u\n", vectors);
}
static void cdev_reference_survives_failed_publication(struct kunit *test)
{
	model->hold_cdev = true;
	model->failure = NODE; model->index = 7;
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), -ENOMEM);
	expect_empty(test);
	KUNIT_ASSERT_NOT_NULL(test, model->held_cdev);
	KUNIT_EXPECT_PTR_EQ(test, model->held_cdev->ops, &gpio_fops);
	KUNIT_EXPECT_EQ(test, kref_read(&model->held_cdev->kobj.kref), 1U);
	kobject_put(&model->held_cdev->kobj);
	model->held_cdev = NULL;
}
static void partially_published_device_rejects_open(struct kunit *test)
{
	model->early_open = true;
	KUNIT_ASSERT_EQ(test, cnc_gpio_init(), 0);
	KUNIT_EXPECT_EQ(test, model->early_result, -ENODEV);
	model->early_open = false;
	cnc_gpio_exit(); expect_empty(test);
	cnc_gpio_exit(); expect_empty(test);
}
static struct kunit_case gpio_cases[] = {
	KUNIT_CASE(sdk_direction_and_ascii_io_work_through_vfs_on_all_pins),
	KUNIT_CASE(node_failure_is_not_reported_as_success),
	KUNIT_CASE(each_registration_failure_rolls_back_and_allows_retry),
	KUNIT_CASE(partially_published_device_rejects_open),
	KUNIT_CASE(cdev_reference_survives_failed_publication),
	KUNIT_CASE(native_claim_blocks_legacy_open_and_auxiliary_paths),
	KUNIT_CASE(legacy_open_blocks_native_claim_until_close),
	KUNIT_CASE(temporary_cross_pin_commands_release_their_claims),
	KUNIT_CASE(legacy_direction_tracks_gpiolib_irq_ownership),
	KUNIT_CASE(sdk_irq_disable_ignores_unspecified_type_bits),
	{}
};
static struct kunit_suite gpio_suite = {
	.name = "cnc1800l-gpio-integration", .init = case_init, .test_cases = gpio_cases,
};
kunit_test_suite(gpio_suite);
MODULE_LICENSE("GPL");
