// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux irqdomain/request_irq/dispatch tests, with synthetic irqchips.
 * UML executes the current kernel core and actual production mapping helper.
 * No CNC1800L hardware or successful application startup is simulated.
 */
#include <kunit/test.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/slab.h>

/* Kept outside the ARM board-driver directory so UML can compile the exact
 * production helper without the unrelated vendor MMIO compatibility header.
 */
#include "../../drivers/celestial/cnc-irq.c"
#include "../../drivers/celestial/peripheral/cnc-gpio-events.h"

struct cnc_irq_test_state {
	struct irq_domain *domain;
	struct fwnode_handle *node;
	unsigned int allocated, mapped, handled, acked, unmasked;
	unsigned int limit;
	bool fail;
	bool events_initialized, high;
	struct cnc_gpio_events events;
};

static void cnc_test_ack(struct irq_data *data)
{
	struct cnc_irq_test_state *state = irq_data_get_irq_chip_data(data);
	state->acked++;
}

static void cnc_test_mask(struct irq_data *data) {}

static void cnc_test_unmask(struct irq_data *data)
{
	struct cnc_irq_test_state *state = irq_data_get_irq_chip_data(data);
	state->unmasked++;
}

static int cnc_test_set_type(struct irq_data *data, unsigned int type)
{
	return type == IRQ_TYPE_LEVEL_HIGH || type == IRQ_TYPE_LEVEL_LOW ? 0 : -EINVAL;
}

static int cnc_test_request_resources(struct irq_data *data)
{
	struct cnc_irq_test_state *state = irq_data_get_irq_chip_data(data);
	return state->fail ? -ENOMEM : 0;
}

static struct irq_chip cnc_test_chip = {
	.name = "cnc-kunit-synthetic",
	.irq_ack = cnc_test_ack,
	.irq_mask = cnc_test_mask,
	.irq_unmask = cnc_test_unmask,
	.irq_set_type = cnc_test_set_type,
	.irq_request_resources = cnc_test_request_resources,
};

static int cnc_test_alloc(struct irq_domain *domain, unsigned int virq,
			  unsigned int count, void *argument)
{
	struct cnc_irq_test_state *state = domain->host_data;
	irq_hw_number_t hwirq;
	unsigned int type, i;
	int ret;

	ret = irq_domain_translate_onecell(domain, argument, &hwirq, &type);
	if (ret)
		return ret;
	if (state->fail)
		return -ENOMEM;
	if (hwirq >= state->limit || count > state->limit - hwirq)
		return -EINVAL;
	state->allocated += count;
	for (i = 0; i < count; i++)
		irq_domain_set_info(domain, virq + i, hwirq + i, &cnc_test_chip,
			state, handle_level_irq, NULL, NULL);
	return 0;
}

static int cnc_test_map(struct irq_domain *domain, unsigned int virq, irq_hw_number_t hwirq)
{
	struct cnc_irq_test_state *state = domain->host_data;

	if (state->fail || hwirq >= state->limit)
		return -EINVAL;
	state->mapped++;
	irq_set_chip_data(virq, state);
	irq_set_chip_and_handler(virq, &cnc_test_chip, handle_level_irq);
	return 0;
}

static const struct irq_domain_ops cnc_test_hierarchy = {
	.alloc = cnc_test_alloc,
	.translate = irq_domain_translate_onecell,
	.free = irq_domain_free_irqs_common,
};

static const struct irq_domain_ops cnc_test_legacy = {
	.map = cnc_test_map,
	.xlate = irq_domain_xlate_twocell,
};

static void cnc_test_cleanup(void *argument)
{
	struct cnc_irq_test_state *state = argument;
	unsigned int hwirq, virq;

	if (state->events_initialized)
		cnc_gpio_events_close(&state->events, state);
	for (hwirq = 0; hwirq < state->limit; hwirq++) {
		virq = irq_find_mapping(state->domain, hwirq);
		if (virq)
			irq_dispose_mapping(virq);
	}
	irq_domain_remove(state->domain);
	irq_domain_free_fwnode(state->node);
}

static struct cnc_irq_test_state *cnc_test_domain(struct kunit *test, bool hierarchy)
{
	struct cnc_irq_test_state *state = kunit_kzalloc(test, sizeof(*state), GFP_KERNEL);

	if (!state)
		return NULL;
	state->limit = hierarchy ? 32 : 64;
	state->node = irq_domain_alloc_named_fwnode(hierarchy ? "cnc-kunit-vic" : "cnc-kunit-gpio");
	if (!state->node)
		return NULL;
	if (hierarchy)
		state->domain = irq_domain_create_hierarchy(NULL, 0, 32, state->node,
			&cnc_test_hierarchy, state);
	else
		state->domain = irq_domain_create_linear(state->node, 64, &cnc_test_legacy, state);
	if (!state->domain) {
		irq_domain_free_fwnode(state->node);
		return NULL;
	}
	if (kunit_add_action_or_reset(test, cnc_test_cleanup, state))
		return NULL;
	return state;
}

static irqreturn_t cnc_test_handler(int irq, void *context)
{
	struct cnc_irq_test_state *state = context;
	state->handled++;
	return IRQ_HANDLED;
}

static void cnc_test_request_dispatch(struct kunit *test, struct cnc_irq_test_state *state,
				      unsigned int virq)
{
	int ret = request_irq(virq, cnc_test_handler, 0, "cnc-kunit", state);

	KUNIT_EXPECT_EQ(test, ret, 0);
	if (!ret) {
		ret = generic_handle_irq_safe(virq);
		free_irq(virq, state);
		KUNIT_EXPECT_EQ(test, ret, 0);
	}
}

static void cnc_vic_allocates_and_dispatches(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, true);
	unsigned int line, virq;

	KUNIT_ASSERT_NOT_NULL(test, state);
	for (line = 0; line < 32; line++) {
		virq = cnc_irq_map_fwnode(state->node, line, false);
		KUNIT_ASSERT_NE(test, virq, 0);
		KUNIT_EXPECT_PTR_EQ(test, irq_get_chip(virq), &cnc_test_chip);
		KUNIT_EXPECT_EQ(test, irq_get_irq_data(virq)->hwirq, (irq_hw_number_t)line);
		KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, line, false), virq);
		cnc_test_request_dispatch(test, state, virq);
	}
	KUNIT_EXPECT_EQ(test, state->allocated, 32);
	KUNIT_EXPECT_EQ(test, state->handled, 32);
	KUNIT_EXPECT_EQ(test, state->acked, 32);
}

static void cnc_gpio_maps_and_dispatches(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, false);
	unsigned int line, virq;

	KUNIT_ASSERT_NOT_NULL(test, state);
	for (line = 0; line < 64; line++) {
		virq = cnc_irq_map_fwnode(state->node, line, true);
		KUNIT_ASSERT_NE(test, virq, 0);
		KUNIT_EXPECT_PTR_EQ(test, irq_get_chip(virq), &cnc_test_chip);
		KUNIT_EXPECT_EQ(test, irq_set_irq_type(virq,
			line & 1 ? IRQ_TYPE_LEVEL_LOW : IRQ_TYPE_LEVEL_HIGH), 0);
		/* Mapping again with unspecified type must preserve an active
		 * consumer's chosen polarity and return the existing descriptor.
		 */
		KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, line, true), virq);
		cnc_test_request_dispatch(test, state, virq);
	}
	KUNIT_EXPECT_EQ(test, state->mapped, 64);
	KUNIT_EXPECT_EQ(test, state->handled, 64);
	KUNIT_EXPECT_EQ(test, state->acked, 64);
}

static void cnc_missing_provider_and_ranges(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, true);

	KUNIT_ASSERT_NOT_NULL(test, state);
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(NULL, 7, false), 0);
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(NULL, 2, true), 0);
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, 32, false), 0);
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, 64, true), 0);
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, ~0U, false), 0);
	KUNIT_EXPECT_EQ(test, state->allocated, 0);
}

static void cnc_allocation_failure_is_reported(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, true);

	KUNIT_ASSERT_NOT_NULL(test, state);
	state->fail = true;
	KUNIT_EXPECT_EQ(test, cnc_irq_map_fwnode(state->node, 7, false), 0);
	KUNIT_EXPECT_EQ(test, irq_find_mapping(state->domain, 7), 0);
	state->fail = false;
	KUNIT_EXPECT_NE(test, cnc_irq_map_fwnode(state->node, 7, false), 0);
	KUNIT_EXPECT_EQ(test, state->allocated, 1);
}

static void cnc_reproduces_old_mapping_bug(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, true);
	unsigned int virq;

	KUNIT_ASSERT_NOT_NULL(test, state);
	/* This is the previous production implementation. It creates a
	 * descriptor, but skips the hierarchy's allocator and leaves no chip.
	 */
	virq = irq_create_mapping(state->domain, 7);
	KUNIT_ASSERT_NE(test, virq, 0);
	KUNIT_EXPECT_EQ(test, state->allocated, 0);
	KUNIT_EXPECT_PTR_EQ(test, irq_get_chip(virq), &no_irq_chip);
}

static irqreturn_t cnc_test_event_handler(int irq, void *argument)
{
	struct cnc_irq_test_state *state = argument;
	cnc_gpio_events_signal(&state->events, state->high);
	state->handled++;
	return IRQ_HANDLED;
}

static void cnc_gpio_request_failure_retries(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, false);
	unsigned int virq;

	KUNIT_ASSERT_NOT_NULL(test, state);
	cnc_gpio_events_init(&state->events);
	state->events_initialized = true;
	virq = cnc_irq_map_fwnode(state->node, 9, true);
	KUNIT_ASSERT_NE(test, virq, 0);
	state->fail = true; /* Real request_irq resource callback failure. */
	KUNIT_EXPECT_EQ(test, cnc_gpio_events_configure(&state->events, virq,
		true, 0, cnc_test_event_handler, state), -ENOMEM);
	KUNIT_EXPECT_FALSE(test, state->events.requested);
	KUNIT_EXPECT_EQ(test, state->events.irq, 0);
	cnc_gpio_events_close(&state->events, state); /* Never free an unowned IRQ. */
	state->fail = false;
	KUNIT_ASSERT_EQ(test, cnc_gpio_events_configure(&state->events, virq,
		true, 0, cnc_test_event_handler, state), 0);
	KUNIT_EXPECT_TRUE(test, state->events.requested);
	KUNIT_EXPECT_EQ(test, state->events.irq, virq);
	state->high = true;
	KUNIT_EXPECT_EQ(test, generic_handle_irq_safe(virq), 0);
	KUNIT_EXPECT_EQ(test, state->handled, 1);
}

static void cnc_gpio_event_polarity_and_consumption(struct kunit *test)
{
	struct cnc_irq_test_state *state = cnc_test_domain(test, false);
	unsigned int virq, high;

	KUNIT_ASSERT_NOT_NULL(test, state);
	cnc_gpio_events_init(&state->events);
	state->events_initialized = true;
	virq = cnc_irq_map_fwnode(state->node, 9, true);
	KUNIT_ASSERT_NE(test, virq, 0);
	KUNIT_ASSERT_EQ(test, cnc_gpio_events_configure(&state->events, virq,
		true, 0, cnc_test_event_handler, state), 0);
	for (high = 0; high < 2; high++) {
		state->high = high;
		KUNIT_EXPECT_EQ(test, generic_handle_irq_safe(virq), 0);
		KUNIT_EXPECT_EQ(test, cnc_gpio_events_consume(&state->events),
			high ? (__poll_t)(EPOLLIN | EPOLLRDNORM) : (__poll_t)(EPOLLOUT | EPOLLWRNORM));
		KUNIT_EXPECT_EQ(test, cnc_gpio_events_consume(&state->events), (__poll_t)0);
	}
	KUNIT_ASSERT_EQ(test, cnc_gpio_events_configure(&state->events, virq,
		true, 1, cnc_test_event_handler, state), 0);
	KUNIT_EXPECT_EQ(test, irq_get_trigger_type(virq), IRQ_TYPE_LEVEL_LOW);
	for (high = 0; high < 2; high++) {
		state->high = high;
		KUNIT_EXPECT_EQ(test, generic_handle_irq_safe(virq), 0);
		KUNIT_EXPECT_EQ(test, cnc_gpio_events_consume(&state->events),
			high ? (__poll_t)(EPOLLOUT | EPOLLWRNORM) : (__poll_t)(EPOLLIN | EPOLLRDNORM));
	}
	KUNIT_EXPECT_EQ(test, cnc_gpio_events_configure(&state->events, 0,
		false, 1, cnc_test_event_handler, state), 0);
	KUNIT_EXPECT_FALSE(test, state->events.requested);
	cnc_gpio_events_close(&state->events, state); /* Idempotent after disable. */
}

static void cnc_gpio_invalid_requests_are_errors(struct kunit *test)
{
	struct cnc_gpio_events events;

	cnc_gpio_events_init(&events);
	KUNIT_EXPECT_EQ(test, cnc_gpio_events_configure(&events, 0,
		true, 0, cnc_test_event_handler, NULL), -ENODEV);
	KUNIT_EXPECT_EQ(test, cnc_gpio_events_configure(&events, 1,
		true, 2, cnc_test_event_handler, NULL), -EINVAL);
	KUNIT_EXPECT_FALSE(test, events.requested);
	KUNIT_EXPECT_EQ(test, cnc_gpio_events_consume(&events), (__poll_t)0);
}

static struct kunit_case cnc_irq_cases[] = {
	KUNIT_CASE(cnc_vic_allocates_and_dispatches),
	KUNIT_CASE(cnc_gpio_maps_and_dispatches),
	KUNIT_CASE(cnc_missing_provider_and_ranges),
	KUNIT_CASE(cnc_allocation_failure_is_reported),
	KUNIT_CASE(cnc_reproduces_old_mapping_bug),
	KUNIT_CASE(cnc_gpio_request_failure_retries),
	KUNIT_CASE(cnc_gpio_event_polarity_and_consumption),
	KUNIT_CASE(cnc_gpio_invalid_requests_are_errors),
	{}
};
static struct kunit_suite cnc_irq_suite = {
	.name = "cnc1800l-irq-mapping",
	.test_cases = cnc_irq_cases,
};
kunit_test_suite(cnc_irq_suite);
MODULE_LICENSE("GPL");
