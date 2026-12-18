/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_GPIO_EVENTS_H
#define CNC_GPIO_EVENTS_H
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/spinlock.h>

/* Shared by the SDK character frontend and its real-kernel regression test.
 * Configuration may sleep; event delivery/poll consumption runs under the
 * separate IRQ-safe lock. Never initialize a live waitqueue again on open.
 */
struct cnc_gpio_events {
	struct mutex config;
	spinlock_t lock;
	wait_queue_head_t wait;
	unsigned int irq, requested_type, last_type;
	bool requested, pending;
};

static inline void cnc_gpio_events_init(struct cnc_gpio_events *events)
{
	mutex_init(&events->config);
	spin_lock_init(&events->lock);
	init_waitqueue_head(&events->wait);
	events->irq = 0;
	events->requested = events->pending = false;
	events->requested_type = events->last_type = 0;
}

static inline void cnc_gpio_events_signal(struct cnc_gpio_events *events, bool high)
{
	unsigned long flags;

	spin_lock_irqsave(&events->lock, flags);
	events->last_type = high ? 0 : 1; /* SDK: HIGH=0, LOW=1. */
	events->pending = true;
	spin_unlock_irqrestore(&events->lock, flags);
	wake_up_interruptible(&events->wait);
}

static inline __poll_t cnc_gpio_events_consume(struct cnc_gpio_events *events)
{
	unsigned long flags;
	__poll_t mask = 0;

	spin_lock_irqsave(&events->lock, flags);
	if (events->pending) {
		mask = events->requested_type == events->last_type ?
			EPOLLIN | EPOLLRDNORM : EPOLLOUT | EPOLLWRNORM;
		events->pending = false;
	}
	spin_unlock_irqrestore(&events->lock, flags);
	return mask;
}

static inline int cnc_gpio_events_configure(struct cnc_gpio_events *events,
	unsigned int irq, bool enable, unsigned int type, irq_handler_t handler, void *context)
{
	unsigned long flags;
	unsigned int old_type;
	int ret = 0;

	if (type > 1)
		return -EINVAL;
	if (mutex_lock_interruptible(&events->config))
		return -ERESTARTSYS;
	if (!enable) {
		if (events->requested) {
			free_irq(events->irq, context);
			events->requested = false;
			events->irq = 0;
		}
		goto out;
	}
	if (!irq) {
		ret = -ENODEV;
		goto out;
	}
	if (events->requested) {
		if (irq != events->irq) {
			ret = -EINVAL;
			goto out;
		}
		if (events->requested_type == type)
			goto out;
		/* The SDK handler changes polarity after each level interrupt.
		 * Synchronize it before applying a new requested polarity.
		 */
		disable_irq(irq);
		ret = irq_set_irq_type(irq, type ? IRQ_TYPE_LEVEL_LOW : IRQ_TYPE_LEVEL_HIGH);
		if (!ret) {
			spin_lock_irqsave(&events->lock, flags);
			events->requested_type = type;
			spin_unlock_irqrestore(&events->lock, flags);
		}
		enable_irq(irq);
		goto out;
	}
	spin_lock_irqsave(&events->lock, flags);
	old_type = events->requested_type;
	events->requested_type = type;
	spin_unlock_irqrestore(&events->lock, flags);
	ret = request_irq(irq, handler, type ? IRQF_TRIGGER_LOW : IRQF_TRIGGER_HIGH,
		"gpio_interrupt", context);
	if (!ret) {
		events->irq = irq;
		events->requested = true;
	} else {
		spin_lock_irqsave(&events->lock, flags);
		events->requested_type = old_type;
		spin_unlock_irqrestore(&events->lock, flags);
	}
out:
	mutex_unlock(&events->config);
	return ret;
}

static inline void cnc_gpio_events_close(struct cnc_gpio_events *events, void *context)
{
	unsigned long flags;

	mutex_lock(&events->config);
	if (events->requested)
		free_irq(events->irq, context);
	events->requested = false;
	events->irq = 0;
	spin_lock_irqsave(&events->lock, flags);
	events->pending = false;
	spin_unlock_irqrestore(&events->lock, flags);
	mutex_unlock(&events->config);
}
#endif
