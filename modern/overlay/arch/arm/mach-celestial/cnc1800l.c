// SPDX-License-Identifier: GPL-2.0-only
/* Experimental DT machine descriptor, based on the DSM232 GPL BSP. */
#include <asm/mach/arch.h>
#include <asm/mach/map.h>
#include <asm/page.h>
#include <mach/hardware.h>

/* Retained vendor engines use the BSP's fixed MMIO addresses. Register these
 * mappings during early boot so vmalloc/ioremap cannot allocate over them.
 */
static struct map_desc cnc_legacy_maps[] __initdata = {
	{ .virtual = VA_IO_REGS_BASE, .pfn = __phys_to_pfn(PA_IO_REGS_BASE),
	  .length = IO_REGS_SIZE, .type = MT_DEVICE },
	{ .virtual = VA_IO_GRAPHICS_BASE, .pfn = __phys_to_pfn(PA_IO_GRAPHICS_BASE),
	  .length = IO_GRAPHICS_SIZE, .type = MT_DEVICE },
	{ .virtual = VA_IO_MEDIA_PROCESSOR_BASE,
	  .pfn = __phys_to_pfn(PA_IO_MEDIA_PROCESSOR_BASE),
	  .length = IO_MEDIA_PROCESSOR_SIZE, .type = MT_DEVICE },
	{ .virtual = VA_IO_SYSTEM_CONTROL_BASE,
	  .pfn = __phys_to_pfn(PA_IO_SYSTEM_CONTROL_BASE),
	  .length = IO_SYSTEM_CONTROL_SIZE, .type = MT_DEVICE },
};

static void __init cnc_map_legacy_io(void)
{
	iotable_init(cnc_legacy_maps, ARRAY_SIZE(cnc_legacy_maps));
}

static const char *const cnc1800l_compat[] __initconst = {
	"dlink,dsm232",
	"celestial,cnc1800l",
	NULL,
};

DT_MACHINE_START(CNC1800L_DT, "Celestial CNC1800L (experimental)")
	.map_io = cnc_map_legacy_io,
	.dt_compat = cnc1800l_compat,
MACHINE_END
