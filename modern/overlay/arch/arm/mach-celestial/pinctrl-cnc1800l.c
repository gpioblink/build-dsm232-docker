// SPDX-License-Identifier: GPL-2.0-only
/* Native bus pin ownership. Values/pins come from the saved SDK mux.c/h.
 * DVIO40..63 retains its separate GPIO-descriptor/IRQ arbitration in mux.c.
 */
#include <linux/bitops.h>
#include <linux/cnc1800l-pinmux.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

struct cnc_mux_group {
	const char *name;
	const unsigned int *pins;
	unsigned int npins, reg, mask, gpio_mask;
	u64 lines;
};
static const unsigned int cnc_i2c0_pins[] = {16, 17};
static const unsigned int cnc_i2c1_pins[] = {0, 1};
static const unsigned int cnc_uart0_pins[] = {18, 19};
static const unsigned int cnc_uart_aux_pins[] = {3, 6};
static const unsigned int cnc_spi_pins[] = {22, 23, 24, 25, 26};
static const unsigned int cnc_smi_pins[] = {27, 28, 29, 30, 31};
static const unsigned int cnc_sdio_pins[] = {32, 33, 34, 35, 36, 37, 38, 39};
#define CNC_GROUP(n, r, m, gm, l) \
	{ #n, cnc_##n##_pins, ARRAY_SIZE(cnc_##n##_pins), r, m, gm, l }
static const struct cnc_mux_group cnc_mux_groups[] = {
	CNC_GROUP(i2c0, 0x04, BIT(0), BIT(0), GENMASK_ULL(17, 16)),
	CNC_GROUP(i2c1, 0x04, 6, BIT(1), GENMASK_ULL(1, 0)),
	CNC_GROUP(uart0, 0x08, BIT(0), BIT(0), GENMASK_ULL(19, 18)),
	CNC_GROUP(uart_aux, 0x08, 0x3e, BIT(5), BIT_ULL(3) | BIT_ULL(6)),
	CNC_GROUP(spi, 0x0c, BIT(0), BIT(0), GENMASK_ULL(26, 22)),
	CNC_GROUP(smi, 0x10, BIT(0), BIT(0), GENMASK_ULL(31, 27)),
	CNC_GROUP(sdio, 0x24, BIT(0), BIT(0), GENMASK_ULL(39, 32)),
};
struct cnc_mux_function {
	const char *name;
	const char *group;
	unsigned int selector, value;
};
static const struct cnc_mux_function cnc_mux_functions[] = {
	{ "i2c0", "i2c0", 0, 1 }, { "i2c1", "i2c1", 1, 2 },
	{ "uart0", "uart0", 2, 1 },
	{ "spi", "spi", 4, 1 }, { "smi", "smi", 5, 1 },
	{ "sdio", "sdio", 6, 1 },
};
struct cnc_pinctrl {
	struct device *dev;
	struct regmap *map;
	struct pinctrl_dev *pctldev;
	struct pinctrl_desc desc;
	struct pinctrl_pin_desc pins[40];
	struct mutex lock;
	u64 native_pins, gpio_pins;
	unsigned long legacy_groups, uncertain_groups;
};
/* Built in; the platform driver does not expose live unbind. */
static struct cnc_pinctrl *cnc_pin_controller;

static unsigned int cnc_mux_known_bits(unsigned int reg)
{
	/* Whole-halfword SDK assignments also cover reserved/read-only bits.
	 * Confirm only fields identified by the SDK helpers/status decoder.
	 */
	switch (reg) {
	case 0x04: return 0xf;
	case 0x08: return 0x3f;
	case 0x0c: case 0x10: case 0x20: case 0x24: return 1;
	case 0x14: return 7 << 8;
	case 0x18: return BIT(14);
	default: return 0;
	}
}

int cnc1800l_pinmux_apply(struct regmap *map,
			 const struct cnc_pinmux_update *updates, unsigned int count)
{
	struct cnc_pinctrl *ctl = READ_ONCE(cnc_pin_controller);
	struct {
		unsigned int reg, mask, old, next;
	} stages[8];
	unsigned int n = 0, applied = 0, i, j, value;
	bool uncertain = false;
	int ret;

	if (!updates || !count || count > ARRAY_SIZE(stages))
		return -EINVAL;
	if (!ctl)
		return -EPROBE_DEFER;
	if (map != ctl->map)
		return -EINVAL;
	mutex_lock(&ctl->lock);
	for (i = 0; i < count; i++) {
		unsigned int reg = updates[i].reg, mask = updates[i].mask & 0xffff;

		/* DVIO has its own long-lived descriptor and direction arbiter. */
		if (reg < 4 || reg > 0x24 || reg % 4 || reg == 0x1c) {
			ret = -EINVAL;
			goto out;
		}
		for (j = 0; j < n; j++)
			if (stages[j].reg == reg)
				break;
		if (j == n) {
			ret = regmap_read(map, reg, &value);
			if (ret)
				goto out;
			stages[n].reg = reg;
			stages[n].mask = 0;
			stages[n].old = stages[n].next = value & 0xffff;
			n++;
		}
		stages[j].mask |= mask;
		stages[j].next = (stages[j].next & ~mask) | (updates[i].value & mask);
	}
	for (i = 0; i < n; i++) {
		for (j = 0; j < ARRAY_SIZE(cnc_mux_groups); j++) {
			const struct cnc_mux_group *g = &cnc_mux_groups[j];

			if (g->reg != stages[i].reg)
				continue;
			if (((ctl->native_pins & g->lines) && ((stages[i].old ^ stages[i].next) & g->mask)) ||
			    ((ctl->gpio_pins & g->lines) && (stages[i].next & g->gpio_mask))) {
				ret = -EBUSY;
				goto out;
			}
		}
	}
	for (i = 0; i < n; i++) {
		/* Include a failing write: a bus error can occur after effects. */
		applied = i + 1;
		ret = regmap_update_bits(map, stages[i].reg, stages[i].mask, stages[i].next);
		if (ret)
			goto rollback;
	}
	for (i = 0; i < n; i++) {
		ret = regmap_read(map, stages[i].reg, &value);
		if (!ret && ((value ^ stages[i].next) & stages[i].mask & cnc_mux_known_bits(stages[i].reg)))
			ret = -EIO;
		if (ret)
			goto rollback;
	}
	for (i = 0; i < n; i++) {
		for (j = 0; j < ARRAY_SIZE(cnc_mux_groups); j++) {
			const struct cnc_mux_group *g = &cnc_mux_groups[j];

			if (g->reg != stages[i].reg || !(stages[i].mask & g->mask))
				continue;
			if (!(ctl->native_pins & g->lines)) {
				if (stages[i].next & g->gpio_mask)
					set_bit(j, &ctl->legacy_groups);
				else
					clear_bit(j, &ctl->legacy_groups);
			}
			if ((stages[i].mask & g->mask) == g->mask ||
			    ((stages[i].mask & g->gpio_mask) == g->gpio_mask && !(stages[i].next & g->gpio_mask)))
				clear_bit(j, &ctl->uncertain_groups);
		}
	}
	ret = 0;
	goto out;
rollback:
	for (i = applied; i-- > 0; ) {
		int restore = regmap_update_bits(map, stages[i].reg, stages[i].mask, stages[i].old);

		if (!restore)
			restore = regmap_read(map, stages[i].reg, &value);
		if (restore || ((value ^ stages[i].old) & stages[i].mask & cnc_mux_known_bits(stages[i].reg)))
			uncertain = true;
	}
	if (uncertain) {
		for (i = 0; i < n; i++)
			for (j = 0; j < ARRAY_SIZE(cnc_mux_groups); j++)
				if (cnc_mux_groups[j].reg == stages[i].reg &&
				    (cnc_mux_groups[j].mask & stages[i].mask))
					set_bit(j, &ctl->uncertain_groups);
		ret = -EIO;
	}
out:
	mutex_unlock(&ctl->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(cnc1800l_pinmux_apply);

int cnc1800l_pinmux_update(struct regmap *map, unsigned int reg,
			 unsigned int mask, unsigned int value)
{
	const struct cnc_pinmux_update update = {reg, mask, value};

	return cnc1800l_pinmux_apply(map, &update, 1);
}
EXPORT_SYMBOL_GPL(cnc1800l_pinmux_update);

static int cnc_mux_request(struct pinctrl_dev *pctldev, unsigned int pin)
{
	struct cnc_pinctrl *ctl = pinctrl_dev_get_drvdata(pctldev);
	unsigned int i;
	int ret = 0;

	mutex_lock(&ctl->lock);
	for (i = 0; i < ARRAY_SIZE(cnc_mux_groups); i++)
		if ((cnc_mux_groups[i].lines & BIT_ULL(pin)) &&
		    (test_bit(i, &ctl->legacy_groups) || test_bit(i, &ctl->uncertain_groups) ||
		     (ctl->gpio_pins & cnc_mux_groups[i].lines))) {
			ret = -EBUSY;
			break;
		}
	if (!ret)
		ctl->native_pins |= BIT_ULL(pin);
	mutex_unlock(&ctl->lock);
	return ret;
}
static int cnc_mux_free(struct pinctrl_dev *pctldev, unsigned int pin)
{
	struct cnc_pinctrl *ctl = pinctrl_dev_get_drvdata(pctldev);

	mutex_lock(&ctl->lock);
	ctl->native_pins &= ~BIT_ULL(pin);
	mutex_unlock(&ctl->lock);
	return 0;
}
static int cnc_mux_count(struct pinctrl_dev *pctldev) { return ARRAY_SIZE(cnc_mux_groups); }
static const char *cnc_mux_name(struct pinctrl_dev *pctldev, unsigned int selector)
{
	return cnc_mux_groups[selector].name;
}
static int cnc_mux_pins(struct pinctrl_dev *pctldev, unsigned int selector,
			const unsigned int **pins, unsigned int *count)
{
	*pins = cnc_mux_groups[selector].pins;
	*count = cnc_mux_groups[selector].npins;
	return 0;
}
static int cnc_function_count(struct pinctrl_dev *pctldev) { return ARRAY_SIZE(cnc_mux_functions); }
static const char *cnc_function_name(struct pinctrl_dev *pctldev, unsigned int selector)
{
	return cnc_mux_functions[selector].name;
}
static int cnc_function_groups(struct pinctrl_dev *pctldev, unsigned int selector,
			       const char * const **groups, unsigned int *count)
{
	*groups = &cnc_mux_functions[selector].group;
	*count = 1;
	return 0;
}
static int cnc_set_mux(struct pinctrl_dev *pctldev, unsigned int function, unsigned int group)
{
	struct cnc_pinctrl *ctl = pinctrl_dev_get_drvdata(pctldev);
	const struct cnc_mux_function *f = &cnc_mux_functions[function];
	const struct cnc_mux_group *g = &cnc_mux_groups[group];
	int ret;

	if (f->selector != group)
		return -EINVAL;
	mutex_lock(&ctl->lock);
	ret = regmap_update_bits(ctl->map, g->reg, g->mask, f->value);
	mutex_unlock(&ctl->lock);
	return ret;
}
static int cnc_gpio_mux_request(struct pinctrl_dev *pctldev,
				struct pinctrl_gpio_range *range, unsigned int pin)
{
	struct cnc_pinctrl *ctl = pinctrl_dev_get_drvdata(pctldev);
	unsigned int i;
	int ret = 0;

	mutex_lock(&ctl->lock);
	for (i = 0; i < ARRAY_SIZE(cnc_mux_groups); i++) {
		const struct cnc_mux_group *g = &cnc_mux_groups[i];

		if (!(g->lines & BIT_ULL(pin)))
			continue;
		/* Also cover an in-progress native group request before the core
		 * publishes its final mux_setting on every member pin.
		 */
		if (test_bit(i, &ctl->legacy_groups) || test_bit(i, &ctl->uncertain_groups) ||
		    (ctl->native_pins & g->lines)) {
			ret = -EBUSY;
			break;
		}
		ret = regmap_update_bits(ctl->map, g->reg, g->gpio_mask, 0);
		break;
	}
	if (!ret)
		ctl->gpio_pins |= BIT_ULL(pin);
	mutex_unlock(&ctl->lock);
	return ret;
}
static void cnc_gpio_mux_free(struct pinctrl_dev *pctldev,
			      struct pinctrl_gpio_range *range, unsigned int pin)
{
	struct cnc_pinctrl *ctl = pinctrl_dev_get_drvdata(pctldev);

	mutex_lock(&ctl->lock);
	ctl->gpio_pins &= ~BIT_ULL(pin);
	mutex_unlock(&ctl->lock);
}
static int cnc_dt_map(struct pinctrl_dev *pctldev, struct device_node *node,
		      struct pinctrl_map **maps, unsigned int *count)
{
	const char *function;
	unsigned int i;
	int ret = of_property_read_string(node, "function", &function);

	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(cnc_mux_functions); i++)
		if (!strcmp(function, cnc_mux_functions[i].name))
			break;
	if (i == ARRAY_SIZE(cnc_mux_functions))
		return -EINVAL;
	*maps = kzalloc(sizeof(**maps), GFP_KERNEL);
	if (!*maps)
		return -ENOMEM;
	(*maps)->type = PIN_MAP_TYPE_MUX_GROUP;
	(*maps)->data.mux.group = cnc_mux_functions[i].group;
	(*maps)->data.mux.function = cnc_mux_functions[i].name;
	*count = 1;
	return 0;
}
static void cnc_dt_free(struct pinctrl_dev *pctldev, struct pinctrl_map *maps, unsigned int count)
{
	kfree(maps);
}
static const struct pinctrl_ops cnc_pinctrl_ops = {
	.get_groups_count = cnc_mux_count, .get_group_name = cnc_mux_name,
	.get_group_pins = cnc_mux_pins, .dt_node_to_map = cnc_dt_map, .dt_free_map = cnc_dt_free,
};
static const struct pinmux_ops cnc_pinmux_ops = {
	.request = cnc_mux_request, .free = cnc_mux_free,
	.get_functions_count = cnc_function_count, .get_function_name = cnc_function_name,
	.get_function_groups = cnc_function_groups, .set_mux = cnc_set_mux,
	.gpio_request_enable = cnc_gpio_mux_request, .gpio_disable_free = cnc_gpio_mux_free,
	.strict = true,
};
static int cnc_pinctrl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cnc_pinctrl *ctl;
	unsigned int i;
	int ret;

	ctl = devm_kzalloc(dev, sizeof(*ctl), GFP_KERNEL);
	if (!ctl)
		return -ENOMEM;
	ctl->dev = dev;
	ctl->map = syscon_regmap_lookup_by_phandle(dev->of_node, "celestial,pinmux-syscon");
	if (IS_ERR(ctl->map))
		return PTR_ERR(ctl->map);
	mutex_init(&ctl->lock);
	for (i = 0; i < ARRAY_SIZE(ctl->pins); i++)
		ctl->pins[i].number = i;
	ctl->desc.name = "cnc1800l-pinctrl";
	ctl->desc.owner = THIS_MODULE;
	ctl->desc.pctlops = &cnc_pinctrl_ops;
	ctl->desc.pmxops = &cnc_pinmux_ops;
	ctl->desc.pins = ctl->pins;
	ctl->desc.npins = ARRAY_SIZE(ctl->pins);
	ret = devm_pinctrl_register_and_init(dev, &ctl->desc, ctl, &ctl->pctldev);
	if (ret)
		return ret;
	ret = pinctrl_enable(ctl->pctldev);
	if (ret)
		return ret;
	WRITE_ONCE(cnc_pin_controller, ctl);
	return 0;
}
static const struct of_device_id cnc_pinctrl_match[] = {
	{ .compatible = "celestial,cnc1800l-pinctrl" }, { }
};
static struct platform_driver cnc_pinctrl_driver = {
	.probe = cnc_pinctrl_probe,
	.driver = { .name = "cnc1800l-pinctrl", .of_match_table = cnc_pinctrl_match,
		    .suppress_bind_attrs = true },
};
static int __init cnc_pinctrl_init(void) { return platform_driver_register(&cnc_pinctrl_driver); }
arch_initcall(cnc_pinctrl_init);
MODULE_LICENSE("GPL");
