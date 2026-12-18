// SPDX-License-Identifier: GPL-2.0-only
/* Map the retained SDK hardware IRQ numbers through the current DT domains.
 * The primary DW APB ICTL uses .alloc/.translate (a hierarchical domain) in
 * Linux 7.3. irq_create_mapping() skips .alloc and leaves its chip/handler
 * uninitialized. Firmware-specifier mapping supports both that controller
 * and the GPIO provider's legacy domain, as native DT devices already do.
 */
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/of.h>

unsigned int cnc_irq_map(unsigned int hwirq);
unsigned int cnc_gpio_irq_map(unsigned int pin);

static unsigned int cnc_irq_map_fwnode(struct fwnode_handle *node,
				      unsigned int hwirq, bool gpio)
{
	struct irq_fwspec spec = {
		.fwnode = node,
		.param_count = gpio ? 2 : 1,
		.param = { hwirq, IRQ_TYPE_NONE },
	};

	/* These are hardware line counts, never Linux virtual IRQ numbers.
	 * A missing provider must not fall back to an unrelated default domain.
	 */
	if (!node || hwirq >= (gpio ? 64 : 32))
		return 0;
	return irq_create_fwspec_mapping(&spec);
}

static unsigned int cnc_irq_map_compatible(const char *compatible,
					  unsigned int hwirq, bool gpio)
{
	struct device_node *node;
	unsigned int virq;

	node = of_find_compatible_node(NULL, NULL, compatible);
	if (!node)
		return 0;
	virq = cnc_irq_map_fwnode(of_fwnode_handle(node), hwirq, gpio);
	of_node_put(node);
	return virq;
}

unsigned int cnc_irq_map(unsigned int hwirq)
{
	return cnc_irq_map_compatible("snps,dw-apb-ictl", hwirq, false);
}

unsigned int cnc_gpio_irq_map(unsigned int pin)
{
	return cnc_irq_map_compatible("celestial,cnc1800l-gpio", pin, true);
}
