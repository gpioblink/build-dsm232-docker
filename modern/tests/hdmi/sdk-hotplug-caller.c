/* A complete real SDK task tick, through HPD, EDID and transmitter init.
 * Only physical register/FIFO/sink/reset/clock/time and CEC peers differ.
 */
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "hotplug-model.h"
extern struct cnc_hdmi_ddc_io plug_io;
extern void (*plug_reset_peer)(void);
extern void (*plug_clock_peer)(int);
extern unsigned short (*plug_get_peer)(void);
extern void (*plug_set_peer)(unsigned short);
extern unsigned char *EDID_Raw_Data, EDID_Data[3], EDID_ERROR;
extern int EDID_Raw_Data_Length;
extern const unsigned char *CSTVOUT_GetHDMIEdidRawData(unsigned int *);
extern void free(void *);
typedef struct { const char *name; void *base; const char *symbol; void *address; } plug_dl_info;
extern int dladdr(const void *, plug_dl_info *);
static unsigned int plug_provider;

unsigned int sdk_hotplug_begin(unsigned int scenario)
{
    free(EDID_Raw_Data); EDID_Raw_Data = 0; EDID_Raw_Data_Length = 0;
    plug_begin(scenario);
    plug_io.read_byte = plug_read; plug_io.write_byte = plug_write;
    plug_io.read_block = plug_read_block; plug_io.write_block = plug_write_block;
    plug_io.sleep_us = plug_pause; plug_reset_peer = plug_reset; plug_clock_peer = plug_clock;
    plug_get_peer = plug_get_pa; plug_set_peer = plug_set_pa;
    siiTXInitParameter(); ChangeInitVideoMode(11);
    siiTX.is_first_time = 0; siiTX.siiTXHDCPEnable = 0;
    siiTX.siiTXOutputMode = 0; siiTX.siiTXOutputState = 0;
    DownStreamAuthState = 0;
    for (unsigned int i = 0; i < 3; i++) EDID_Data[i] = 0;
    EDID_ERROR = 0;
    plug_dl_info info;
    if (!dladdr((void *)siiTXTaskHandler, &info) || !info.name) return 1;
    plug_provider = 0;
    for (unsigned int i = 0; info.name[i]; i++)
        if (info.name[i] == 'c' && info.name[i+1] == 'n' && info.name[i+2] == 'c') plug_provider = 1;
    return 0;
}
unsigned int sdk_hotplug_step(unsigned int step, unsigned int record[19], unsigned char state[16])
{
    if (step == 1) plug.hpd = 1;
    if (step == 2) plug.sink = 1; /* Recovery after the failing advertisement. */
    if (step == 3) { plug.hpd = 0; plug.pending = 0x40; }
    if (step == 4) { plug.hpd = 1; plug.sink = 0; }
    if (step == 5) { plug.hpd = 0; plug.pending = 0; } /* Lost/cleared edge. */
    if (step == 6) { plug.hpd = 1; plug.sink = 1; }
    siiTXTaskHandler();
    unsigned int length = 0;
    const unsigned char *raw = CSTVOUT_GetHDMIEdidRawData(&length);
    if (raw != EDID_Raw_Data || length != (unsigned int)EDID_Raw_Data_Length) plug.invalid++;
    record[0] = step; record[1] = siiTX.siiTXOutputState; record[2] = siiTX.siiTXOutputMode;
    record[3] = DownStreamAuthState; record[4] = length; record[5] = 2166136261U;
    for (unsigned int i = 0; i < length; i++) record[5] = (record[5] ^ raw[i]) * 16777619U;
    record[6] = plug.physical; record[7] = EDID_Data[0] * 65536 + EDID_Data[1] * 256 + EDID_Data[2];
    record[8] = plug.commands; record[9] = plug.resets; record[10] = plug.on; record[11] = plug.off;
    record[12] = plug.regs[0][8]; record[13] = plug.regs[0][0x75]; record[14] = plug.invalid;
    record[15] = plug.samples; record[16] = plug.waits; record[17] = plug.usecs;
    record[18] = plug_provider;
    for (unsigned int i = 0; i < 16; i++) state[i] = ((unsigned char *)&siiTX)[i];
    return 0;
}
void sdk_hotplug_end(void)
{
    free(EDID_Raw_Data); EDID_Raw_Data = 0; EDID_Raw_Data_Length = 0;
    plug_reset_peer = 0; plug_clock_peer = 0; plug_get_peer = 0; plug_set_peer = 0;
}
