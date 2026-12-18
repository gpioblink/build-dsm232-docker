// SPDX-License-Identifier: GPL-2.0-only
/* Full CNC timer, Linux clocks and IRQ dispatch. Publication into UML's
 * global timekeeping is deliberately replaced by isolated registries. */
#include <kunit/test.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/hardirq.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/sched_clock.h>
#include "../../kernel/time/tick-internal.h"
#include "cnc-timer-mode.h"

enum failure {NONE, MAP0, MAP1, GET0, GET1, PREP0, PREP1, ENABLE0, ENABLE1,
	ZERO0, ZERO1, IRQ_MAP, IRQ_REQUEST, SOURCE_REGISTER};
struct timer_clock { struct clk_hw hw; unsigned int index; };
struct trace { unsigned int bank, offset, width, value; };
struct model {
	u32 registers[2][0x100 / 4], counter, step;
	struct trace writes[2048];
	unsigned int nwrites, nreads, maps, gets, puts, events, early_irqs, sdk_sources;
	struct timer_clock clocks[2];
	struct clk *handles[2];
	struct fwnode_handle *node;
	struct irq_domain *domain;
	unsigned int irq;
	bool mapped[2], prepared[2], enabled[2], clock_registered[2];
	bool irq_requested, source_registered, events_registered, sched_registered, invalid;
	u32 event_hz, source_hz, sched_hz;
	u64 (*sched_read)(void);
	enum failure failure;
};
static struct model *m;
#define check(c) do { if (!(c)) m->invalid = true; } while (0)
static struct timer_clock *as_clock(struct clk_hw *hw) { return container_of(hw, struct timer_clock, hw); }
static int prepare(struct clk_hw *hw)
{
	unsigned int i = as_clock(hw)->index;
	if (m->failure == PREP0 + i) return -EIO;
	m->prepared[i] = true; return 0;
}
static void unprepare(struct clk_hw *hw) { unsigned int i = as_clock(hw)->index; check(m->prepared[i] && !m->enabled[i]); m->prepared[i] = false; }
static int enable(struct clk_hw *hw)
{
	unsigned int i = as_clock(hw)->index; check(m->prepared[i]);
	if (m->failure == ENABLE0 + i) return -EIO;
	m->enabled[i] = true; return 0;
}
static void disable(struct clk_hw *hw) { unsigned int i = as_clock(hw)->index; check(m->enabled[i]); m->enabled[i] = false; }
static unsigned long recalc(struct clk_hw *hw, unsigned long parent)
{
	unsigned int i = as_clock(hw)->index;
	return m->failure == ZERO0 + i ? 0 : (i ? 47250000 : 94500000);
}
static const struct clk_ops clock_ops = {.prepare=prepare, .unprepare=unprepare, .enable=enable, .disable=disable, .recalc_rate=recalc};
static struct clk *get_clock(struct device_node *np, const char *name)
{
	unsigned int i = !strcmp(name, "source"); check(i || !strcmp(name, "event"));
	if (m->failure == GET0 + i) return ERR_PTR(-EPROBE_DEFER);
	struct clk *clk = clk_hw_get_clk(&m->clocks[i].hw, name);
	if (!IS_ERR(clk)) { m->handles[i] = clk; m->gets++; }
	return clk;
}
static void put_clock(struct clk *clk)
{
	for (unsigned int i = 0; i < 2; i++) if (m->handles[i] == clk) {
		check(!m->enabled[i] && !m->prepared[i]); m->handles[i] = NULL; m->puts++; clk_put(clk); return;
	}
	m->invalid = true;
}
static void __iomem *map(struct device_node *np, int i)
{
	m->maps++; if (i < 0 || i > 1) { m->invalid = true; return NULL; }
	if (m->failure == MAP0 + i) return NULL;
	check(!m->mapped[i]); m->mapped[i] = true; return m->registers[i];
}
static void unmap(volatile void __iomem *p)
{
	for (unsigned int i = 0; i < 2; i++) if (p == m->registers[i]) {
		check(m->mapped[i] && !m->irq_requested && !m->source_registered && !m->enabled[i] && !m->handles[i]);
		m->mapped[i] = false; return;
	}
	m->invalid = true;
}
static int bank(const volatile void __iomem *p, unsigned int width, unsigned long *offset)
{
	for (unsigned int i = 0; i < 2; i++) {
		*offset = (unsigned long)p - (unsigned long)m->registers[i];
		if (*offset + width <= sizeof(m->registers[i])) {
			check(m->mapped[i] && m->enabled[i] && !(*offset & (width - 1))); return i;
		}
	}
	m->invalid = true; return -1;
}
static u32 read32(const volatile void __iomem *p)
{
	unsigned long offset; int i = bank(p, 4, &offset); m->nreads++;
	return i < 0 ? 0 : READ_ONCE(m->registers[i][offset / 4]);
}
static u16 read16(const volatile void __iomem *p)
{
	unsigned long offset; int i = bank(p, 2, &offset); m->nreads++;
	if (i < 0) return 0;
	if (i == 1 && (offset == 4 || offset == 6)) {
		u16 value = m->counter >> (offset == 6 ? 16 : 0);
		if (m->registers[1][2] & 1) m->counter -= m->step;
		return value;
	}
	return READ_ONCE(*(u16 *)p);
}
static void write_value(u32 value, volatile void __iomem *p, unsigned int width)
{
	unsigned long offset; int i = bank(p, width, &offset);
	if (i < 0) return;
	check(m->nwrites < ARRAY_SIZE(m->writes));
	if (m->nwrites < ARRAY_SIZE(m->writes)) m->writes[m->nwrites] = (struct trace){i, offset, width, value};
	m->nwrites++;
	if (i == 1 && offset == 8 && !(m->registers[1][2] & 1) && (value & 1)) m->counter = m->registers[1][0];
	if (width == 2) WRITE_ONCE(*(u16 *)p, value); else WRITE_ONCE(*(u32 *)p, value);
}
static void write32(u32 value, volatile void __iomem *p) { write_value(value, p, 4); }
static void write16(u16 value, volatile void __iomem *p) { write_value(value, p, 2); }
static void event(struct clock_event_device *dev) { check(in_hardirq()); m->events++; }
static void raise_irq(void)
{
	unsigned long flags; local_irq_save(flags); irq_enter_rcu(); generic_handle_irq(m->irq); irq_exit_rcu(); local_irq_restore(flags);
}
static unsigned int map_irq(struct device_node *np, int index) { check(index == 0); return m->failure == IRQ_MAP ? 0 : m->irq; }
static int request(unsigned int irq, irq_handler_t handler, unsigned long flags, const char *name, void *data)
{
	check(irq == m->irq && (flags & IRQF_TIMER));
	if (m->failure == IRQ_REQUEST) return -EBUSY;
	int ret = request_irq(irq, handler, flags, name, data);
	if (!ret) {
		m->irq_requested = true;
#ifndef CNC_TIMER_BASELINE
		m->early_irqs++; raise_irq();
#endif
	}
	return ret;
}
static void release_irq(unsigned int irq, void *data)
{
	check(m->irq_requested && m->mapped[0] && m->mapped[1]);
	check(!m->registers[0][0x1c / 4] && !m->registers[0][0x14 / 4] && !m->registers[1][2]);
	free_irq(irq, data); m->irq_requested = false;
}
static int register_source(struct clocksource *source, u32 hz)
{
	check(m->irq_requested && m->mapped[1] && m->registers[1][2] == 7);
	check(source->mask == CLOCKSOURCE_MASK(32));
	if (m->failure == SOURCE_REGISTER) return -EIO;
	m->source_registered = true; m->source_hz = hz;
	check(source->read(source) == 0); return 0;
}
static void register_sched(u64 (*read)(void), int bits, unsigned long hz)
{
	check(m->source_registered && bits == 32); m->sched_registered = true; m->sched_read = read; m->sched_hz = hz;
}
static void register_event(struct clock_event_device *dev)
{
	check(m->source_registered && m->sched_registered && dev->irq == m->irq && cpumask_test_cpu(0, dev->cpumask));
	check(dev->min_delta_ticks == 15 && dev->max_delta_ticks == 0xfffffffc);
	m->events_registered = true; dev->event_handler = event;
}
#define clockevents_register_device register_event
static void model_clockevents_config_and_register(struct clock_event_device *, u32, unsigned long, unsigned long);
#include "cnc-timer-event-config.h"
#undef clockevents_register_device
#undef readw_relaxed
#undef writel
#undef writew
#undef iounmap
#define readw_relaxed read16
#define writel write32
#define writew write16
#define iounmap unmap
#define of_iomap map
#define of_clk_get_by_name get_clock
#define clk_put put_clock
#define irq_of_parse_and_map map_irq
#define request_irq request
#define free_irq release_irq
#define clocksource_register_hz register_source
#define sched_clock_register register_sched
#define clockevents_config_and_register model_clockevents_config_and_register
#include "cnc-timer-body.h"
#undef readw_relaxed
#undef writel
#undef writew
#undef iounmap
#undef of_iomap
#undef of_clk_get_by_name
#undef clk_put
#undef irq_of_parse_and_map
#undef request_irq
#undef free_irq
#undef clocksource_register_hz
#undef sched_clock_register
#undef clockevents_config_and_register

static int sdk_clocksource_register(struct clocksource *cs) { m->sdk_sources++; return 0; }
#define VA_TIMER0_BASE ((void __iomem *)m->registers[0])
#define VA_APB_TIMER_BASE ((void __iomem *)m->registers[1])
#undef readl
#undef readw
#define readl read32
#define readw read16
#define writel write32
#define writew write16
#include "cnc-timer-sdk.h"
#undef readl
#undef readw
#undef writel
#undef writew

static void chip_nop(struct irq_data *d) {}
static struct irq_chip chip = {.name="cnc-timer-model", .irq_mask=chip_nop, .irq_unmask=chip_nop, .irq_ack=chip_nop};
static int domain_map(struct irq_domain *d, unsigned int irq, irq_hw_number_t n)
{ irq_set_chip_and_handler(irq, &chip, handle_level_irq); return 0; }
static const struct irq_domain_ops domain_ops = {.map=domain_map, .xlate=irq_domain_xlate_onecell};
/* Only test-owned isolated registries are detached here. The production
 * timer is built in and its successful global registration lasts for boot. */
static void detach_model(void)
{
	if (m->events_registered) { cnc_event.event_handler = NULL; m->events_registered = false; }
	m->source_registered = m->sched_registered = false;
	if (m->irq_requested) {
		cnc_shutdown(&cnc_event); write32(0, source_base + APB_CONTROL); release_irq(m->irq, &cnc_event);
	}
	for (unsigned int i = 0; i < 2; i++) if (m->handles[i]) { clk_disable_unprepare(m->handles[i]); put_clock(m->handles[i]); }
	for (unsigned int i = 0; i < 2; i++) if (m->mapped[i]) unmap(m->registers[i]);
	event_base = source_base = NULL; event_rate = 0; cnc_event.irq = 0; cnc_event.event_handler = NULL; cnc_timer_registered = false;
	clockevent_set_state(&cnc_event, CLOCK_EVT_STATE_DETACHED);
}
static void cleanup(void *unused)
{
	detach_model();
	if (m->irq) irq_dispose_mapping(m->irq);
	if (m->domain) irq_domain_remove(m->domain);
	if (m->node) irq_domain_free_fwnode(m->node);
	for (unsigned int i = 0; i < 2; i++) if (m->clock_registered[i]) clk_hw_unregister(&m->clocks[i].hw);
}
static int init_case(struct kunit *test)
{
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	int ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	for (unsigned int i = 0; i < 2; i++) {
		struct clk_init_data init = {.name=i ? "cnc-test-source" : "cnc-test-event", .ops=&clock_ops, .flags=CLK_GET_RATE_NOCACHE};
		m->clocks[i].index = i; m->clocks[i].hw.init = &init;
		ret = clk_hw_register(NULL, &m->clocks[i].hw); if (ret) return ret; m->clock_registered[i] = true;
	}
	m->node = irq_domain_alloc_named_fwnode("cnc-timer-model"); if (!m->node) return -ENOMEM;
	m->domain = irq_domain_create_linear(m->node, 32, &domain_ops, m); if (!m->domain) return -ENOMEM;
	m->irq = irq_create_mapping(m->domain, 4); return m->irq ? 0 : -ENOMEM;
}
static bool resources_released(void)
{
	return !m->mapped[0] && !m->mapped[1] && !m->prepared[0] && !m->prepared[1] && !m->enabled[0] && !m->enabled[1] &&
		!m->handles[0] && !m->handles[1] && !m->irq_requested && !m->source_registered && !m->events_registered;
}
static void probe_uses_dts_rates_and_sdk_counter_setup(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0);
	KUNIT_EXPECT_EQ(test, event_rate, 94500000UL); KUNIT_EXPECT_EQ(test, m->source_hz, 47250000U); KUNIT_EXPECT_EQ(test, m->sched_hz, 47250000U);
	KUNIT_EXPECT_TRUE(test, m->events_registered && m->source_registered && m->sched_registered);
	KUNIT_EXPECT_EQ(test, cnc_event.min_delta_ns, 1000ULL); KUNIT_EXPECT_GT(test, cnc_event.max_delta_ns, 45000000000ULL);
	u32 load = m->registers[1][0], control = m->registers[1][2];
	sdk_setup_apb_clk_src_timer();
	KUNIT_EXPECT_EQ(test, m->registers[1][0], load); KUNIT_EXPECT_EQ(test, m->registers[1][2], control);
	KUNIT_EXPECT_EQ(test, load, 0xffffffffU); KUNIT_EXPECT_EQ(test, control, 7U); KUNIT_EXPECT_EQ(test, m->sdk_sources, 1U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void all_initialization_failures_release_live_resources_and_retry(struct kunit *test)
{
	for (enum failure stage = MAP0; stage <= SOURCE_REGISTER; stage++) {
		m->failure = stage; int ret = cnc_timer_init(NULL);
		KUNIT_EXPECT_LT(test, ret, 0); if (stage == GET0 || stage == GET1) KUNIT_EXPECT_EQ(test, ret, -EPROBE_DEFER);
		KUNIT_EXPECT_TRUE(test, resources_released()); KUNIT_EXPECT_EQ(test, m->gets, m->puts);
		KUNIT_EXPECT_PTR_EQ(test, event_base, NULL); KUNIT_EXPECT_PTR_EQ(test, source_base, NULL); KUNIT_EXPECT_EQ(test, event_rate, 0UL);
		m->failure = NONE; KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0); detach_model();
		KUNIT_EXPECT_TRUE(test, resources_released()); KUNIT_EXPECT_EQ(test, m->gets, m->puts);
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void duplicate_node_cannot_replace_live_timer(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0);
	unsigned int maps=m->maps, gets=m->gets, writes=m->nwrites;
	KUNIT_EXPECT_EQ(test, cnc_timer_init(NULL), -EBUSY);
	KUNIT_EXPECT_EQ(test, m->maps, maps); KUNIT_EXPECT_EQ(test, m->gets, gets); KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	KUNIT_EXPECT_TRUE(test, cnc_timer_registered && m->irq_requested && m->events_registered); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void zero_delta_rejects_without_register_access(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0); unsigned int before = m->nwrites;
	KUNIT_EXPECT_EQ(test, cnc_next_event(0, &cnc_event), -ETIME); KUNIT_EXPECT_EQ(test, m->nwrites, before);
	KUNIT_EXPECT_EQ(test, sdk_cs_clkevt_next_event(0, &cnc_event), -ETIME); KUNIT_EXPECT_EQ(test, m->nwrites, before);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void oneshot_commands_match_sdk_across_64_deltas(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0);
	u32 value = 15;
	for (unsigned int i = 0; i < 64; i++) {
		unsigned long delta = i == 0 ? 15 : i == 1 ? 0xfffffffcU : (value ?: 1);
		m->nwrites = 0; KUNIT_ASSERT_EQ(test, cnc_next_event(delta, &cnc_event), 0); KUNIT_ASSERT_EQ(test, m->nwrites, 8U);
		struct trace actual[8]; memcpy(actual, m->writes, sizeof(actual));
		m->nwrites = 0; KUNIT_ASSERT_EQ(test, sdk_cs_clkevt_next_event(delta, &cnc_event), 0); KUNIT_ASSERT_EQ(test, m->nwrites, 8U);
		KUNIT_EXPECT_MEMEQ(test, actual, m->writes, sizeof(actual)); value = value * 1664525U + 1013904223U;
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SDK timer oneshot traces: 64\n");
}
static void periodic_and_shutdown_keep_sdk_mode_and_quiesce(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0); unsigned long flags;
	local_irq_save(flags); clockevents_switch_state(&cnc_event, CLOCK_EVT_STATE_PERIODIC); local_irq_restore(flags);
	KUNIT_EXPECT_EQ(test, m->registers[0][THRESHOLD / 4], (u32)(94500000 / HZ));
	KUNIT_EXPECT_EQ(test, m->registers[0][MODE / 4], 0U); KUNIT_EXPECT_EQ(test, m->registers[0][ENABLE / 4], 1U);
	local_irq_save(flags); clockevents_switch_state(&cnc_event, CLOCK_EVT_STATE_ONESHOT); local_irq_restore(flags);
	KUNIT_EXPECT_EQ(test, m->registers[0][ENABLE / 4], 0U); KUNIT_EXPECT_EQ(test, m->registers[0][IRQ_ENABLE / 4], 0U);
	KUNIT_ASSERT_EQ(test, cnc_next_event(0x1234, &cnc_event), 0); KUNIT_EXPECT_EQ(test, m->registers[0][MODE / 4], 1U);
	local_irq_save(flags); clockevents_shutdown(&cnc_event); local_irq_restore(flags);
	KUNIT_EXPECT_EQ(test, m->registers[0][ENABLE / 4], 0U); KUNIT_EXPECT_EQ(test, m->registers[0][IRQ_ENABLE / 4], 0U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void counter_reads_match_sdk_and_survive_halfword_rollover(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0);
	for (unsigned int i = 0; i < 256; i++) {
		m->counter = i * 0x01010101U;
		KUNIT_EXPECT_EQ(test, cnc_read_counter(), sdk_cs_clksrc_read(NULL)); KUNIT_EXPECT_EQ(test, cnc_read_counter(), (u64)(u32)~m->counter);
	}
	const u32 starts[] = {0, 1, 0x10000, 0x10001, 0xffffffff, 0xffff0000, 0x7fff0000, 0x80000000};
	for (unsigned int i = 0; i < ARRAY_SIZE(starts); i++) {
		m->counter = starts[i]; m->step = 1; unsigned int before = m->nreads;
		u32 sample = cnc_read_counter(), elapsed = sample - (u32)~starts[i];
		KUNIT_EXPECT_LE(test, elapsed, m->nreads - before); KUNIT_EXPECT_LE(test, m->nreads - before, 6U);
	}
	m->step = 0; KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SDK timer stable counter samples: 256\n");
}
static void real_irq_dispatch_acknowledges_before_and_after_handler_publication(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_timer_init(NULL), 0);
	KUNIT_EXPECT_EQ(test, m->early_irqs, 1U); KUNIT_EXPECT_EQ(test, m->events, 0U);
	unsigned int before = m->nwrites; raise_irq();
	KUNIT_EXPECT_EQ(test, m->events, 1U); KUNIT_EXPECT_EQ(test, m->nwrites - before, 2U);
	KUNIT_EXPECT_EQ(test, m->writes[before].offset, (unsigned int)IRQ_CLEAR); KUNIT_EXPECT_EQ(test, m->writes[before].value, 1U);
	KUNIT_EXPECT_EQ(test, m->writes[before + 1].value, 0U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(probe_uses_dts_rates_and_sdk_counter_setup),
	KUNIT_CASE(all_initialization_failures_release_live_resources_and_retry),
	KUNIT_CASE(duplicate_node_cannot_replace_live_timer), KUNIT_CASE(zero_delta_rejects_without_register_access),
	KUNIT_CASE(oneshot_commands_match_sdk_across_64_deltas), KUNIT_CASE(periodic_and_shutdown_keep_sdk_mode_and_quiesce),
	KUNIT_CASE(counter_reads_match_sdk_and_survive_halfword_rollover),
	KUNIT_CASE(real_irq_dispatch_acknowledges_before_and_after_handler_publication), {}};
static struct kunit_suite suite = {.name="cnc1800l-timer", .init=init_case, .test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
