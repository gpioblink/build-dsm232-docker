/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CNC1800L_GPIO_H
#define _LINUX_CNC1800L_GPIO_H
#include <linux/types.h>

/* The built-in provider and retained SDK frontend share exclusive claims. */
int gpio_hw_request(unsigned int pin);
void gpio_hw_free(unsigned int pin);
int gpio_hw_set_direct(int pin, int direction);
int gpio_hw_read(unsigned char pin);
int gpio_hw_write(unsigned char pin, unsigned char value);

/* Long-lived alternate-function users must reserve every affected line.
 * The built-in provider keeps the GPIO map alive for these claims.
 */
struct cnc_gpio_claim;
struct cnc_gpio_claim *cnc_gpio_claim_lines(u64 pins);
void cnc_gpio_release_lines(struct cnc_gpio_claim *claim);
int cnc_gpio_claim_inputs(struct cnc_gpio_claim *claim);

#endif
