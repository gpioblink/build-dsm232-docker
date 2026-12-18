// SPDX-License-Identifier: GPL-2.0-only
/* Production platform setup/cleanup with injected resource API failures.
 * The resource APIs below are a model, not real MMIO or physical IRQs.
 */
#include <kunit/test.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/semaphore.h>
#include <linux/spinlock.h>

#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "cnc-xport-header.h"

#define NODE_COUNT (1 + XPORT_MAX_CHL_NUM + MAX_FILTER_NUM)
enum failure {
	NO_FAILURE, MEMORY_REQUEST, MEMORY_MAP, HARDWARE_INIT,
	IRQ0_MAP, IRQ1_MAP, IRQ0_REQUEST, IRQ1_REQUEST, PLATFORM_REGISTER,
	CLASS_CREATE, NODE_CREATE, PROC_CREATE, CHRDEV_REGISTER,
};
struct lifetime_model {
	enum failure fail;
	int failed_node;
	bool region, memory, dma, hardware, irq[2], platform, class, proc, chrdev;
	u32 enabled[2];
	unsigned int nodes;
	dev_t numbers[NODE_COUNT];
	bool invalid;
};
static struct lifetime_model state;
static struct platform_device platform;
static struct device nodes[NODE_COUNT];
static struct resource memory_resource;
static struct class device_class;
static char memory_backing, static_registers;
void __iomem *xport_mem_base, *xport_regs_base;
static struct class *cnc180x_xport_class;
static struct platform_device *xport_pdev;
static struct proc_dir_entry *xport_proc_entry;
static unsigned int irq0_dev_id = XPORT_IRQ0_ID, irq1_dev_id = XPORT_IRQ1_ID;
static unsigned int xport_irq_numbers[2];
static wait_queue_head_t filter_wait_queue[MAX_FILTER_NUM];
static const struct file_operations xport_fops = { .owner = THIS_MODULE };

#define VA_XPORT_BASE (&static_registers)
#define require(condition) do { if (!(condition)) state.invalid = true; } while (0)

static void __iomem *model_ioremap(phys_addr_t start, size_t length)
{
	require(start == XPORT_MEM_BASE && length == XPORT_MEM_SIZE && state.region && !state.memory);
	if (state.fail == MEMORY_MAP)
		return NULL;
	state.memory = true;
	return (void __iomem *)&memory_backing;
}

static void model_iounmap(volatile void __iomem *address)
{
	if (address == (void __iomem *)&memory_backing) {
		require(state.memory && !state.irq[0] && !state.irq[1] && !state.chrdev && !state.proc && !state.nodes);
		state.memory = false;
	} else {
		/* Includes accidental unmapping of the static register window. */
		state.invalid = true;
	}
}

static struct resource *model_request_memory(resource_size_t start, resource_size_t length, const char *name)
{
	require(start == XPORT_MEM_BASE && length == XPORT_MEM_SIZE && !state.region);
	if (state.fail == MEMORY_REQUEST)
		return NULL;
	state.region = true;
	return &memory_resource;
}

static void model_release_memory(resource_size_t start, resource_size_t length)
{
	require(start == XPORT_MEM_BASE && length == XPORT_MEM_SIZE && state.region && !state.memory);
	state.region = false;
}

static void model_writel(int address, int value)
{
	unsigned int index = address == XPORT_INT_ENB_ADDR0 ? 0 : 1;

	require(address == XPORT_INT_ENB_ADDR0 || address == XPORT_INT_ENB_ADDR1);
	require(state.memory && xport_regs_base == (void __iomem *)VA_XPORT_BASE && value == 0);
	state.enabled[index] = value;
}

static void model_dma_init(void)
{
	require(state.memory && !state.enabled[0] && !state.enabled[1]);
	state.dma = true;
}

static int model_hw_init(void)
{
	require(state.dma && state.memory);
	if (state.fail == HARDWARE_INIT)
		return -ERANGE;
	state.hardware = true;
	return 0;
}

static unsigned int model_irq_map(unsigned int hardware)
{
	require(hardware == XPORT_IRQ0 || hardware == XPORT_IRQ1);
	if ((hardware == XPORT_IRQ0 && state.fail == IRQ0_MAP) ||
	    (hardware == XPORT_IRQ1 && state.fail == IRQ1_MAP))
		return 0;
	return hardware + 1000;
}

static irqreturn_t model_handler(int irq, void *data)
{
	return IRQ_HANDLED;
}

static int model_request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags,
			     const char *name, void *data)
{
	unsigned int index = irq == XPORT_IRQ0 + 1000 ? 0 : 1;

	require(irq == XPORT_IRQ0 + 1000 || irq == XPORT_IRQ1 + 1000);
	require(state.memory && state.hardware && state.dma && !state.irq[index] && !state.enabled[index]);
	require(handler == model_handler && !flags && data == (index ? &irq1_dev_id : &irq0_dev_id));
	if (state.fail == (index ? IRQ1_REQUEST : IRQ0_REQUEST))
		return -EBUSY;
	state.irq[index] = true;
	return 0;
}

static void model_free_irq(unsigned int irq, void *data)
{
	unsigned int index = irq == XPORT_IRQ0 + 1000 ? 0 : 1;

	require(state.irq[index] && state.memory && !state.enabled[index]);
	require(data == (index ? &irq1_dev_id : &irq0_dev_id));
	state.irq[index] = false;
}

static struct platform_device *model_platform_register(const char *name, int id,
					const struct resource *resources, unsigned int count)
{
	require(state.irq[0] && state.irq[1] && !state.platform && !resources && !count);
	if (state.fail == PLATFORM_REGISTER)
		return ERR_PTR(-EPROBE_DEFER);
	state.platform = true;
	return &platform;
}

static void model_platform_unregister(struct platform_device *device)
{
	require(device == &platform && state.platform && !state.class && !state.proc && !state.chrdev);
	state.platform = false;
}

static struct class *model_class_create(const char *name)
{
	require(state.platform && !state.class);
	if (state.fail == CLASS_CREATE)
		return ERR_PTR(-EEXIST);
	state.class = true;
	return &device_class;
}

static void model_class_destroy(const struct class *class)
{
	require(class == &device_class && state.class && !state.nodes && !state.proc && !state.chrdev);
	state.class = false;
}

static struct device *model_device_create(const struct class *class, struct device *parent,
					  dev_t number, void *data, const char *format, const char *name)
{
	unsigned int index = state.nodes;
	dev_t expected;
	char expected_name[32];

	require(state.class && class == &device_class && parent == &platform.dev && index < NODE_COUNT);
	if (state.fail == NODE_CREATE && index == state.failed_node)
		return ERR_PTR(-ENOSPC);
	if (!index) {
		expected = MKDEV(XPORT_MAJOR, XPORT_MINOR);
		strscpy(expected_name, "cnc_xport");
	} else if (index <= XPORT_MAX_CHL_NUM) {
		expected = MKDEV(XPORT_MAJOR, XPORT_MINOR_CHL(index - 1));
		snprintf(expected_name, sizeof(expected_name), "channel_%u", index - 1);
	} else {
		unsigned int filter = index - XPORT_MAX_CHL_NUM - 1;

		expected = MKDEV(XPORT_MAJOR, XPORT_MINOR_FT_BASE + filter);
		snprintf(expected_name, sizeof(expected_name), "xport_filter%u", filter);
	}
	require(number == expected && !strcmp(format, "%s") && !strcmp(name, expected_name));
	state.numbers[state.nodes++] = number;
	return &nodes[index];
}

static void model_device_destroy(const struct class *class, dev_t number)
{
	require(state.nodes && state.class && class == &device_class);
	if (state.nodes)
		require(number == state.numbers[--state.nodes]);
}

static int model_proc_write(struct file *file, const char *buffer, unsigned long length, void *data)
{
	return length;
}

static struct proc_dir_entry *model_proc_create(const char *name, umode_t mode, struct proc_dir_entry *parent,
			void *read, typeof(model_proc_write) *write, void *data)
{
	require(state.platform && state.class && state.nodes == NODE_COUNT && !state.proc);
	if (state.fail == PROC_CREATE)
		return NULL;
	state.proc = true;
	return (struct proc_dir_entry *)&state.proc;
}

static void model_proc_remove(const char *name, struct proc_dir_entry *parent)
{
	require(state.proc && state.memory && state.platform && state.irq[0] && state.irq[1]);
	state.proc = false;
}

static int model_register_chrdev(unsigned int major, const char *name, const struct file_operations *fops)
{
	require(state.memory && state.platform && state.class && state.proc && state.nodes == NODE_COUNT);
	require(state.irq[0] && state.irq[1] && state.hardware && state.dma && !state.chrdev);
	require(major == XPORT_MAJOR && fops == &xport_fops);
	if (state.fail == CHRDEV_REGISTER)
		return -EBUSY;
	state.chrdev = true;
	return 0;
}

static void model_unregister_chrdev(unsigned int major, const char *name)
{
	require(state.chrdev && state.memory && state.irq[0] && state.irq[1] && major == XPORT_MAJOR);
	state.chrdev = false;
}

#undef request_irq
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#define ioremap model_ioremap
#define iounmap model_iounmap
#define request_mem_region model_request_memory
#define release_mem_region model_release_memory
#define xport_writel model_writel
#define xport_dma_init model_dma_init
#define xport_hw_init model_hw_init
#define cnc_irq_map model_irq_map
#define xport_irq0 model_handler
#define xport_irq1 model_handler
#define request_irq model_request_irq
#define free_irq model_free_irq
#define platform_device_register_simple model_platform_register
#define platform_device_unregister model_platform_unregister
#define class_create model_class_create
#define class_destroy model_class_destroy
#define device_create model_device_create
#define device_destroy model_device_destroy
#define xport_proc_write model_proc_write
#define cnc_proc_create model_proc_create
#define cnc_proc_remove model_proc_remove
#define register_chrdev model_register_chrdev
#define unregister_chrdev model_unregister_chrdev
#include "cnc-xport-lifetime.h"

static void reset_model(enum failure failure)
{
	memset(&state, 0, sizeof(state));
	state.enabled[0] = state.enabled[1] = U32_MAX;
	state.fail = failure;
	state.failed_node = -1;
}

static void expect_released(struct kunit *test)
{
	KUNIT_EXPECT_FALSE(test, state.region || state.memory || state.irq[0] || state.irq[1] ||
		state.platform || state.class || state.proc || state.chrdev || state.nodes || state.invalid);
}

static void platform_ready_before_publish_and_irqs_freed_before_unmap(struct kunit *test)
{
	reset_model(NO_FAILURE);
	KUNIT_ASSERT_EQ(test, xport_init(), 0);
	KUNIT_EXPECT_EQ(test, state.nodes, (unsigned int)NODE_COUNT);
	KUNIT_EXPECT_TRUE(test, state.chrdev && state.proc);
	/* Emulate userspace enabling both hardware interrupt banks. */
	state.enabled[0] = state.enabled[1] = U32_MAX;
	xport_exit();
	expect_released(test);
}

static void every_platform_failure_unwinds_acquired_resources(struct kunit *test)
{
	static const struct { enum failure failure; int error; } cases[] = {
		{ MEMORY_REQUEST, -EBUSY }, { MEMORY_MAP, -ENOMEM },
		{ HARDWARE_INIT, -ERANGE }, { IRQ0_MAP, -ENXIO }, { IRQ1_MAP, -ENXIO },
		{ IRQ0_REQUEST, -EBUSY }, { IRQ1_REQUEST, -EBUSY },
		{ PLATFORM_REGISTER, -EPROBE_DEFER }, { CLASS_CREATE, -EEXIST },
		{ PROC_CREATE, -ENOMEM }, { CHRDEV_REGISTER, -EBUSY },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		reset_model(cases[i].failure);
		KUNIT_EXPECT_EQ_MSG(test, xport_init(), cases[i].error, "failure stage %u", i);
		expect_released(test);
		state.fail = NO_FAILURE;
		KUNIT_ASSERT_EQ(test, xport_init(), 0);
		xport_exit();
		expect_released(test);
	}
}

static void each_device_failure_removes_only_created_nodes(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < NODE_COUNT; i++) {
		reset_model(NODE_CREATE);
		state.failed_node = i;
		KUNIT_EXPECT_EQ_MSG(test, xport_init(), -ENOSPC, "node %u", i);
		expect_released(test);
		state.fail = NO_FAILURE;
		KUNIT_ASSERT_EQ(test, xport_init(), 0);
		xport_exit();
		expect_released(test);
	}
}

static struct kunit_case lifetime_cases[] = {
	KUNIT_CASE(platform_ready_before_publish_and_irqs_freed_before_unmap),
	KUNIT_CASE(every_platform_failure_unwinds_acquired_resources),
	KUNIT_CASE(each_device_failure_removes_only_created_nodes),
	{}
};
static struct kunit_suite lifetime_suite = {
	.name = "cnc1800l-media-xport-lifetime",
	.test_cases = lifetime_cases,
};
kunit_test_suite(lifetime_suite);
MODULE_LICENSE("GPL");
