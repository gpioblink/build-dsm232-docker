/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC1800L_PCMCIA_CORE_H
#define CNC1800L_PCMCIA_CORE_H
#ifdef CNC_PCMCIA_STANDALONE
#include <stdint.h>
#include <stdbool.h>
typedef uint8_t u8;
typedef uint32_t u32;
#else
#include <linux/types.h>
#endif

enum cnc_pcmcia_space { CNC_PCMCIA_ATTRIBUTE, CNC_PCMCIA_COMMON, CNC_PCMCIA_IO };
struct cnc_pcmcia_io {
	void *context;
	u8 (*read8)(void *context, u32 offset);
	void (*write8)(void *context, u32 offset, u8 value);
	void (*write32)(void *context, u32 offset, u32 value);
};
/* Caller owns the controller mutex for the entire mode/bank/data transfer.
 * The SDK masks the bank to six bits, despite its "15 address lines" comment;
 * expose the actual 16 KiB range and reject aliasing beyond it.
 */
static inline int cnc_pcmcia_transfer(struct cnc_pcmcia_io *io,
	enum cnc_pcmcia_space space, bool writing, u32 address, u32 stride,
	u8 *buffer, u32 bytes, u32 timing)
{
	u32 bank, mode, i;

	if (space > CNC_PCMCIA_IO || stride > 2 || address >= 0x4000 ||
	    bytes > 0x4000 || (bytes && !buffer) ||
	    (bytes > 1 && stride && (bytes - 1) > (0x3fff - address) / stride))
		return -22;
	bank = 0x118 + space * 4;
	mode = space * 2;
	io->write32(io->context, 0x104, mode);
	io->write32(io->context, 0x100, timing);
	for (i = 0; i < bytes; i++, address += stride) {
		io->write32(io->context, bank, (address >> 8) & 0x3f);
		if (writing)
			io->write8(io->context, address & 0xff, buffer[i]);
		else
			buffer[i] = io->read8(io->context, address & 0xff);
	}
	return 0;
}
#endif
