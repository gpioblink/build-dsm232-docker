# SPDX-License-Identifier: GPL-2.0-only
obj-y += cnc1800l.o
obj-y += pinctrl-cnc1800l.o
ccflags-y += -I$(srctree)/arch/arm/mach-celestial/include
obj-$(CONFIG_CELESTIAL_LEGACY_MEDIA) += cnc1800l_mux.o cnc1800l_power_clk.o
CFLAGS_cnc1800l_mux.o += -include $(srctree)/drivers/celestial/cnc-compat.h
CFLAGS_cnc1800l_power_clk.o += -include $(srctree)/drivers/celestial/cnc-compat.h
