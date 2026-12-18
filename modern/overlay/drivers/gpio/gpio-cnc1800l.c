// SPDX-License-Identifier: GPL-2.0-only
/* CNC1800L GPIO/level IRQ port from Cavium's cnc18xx_gpio.c.
 * Unlike DW APB GPIO, DDR=1 means INPUT and IRQ polarity=1 means LOW.
 * Keep those vendor-specific inversions when exposing the gpiolib API.
 */
#include <linux/cnc1800l-gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqchip/chained_irq.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

struct cnc_gpio {
	struct gpio_chip chip;
	void __iomem *base;
	raw_spinlock_t lock;
	struct gpio_desc *legacy[64];
	u64 mux_claims, irq_claims;
	u64 gpio_mux_users, irq_mux_users;
};
static struct cnc_gpio *cnc_soc_gpio;
static DEFINE_MUTEX(cnc_gpio_mux_lock);
extern void gpio_configure_status_bit(unsigned int bit, const char *command, char pinmux);

/* GPIO and IRQ clients may share a line. Hold its pinctrl GPIO reservation
 * until both uses end; IRQ-only clients must also exclude native bus muxes.
 * No pinctrl/core GPIO calls are made under the hardware register spinlock.
 */
static int cnc_gpio_mux_get(struct gpio_chip *chip, unsigned int pin, bool irq)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	u64 bit = BIT_ULL(pin);
	int ret = 0;

	mutex_lock(&cnc_gpio_mux_lock);
	if (!((gpio->gpio_mux_users | gpio->irq_mux_users) & bit))
		ret = gpiochip_generic_request(chip, pin);
	if (!ret) {
		if (irq)
			gpio->irq_mux_users |= bit;
		else
			gpio->gpio_mux_users |= bit;
	}
	mutex_unlock(&cnc_gpio_mux_lock);
	return ret;
}
static void cnc_gpio_mux_put(struct gpio_chip *chip, unsigned int pin, bool irq)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	u64 bit = BIT_ULL(pin);

	mutex_lock(&cnc_gpio_mux_lock);
	if (irq)
		gpio->irq_mux_users &= ~bit;
	else
		gpio->gpio_mux_users &= ~bit;
	if (!((gpio->gpio_mux_users | gpio->irq_mux_users) & bit))
		gpiochip_generic_free(chip, pin);
	mutex_unlock(&cnc_gpio_mux_lock);
}
static int cnc_gpio_request(struct gpio_chip *chip, unsigned int pin)
{
	return cnc_gpio_mux_get(chip, pin, false);
}
static void cnc_gpio_free(struct gpio_chip *chip, unsigned int pin)
{
	cnc_gpio_mux_put(chip, pin, false);
}

static unsigned int cnc_bank(unsigned int pin)
{
	return pin < 32 ? 0x20 : 0x34;
}

static void cnc_update(struct cnc_gpio *gpio, unsigned int reg,
		       u32 mask, u32 value)
{
	unsigned long flags;
	u32 old;

	raw_spin_lock_irqsave(&gpio->lock, flags);
	old = readl(gpio->base + reg);
	writel((old & ~mask) | (value & mask), gpio->base + reg);
	raw_spin_unlock_irqrestore(&gpio->lock, flags);
}

static int cnc_get_direction(struct gpio_chip *chip, unsigned int pin)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);

	return !!(readl(gpio->base + cnc_bank(pin) + 4) & BIT(pin % 32));
}

static int cnc_input(struct gpio_chip *chip, unsigned int pin)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	u32 mask = BIT(pin % 32);

	cnc_update(gpio, cnc_bank(pin) + 4, mask, mask);
	return 0;
}

static int cnc_set(struct gpio_chip *chip, unsigned int pin, int value)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	u32 mask = BIT(pin % 32);

	cnc_update(gpio, cnc_bank(pin), mask, value ? mask : 0);
	if (IS_ENABLED(CONFIG_CELESTIAL_LEGACY_MEDIA))
		gpio_configure_status_bit(pin, value ? "SET" : "CLR", 0);
	return 0;
}

static int cnc_output(struct gpio_chip *chip, unsigned int pin, int value)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);

	cnc_set(chip, pin, value);
	cnc_update(gpio, cnc_bank(pin) + 4, BIT(pin % 32), 0);
	return 0;
}

static int cnc_get(struct gpio_chip *chip, unsigned int pin)
{
	struct cnc_gpio *gpio = gpiochip_get_data(chip);

	return !!(readl(gpio->base + (pin < 32 ? 0x60 : 0x64)) & BIT(pin % 32));
}

/* Shared hardware access for the retained vendor character-device ABI.
 * The SoC provider is built in and does not expose manual unbind controls.
 * The frontend serializes claim/free and holds a claim until its final file
 * operation or temporary cross-pin/proc transaction has completed.
 */
int gpio_hw_request(unsigned int pin)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);
	struct gpio_desc *desc;

	if (!gpio)
		return -EPROBE_DEFER;
	if (pin >= 64)
		return -EINVAL;
	desc = gpiochip_request_own_desc(&gpio->chip, pin, "cnc-sdk-gpio", 0, GPIOD_ASIS);
	if (IS_ERR(desc))
		return PTR_ERR(desc);
	WRITE_ONCE(gpio->legacy[pin], desc);
	return 0;
}
EXPORT_SYMBOL_GPL(gpio_hw_request);

void gpio_hw_free(unsigned int pin)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);

	if (gpio && pin < 64)
		gpiochip_free_own_desc(xchg(&gpio->legacy[pin], NULL));
}
EXPORT_SYMBOL_GPL(gpio_hw_free);

int gpio_hw_set_direct(int pin, int direction)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);
	struct gpio_desc *desc;

	if (!gpio)
		return -EPROBE_DEFER;
	if (pin < 0 || pin >= 64 || (direction != 0 && direction != 1))
		return -EINVAL;
	desc = READ_ONCE(gpio->legacy[pin]);
	if (!desc)
		return -EACCES;
	if (!direction)
		return gpiod_direction_input(desc);
	/* Own descriptors have no active-low flag. The logical API also
	 * rejects driving an enabled IRQ; preserve the saved output latch.
	 */
	return gpiod_direction_output(desc,
		!!(readl(gpio->base + cnc_bank(pin)) & BIT(pin % 32)));
}
EXPORT_SYMBOL_GPL(gpio_hw_set_direct);

int gpio_hw_read(unsigned char pin)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);
	struct gpio_desc *desc;

	if (!gpio)
		return -EPROBE_DEFER;
	if (pin >= 64)
		return -EINVAL;
	desc = READ_ONCE(gpio->legacy[pin]);
	return desc ? gpiod_get_raw_value(desc) : -EACCES;
}
EXPORT_SYMBOL_GPL(gpio_hw_read);

int gpio_hw_write(unsigned char pin, unsigned char value)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);
	struct gpio_desc *desc;

	if (!gpio)
		return -EPROBE_DEFER;
	if (pin >= 64)
		return -EINVAL;
	desc = READ_ONCE(gpio->legacy[pin]);
	/* The vendor write ABI also permits preloading the output latch while
	 * input is selected. Keep that behavior under the exclusive claim.
	 */
	return desc ? cnc_set(&gpio->chip, pin, value) : -EACCES;
}
EXPORT_SYMBOL_GPL(gpio_hw_write);

struct cnc_gpio_claim {
	struct cnc_gpio *gpio;
	u64 pins;
	struct gpio_desc *lines[64];
};

void cnc_gpio_release_lines(struct cnc_gpio_claim *claim)
{
	unsigned int pin;
	unsigned long flags;

	if (!claim)
		return;
	for (pin = 64; pin-- > 0; )
		if (claim->lines[pin])
			gpiochip_free_own_desc(claim->lines[pin]);
	raw_spin_lock_irqsave(&claim->gpio->lock, flags);
	claim->gpio->mux_claims &= ~claim->pins;
	raw_spin_unlock_irqrestore(&claim->gpio->lock, flags);
	kfree(claim);
}
EXPORT_SYMBOL_GPL(cnc_gpio_release_lines);

struct cnc_gpio_claim *cnc_gpio_claim_lines(u64 pins)
{
	struct cnc_gpio *gpio = READ_ONCE(cnc_soc_gpio);
	struct cnc_gpio_claim *claim;
	unsigned int pin;
	unsigned long flags;
	int ret;

	if (!gpio)
		return ERR_PTR(-EPROBE_DEFER);
	if (!pins)
		return ERR_PTR(-EINVAL);
	claim = kzalloc(sizeof(*claim), GFP_KERNEL);
	if (!claim)
		return ERR_PTR(-ENOMEM);
	claim->gpio = gpio;
	claim->pins = pins;
	ret = 0;
	raw_spin_lock_irqsave(&gpio->lock, flags);
	if ((gpio->mux_claims | gpio->irq_claims) & pins)
		ret = -EBUSY;
	for (pin = 0; !ret && pin < 64; pin++)
		if ((pins & BIT_ULL(pin)) && gpiochip_line_is_irq(&gpio->chip, pin))
			ret = -EBUSY;
	if (!ret)
		gpio->mux_claims |= pins;
	raw_spin_unlock_irqrestore(&gpio->lock, flags);
	if (ret) {
		kfree(claim);
		return ERR_PTR(ret);
	}
	for (pin = 0; pin < 64; pin++) {
		struct gpio_desc *line;

		if (!(pins & BIT_ULL(pin)))
			continue;
		line = gpiochip_request_own_desc(&gpio->chip, pin, "cnc-pinmux", 0, GPIOD_ASIS);
		if (IS_ERR(line)) {
			ret = PTR_ERR(line);
			cnc_gpio_release_lines(claim);
			return ERR_PTR(ret);
		}
		claim->lines[pin] = line;
	}
	return claim;
}
EXPORT_SYMBOL_GPL(cnc_gpio_claim_lines);

int cnc_gpio_claim_inputs(struct cnc_gpio_claim *claim)
{
	unsigned int pin, bank;

	if (!claim)
		return -EINVAL;
	/* Preserve the SDK's atomic direction mask write, in the bank belonging
	 * to the claimed pins. Only exclusive lines may change direction here.
	 */
	for (bank = 0; bank < 2; bank++) {
		u32 mask = claim->pins >> (bank * 32);

		if (mask)
			cnc_update(claim->gpio, bank ? 0x38 : 0x24, mask, mask);
	}
	/* Read back through gpiolib to refresh its cached direction flags
	 * without adding per-pin writes to the hardware transition.
	 */
	for (pin = 0; pin < 64; pin++) {
		int ret;

		if (!claim->lines[pin])
			continue;
		ret = gpiod_get_direction(claim->lines[pin]);
		if (ret != 1)
			return ret < 0 ? ret : -EIO;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(cnc_gpio_claim_inputs);

static int cnc_gpio_irq_request_resources(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	unsigned int pin = irqd_to_hwirq(data);
	unsigned long flags;
	int ret;

	if (pin >= chip->ngpio)
		return -EINVAL;
	raw_spin_lock_irqsave(&gpio->lock, flags);
	ret = (gpio->mux_claims | gpio->irq_claims) & BIT_ULL(pin) ? -EBUSY : 0;
	if (!ret)
		gpio->irq_claims |= BIT_ULL(pin);
	raw_spin_unlock_irqrestore(&gpio->lock, flags);
	if (ret)
		return ret;
	/* Keep the pending reservation across the gpiolib call, without
	 * nesting its direction/SRCU helpers inside the register spinlock.
	 */
	ret = cnc_gpio_mux_get(chip, pin, true);
	if (!ret) {
		ret = gpiochip_irq_reqres(data);
		if (ret)
			cnc_gpio_mux_put(chip, pin, true);
	}
	if (ret) {
		raw_spin_lock_irqsave(&gpio->lock, flags);
		gpio->irq_claims &= ~BIT_ULL(pin);
		raw_spin_unlock_irqrestore(&gpio->lock, flags);
	}
	return ret;
}

static void cnc_gpio_irq_release_resources(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	unsigned int pin = irqd_to_hwirq(data);
	unsigned long flags;

	if (pin >= chip->ngpio)
		return;
	gpiochip_irq_relres(data);
	cnc_gpio_mux_put(chip, pin, true);
	raw_spin_lock_irqsave(&gpio->lock, flags);
	gpio->irq_claims &= ~BIT_ULL(pin);
	raw_spin_unlock_irqrestore(&gpio->lock, flags);
}

static void cnc_irq_mask(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	unsigned int pin = irqd_to_hwirq(data);
	u32 mask = BIT(pin % 32);

	cnc_update(gpio, cnc_bank(pin) + 8, mask, mask);
	gpiochip_disable_irq(chip, pin);
}

static void cnc_irq_unmask(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	unsigned int pin = irqd_to_hwirq(data);

	gpiochip_enable_irq(chip, pin);
	cnc_update(gpio, cnc_bank(pin) + 8, BIT(pin % 32), 0);
}

static int cnc_irq_set_type(struct irq_data *data, unsigned int type)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	unsigned int pin = irqd_to_hwirq(data);
	u32 mask = BIT(pin % 32);

	if (type != IRQ_TYPE_LEVEL_HIGH && type != IRQ_TYPE_LEVEL_LOW)
		return -EINVAL;
	cnc_input(chip, pin);
	cnc_update(gpio, cnc_bank(pin) + 12, mask,
		   type == IRQ_TYPE_LEVEL_LOW ? mask : 0);
	irq_set_handler_locked(data, handle_level_irq);
	return 0;
}

static const struct irq_chip cnc_gpio_irqchip = {
	.name = "cnc1800l-gpio",
	.irq_mask = cnc_irq_mask,
	.irq_mask_ack = cnc_irq_mask,
	.irq_unmask = cnc_irq_unmask,
	.irq_set_type = cnc_irq_set_type,
	.flags = IRQCHIP_IMMUTABLE,
	.irq_request_resources = cnc_gpio_irq_request_resources,
	.irq_release_resources = cnc_gpio_irq_release_resources,
};

static void cnc_gpio_chained(struct irq_desc *desc)
{
	struct gpio_chip *chip = irq_desc_get_handler_data(desc);
	struct cnc_gpio *gpio = gpiochip_get_data(chip);
	struct irq_chip *parent = irq_desc_get_chip(desc);
	u32 pending;
	unsigned int bank, pin;

	chained_irq_enter(parent, desc);
	for (bank = 0; bank < 2; bank++) {
		pending = readl(gpio->base + 0x68 + bank * 4);
		pending &= ~readl(gpio->base + (bank ? 0x3c : 0x28));
		while (pending) {
			pin = __ffs(pending);
			generic_handle_domain_irq(chip->irq.domain, bank * 32 + pin);
			pending &= ~BIT(pin);
		}
	}
	chained_irq_exit(parent, desc);
}

static int cnc_gpio_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cnc_gpio *gpio;
	struct gpio_irq_chip *irq;
	int parent, ret;

	gpio = devm_kzalloc(dev, sizeof(*gpio), GFP_KERNEL);
	if (!gpio)
		return -ENOMEM;
	gpio->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(gpio->base))
		return PTR_ERR(gpio->base);
	raw_spin_lock_init(&gpio->lock);
	gpio->chip.label = "cnc1800l-gpio";
	gpio->chip.parent = dev;
	gpio->chip.owner = THIS_MODULE;
	gpio->chip.base = -1;
	gpio->chip.ngpio = 64;
	gpio->chip.request = cnc_gpio_request;
	gpio->chip.free = cnc_gpio_free;
	gpio->chip.get_direction = cnc_get_direction;
	gpio->chip.direction_input = cnc_input;
	gpio->chip.direction_output = cnc_output;
	gpio->chip.get = cnc_get;
	gpio->chip.set = cnc_set;
	parent = platform_get_irq(pdev, 0);
	if (parent < 0)
		return parent;
	irq = &gpio->chip.irq;
	gpio_irq_chip_set_chip(irq, &cnc_gpio_irqchip);
	irq->parent_handler = cnc_gpio_chained;
	irq->num_parents = 1;
	irq->parents = devm_kmalloc(dev, sizeof(*irq->parents), GFP_KERNEL);
	if (!irq->parents)
		return -ENOMEM;
	irq->parents[0] = parent;
	irq->default_type = IRQ_TYPE_NONE;
	irq->handler = handle_bad_irq;
	writel(~0U, gpio->base + 0x28);
	writel(~0U, gpio->base + 0x3c);
	ret = devm_gpiochip_add_data(dev, &gpio->chip, gpio);
	if (!ret)
		WRITE_ONCE(cnc_soc_gpio, gpio);
	return ret;
}

static const struct of_device_id cnc_gpio_match[] = {
	{ .compatible = "celestial,cnc1800l-gpio" },
	{ }
};
MODULE_DEVICE_TABLE(of, cnc_gpio_match);
static struct platform_driver cnc_gpio_driver = {
	.probe = cnc_gpio_probe,
	.driver = {
		.name = "cnc1800l-gpio",
		.of_match_table = cnc_gpio_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(cnc_gpio_driver);
MODULE_LICENSE("GPL");
