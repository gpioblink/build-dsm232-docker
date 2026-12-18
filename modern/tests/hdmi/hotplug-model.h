/* Synthetic sink and byte register banks. Real native/SDK code owns link
 * decisions, DDC transfers, video/audio programming and interrupt handling.
 */
#include "edid-vectors.h"
#define CNC_HOTPLUG_STEPS 7
static struct {
    unsigned char regs[2][256], header[5];
    unsigned int sink, hpd, samples, pending, remaining, offset, position;
    unsigned int commands, resets, on, off, waits, usecs, invalid;
    unsigned int pattern, pattern_length, pattern_position;
    unsigned short physical;
} plug;
static unsigned int plug_bank(unsigned char slave)
{
    if (slave == 0x39) return 0;
    if (slave == 0x3d) return 1;
    plug.invalid++; return 0;
}
static unsigned char plug_read(unsigned char slave, unsigned char reg)
{
    unsigned int bank = plug_bank(slave);
    if (!bank) {
        if (reg == 9) {
            unsigned int high = plug.hpd;
            if (plug.pattern_position < plug.pattern_length)
                high = (plug.pattern >> plug.pattern_position++) & 1;
            plug.samples++; return high ? 2 : 0;
        }
        if (reg == 0x70) return !!plug.pending;
        if (reg == 0x71) return plug.pending;
        if (reg == 0xf2) return plug.sink == 10 && plug.commands ? 0x20 : 0;
        if (reg == 0xf5) return !!plug.remaining;
    }
    return plug.regs[bank][reg];
}
static unsigned char plug_write(unsigned char slave, unsigned char reg, unsigned char value)
{
    unsigned int bank = plug_bank(slave);
    if (!bank && reg == 0x71) plug.pending &= ~value;
    else plug.regs[bank][reg] = value;
    return 0;
}
static void plug_read_block(unsigned char slave, unsigned char reg, unsigned char count, unsigned char *data)
{
    if (slave == 0x39 && reg == 0xf4) {
        unsigned char block[128];
        for (unsigned int i = 0; i < count; i++) {
            unsigned int offset = plug.offset + plug.position;
            edid_block(plug.sink, offset / 128, block);
            if (!plug.remaining) plug.invalid++;
            data[i] = block[offset % 128]; plug.position++;
            if (plug.remaining) plug.remaining--;
        }
    } else for (unsigned int i = 0; i < count; i++) data[i] = plug_read(slave, reg + i);
}
static void plug_write_block(unsigned char slave, unsigned char reg, unsigned char count, unsigned char *data)
{
    if (slave == 0x39 && reg == 0xed && count == 5) {
        for (unsigned int i = 0; i < 5; i++) plug.header[i] = data[i];
    } else if (slave == 0x39 && reg == 0xf3 && count == 1 && (data[0] == 2 || data[0] == 4)) {
        if (plug.header[0] != 0xa0 || plug.header[3] != 128 || plug.header[4]) plug.invalid++;
        plug.offset = plug.header[1] * 256 + plug.header[2];
        plug.position = 0; plug.remaining = plug.header[3]; plug.commands++;
    } else for (unsigned int i = 0; i < count; i++) plug_write(slave, reg + i, data[i]);
}
static inline void plug_reset(void)
{
    for (unsigned int i = 0; i < 512; i++) ((unsigned char *)plug.regs)[i] = 0;
    plug.regs[0][4] = 2; plug.pending = plug.remaining = 0; plug.resets++;
}
static int plug_pause(unsigned int usecs) { plug.waits++; plug.usecs += usecs; return 0; }
static void plug_clock(int enabled) { if (enabled) plug.on++; else plug.off++; }
static inline unsigned short plug_get_pa(void) { return plug.physical; }
static inline void plug_set_pa(unsigned short value) { plug.physical = value; }
static void plug_begin(unsigned int scenario)
{
    for (unsigned int i = 0; i < sizeof(plug); i++) ((unsigned char *)&plug)[i] = 0;
    plug.sink = scenario == 1 ? 0 : scenario == 2 ? 7 : scenario == 3 ? 10 : 1;
    plug.physical = 0xffff; plug.regs[0][4] = 2;
}
