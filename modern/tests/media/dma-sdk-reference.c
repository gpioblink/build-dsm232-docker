/* SPDX-License-Identifier: GPL-2.0-only */
/* User-mode environment for the original SDK C, compiled for ARM1176.
 * Memory, semaphores and register replies are fixtures, not board hardware.
 */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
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
struct semaphore { int permits; };
static void sema_init(struct semaphore *semaphore, int permits) { semaphore->permits = permits; }
#define init_MUTEX(semaphore) sema_init(semaphore, 1)
static int down_interruptible(struct semaphore *semaphore) { assert(semaphore->permits > 0); semaphore->permits--; return 0; }
static void up(struct semaphore *semaphore) { semaphore->permits++; }
#include "board-config.h"
#include "mem_define.h"
#include "xport_drv1800.h"
#include "xport_dma1800.h"
void *xport_mem_base, *xport_regs_base;
static u32 registers[0x1000 / 4];
void xport_writel(int address, int value) { assert(((u32)address & 0xfffff) < sizeof(registers)); registers[((u32)address & 0xfffff) / 4] = value; }
unsigned int xport_readl(int address) { assert(((u32)address & 0xfffff) < sizeof(registers)); return registers[((u32)address & 0xfffff) / 4]; }
static void writel(u32 value, void *address) { *(u32 *)address = value; }
static unsigned long copy_from_user(void *to, const void *from, size_t size) { memcpy(to, from, size); return 0; }
#define printk(...) ((void)0)
/* Generated verbatim after the original kernel-only #include directives. */
#include "sdk-dma-body.h"
#include "dma-scenarios.h"

int main(int argc, char **argv)
{
	u32 words[DMA_ORACLE_WORDS] = {0};
	unsigned int id, i;
	unsigned char payload[8192];
	char filename[512];
	FILE *stream;

	assert(argc == 2 && sizeof(void *) == 4 && sizeof(DMA_LIST_NODE) == 16);
	xport_mem_base = malloc(DMA_SNAPSHOT_BYTES);
	assert(xport_mem_base);
	for (id = 0; id < sizeof(dma_scenarios) / sizeof(*dma_scenarios); id++) {
		memset(xport_mem_base, 0xa5, DMA_SNAPSHOT_BYTES);
		memset(registers, 0, sizeof(registers));
		memset(xport_dma, 0, sizeof(xport_dma));
		memset(dir_dma, 0, sizeof(dir_dma));
		for (i = 0; i < sizeof(payload); i++)
			payload[i] = i * 29 + id * 17 + 11;
		xport_dma_init();
		words[0] = DMA_ORACLE_MAGIC;
		words[1] = id;
		words[2] = run_dma_scenario(&dma_scenarios[id], (char *)payload);
		words[3] = sizeof(DMA_LIST_NODE);
		words[4] = offsetof(DMA_LIST_NODE, buf_addr);
		words[5] = offsetof(DMA_LIST_NODE, data_size);
		words[6] = offsetof(DMA_LIST_NODE, next_addr);
		words[7] = offsetof(DMA_LIST_NODE, next_valid);
		words[8] = xport_readl(XPORT_CHL_DMA_WP_ADDR(0));
		words[9] = xport_readl(XPORT_CHL_DMA_WP_ADDR(1));
		words[10] = xport_readl(DMA_INPUT0_HEAD_ADDR);
		words[11] = xport_dma[0].cur_index;
		words[12] = xport_dma[0].dma_list[0].next_index;
		words[13] = xport_dma[0].dma_list[1].next_index;
		words[14] = xport_dma[0].dma_list[0].cur_index;
		words[15] = xport_dma[0].dma_list[1].cur_index;
		words[16] = xport_dma[0].dma_list[0].block_size_sum;
		words[17] = xport_dma[0].dma_list[1].block_size_sum;
		words[18] = DMA_SNAPSHOT_BYTES;
		snprintf(filename, sizeof(filename), "%s/%02u.bin", argv[1], id);
		stream = fopen(filename, "wb");
		assert(stream);
		assert(fwrite(words, sizeof(words), 1, stream) == 1);
		assert(fwrite(xport_mem_base, DMA_SNAPSHOT_BYTES, 1, stream) == 1);
		assert(fclose(stream) == 0);
	}
	free(xport_mem_base);
	return 0;
}
