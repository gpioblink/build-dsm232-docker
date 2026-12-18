/* SPDX-License-Identifier: GPL-2.0-only */
/* Original SDK payload bodies, compiled as 32-bit ARM1176 code. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#define __iomem
#define __user
typedef uint32_t u32;
typedef int spinlock_t;
typedef int wait_queue_head_t;
struct semaphore { int unused; };
#include "board-config.h"
#include "mem_define.h"
#include "xport_drv1800.h"
static u32 registers[0x1000 / 4];
void *xport_mem_base, *xport_regs_base;
void xport_writel(int address, int value) { assert(((u32)address & 0xfffff) < sizeof(registers)); registers[((u32)address & 0xfffff) / 4] = value; }
unsigned int xport_readl(int address) { assert(((u32)address & 0xfffff) < sizeof(registers)); return registers[((u32)address & 0xfffff) / 4]; }
static unsigned long copy_to_user(void *to, const void *from, size_t bytes) { assert(bytes <= 8192); memcpy(to, from, bytes); return 0; }
#define printk(...) ((void)0)
#include "sdk-filter-payload.h"
#include "filter-payload-scenarios.h"

int main(int argc, char **argv)
{
	u32 words[PAYLOAD_ORACLE_WORDS];
	unsigned char output[PAYLOAD_ORACLE_BYTES];
	char filename[512];
	FILE *stream;

	assert(argc == 2 && sizeof(void *) == 4);
	xport_mem_base = malloc(XPORT_MEM_SIZE);
	assert(xport_mem_base);
	for (u32 id = 0; id < sizeof(payload_scenarios) / sizeof(*payload_scenarios); id++) {
		const struct payload_scenario *s = &payload_scenarios[id];

		memset(xport_mem_base, 0xa5, XPORT_MEM_SIZE);
		memset(output, 0xcc, sizeof(output));
		memset(registers, 0, sizeof(registers));
		payload_prepare(s, xport_mem_base);
		words[0] = PAYLOAD_ORACLE_MAGIC;
		words[1] = id;
		words[2] = payload_ready(s);
		words[3] = payload_read(s, (char *)output);
		words[4] = get_xport_filter_rp(s->index);
		words[5] = get_xport_filter_wp(s->index);
		words[6] = s->difference;
		words[7] = sizeof(void *);
		snprintf(filename, sizeof(filename), "%s/%02u.bin", argv[1], id);
		stream = fopen(filename, "wb");
		assert(stream);
		assert(fwrite(words, sizeof(words), 1, stream) == 1);
		assert(fwrite(output, sizeof(output), 1, stream) == 1);
		assert(fclose(stream) == 0);
	}
	free(xport_mem_base);
	return 0;
}
