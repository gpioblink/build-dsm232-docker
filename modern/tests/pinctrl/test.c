// SPDX-License-Identifier: GPL-2.0-only
#include <kunit/test.h>
#include <linux/cnc1800l-gpio.h>
#include <linux/cnc1800l-pinmux.h>
#include <linux/completion.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#define CONFIG_MACH_CELESTIAL_CNC1800L 1
#include "cnc-pinctrl-types.h"
struct model {
	u32 regs[64], gpio[64];
	struct regmap *map;
	struct platform_device *provider, *consumer;
	struct device *gpio_dev;
	struct pinctrl *client;
	struct pinctrl_map maps[7];
	bool mapped, gpio_added, fail_lookup, invalid, readonly_disp_reserved;
	int reads, writes, fail_read, fail_write, drop_write, after_write_error;
};
static struct model *m;
static int bus_read(void *context, unsigned int reg, unsigned int *value)
{
	m->reads++;
	if (m->fail_read && m->reads == m->fail_read) return -EIO;
	if (reg >= sizeof(m->regs) || reg % 4) { m->invalid = true; return -EINVAL; }
	*value = m->regs[reg / 4] & 0xffff;
	return 0;
}
static int bus_write(void *context, unsigned int reg, unsigned int value)
{
	m->writes++;
	if (m->fail_write && m->writes == m->fail_write) return -EIO;
	if (reg >= sizeof(m->regs) || reg % 4) { m->invalid = true; return -EINVAL; }
	if (m->drop_write == m->writes) return 0;
	if (reg == 0x14 && m->readonly_disp_reserved)
		value = (value & 0x700) | (m->regs[reg / 4] & 0xf8ff);
	m->regs[reg / 4] = (m->regs[reg / 4] & 0xffff0000) | (value & 0xffff);
	return m->after_write_error == m->writes ? -EIO : 0;
}
static const struct regmap_bus bus = { .reg_read = bus_read, .reg_write = bus_write };
static const struct regmap_config config = { .reg_bits = 32, .val_bits = 16, .reg_stride = 2, .max_register = 0xfe };
static struct regmap *lookup(struct device_node *node, const char *name)
{
	if (strcmp(name, "celestial,pinmux-syscon")) m->invalid = true;
	return m->fail_lookup ? ERR_PTR(-EPROBE_DEFER) : m->map;
}
#define syscon_regmap_lookup_by_phandle lookup
#include "cnc-pinctrl-provider.h"
#undef syscon_regmap_lookup_by_phandle
static void gpio_configure_status_bit(unsigned int pin, const char *command, char mux) { }
static u32 gpio_read(const void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)m->gpio;
	if (offset >= sizeof(m->gpio) || offset % 4) { m->invalid = true; return 0; }
	return m->gpio[offset / 4];
}
static void gpio_write(u32 value, void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)m->gpio;
	if (offset >= sizeof(m->gpio) || offset % 4) { m->invalid = true; return; }
	m->gpio[offset / 4] = value;
}
#undef readl
#undef writel
#define readl gpio_read
#define writel gpio_write
#include "cnc-pinctrl-gpio.h"
#undef readl
#undef writel
static struct cnc_gpio native;
#define REG_PINMUX_I2C 0x04
#define REG_PINMUX_UART 0x08
#define REG_PINMUX_SPI 0x0c
#define REG_PINMUX_SMI 0x10
#define REG_PINMUX_DISP 0x14
#define REG_PINMUX_TS 0x18
#define REG_PINMUX_DVIO 0x1c
#define REG_PINMUX_ETHER 0x20
#define REG_PINMUX_SDIO 0x24
#define REG_GPIO_SWPORTA_DDR 0x24
#define PINMUX_REG_UPDATE(reg, mask, value) do { \
	int error = cnc1800l_pinmux_update(m->map, reg, mask, value); if (error) return error; \
} while (0)
int cnc_gpio_register_module_set(const char *name, unsigned int value) { return 0; }
static struct regmap *pinmux_regs;
#include "cnc-pinctrl-legacy.h"
static u16 *sdk_pinmux_base, *sdk_rc_base, *sdk_fpc_base;
static u32 *sdk_gpio_base;
static void sdk_gpio_configure_status_bit(unsigned int pin, const char *command, char mux) { }
#include "cnc-pinctrl-sdk.h"
static struct pinctrl_state *state(const char *name) { return pinctrl_lookup_state(m->client, name); }
static int select_function(unsigned int function)
{
	return pinctrl_select_state(m->client, state(cnc_mux_functions[function].name));
}
static int off(void) { return pinctrl_select_state(m->client, state("off")); }
static struct gpio_desc *line(unsigned int pin)
{
	return gpiochip_request_own_desc(&native.chip, pin, "cnc-pinctrl-test", 0, GPIOD_ASIS);
}
static struct irq_data irq_data_for(unsigned int pin)
{
	struct irq_data data = { .hwirq = pin, .chip_data = &native.chip };
	return data;
}
static void cleanup(void *unused)
{
	if (!IS_ERR_OR_NULL(m->client)) pinctrl_put(m->client);
	if (m->mapped) pinctrl_unregister_mappings(m->maps);
	if (m->gpio_added) gpiochip_remove(&native.chip);
	WRITE_ONCE(cnc_soc_gpio, NULL); WRITE_ONCE(cnc_pin_controller, NULL);
	if (m->gpio_dev) root_device_unregister(m->gpio_dev);
	if (!IS_ERR_OR_NULL(m->consumer)) platform_device_unregister(m->consumer);
	if (!IS_ERR_OR_NULL(m->provider)) platform_device_unregister(m->provider);
	if (!IS_ERR_OR_NULL(m->map)) regmap_exit(m->map);
}
static int init_case(struct kunit *test)
{
	int ret;
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL);
	if (!m) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL);
	if (ret) return ret;
	m->map = regmap_init(NULL, &bus, m, &config);
	if (IS_ERR(m->map)) return PTR_ERR(m->map);
	pinmux_regs = m->map;
	m->provider = platform_device_register_simple("cnc-pinctrl-provider-test", -1, NULL, 0);
	if (IS_ERR(m->provider)) return PTR_ERR(m->provider);
	ret = cnc_pinctrl_probe(m->provider);
	if (ret) return ret;
	m->gpio_dev = root_device_register("cnc-pinctrl-gpio-test");
	if (IS_ERR(m->gpio_dev)) { ret = PTR_ERR(m->gpio_dev); m->gpio_dev = NULL; return ret; }
	memset(&native, 0, sizeof(native)); raw_spin_lock_init(&native.lock);
	native.base = (void __iomem *)m->gpio;
	m->gpio[0x24 / 4] = m->gpio[0x38 / 4] = ~0U;
	native.chip.label = "cnc-pinctrl-gpio-test"; native.chip.parent = m->gpio_dev;
	native.chip.owner = THIS_MODULE; native.chip.base = -1; native.chip.ngpio = 64;
	native.chip.request = cnc_gpio_request; native.chip.free = cnc_gpio_free;
	native.chip.get_direction = cnc_get_direction; native.chip.direction_input = cnc_input;
	native.chip.direction_output = cnc_output; native.chip.get = cnc_get; native.chip.set = cnc_set;
	ret = gpiochip_add_data(&native.chip, &native);
	if (ret) return ret;
	m->gpio_added = true; WRITE_ONCE(cnc_soc_gpio, &native);
	ret = gpiochip_add_pin_range(&native.chip, dev_name(&m->provider->dev), 0, 0, 40);
	if (ret) return ret;
	m->consumer = platform_device_register_simple("cnc-pinctrl-consumer-test", -1, NULL, 0);
	if (IS_ERR(m->consumer)) return PTR_ERR(m->consumer);
	for (unsigned int i = 0; i < ARRAY_SIZE(cnc_mux_functions); i++) {
		m->maps[i].dev_name = dev_name(&m->consumer->dev);
		m->maps[i].name = cnc_mux_functions[i].name;
		m->maps[i].ctrl_dev_name = dev_name(&m->provider->dev);
		m->maps[i].type = PIN_MAP_TYPE_MUX_GROUP;
		m->maps[i].data.mux.group = cnc_mux_functions[i].group;
		m->maps[i].data.mux.function = cnc_mux_functions[i].name;
	}
	m->maps[6].dev_name = dev_name(&m->consumer->dev); m->maps[6].name = "off";
	m->maps[6].type = PIN_MAP_TYPE_DUMMY_STATE;
	ret = pinctrl_register_mappings(m->maps, ARRAY_SIZE(m->maps));
	if (ret) return ret;
	m->mapped = true; m->client = pinctrl_get(&m->consumer->dev);
	if (IS_ERR(m->client)) return PTR_ERR(m->client);
	return off();
}
static void native_buses_exclude_gpio_irq_and_legacy_remux(struct kunit *test)
{
	for (unsigned int f = 0; f < ARRAY_SIZE(cnc_mux_functions); f++) {
		const struct cnc_mux_function *fn = &cnc_mux_functions[f];
		const struct cnc_mux_group *g = &cnc_mux_groups[fn->selector];
		KUNIT_ASSERT_EQ(test, select_function(f), 0);
		for (unsigned int i = 0; i < g->npins; i++) {
			struct gpio_desc *desc = line(g->pins[i]);
			struct irq_data data = irq_data_for(g->pins[i]);
			KUNIT_ASSERT_TRUE(test, IS_ERR(desc));
			KUNIT_EXPECT_LT(test, cnc_gpio_irq_request_resources(&data), 0);
		}
		u32 before[64]; memcpy(before, m->regs, sizeof(before));
		KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(m->map, g->reg, g->gpio_mask, 0), -EBUSY);
		KUNIT_EXPECT_MEMEQ(test, before, m->regs, sizeof(before));
		KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(m->map, g->reg, g->mask, fn->value), 0);
		KUNIT_EXPECT_EQ(test, cnc_pin_controller->legacy_groups, 0UL);
		KUNIT_ASSERT_EQ(test, off(), 0);
		KUNIT_EXPECT_EQ(test, cnc_pin_controller->native_pins, 0ULL);
	}
}
static void gpio_owners_exclude_native_and_sdk_function_selection(struct kunit *test)
{
	for (unsigned int f = 0; f < ARRAY_SIZE(cnc_mux_functions); f++) {
		const struct cnc_mux_function *fn = &cnc_mux_functions[f];
		const struct cnc_mux_group *g = &cnc_mux_groups[fn->selector];
		for (unsigned int i = 0; i < g->npins; i++) {
			struct gpio_desc *desc = line(g->pins[i]);
			KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
			KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(m->map, g->reg, g->mask, fn->value), -EBUSY);
			KUNIT_EXPECT_LT(test, select_function(f), 0);
			gpiochip_free_own_desc(desc);
			KUNIT_ASSERT_EQ(test, select_function(f), 0);
			KUNIT_ASSERT_EQ(test, off(), 0);
		}
	}
}
static void irq_and_gpio_users_keep_pin_ownership_until_both_release(struct kunit *test)
{
	for (unsigned int order = 0; order < 2; order++) {
		struct irq_data data = irq_data_for(16);
		KUNIT_ASSERT_EQ(test, cnc_gpio_irq_request_resources(&data), 0);
		struct gpio_desc *desc = line(16); KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
		KUNIT_EXPECT_LT(test, select_function(0), 0);
		if (order) cnc_gpio_irq_release_resources(&data); else gpiochip_free_own_desc(desc);
		KUNIT_EXPECT_LT(test, select_function(0), 0);
		KUNIT_EXPECT_EQ(test, pinmux_enable_i2c(_i2c_0), -EBUSY);
		if (order) gpiochip_free_own_desc(desc); else cnc_gpio_irq_release_resources(&data);
		KUNIT_ASSERT_EQ(test, select_function(0), 0); KUNIT_ASSERT_EQ(test, off(), 0);
	}
	m->gpio[0x24 / 4] &= ~BIT(16);
	struct irq_data data = irq_data_for(16);
	KUNIT_EXPECT_EQ(test, cnc_gpio_irq_request_resources(&data), -EIO);
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->gpio_pins, 0ULL);
	KUNIT_EXPECT_EQ(test, native.irq_claims, 0ULL);
	KUNIT_EXPECT_EQ(test, select_function(0), 0);
}
static void legacy_modes_hold_shared_groups_until_explicit_gpio_selection(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, pinmux_enable_i2c(_i2c_0), 0);
	KUNIT_EXPECT_LT(test, select_function(0), 0);
	KUNIT_EXPECT_TRUE(test, IS_ERR(line(16)));
	KUNIT_ASSERT_EQ(test, pinmux_enable_gpio(_gpio_16), 0);
	KUNIT_ASSERT_EQ(test, select_function(0), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_i2c(_i2c_0), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(_gpio_17), -EBUSY);
	KUNIT_ASSERT_EQ(test, off(), 0);
	KUNIT_ASSERT_EQ(test, pinmux_enable_uart(_uart_1), 0);
	KUNIT_EXPECT_TRUE(test, IS_ERR(line(3))); KUNIT_EXPECT_TRUE(test, IS_ERR(line(6)));
	KUNIT_ASSERT_EQ(test, pinmux_enable_gpio(_gpio_3), 0);
	struct gpio_desc *desc = line(6); KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
	KUNIT_EXPECT_EQ(test, pinmux_enable_uart(_uart_2), -EBUSY);
	gpiochip_free_own_desc(desc);
}
static void failed_register_operations_release_core_reservations_and_allow_retry(struct kunit *test)
{
	m->fail_read = m->reads + 1;
	KUNIT_EXPECT_TRUE(test, IS_ERR(line(32)));
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->gpio_pins, 0ULL);
	m->fail_read = 0; m->fail_write = m->writes + 1;
	KUNIT_EXPECT_EQ(test, select_function(5), -EIO);
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->native_pins, 0ULL);
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->legacy_groups, 0UL);
	m->fail_write = 0;
	KUNIT_ASSERT_EQ(test, select_function(5), 0); KUNIT_ASSERT_EQ(test, off(), 0);
	m->regs[0x24 / 4] = 0; m->fail_write = m->writes + 1;
	KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(m->map, 0x24, 1, 1), -EIO);
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->legacy_groups, 0UL);
	m->fail_write = 0;
	KUNIT_EXPECT_EQ(test, select_function(5), 0);
}
static void native_function_words_match_saved_sdk_and_gpio_preserves_other_bits(struct kunit *test)
{
	u32 reference[64], gpio[64], fpc[256], sdk_gpio[64];
	for (unsigned int seed = 0; seed < 4; seed++) {
	  for (unsigned int f = 0; f < ARRAY_SIZE(cnc_mux_functions); f++) {
		for (unsigned int i = 0; i < 64; i++) reference[i] = 0xcab00000 | ((i * 97 + seed * 23117) & 0xffff);
		memcpy(m->regs, reference, sizeof(reference));
		sdk_pinmux_base = (u16 *)reference; sdk_fpc_base = sdk_rc_base = (u16 *)fpc; sdk_gpio_base = sdk_gpio;
		switch (f) {
		case 0: sdk_pinmux_enable_i2c(_i2c_0); break;
		case 1: sdk_pinmux_enable_i2c(_i2c_1); break;
		case 2: sdk_pinmux_enable_uart(_uart_0); break;
		case 3: sdk_pinmux_enable_spi(); break;
		case 4: sdk_pinmux_enable_smi(); break;
		case 5: sdk_pinmux_set_status_bit(PINMUX_SDIO, 1, 1); break;
		}
		KUNIT_ASSERT_EQ(test, select_function(f), 0);
		KUNIT_EXPECT_MEMEQ(test, reference, m->regs, sizeof(reference));
		KUNIT_ASSERT_EQ(test, off(), 0);
		const struct cnc_mux_group *g = &cnc_mux_groups[cnc_mux_functions[f].selector];
		memcpy(gpio, m->gpio, sizeof(gpio));
		struct gpio_desc *desc = line(g->pins[0]); KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
		KUNIT_EXPECT_EQ(test, m->regs[g->reg / 4], reference[g->reg / 4] & ~g->gpio_mask);
		KUNIT_EXPECT_MEMEQ(test, gpio, m->gpio, sizeof(gpio));
		gpiochip_free_own_desc(desc);
	  }
	}
	kunit_info(test, "Native mux SDK snapshots: 24\n");
}
static void dt_function_parser_and_provider_errors_are_checked(struct kunit *test)
{
	struct property prop = { .name = "function" };
	struct device_node node = { .properties = &prop };
	struct pinctrl_map *maps;
	unsigned int count;
	for (unsigned int f = 0; f < ARRAY_SIZE(cnc_mux_functions); f++) {
		prop.value = (void *)cnc_mux_functions[f].name; prop.length = strlen(prop.value) + 1;
		KUNIT_ASSERT_EQ(test, cnc_dt_map(cnc_pin_controller->pctldev, &node, &maps, &count), 0);
		KUNIT_EXPECT_EQ(test, count, 1U); KUNIT_EXPECT_STREQ(test, maps->data.mux.function, prop.value);
		cnc_dt_free(cnc_pin_controller->pctldev, maps, count);
	}
	prop.value = "sdio-extra"; prop.length = 11;
	KUNIT_EXPECT_EQ(test, cnc_dt_map(cnc_pin_controller->pctldev, &node, &maps, &count), -EINVAL);
	node.properties = NULL;
	KUNIT_EXPECT_LT(test, cnc_dt_map(cnc_pin_controller->pctldev, &node, &maps, &count), 0);
	struct cnc_pinctrl *saved = cnc_pin_controller; cnc_pin_controller = NULL;
	KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(m->map, 4, 1, 1), -EPROBE_DEFER);
	cnc_pin_controller = saved;
	KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_update(NULL, 4, 1, 1), -EINVAL);
	struct platform_device *failed = platform_device_register_simple("cnc-pinctrl-failed-test", -1, NULL, 0);
	KUNIT_ASSERT_FALSE(test, IS_ERR(failed));
	m->fail_lookup = true;
	KUNIT_EXPECT_EQ(test, cnc_pinctrl_probe(failed), -EPROBE_DEFER);
	KUNIT_EXPECT_PTR_EQ(test, cnc_pin_controller, saved);
	m->fail_lookup = false; platform_device_unregister(failed);
}
struct race { struct completion done; bool mux; int invalid, successes; };
static int compete(void *argument)
{
	struct race *r = argument;
	for (unsigned int i = 0; i < 256 && !kthread_should_stop(); i++) {
		if (r->mux) {
			if (!select_function(5)) { r->successes++; cond_resched(); if (off()) r->invalid++; }
		} else {
			bool irq = i & 1;
			struct irq_data data = irq_data_for(32);
			struct gpio_desc *desc = irq ? NULL : line(32);
			int ret = irq ? cnc_gpio_irq_request_resources(&data) : PTR_ERR_OR_ZERO(desc);
			if (!ret) {
				u32 value;
				regmap_read(m->map, 0x24, &value);
				if (value & 1) r->invalid++;
				r->successes++; cond_resched();
				if (irq) cnc_gpio_irq_release_resources(&data); else gpiochip_free_own_desc(desc);
			}
		}
		cond_resched();
	}
	complete(&r->done);
	while (!kthread_should_stop()) schedule_timeout_interruptible(1);
	return 0;
}
static void stop_thread(void *task) { kthread_stop(task); put_task_struct(task); }
static void concurrent_gpio_and_native_selection_never_share_sdio(struct kunit *test)
{
	struct race *r = kunit_kzalloc(test, 2 * sizeof(*r), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, r);
	for (unsigned int i = 0; i < 2; i++) {
		init_completion(&r[i].done); r[i].mux = i == 0;
		struct task_struct *task = kthread_create(compete, &r[i], "cnc-pinctrl-race-%u", i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(task)); get_task_struct(task);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_thread, task), 0); wake_up_process(task);
	}
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&r[i].done, 10 * HZ), 0UL);
		KUNIT_EXPECT_EQ(test, r[i].invalid, 0);
		KUNIT_EXPECT_GT(test, r[i].successes, 0);
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void rgb_mux_preflights_all_registers_before_rejecting_i2c_conflicts(struct kunit *test)
{
	u32 before[64];
	KUNIT_ASSERT_EQ(test, select_function(0), 0);
	struct gpio_desc *desc = line(0); KUNIT_ASSERT_FALSE(test, IS_ERR(desc));
	const struct cnc_pinmux_update coalesced[] = {{4, 1, 0}, {4, 1, 1}};
	int unchanged_writes = m->writes;
	KUNIT_EXPECT_EQ(test, cnc1800l_pinmux_apply(m->map, coalesced, ARRAY_SIZE(coalesced)), 0);
	KUNIT_EXPECT_EQ(test, m->writes, unchanged_writes);
	m->regs[0x14 / 4] = 0xa55a0033;
	memcpy(before, m->regs, sizeof(before));
	int writes = m->writes;
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), -EBUSY);
	KUNIT_EXPECT_MEMEQ(test, m->regs, before, sizeof(before)); KUNIT_EXPECT_EQ(test, m->writes, writes);
	gpiochip_free_own_desc(desc);
	KUNIT_ASSERT_EQ(test, select_function(1), 0);
	memcpy(before, m->regs, sizeof(before));
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp1_rgb), -EBUSY);
	KUNIT_EXPECT_MEMEQ(test, m->regs, before, sizeof(before));
	KUNIT_ASSERT_EQ(test, off(), 0);
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), 0);
	KUNIT_EXPECT_EQ(test, m->regs[0x14 / 4], 0xa55a0100U);
	KUNIT_EXPECT_EQ(test, m->regs[0x04 / 4] & 0xfU, 0xfU);
	KUNIT_EXPECT_TRUE(test, IS_ERR(line(0)));
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(_gpio_0), 0);
	m->regs[0x14 / 4] = 0xa55ab8aa; m->readonly_disp_reserved = true;
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), 0);
	KUNIT_EXPECT_EQ(test, m->regs[0x14 / 4], 0xa55ab9aaU);
}
static void mux_batches_roll_back_bus_errors_and_rejected_readbacks(struct kunit *test)
{
	u32 before[64];
	for (unsigned int kind = 0; kind < 4; kind++) {
	 for (unsigned int point = 1; point <= (kind == 0 ? 6 : 2); point++) {
		KUNIT_ASSERT_EQ(test, pinmux_enable_gpio(_gpio_0), 0);
		m->regs[0x14 / 4] = 0x77550033; m->regs[0x04 / 4] = 0x33110001;
		memcpy(before, m->regs, sizeof(before));
		m->reads = m->writes = 0;
		m->fail_read = kind == 0 ? point : 0; m->fail_write = kind == 1 ? point : 0;
		m->drop_write = kind == 2 ? point : 0; m->after_write_error = kind == 3 ? point : 0;
		KUNIT_EXPECT_EQ_MSG(test, pinmux_set_dac1mode(_dac1_disp0_rgb), -EIO, "kind %u point %u", kind, point);
		KUNIT_EXPECT_MEMEQ(test, m->regs, before, sizeof(before));
		KUNIT_EXPECT_EQ(test, cnc_pin_controller->legacy_groups, 0UL);
		KUNIT_EXPECT_EQ(test, cnc_pin_controller->uncertain_groups, 0UL);
		m->fail_read = m->fail_write = m->drop_write = m->after_write_error = 0;
		KUNIT_ASSERT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), 0);
	 }
	}
}
static void failed_mux_rollback_blocks_group_reuse_until_a_confirmed_retry(struct kunit *test)
{
	m->regs[0x04 / 4] = 1; m->regs[0x14 / 4] = 0x3300;
	m->reads = m->writes = 0; m->after_write_error = 2; m->fail_write = 3;
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), -EIO);
	KUNIT_EXPECT_TRUE(test, test_bit(1, &cnc_pin_controller->uncertain_groups));
	m->after_write_error = m->fail_write = 0;
	KUNIT_EXPECT_TRUE(test, IS_ERR(line(0)));
	KUNIT_EXPECT_LT(test, select_function(1), 0);
	KUNIT_EXPECT_EQ(test, pinmux_enable_gpio(_gpio_0), 0);
	KUNIT_EXPECT_EQ(test, cnc_pin_controller->uncertain_groups, 0UL);
	struct gpio_desc *desc = line(0); KUNIT_ASSERT_FALSE(test, IS_ERR(desc)); gpiochip_free_own_desc(desc);
	KUNIT_EXPECT_EQ(test, pinmux_set_dac1mode(_dac1_disp0_rgb), 0);
}

static struct kunit_case cases[] = {
	KUNIT_CASE(rgb_mux_preflights_all_registers_before_rejecting_i2c_conflicts),
	KUNIT_CASE(mux_batches_roll_back_bus_errors_and_rejected_readbacks),
	KUNIT_CASE(failed_mux_rollback_blocks_group_reuse_until_a_confirmed_retry),
	KUNIT_CASE(native_buses_exclude_gpio_irq_and_legacy_remux),
	KUNIT_CASE(gpio_owners_exclude_native_and_sdk_function_selection),
	KUNIT_CASE(irq_and_gpio_users_keep_pin_ownership_until_both_release),
	KUNIT_CASE(legacy_modes_hold_shared_groups_until_explicit_gpio_selection),
	KUNIT_CASE(failed_register_operations_release_core_reservations_and_allow_retry),
	KUNIT_CASE(native_function_words_match_saved_sdk_and_gpio_preserves_other_bits),
	KUNIT_CASE(dt_function_parser_and_provider_errors_are_checked),
	KUNIT_CASE_SLOW(concurrent_gpio_and_native_selection_never_share_sdio), {}
};
static struct kunit_suite suite = { .name = "cnc1800l-pinctrl", .init = init_case, .test_cases = cases };
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
