/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CNC1800L_PINMUX_H
#define _LINUX_CNC1800L_PINMUX_H
struct regmap;
struct cnc_pinmux_update {
	unsigned int reg, mask, value;
};

/* Validate the complete batch before writing, coalescing repeated registers.
 * A failed write/readback attempts masked rollback. Uncertain GPIO groups
 * remain reserved until a successful explicit reconfiguration.
 */
int cnc1800l_pinmux_apply(struct regmap *map,
			 const struct cnc_pinmux_update *updates, unsigned int count);

/* Legacy writes share the native pin controller's ownership checks. */
int cnc1800l_pinmux_update(struct regmap *map, unsigned int reg,
			 unsigned int mask, unsigned int value);
#endif
