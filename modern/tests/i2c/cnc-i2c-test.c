// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux I2C adapters/transfer/retry/bus locks, complete CNC transaction
 * bodies and verbatim SDK reference callbacks. MMIO and a queued controller
 * are fixtures; no electrical I2C slave, timing or device data is modeled.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/i2c-cnc1800l.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/slab.h>

struct controller_model;
static u16 model_read(const volatile void __iomem *);
static void model_write(u16, volatile void __iomem *);
#undef readw
#undef writew
#define readw(address) model_read(address)
#define writew(value,address) model_write(value,address)
#include "cnc-i2c-body.h"

#define TRACE_MAX 1024
struct controller_model {
	struct cnc_i2c bus;
	u16 registers[0x44 / 2], pending[TRACE_MAX], received[TRACE_MAX];
	u16 commands[TRACE_MAX];
	pid_t owners[TRACE_MAX];
	unsigned int command_count, head, tail, rx_head, rx_tail, reads;
	unsigned int reset_count, stops, fail_at;
	u16 fault, inject;
	bool enabled, busy, invalid, stall_tx, stall_rx, stall_drain, hold_stop;
	bool registered, hold;
	struct completion entered, resume;
};
static struct controller_model *models;

static struct controller_model *decode(const volatile void __iomem *address,
				       unsigned int *offset)
{
	unsigned long a = (unsigned long)address;
	for (int i = 0; i < 2; i++) {
		unsigned long base = (unsigned long)models[i].registers;
		if (a >= base && a < base + sizeof(models[i].registers)) {
			*offset = a - base;
			if (*offset & 1) models[i].invalid = true;
			return &models[i];
		}
	}
	return NULL;
}

/* Writes enqueue commands; a later status read advances the controller.
 * RESET and FIFO_CLEAR discard queued work. A STOP queued before RESET
 * cannot release a slave that still holds the bus after reset.
 */
static void progress(struct controller_model *m)
{
	u16 command;
	/* Fatal raw interrupts stop command progress until recovery. Threshold
	 * notifications (bits 2/4) do not stop a healthy transfer.
	 */
	if (!m->enabled || (m->fault & 0xeb) || m->head == m->tail)
		return;
	command = m->pending[m->head++ % TRACE_MAX];
	switch (command & 0x700) {
	case 0x100: m->busy = true; break;
	case 0x200: break;
	case 0x300: if (!m->hold_stop) m->busy = false; break;
	case 0x400:
	case 0x600:
		if (m->rx_tail - m->rx_head >= TRACE_MAX) m->invalid = true;
		else m->received[m->rx_tail++ % TRACE_MAX] = (0x80 + m->reads++) & 0xff;
		if ((command & 0x700) == 0x600 && !m->hold_stop) m->busy = false;
		break;
	case 0x700: m->busy = false; m->hold_stop = false; m->stops++; break;
	default: m->invalid = true;
	}
}

static u16 model_read(const volatile void __iomem *address)
{
	unsigned int offset;
	struct controller_model *m = decode(address, &offset);
	if (!m) return 0;
	switch (offset) {
	case IC_STATUS:
		progress(m);
		return (!m->enabled ? BIT(0) : 0) |
			(!m->stall_tx && m->tail - m->head < 8 ? IC_TX_READY : 0) |
			(!m->stall_drain && m->head == m->tail ? IC_TX_EMPTY : 0) |
			(!m->stall_rx && m->rx_head != m->rx_tail ? IC_RX_READY : 0) |
			(m->busy ? IC_BUS_BUSY : 0);
	case IC_RAW_INTR: return m->fault;
	case IC_DATA:
		if (m->rx_head == m->rx_tail) { m->invalid = true; return 0; }
		return m->received[m->rx_head++ % TRACE_MAX];
	default: return m->registers[offset / 2];
	}
}

static void model_write(u16 value, volatile void __iomem *address)
{
	unsigned int offset;
	struct controller_model *m = decode(address, &offset);
	if (!m) return;
	m->registers[offset / 2] = value;
	switch (offset) {
	case IC_ENABLE: m->enabled = !!value; break;
	case IC_RESET:
		if (value) {
			m->head = m->tail = m->rx_head = m->rx_tail = 0;
			m->fault = 0; m->enabled = false; m->reset_count++;
		}
		break;
	case IC_FIFO_CLEAR:
		if (value & 1) m->head = m->tail = 0;
		if (value & 2) m->rx_head = m->rx_tail = 0;
		break;
	case IC_INTR_CLEAR: m->fault &= ~value; break;
	case IC_DATA:
		if (m->command_count >= TRACE_MAX || m->tail - m->head >= TRACE_MAX) {
			m->invalid = true; break;
		}
		m->commands[m->command_count] = value;
		m->owners[m->command_count++] = task_pid_nr(current);
		m->pending[m->tail++ % TRACE_MAX] = value;
		if (m->fail_at && m->command_count == m->fail_at) {
			m->fault = m->inject; m->fail_at = 0;
		}
		if (m->hold) {
			m->hold = false;
			complete(&m->entered);
			if (!wait_for_completion_timeout(&m->resume, 2 * HZ)) m->invalid = true;
		}
		break;
	default: break;
	}
}

/* Original callbacks and their real register definitions, manifest checked
 * and copied without body edits by run.py. The SDK ARM and UML host used
 * here are both little endian; this is C execution, not ARM instruction emulation.
 */
#include "cnc-i2c-sdk.h"

static void reset_model(struct controller_model *m)
{
	memset(m->registers, 0, sizeof(m->registers));
	m->command_count = m->head = m->tail = m->rx_head = m->rx_tail = m->reads = 0;
	m->reset_count = m->stops = m->fail_at = m->fault = m->inject = 0;
	m->enabled = m->busy = m->invalid = false;
	m->stall_tx = m->stall_rx = m->stall_drain = m->hold_stop = m->hold = false;
	init_completion(&m->entered); init_completion(&m->resume);
}

static int controller_init(struct kunit *test)
{
	models = kunit_kcalloc(test, 2, sizeof(*models), GFP_KERNEL);
	if (!models) return -ENOMEM;
	test->priv = models;
	for (int i = 0; i < 2; i++) {
		struct controller_model *m = &models[i];
		reset_model(m);
		m->bus.base = (void __iomem *)m->registers;
		m->bus.clock_mhz = 47;
		m->bus.adap.owner = THIS_MODULE;
		m->bus.adap.algo = &cnc_i2c_algo;
		m->bus.adap.timeout = HZ;
		strscpy(m->bus.adap.name, "CNC1800L KUnit fixture", sizeof(m->bus.adap.name));
		i2c_set_adapdata(&m->bus.adap, &m->bus);
		int ret = i2c_add_adapter(&m->bus.adap);
		if (ret) {
			if (i) i2c_del_adapter(&models[0].bus.adap);
			return ret;
		}
		m->registered = true;
		cnc_buses[i] = &m->bus;
	}
	return 0;
}

static void controller_exit(struct kunit *test)
{
	for (int i = 0; i < 2; i++) {
		KUNIT_EXPECT_FALSE(test, models[i].invalid);
		cnc_buses[i] = NULL;
		if (models[i].registered) i2c_del_adapter(&models[i].bus.adap);
	}
}

static void sdk_legacy_commands_and_timing_match(struct kunit *test)
{
	u16 expected[64];
	u8 reference[17], actual[17];
	unsigned int scenarios = 0;
	for (int id = 0; id < 2; id++)
	for (int fast = 0; fast < 2; fast++)
	for (int alen = 0; alen <= 4; alen++)
	for (int read = 0; read < 2; read++) {
		struct controller_model *m = &models[id];
		unsigned int count;
		u16 high, low;
		memset(reference, 0x5a, sizeof(reference)); memcpy(actual, reference, sizeof(actual));
		reset_model(m);
		sdk_ss_high = 117; sdk_ss_total = 235;
		sdk_fs_high = 19; sdk_fs_total = 58; sdk_previous_speed = 0;
		int ret = read ? sdk_read(0x50, 0x12345678, fast ? 58 : 235, alen, reference, sizeof(reference), id) :
			sdk_write(0x50, 0x12345678, fast ? 58 : 235, alen, reference, sizeof(reference), id);
		KUNIT_ASSERT_EQ(test, ret, 0);
		count = m->command_count;
		KUNIT_ASSERT_LE(test, count, (unsigned int)ARRAY_SIZE(expected));
		memcpy(expected, m->commands, count * sizeof(*expected));
		high = m->registers[IC_SCLH / 2]; low = m->registers[IC_SCLL / 2];
		reset_model(m);
		KUNIT_ASSERT_EQ(test, cnc1800l_i2c_legacy_xfer(id, 0x50, fast, 0x12345678,
			alen, actual, sizeof(actual), read), 0);
		KUNIT_EXPECT_EQ(test, m->command_count, count);
		KUNIT_EXPECT_MEMEQ(test, m->commands, expected, count * sizeof(*expected));
		KUNIT_EXPECT_EQ(test, m->registers[IC_SCLH / 2], high);
		KUNIT_EXPECT_EQ(test, m->registers[IC_SCLL / 2], low);
		KUNIT_EXPECT_MEMEQ(test, actual, reference, sizeof(actual));
		KUNIT_EXPECT_FALSE(test, m->busy);
		scenarios++;
	}
	KUNIT_EXPECT_EQ(test, scenarios, 40U);
	kunit_info(test, "SDK reference scenarios: %u", scenarios);
}

static void native_combined_transfer_and_speed_switch(struct kunit *test)
{
	u8 offset[] = {0x12, 0x34}, data[3];
	struct i2c_msg messages[] = {
		{.addr = 0x50, .buf = offset, .len = sizeof(offset)},
		{.addr = 0x50, .buf = data, .len = sizeof(data), .flags = I2C_M_RD},
	};
	static const u16 expected[] = {0x1a0, 0x212, 0x234, 0x1a1, 0x400, 0x400, 0x600};
	KUNIT_ASSERT_EQ(test, i2c_transfer(&models[0].bus.adap, messages, 2), 2);
	KUNIT_EXPECT_MEMEQ(test, models[0].commands, expected, sizeof(expected));
	KUNIT_EXPECT_MEMEQ(test, data, ((u8[]){0x80, 0x81, 0x82}), sizeof(data));
	KUNIT_ASSERT_EQ(test, cnc1800l_i2c_legacy_xfer(0, 0x50, true, 0, 0, data, 1, false), 0);
	KUNIT_EXPECT_EQ(test, models[0].registers[IC_SCLH / 2], (u16)19);
	KUNIT_ASSERT_EQ(test, i2c_transfer(&models[0].bus.adap, messages, 2), 2);
	KUNIT_EXPECT_EQ(test, models[0].registers[IC_SCLH / 2], (u16)117);
}

static void nack_reset_stop_allows_retry(struct kunit *test)
{
	u8 value = 0x55;
	struct i2c_msg msg = {.addr = 0x50, .buf = &value, .len = 1};
	models[0].fail_at = 2; models[0].inject = BIT(5);
	KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), -ENXIO);
	KUNIT_EXPECT_EQ(test, models[0].reset_count, 1U);
	KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), 1);
	KUNIT_EXPECT_FALSE(test, models[0].busy);
	KUNIT_EXPECT_EQ(test, models[0].stops, 1U);
}

static void linux_core_retries_arbitration_loss(struct kunit *test)
{
	u8 value = 0x55;
	struct i2c_msg msg = {.addr = 0x50, .buf = &value, .len = 1};
	models[0].bus.adap.retries = 1;
	models[0].fail_at = 2; models[0].inject = BIT(6);
	KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), 1);
	KUNIT_EXPECT_EQ(test, models[0].reset_count, 1U);
	KUNIT_EXPECT_EQ(test, models[0].stops, 1U);
}

static void timeouts_recover_without_false_success(struct kunit *test)
{
	u8 value = 0x55;
	struct i2c_msg msg = {.addr = 0x50, .buf = &value, .len = 1};
	for (int kind = 0; kind < 5; kind++) {
		reset_model(&models[0]);
		msg.flags = 0;
		switch (kind) {
		case 0: models[0].stall_tx = true; break;
		case 1: models[0].stall_rx = true; msg.flags = I2C_M_RD; break;
		case 2: models[0].stall_drain = true; break;
		case 3: models[0].hold_stop = true; break;
		case 4: models[0].fail_at = 2; models[0].inject = BIT(7); break;
		}
		KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), -ETIMEDOUT);
		KUNIT_EXPECT_EQ(test, models[0].reset_count, 1U);
		models[0].stall_tx = models[0].stall_rx = models[0].stall_drain = false;
		KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), 1);
	}
}

static void unsupported_requests_do_not_touch_bus(struct kunit *test)
{
	u8 value = 0;
	struct i2c_msg msg = {.addr = 0x80, .buf = &value, .len = 1};
	KUNIT_EXPECT_EQ(test, cnc_i2c_transfer(&models[0].bus, &msg, 1, false), -EOPNOTSUPP);
	msg.addr = 0x50; msg.len = 0;
	KUNIT_EXPECT_EQ(test, cnc_i2c_transfer(&models[0].bus, &msg, 1, false), -EOPNOTSUPP);
	msg.len = 1; msg.flags = I2C_M_TEN;
	KUNIT_EXPECT_EQ(test, cnc_i2c_transfer(&models[0].bus, &msg, 1, false), -EOPNOTSUPP);
	KUNIT_EXPECT_EQ(test, cnc1800l_i2c_legacy_xfer(2, 0x50, false, 0, 1, &value, 1, true), -ENODEV);
	KUNIT_EXPECT_EQ(test, cnc1800l_i2c_legacy_xfer(0, 0x50, false, 0, 5, &value, 1, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, cnc1800l_i2c_legacy_xfer(0, 0x50, false, 0, 4, &value, U16_MAX, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, models[0].command_count, 0U);
}

static void fifo_errors_are_reported_and_recover(struct kunit *test)
{
	u8 value = 0x55;
	struct i2c_msg msg = {.addr = 0x50, .buf = &value, .len = 1};
	static const u16 faults[] = {BIT(0), BIT(1), BIT(3)};
	for (unsigned int i = 0; i < ARRAY_SIZE(faults); i++) {
		reset_model(&models[0]);
		models[0].fail_at = 2; models[0].inject = faults[i];
		KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), -EIO);
		KUNIT_EXPECT_EQ(test, models[0].reset_count, 1U);
		KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), 1);
	}
}

static void fifo_threshold_notifications_are_not_errors(struct kunit *test)
{
	u8 value = 0x55;
	struct i2c_msg msg = {.addr = 0x50, .buf = &value, .len = 1};
	models[0].fail_at = 2; models[0].inject = BIT(2) | BIT(4);
	KUNIT_EXPECT_EQ(test, i2c_transfer(&models[0].bus.adap, &msg, 1), 1);
	KUNIT_EXPECT_EQ(test, models[0].reset_count, 0U);
}

struct request_task {
	bool legacy;
	int ret;
	struct completion started, done;
};
static int request_worker(void *argument)
{
	struct request_task *task = argument;
	u8 bytes[] = {0x23, 0x45};
	struct i2c_msg msg = {.addr = 0x50, .buf = bytes, .len = sizeof(bytes)};
	complete(&task->started);
	if (task->legacy)
		task->ret = cnc1800l_i2c_legacy_xfer(0, 0x50, true, 0x1234, 2, bytes, sizeof(bytes), false);
	else task->ret = i2c_transfer(&models[0].bus.adap, &msg, 1);
	complete(&task->done);
	return 0;
}

static void native_and_legacy_share_real_adapter_lock(struct kunit *test)
{
	struct request_task first = {}, second = {.legacy = true};
	struct task_struct *a, *b = NULL;
	bool waiter = false;
	init_completion(&first.started); init_completion(&first.done);
	init_completion(&second.started); init_completion(&second.done);
	models[0].hold = true;
	a = kthread_run(request_worker, &first, "cnc-i2c-native");
	KUNIT_ASSERT_FALSE(test, IS_ERR(a));
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&models[0].entered, HZ), 0UL);
	b = kthread_run(request_worker, &second, "cnc-i2c-legacy");
	if (IS_ERR(b)) { b = NULL; KUNIT_FAIL(test, "second worker failed"); goto out; }
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&second.started, HZ), 0UL);
	for (int i = 0; i < 100; i++) {
		struct rt_mutex_base *lock = &models[0].bus.adap.bus_lock.rtmutex;
		unsigned long flags;
		raw_spin_lock_irqsave(&lock->wait_lock, flags);
		waiter = !RB_EMPTY_ROOT(&lock->waiters.rb_root);
		raw_spin_unlock_irqrestore(&lock->wait_lock, flags);
		if (waiter) break;
		msleep(1);
	}
	KUNIT_EXPECT_TRUE(test, waiter);
	KUNIT_EXPECT_FALSE(test, completion_done(&second.done));
	KUNIT_EXPECT_EQ(test, models[0].command_count, 1U);
out:
	complete_all(&models[0].resume);
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&first.done, HZ), 0UL);
	if (b) KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&second.done, HZ), 0UL);
	kthread_stop(a); if (b) kthread_stop(b);
	KUNIT_EXPECT_EQ(test, first.ret, 1);
	if (b) KUNIT_EXPECT_EQ(test, second.ret, 0);
	KUNIT_EXPECT_EQ(test, models[0].command_count, 8U);
	for (int i = 1; i < 3; i++) KUNIT_EXPECT_EQ(test, models[0].owners[i], models[0].owners[0]);
	for (int i = 4; i < 8; i++) KUNIT_EXPECT_EQ(test, models[0].owners[i], models[0].owners[3]);
	KUNIT_EXPECT_NE(test, models[0].owners[0], models[0].owners[3]);
}

static struct kunit_case controller_cases[] = {
	KUNIT_CASE(sdk_legacy_commands_and_timing_match),
	KUNIT_CASE(native_combined_transfer_and_speed_switch),
	KUNIT_CASE(nack_reset_stop_allows_retry),
	KUNIT_CASE(linux_core_retries_arbitration_loss),
	KUNIT_CASE(timeouts_recover_without_false_success),
	KUNIT_CASE(unsupported_requests_do_not_touch_bus),
	KUNIT_CASE(fifo_errors_are_reported_and_recover),
	KUNIT_CASE(fifo_threshold_notifications_are_not_errors),
	KUNIT_CASE(native_and_legacy_share_real_adapter_lock),
	{}
};
static struct kunit_suite controller_suite = {
	.name = "cnc1800l-i2c-controller", .init = controller_init,
	.exit = controller_exit, .test_cases = controller_cases,
};
kunit_test_suite(controller_suite);
MODULE_LICENSE("GPL");
