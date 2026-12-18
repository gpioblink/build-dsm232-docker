// SPDX-License-Identifier: GPL-2.0-only
/* Actual SDK frontend function bodies with real Linux file/usercopy/locks.
 * Only the hardware accessors and pin ownership bookkeeping are synthetic.
 * Registration/probe and electrical GPIO behavior are outside this harness.
 */
#include <kunit/test.h>
#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/mman.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "../../drivers/celestial/peripheral/cnc-gpio-events.h"

static int hardware_error, hardware_calls;
static int levels[64], directions[64];
static bool held[64];
static bool mux[64];
static bool claimed[64];

static int gpio_hw_request(unsigned int pin)
{
	if (hardware_error) return hardware_error;
	if (claimed[pin]) return -EBUSY;
	claimed[pin] = true;
	return 0;
}
static void gpio_hw_free(unsigned int pin) { claimed[pin] = false; }

static int gpio_hw_read(unsigned char pin)
{
	hardware_calls++;
	return hardware_error ?: levels[pin];
}
static int gpio_hw_write(unsigned char pin, unsigned char value)
{
	hardware_calls++;
	if (hardware_error)
		return hardware_error;
	levels[pin] = !!value;
	/* Original diagnostic bookkeeping also uses the output value. */
	held[pin] = !!value;
	return 0;
}
static int gpio_hw_set_direct(int pin, int direction)
{
	hardware_calls++;
	if (hardware_error)
		return hardware_error;
	directions[pin] = direction;
	return 0;
}
static void gpio_configure_status_bit(unsigned int pin, const char *command, char pinmux)
{
	held[pin] = !strcmp(command, "SET");
	if (pinmux) mux[pin] = held[pin];
}
static int gpio_get_status_bit(unsigned int pin, char pinmux)
{
	return held[pin] && (!pinmux || mux[pin]);
}
static unsigned int cnc_gpio_irq_map(unsigned int pin) { return 0; }
static irqreturn_t gpio_interrupt_handler(int irq, void *context) { return IRQ_HANDLED; }

/* Generated verbatim from the tracked production source by run.py. */
#include "cnc-gpio-frontend-slice.h"

struct gpio_frontend_test {
	struct inode inode;
	struct file file;
	void __user *user;
};

static int gpio_frontend_init(struct kunit *test)
{
	struct gpio_frontend_test *context = kunit_kzalloc(test, sizeof(*context), GFP_KERNEL);
	unsigned long user;
	unsigned int pin;

	if (!context)
		return -ENOMEM;
	gpio_devices = kunit_kcalloc(test, 64, sizeof(*gpio_devices), GFP_KERNEL);
	if (!gpio_devices)
		return -ENOMEM;
	for (pin = 0; pin < 64; pin++) {
		gpio_devices[pin].gpio_id = pin;
		cnc_gpio_events_init(&gpio_devices[pin].events);
	}
	/* This older slice harness starts after registration. The separate
	 * complete GPIO suite checks publication and failure rollback.
	 */
	gpio_ready = true;
	hardware_error = hardware_calls = 0;
	memset(levels, 0, sizeof(levels));
	memset(directions, 0, sizeof(directions));
	memset(held, 0, sizeof(held));
	memset(mux, 0, sizeof(mux));
	memset(claimed, 0, sizeof(claimed));
	context->inode.i_rdev = MKDEV(0, 2);
	context->file.f_inode = &context->inode;
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user))
		return -ENOMEM;
	context->user = (void __user *)user;
	test->priv = context;
	return 0;
}

static void gpio_zero_length_and_backend_errors(struct kunit *test)
{
	struct gpio_frontend_test *context = test->priv;
	char byte = 0;
	loff_t pos = 0;

	KUNIT_EXPECT_EQ(test, cnc_gpio_read(&context->file, NULL, 0, &pos), (ssize_t)0);
	KUNIT_EXPECT_EQ(test, hardware_calls, 0);
	hardware_error = -ENODEV;
	KUNIT_EXPECT_EQ(test, cnc_gpio_read(&context->file, context->user, 1, &pos), (ssize_t)-ENODEV);
	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file,
		CMD_SET_DIRECTION, GPIO_WRITE), -ENODEV);
	KUNIT_EXPECT_EQ(test, copy_to_user(context->user, "1", 1), 0UL);
	KUNIT_EXPECT_EQ(test, cnc_gpio_write(&context->file, context->user, 1, &pos), (ssize_t)-ENODEV);
	hardware_error = 0;
	levels[2] = 1;
	KUNIT_EXPECT_EQ(test, cnc_gpio_read(&context->file, context->user, 1, &pos), (ssize_t)1);
	KUNIT_EXPECT_EQ(test, copy_from_user(&byte, context->user, 1), 0UL);
	KUNIT_EXPECT_EQ(test, byte, '1');
}

static void gpio_low_output_preserves_exclusive_open(struct kunit *test)
{
	struct gpio_frontend_test *context = test->priv;
	loff_t pos = 0;

	KUNIT_ASSERT_EQ(test, cnc_gpio_open(&context->inode, &context->file), 0);
	KUNIT_EXPECT_EQ(test, copy_to_user(context->user, "0", 1), 0UL);
	KUNIT_EXPECT_EQ(test, cnc_gpio_write(&context->file, context->user, 1, &pos), (ssize_t)1);
	KUNIT_EXPECT_FALSE(test, held[2]);
	KUNIT_EXPECT_EQ(test, cnc_gpio_open(&context->inode, &context->file), -EBUSY);
	KUNIT_EXPECT_EQ(test, cnc_gpio_close(&context->inode, &context->file), 0);
	KUNIT_EXPECT_EQ(test, cnc_gpio_open(&context->inode, &context->file), 0);
	KUNIT_EXPECT_EQ(test, cnc_gpio_close(&context->inode, &context->file), 0);
}

static void gpio_ioctl_validates_usercopy_and_provider(struct kunit *test)
{
	struct gpio_frontend_test *context = test->priv;
	struct gpio_cmd command = { .gpio = 2, .value = 1 };
	gpio_intr_param request = { .enable = 1, .irq_type = 0, .gpio_index = 2 };

	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file, CMD_READ_GPIO, 0), -EFAULT);
	KUNIT_EXPECT_EQ(test, copy_to_user(context->user, &command, sizeof(command)), 0UL);
	hardware_error = -ENODEV;
	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file,
		CMD_WRITE_GPIO, (unsigned long)context->user), -ENODEV);
	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file,
		CMD_READ_GPIO, (unsigned long)context->user), -ENODEV);
	hardware_error = 0;
	command.gpio = 64;
	KUNIT_EXPECT_EQ(test, copy_to_user(context->user, &command, sizeof(command)), 0UL);
	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file,
		CMD_WRITE_GPIO, (unsigned long)context->user), -EINVAL);
	KUNIT_EXPECT_EQ(test, copy_to_user(context->user, &request, sizeof(request)), 0UL);
	KUNIT_EXPECT_EQ(test, cnc_gpio_ioctl(&context->inode, &context->file,
		CMD_ENA_GPIO_INTR, (unsigned long)context->user), -ENODEV);
	KUNIT_EXPECT_FALSE(test, gpio_devices[2].events.requested);
}

static void gpio_proc_short_commands_are_bounded(struct kunit *test)
{
	static const char * const invalid[] = { "", "wwgpio", "wwgpio ", "rrgpio", "wwgpio ff 0", "wwgpio 2 0 junk" };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(invalid); i++)
		KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, invalid[i], strlen(invalid[i]), NULL), -EINVAL);
	KUNIT_EXPECT_EQ(test, hardware_calls, 0);
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "wwgpio 2 1", 10, NULL), 10);
	KUNIT_EXPECT_EQ(test, levels[2], 1);
	KUNIT_EXPECT_EQ(test, directions[2], GPIO_WRITE);
	hardware_error = -ENODEV;
	KUNIT_EXPECT_EQ(test, gpio_proc_write(NULL, "rrgpio 2", 8, NULL), -ENODEV);
}

static void kernel_unpacks_xz_initramfs(struct kunit *test)
{
	static const char expected[] = "DSM232 initramfs: xz crc32 dict=1MiB\n";
	char buffer[sizeof(expected)] = {};
	struct file *file;
	loff_t offset = 0;
	ssize_t bytes;

	/* Built-in tests run before the kernel's normal initramfs wait. */
	wait_for_initramfs();
	/* Linux 7.3 isolates kthreads in nullfs. Resolve this known fixture
	 * in the initial userspace root, as the initramfs unpacker itself does.
	 */
	scoped_with_init_fs()
		file = filp_open("/dsm232-initramfs-format.txt", O_RDONLY, 0);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(file), "open failed: %ld", PTR_ERR(file));
	bytes = kernel_read(file, buffer, sizeof(buffer), &offset);
	filp_close(file, NULL);
	KUNIT_EXPECT_EQ(test, bytes, (ssize_t)(sizeof(expected) - 1));
	KUNIT_EXPECT_STREQ(test, buffer, expected);
}

static struct kunit_case gpio_frontend_cases[] = {
	KUNIT_CASE(gpio_zero_length_and_backend_errors),
	KUNIT_CASE(gpio_low_output_preserves_exclusive_open),
	KUNIT_CASE(gpio_ioctl_validates_usercopy_and_provider),
	KUNIT_CASE(gpio_proc_short_commands_are_bounded),
	KUNIT_CASE(kernel_unpacks_xz_initramfs),
	{}
};
static struct kunit_suite gpio_frontend_suite = {
	.name = "cnc1800l-gpio-frontend",
	.init = gpio_frontend_init,
	.test_cases = gpio_frontend_cases,
};
kunit_test_suite(gpio_frontend_suite);
MODULE_LICENSE("GPL");
