subdir-ccflags-y += -I$(srctree)/arch/arm/mach-celestial/include -include $(srctree)/drivers/celestial/cnc-compat.h
obj-y += cnc-compat.o cnc-irq.o
#
# Makefile for the Linux kernel device drivers.
#
# 15 Sep 2000, Christoph Hellwig <hch@infradead.org>
# Rewritten to use lists instead of if-statements.
#

obj-y				+= peripheral/
obj-y				+= security/
obj-$(CONFIG_CELESTIAL_DF)	+= df/
obj-$(CONFIG_CELESTIAL_XPORT)	+= xport/
obj-$(CONFIG_CELESTIAL_VIDEO)   += video/
obj-$(CONFIG_CELESTIAL_AUDIO)	+= audio/
obj-$(CONFIG_CELESTIAL_GRAPHICS)+= graphics/
obj-$(CONFIG_CELESTIAL_HDMI)	+= hdmi/
