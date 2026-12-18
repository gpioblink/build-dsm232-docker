/* SPDX-License-Identifier: GPL-2.0-only */
/* Actual original C and original 32-bit headers, compiled for ARM1176. */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
#define __iomem
#define printk(...) ((void)0)
#include "blit_ioctl.h"
static u32 regs[128], words[BLIT_REFERENCE_WORDS];
static unsigned int count;
static u32 ioread32(const void *address)
{
	uintptr_t offset = (uintptr_t)address - 0xfb000000U;
	assert(offset < sizeof(regs) && !(offset & 3));
	return regs[offset / 4];
}
static void iowrite32(u32 value, void *address)
{
	uintptr_t offset = (uintptr_t)address - 0xfb000000U;
	assert(offset < sizeof(regs) && !(offset & 3));
	if (offset == BLIT_REG_CMD_QUE) { assert(count < BLIT_REFERENCE_WORDS); words[count++] = value; }
	else if (offset != BLIT_REG_SW_RESET) regs[offset / 4] = value;
}
#include "blit_hw.c"
#include "blit_ioctl.c"
static int blit_lock;
static void spin_lock(int *unused) {}
static void spin_unlock(int *unused) {}
static unsigned long copy_from_user(void *to, const void *from, size_t n) { memcpy(to, from, n); return 0; }
static struct { CSBlit_HW_Device_t hwdev; } device, *pblit_dev = &device;
#include "frontend.h"
#define BLIT_ADDRESS(value) ((void *)(value))
#include "scenarios.h"
int main(int argc, char **argv)
{
	FILE *file;
	u32 header[2], layout[] = {sizeof(CSBLIT_Bitmap_t), sizeof(CSBLIT_FillRectParams_t),
		sizeof(CSBLIT_CopyRectParams_t), sizeof(CSBLIT_ScalorParams_t), sizeof(CSBLIT_CompParams_t),
		sizeof(CSBlit_HW_Device_t), offsetof(CSBLIT_Bitmap_t, Data_p)};
	union blit_arguments arg;
	size_t length;
	unsigned int id, cmd;

	assert(argc == 2 && sizeof(void *) == 4); file = fopen(argv[1], "wb"); assert(file);
	assert(fwrite(layout, sizeof(layout), 1, file) == 1);
	for (id = 0; id < BLIT_REFERENCE_CASES; id++) {
		memset(&device, 0, sizeof(device)); memset(regs, 0, sizeof(regs)); memset(words, 0, sizeof(words));
		regs[BLIT_REG_STATUS / 4] = 1 << BLIT_STATUS_BIT;
		regs[BLIT_REG_CMDQUE_EMPTY_CNT / 4] = 128 << BLIT_REG_CMDQUE_EMPTY_CNT_LSB;
		device.hwdev.RegBaseAddr = 0xfb000000U; device.hwdev.BlitType = BLIT_TYPE_1200;
		assert(blit_initialize(&device.hwdev) == 0); count = 0;
		cmd = scenario(id, &arg, &length);
		header[0] = reference_ioctl(NULL, NULL, _IOW('B', cmd, int), (unsigned long)&arg); header[1] = count;
		assert(fwrite(header, sizeof(header), 1, file) == 1);
		assert(fwrite(words, sizeof(words), 1, file) == 1);
		assert(fwrite(&device.hwdev, sizeof(device.hwdev), 1, file) == 1);
	}
	assert(fclose(file) == 0);
	return 0;
}
