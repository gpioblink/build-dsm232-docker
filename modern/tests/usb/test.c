// SPDX-License-Identifier: GPL-2.0-only
/* Real OF/platform/regmap/USB allocation APIs. Host controllers are not
 * registered: EHCI setup, MMIO and syscon/delay/query hardware are fixtures. */
#include <kunit/test.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/of_fdt.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/regmap.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include <linux/usb/ehci_pdriver.h>
#include "../../drivers/usb/host/ehci.h"
#include "cnc-usb-tree.h"
#include "cnc-usb-sdk-clocks.h"

struct model {
	struct regmap *map;
	u32 regs[0x400 / 4], sdk_regs[0x400 / 4], hci[2][0x1000 / 4];
	void *tree_memory;
	struct device_node *root, *usb, *ehci, *ohci;
	struct platform_device *parent, *foreign;
	struct device *foreign_root;
	struct notifier_block notifier;
	struct usb_hcd *hcd;
	struct platform_device *hcd_device;
	bool driver_registered, notifier_registered, bound, removing, invalid;
	bool disabled, missing_child, after_effect, error_seen, rollback, fail_rollback;
	int lookup_error, population_error, probe_result, setup_error;
	unsigned int reads, writes, fail_read, fail_write, children, added, deleted;
	unsigned int delays, lookup_calls, setup_calls, probes;
	unsigned int allocations, additions, fail_allocation, fail_addition;
	bool fail_data;
	bool mutate_unrelated;
};
static struct model *m;
#define check(c) do { if (!(c)) m->invalid = true; } while (0)
static int bus_read(void *ctx, unsigned int reg, unsigned int *value)
{
	check(reg < sizeof(m->regs) && !(reg & 3));
	m->reads++;
	if (m->reads == m->fail_read) { m->error_seen = m->rollback = true; return -EIO; }
	*value = m->regs[reg / 4]; return 0;
}
static int bus_write(void *ctx, unsigned int reg, unsigned int value)
{
	check(reg < sizeof(m->regs) && !(reg & 3));
	if (m->removing || m->rollback) check(!m->children);
	m->writes++;
	if (m->error_seen && m->fail_rollback) return -EIO;
	if (m->writes == m->fail_write) {
		if (m->after_effect) m->regs[reg / 4] = value;
		m->error_seen = m->rollback = true; return -EIO;
	}
	m->regs[reg / 4] = value; return 0;
}
static const struct regmap_bus bus = {.reg_read=bus_read, .reg_write=bus_write};
static const struct regmap_config config = {.reg_bits=32, .val_bits=32, .reg_stride=4, .max_register=0x3fc};
static struct regmap *lookup(struct device_node *np, const char *name)
{
	check(np == m->usb && !strcmp(name, "celestial,clock-syscon")); m->lookup_calls++;
	return m->lookup_error ? ERR_PTR(m->lookup_error) : m->map;
}
static int is_disabled(void) { return m->disabled; }
static void delay(unsigned long us) { check(us == 100); m->delays += us; }
static u32 read32(const volatile void __iomem *p)
{
	for (unsigned int i = 0; i < 2; i++) {
		unsigned long start = (unsigned long)m->hci[i], addr = (unsigned long)p;
		if (addr >= start && addr + 4 <= start + sizeof(m->hci[i])) return READ_ONCE(*(u32 *)p);
	}
	m->invalid = true; return 0;
}
static void write32(u32 value, volatile void __iomem *p)
{
	check((unsigned long)p >= (unsigned long)m->hci[0] &&
	      (unsigned long)p + 4 <= (unsigned long)m->hci[0] + sizeof(m->hci[0]));
	WRITE_ONCE(*(u32 *)p, value);
}
static struct platform_device *allocate(struct device_node *node, const char *id, struct device *parent)
{
	if (++m->allocations == m->fail_allocation) return NULL;
	return of_device_alloc(node, id, parent);
}
static int add_data(struct platform_device *pdev, const void *data, size_t size)
{
	return m->fail_data ? -ENOMEM : platform_device_add_data(pdev, data, size);
}
static int add_device(struct platform_device *pdev)
{
	check((m->regs[0x200 / 4] & BIT(4)) && (m->regs[0x218 / 4] & 3) == 3);
	if (++m->additions == m->fail_addition) return -EIO;
	return of_device_add(pdev);
}
static int populate(struct platform_device *pdev);

#undef readl
#undef writel
#undef udelay
#define readl read32
#define writel write32
#define udelay delay
#define usb_disabled is_disabled
#define syscon_regmap_lookup_by_phandle lookup
#define of_device_alloc allocate
#define platform_device_add_data add_data
#define of_device_add add_device
/* Rename the subject helper to wrap its result, never its child operations. */
#define cnc_usb_populate real_populate
#include "cnc-usb-body.h"
#undef readl
#undef writel
#undef udelay
#undef usb_disabled
#undef syscon_regmap_lookup_by_phandle
#undef of_device_alloc
#undef platform_device_add_data
#undef of_device_add
#undef cnc_usb_populate

static int populate(struct platform_device *pdev)
{
	int ret = real_populate(pdev);
	if (ret) return ret;
	if (m->missing_child) {
		struct platform_device *child = of_find_device_by_node(m->ohci);
		if (!child) { m->invalid = true; return -ENODEV; }
		of_platform_device_destroy(&child->dev, NULL); platform_device_put(child);
	}
	if (m->population_error) {
		if (m->mutate_unrelated) { m->regs[0x200 / 4] ^= BIT(20); m->regs[0x218 / 4] ^= BIT(24); }
		m->rollback = true; return m->population_error;
	}
	return 0;
}

static int setup_delegate(struct usb_hcd *hcd)
{
	m->setup_calls++;
	struct ehci_hcd *ehci = hcd_to_ehci(hcd);
	check(ehci->caps == (void *)m->hci[0] + 0x100);
	if (m->setup_error) return m->setup_error;
	ehci->regs = (void *)ehci->caps + HC_LENGTH(ehci, read32(&ehci->caps->hc_capbase));
	ehci->need_io_watchdog = 1; return 0;
}
#define ehci_setup setup_delegate
#include "cnc-usb-reset-wrapper.h"
#undef ehci_setup

static u32 sdk_clk_read(unsigned int address) { return m->sdk_regs[(address & 0xfff) / 4]; }
static void sdk_clk_write(unsigned int address, unsigned int value) { m->sdk_regs[(address & 0xfff) / 4] = value; }
#define df_clk_read sdk_clk_read
#define df_clk_write sdk_clk_write
#define readl read32
#include "cnc-usb-sdk.h"
#undef readl
#undef df_clk_read
#undef df_clk_write

static int record_probe(struct platform_device *pdev)
{
	m->parent = pdev; m->probes++;
	m->probe_result = cnc_usb_probe(pdev); m->bound = !m->probe_result;
	return m->probe_result;
}
static void record_remove(struct platform_device *pdev)
{
	m->removing = true; cnc_usb_remove(pdev); m->removing = m->bound = false;
}
static int observe(struct notifier_block *nb, unsigned long action, void *data)
{
	struct device *dev = data;
	if (!m->parent || dev->parent != &m->parent->dev) return NOTIFY_DONE;
	if (action == BUS_NOTIFY_ADD_DEVICE) { m->children++; m->added++; }
	if (action == BUS_NOTIFY_DEL_DEVICE) {
		check(m->children && (m->regs[0x218 / 4] & 3) == 3);
		m->children--; m->deleted++;
	}
	return NOTIFY_DONE;
}
static void free_hcd(void)
{
	if (m->hcd) { usb_put_hcd(m->hcd); m->hcd = NULL; }
	if (m->hcd_device) { platform_set_drvdata(m->hcd_device, NULL); platform_device_put(m->hcd_device); m->hcd_device = NULL; }
}
static void stop_parent(void)
{
	free_hcd();
	if (m->parent) {
		platform_device_unregister(m->parent);
		check(!m->children);
		of_node_clear_flag(m->usb, OF_POPULATED); m->parent = NULL;
	}
}
static void cleanup(void *unused)
{
	stop_parent();
	if (m->foreign) of_platform_device_destroy(&m->foreign->dev, NULL);
	if (!IS_ERR_OR_NULL(m->foreign_root)) root_device_unregister(m->foreign_root);
	if (m->driver_registered) platform_driver_unregister(&cnc_usb_driver);
	if (m->notifier_registered) bus_unregister_notifier(&platform_bus_type, &m->notifier);
	if (!IS_ERR_OR_NULL(m->map)) regmap_exit(m->map);
	synchronize_rcu(); kfree(m->tree_memory);
	cnc_usb_driver.probe = cnc_usb_probe; cnc_usb_driver.remove = cnc_usb_remove;
}
static void seed(u32 reset, u32 bypass)
{
	m->regs[0x200 / 4] = m->sdk_regs[0x200 / 4] = reset;
	m->regs[0x218 / 4] = m->sdk_regs[0x218 / 4] = bypass;
	m->reads = m->writes = m->delays = m->lookup_calls = 0;
	m->allocations = m->additions = 0;
	m->rollback = m->error_seen = false;
}
static int init_case(struct kunit *test)
{
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	int ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->tree_memory = of_fdt_unflatten_tree((const unsigned long *)usb_model_tree, NULL, &m->root);
	if (!m->tree_memory) return -ENOMEM;
	m->usb = of_get_child_by_name(m->root, "usb-host"); if (!m->usb) return -ENOENT;
	m->ehci = of_get_compatible_child(m->usb, "generic-ehci"); m->ohci = of_get_compatible_child(m->usb, "generic-ohci");
	if (!m->ehci || !m->ohci) return -ENOENT;
	m->map = regmap_init(NULL, &bus, m, &config); if (IS_ERR(m->map)) return PTR_ERR(m->map);
	m->notifier.notifier_call = observe;
	ret = bus_register_notifier(&platform_bus_type, &m->notifier); if (ret) return ret; m->notifier_registered = true;
	cnc_usb_driver.probe = record_probe; cnc_usb_driver.remove = record_remove;
	/* Deterministic explicit retry, with the subject's original defer
	 * return captured above. No background deferred-probe race in UML.
	 */
	cnc_usb_driver.prevent_deferred_probe = true;
	cnc_usb_driver.driver.probe_type = PROBE_FORCE_SYNCHRONOUS;
	ret = platform_driver_register(&cnc_usb_driver); if (ret) return ret; m->driver_registered = true;
	seed(0xa5a50010, 0x5a5a0000); return 0;
}
static void start_parent(struct kunit *test)
{
	struct platform_device *parent = of_platform_device_create(m->usb, "cnc-usb-model-parent", NULL);
	KUNIT_ASSERT_NOT_NULL(test, parent); KUNIT_EXPECT_PTR_EQ(test, m->parent, parent);
}
static struct platform_device *child_device(struct kunit *test, struct device_node *np)
{
	struct platform_device *child = of_find_device_by_node(np); KUNIT_ASSERT_NOT_NULL(test, child); return child;
}
static struct usb_hcd *make_hcd(struct kunit *test)
{
	static const struct hc_driver driver = {.description="cnc-usb-model", .flags=HCD_MEMORY | HCD_USB2, .hcd_priv_size=sizeof(struct ehci_hcd)};
	m->hcd_device = child_device(test, m->ehci);
	m->hcd = usb_create_hcd(&driver, &m->hcd_device->dev, "cnc-usb-model"); KUNIT_ASSERT_NOT_NULL(test, m->hcd);
	m->hcd->regs = (void __iomem *)m->hci[0]; m->hci[0][0x100 / 4] = 0x01000020;
	return m->hcd;
}
static void status(struct device_node *np, const char *value)
{
	struct property *property = of_find_property(np, "status", NULL);
	check(property); if (!property) return;
	/* Seed a detached fixture before any device is created. This is not
	 * a test of live OF status mutation or overlay notifications.
	 */
	property->value = (void *)value; property->length = strlen(value) + 1;
}
static void real_dt_population_hands_ehci_platform_data_to_reset(struct kunit *test)
{
	start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0); KUNIT_EXPECT_EQ(test, m->children, 2U);
	struct platform_device *child = child_device(test, m->ehci);
	KUNIT_EXPECT_PTR_NE(test, child->dev.platform_data, &cnc_ehci_data);
	KUNIT_ASSERT_NOT_NULL(test, child->dev.platform_data);
	KUNIT_EXPECT_MEMEQ(test, child->dev.platform_data, &cnc_ehci_data, sizeof(cnc_ehci_data));
	KUNIT_EXPECT_EQ(test, child->resource[0].start, (resource_size_t)0x80200000);
	KUNIT_EXPECT_EQ(test, child->resource[0].end, (resource_size_t)0x80200fff);
	KUNIT_EXPECT_EQ(test, child->dev.coherent_dma_mask, DMA_BIT_MASK(32)); KUNIT_EXPECT_PTR_EQ(test, child->dev.driver, NULL);
	platform_device_put(child);
	struct usb_hcd *hcd = make_hcd(test);
	KUNIT_ASSERT_EQ(test, ehci_platform_reset(hcd), 0); KUNIT_EXPECT_EQ(test, m->setup_calls, 1U);
	KUNIT_EXPECT_PTR_EQ(test, hcd_to_ehci(hcd)->regs, (void *)m->hci[0] + 0x120);
	KUNIT_EXPECT_EQ(test, m->hci[0][0x110 / 4], 3U); KUNIT_EXPECT_PTR_EQ(test, hcd->self.root_hub, NULL);
	m->setup_error = -ETIMEDOUT; KUNIT_EXPECT_EQ(test, ehci_platform_reset(hcd), -ETIMEDOUT);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void startup_and_removal_match_64_sdk_snapshots(struct kunit *test)
{
	u32 random = 0x1743859a;
	for (unsigned int i = 0; i < 64; i++) {
		seed(random, random ^ 0x5a5a5a5a); start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0);
		sdk_clock_usb_reset(_do_reset); sdk_clock_usb_reset(_do_set); sdk_clock_usb1phy_bypassenable();
		KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4], m->sdk_regs[0x200 / 4]);
		KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], m->sdk_regs[0x218 / 4]); KUNIT_EXPECT_EQ(test, m->delays, 200U);
		stop_parent(); sdk_clock_usb1phy_bypassdisable();
		KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], m->sdk_regs[0x218 / 4]); KUNIT_EXPECT_EQ(test, m->children, 0U);
		random = random * 1664525U + 1013904223U;
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SDK USB start/stop snapshots: 64\n");
}
static void ehci_host_modes_match_256_sdk_vectors(struct kunit *test)
{
	start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0); struct usb_hcd *hcd = make_hcd(test);
	u32 random = 0xfedcba98;
	for (unsigned int i = 0; i < 64; i++) for (u32 mode = 0; mode < 4; mode++) {
		u32 value = (random & ~3U) | mode; unsigned int setups = m->setup_calls;
		m->hci[0][0x110 / 4] = m->hci[1][0x110 / 4] = value; hcd_to_ehci(hcd)->caps = NULL;
		int actual = ehci_platform_reset(hcd);
		hcd->regs = (void *)m->hci[1] + 0x100; int expected = sdk_usb_hcd_cnc18xx_make_hc(hcd); hcd->regs = (void *)m->hci[0];
		KUNIT_EXPECT_EQ(test, actual, expected); KUNIT_EXPECT_EQ(test, m->hci[0][0x110 / 4], m->hci[1][0x110 / 4]);
		KUNIT_EXPECT_EQ(test, m->setup_calls - setups, (mode == 0 || mode == 3) ? 1U : 0U);
		if (mode == 1 || mode == 2) KUNIT_EXPECT_PTR_EQ(test, hcd_to_ehci(hcd)->caps, NULL);
		KUNIT_EXPECT_PTR_EQ(test, hcd->self.root_hub, NULL); random = random * 1103515245U + 12345U;
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SDK EHCI mode vectors: 256\n");
}
static void regmap_faults_restore_owned_bits_and_allow_retry(struct kunit *test)
{
	unsigned int vectors = 0;
	for (unsigned int kind = 0; kind < 3; kind++) for (unsigned int point = 1; point <= (kind ? 3 : 5); point++) {
		seed(0xa5a50010, 0x5a5a0000); m->fail_read = kind ? 0 : point; m->fail_write = kind ? point : 0; m->after_effect = kind == 2;
		start_parent(test); KUNIT_EXPECT_EQ(test, m->probe_result, -EIO); KUNIT_EXPECT_FALSE(test, m->bound);
		KUNIT_EXPECT_EQ(test, m->children, 0U); KUNIT_EXPECT_PTR_EQ(test, platform_get_drvdata(m->parent), NULL);
		KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4], 0xa5a50010U); KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], 0x5a5a0000U);
		stop_parent(); m->fail_read = m->fail_write = 0; m->after_effect = false; m->rollback = m->error_seen = false;
		start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0); stop_parent(); vectors++;
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "USB regmap fault vectors: %u\n", vectors);
}
static void child_registration_failures_unwind_and_retry(struct kunit *test)
{
	for (unsigned int point = 0; point < 5; point++) {
		seed(0xa5a50010, 0x5a5a0000);
		m->fail_allocation = point < 2 ? point + 1 : 0;
		m->fail_data = point == 2;
		m->fail_addition = point >= 3 ? point - 2 : 0;
		start_parent(test);
		KUNIT_EXPECT_EQ(test, m->probe_result, point < 3 ? -ENOMEM : -EIO);
		KUNIT_EXPECT_FALSE(test, m->bound); KUNIT_EXPECT_EQ(test, m->children, 0U);
		KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4], 0xa5a50010U);
		KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], 0x5a5a0000U);
		KUNIT_EXPECT_PTR_EQ(test, platform_get_drvdata(m->parent), NULL);
		KUNIT_EXPECT_FALSE(test, of_node_check_flag(m->ehci, OF_POPULATED));
		KUNIT_EXPECT_FALSE(test, of_node_check_flag(m->ohci, OF_POPULATED));
		stop_parent(); m->fail_allocation = m->fail_addition = 0; m->fail_data = false;
		seed(0xa5a50010, 0x5a5a0000); start_parent(test);
		KUNIT_ASSERT_EQ(test, m->probe_result, 0); stop_parent();
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "USB child registration failure stages: 5\n");
}
static void missing_child_is_a_probe_failure(struct kunit *test)
{
	m->missing_child = true; start_parent(test);
	KUNIT_EXPECT_EQ(test, m->probe_result, -ENODEV); KUNIT_EXPECT_FALSE(test, m->bound);
	KUNIT_EXPECT_EQ(test, m->children, 0U); KUNIT_EXPECT_EQ(test, m->added, m->deleted);
	KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4], 0xa5a50010U); KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], 0x5a5a0000U);
	stop_parent(); m->missing_child = false; start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0); KUNIT_EXPECT_EQ(test, m->children, 2U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void population_error_removes_children_before_masked_rollback(struct kunit *test)
{
	m->population_error = -EIO; m->mutate_unrelated = true; start_parent(test);
	KUNIT_EXPECT_EQ(test, m->probe_result, -EIO); KUNIT_EXPECT_EQ(test, m->children, 0U);
	KUNIT_EXPECT_EQ(test, m->added, 2U); KUNIT_EXPECT_EQ(test, m->deleted, 2U);
	KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4], 0xa5b50010U); KUNIT_EXPECT_EQ(test, m->regs[0x218 / 4], 0x5b5a0000U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void disabled_and_existing_children_never_reset_hardware(struct kunit *test)
{
	m->disabled = true; start_parent(test); KUNIT_EXPECT_EQ(test, m->probe_result, -ENODEV); KUNIT_EXPECT_EQ(test, m->lookup_calls, 0U); stop_parent();
	m->disabled = false; status(m->ehci, "disabled"); status(m->ohci, "disabled");
	start_parent(test); KUNIT_EXPECT_EQ(test, m->probe_result, -ENODEV); KUNIT_EXPECT_EQ(test, m->lookup_calls, 0U); stop_parent();
	status(m->ehci, "okay"); status(m->ohci, "okay");
	m->foreign_root = root_device_register("cnc-usb-foreign"); KUNIT_ASSERT_FALSE(test, IS_ERR(m->foreign_root));
	m->foreign = of_platform_device_create(m->ehci, "cnc-usb-foreign-ehci", m->foreign_root); KUNIT_ASSERT_NOT_NULL(test, m->foreign);
	start_parent(test); KUNIT_EXPECT_EQ(test, m->probe_result, -EBUSY); KUNIT_EXPECT_EQ(test, m->lookup_calls, 0U);
	KUNIT_EXPECT_EQ(test, m->writes, 0U); KUNIT_EXPECT_EQ(test, m->delays, 0U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void disabled_companion_leaves_a_single_registered_ehci_child(struct kunit *test)
{
	status(m->ohci, "disabled"); start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0);
	KUNIT_EXPECT_EQ(test, m->children, 1U); KUNIT_EXPECT_PTR_EQ(test, of_find_device_by_node(m->ohci), NULL);
	struct platform_device *child = child_device(test, m->ehci); KUNIT_EXPECT_PTR_NE(test, child->dev.platform_data, &cnc_ehci_data);
	KUNIT_ASSERT_NOT_NULL(test, child->dev.platform_data);
	KUNIT_EXPECT_MEMEQ(test, child->dev.platform_data, &cnc_ehci_data, sizeof(cnc_ehci_data)); platform_device_put(child);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void rollback_errors_never_publish_success_and_can_retry(struct kunit *test)
{
	m->fail_write = 1; m->after_effect = m->fail_rollback = true; start_parent(test);
	KUNIT_EXPECT_EQ(test, m->probe_result, -EIO); KUNIT_EXPECT_EQ(test, m->children, 0U); KUNIT_EXPECT_FALSE(test, m->bound);
	KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4] & BIT(4), 0U);
	stop_parent(); m->fail_write = 0; m->after_effect = m->fail_rollback = m->rollback = m->error_seen = false;
	start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0); KUNIT_EXPECT_EQ(test, m->regs[0x200 / 4] & BIT(4), BIT(4));
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void lookup_failure_and_unbound_child_drivers_are_distinct(struct kunit *test)
{
	m->lookup_error = -EPROBE_DEFER; start_parent(test); KUNIT_EXPECT_EQ(test, m->probe_result, -EPROBE_DEFER);
	KUNIT_EXPECT_EQ(test, m->writes, 0U); KUNIT_EXPECT_EQ(test, m->reads, 0U); stop_parent();
	m->lookup_error = 0; start_parent(test); KUNIT_ASSERT_EQ(test, m->probe_result, 0);
	struct platform_device *ehci = child_device(test, m->ehci), *ohci = child_device(test, m->ohci);
	KUNIT_EXPECT_PTR_EQ(test, ehci->dev.driver, NULL); KUNIT_EXPECT_PTR_EQ(test, ohci->dev.driver, NULL);
	platform_device_put(ehci); platform_device_put(ohci); KUNIT_EXPECT_TRUE(test, m->bound); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(real_dt_population_hands_ehci_platform_data_to_reset), KUNIT_CASE(startup_and_removal_match_64_sdk_snapshots),
	KUNIT_CASE(ehci_host_modes_match_256_sdk_vectors), KUNIT_CASE(regmap_faults_restore_owned_bits_and_allow_retry),
	KUNIT_CASE(child_registration_failures_unwind_and_retry), KUNIT_CASE(missing_child_is_a_probe_failure), KUNIT_CASE(population_error_removes_children_before_masked_rollback),
	KUNIT_CASE(disabled_and_existing_children_never_reset_hardware), KUNIT_CASE(disabled_companion_leaves_a_single_registered_ehci_child),
	KUNIT_CASE(rollback_errors_never_publish_success_and_can_retry), KUNIT_CASE(lookup_failure_and_unbound_child_drivers_are_distinct), {}};
static struct kunit_suite suite = {.name="cnc1800l-usb", .init=init_case, .test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
