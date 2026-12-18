/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#define printk(...) ((void)0)
#define __user
#define __iomem
typedef uint32_t u32;
typedef uint8_t u8;
typedef int spinlock_t;
typedef int wait_queue_head_t;
struct fb_info;
#include "tve-headers.h"
static dfdev df_dev[9];
static int outputmode;
static unsigned long copy_to_user(void *to, const void *from, size_t size) { assert(size <= 128); memcpy(to, from, size); return 0; }
#define __put_user(value, pointer) (*(pointer) = (value), 0)
#include "tve-state.h"
#include "tve-fixture.h"
#include "tve-sdk-body.h"
#include "tve-scenarios.h"
int main(int argc, char **argv)
{
	char name[512];
	FILE *stream;

	assert(argc == 2 && sizeof(void *) == 4 && (char)0xff == 255);
	for (unsigned int id = 0; id < TVE_CASES; id++) {
		tve_prepare(id);
		tve_complete(tve_run(id, (char *)tve_state.values, cnc_tve_ioctl));
		assert(!tve_state.invalid);
		snprintf(name, sizeof(name), "%s/%03u.bin", argv[1], id);
		stream = fopen(name, "wb");
		assert(stream);
		assert(fwrite(&tve_state, sizeof(tve_state), 1, stream) == 1);
		assert(!fclose(stream));
	}
	return 0;
}
