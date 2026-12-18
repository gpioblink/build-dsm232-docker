/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared API environment for independent ARM SDK and Linux production bodies.
 * Replies/registers/timing/clock effects are synthetic. No firmware executes.
 */
#define TVE_EVENT_LIMIT 128
#define TVE_MAGIC 0x54564531
#define TVE_MODES 29
#define TVE_MODE_CASES (TVE_MODES * 4)
#define TVE_PICTURE_CASES 512
#define TVE_CASES (TVE_MODE_CASES + TVE_PICTURE_CASES + 4)
enum tve_event_id { T_UPDATE_START, T_UPDATE_END, T_PINMUX, T_TMS, T_RESET,
	T_DISP_CLOCK, T_HDMI_CLOCK, T_OUT_FORMAT, T_VIDEO_WRITE, T_TVE_WRITE,
	T_DF_WRITE, T_VIDEO_ENABLE, T_CAPTURE_ENABLE, T_DELAY_MS, T_DELAY_US };
struct tve_event { u32 kind, a, b, c; };
struct tve_snapshot {
	u32 magic, id, result, events, host_size, invalid;
	u32 output_mode, first, is_tv, is_hd2sd, live_modes[2];
	DF_OUTPUT_CONFIG_t bindings;
	u32 values[8];
	_VIDEO_RECT_t published[2];
	struct tve_event trace[TVE_EVENT_LIMIT];
	u32 df[4096 / 4], video[128], tve[2][256];
	_HOST_FW_IF_t host;
};
static struct tve_snapshot tve_state;
static _HOST_FW_IF_t *host2videofw_if;
static u32 tve_ticks, tve_failure;
static int tve_pinmux_error, tve_clock_check_error, tve_disp_clock_error, tve_hdmi_clock_error;
static unsigned int tve_clock_error_output = 2;
static int tve_power_error, tve_dac_error;
static unsigned int tve_power_calls, tve_dac_calls;

static void tve_event(u32 kind, u32 a, u32 b, u32 c)
{
	if (tve_state.events >= TVE_EVENT_LIMIT) {
		tve_state.invalid = 1;
		return;
	}
	tve_state.trace[tve_state.events++] = (struct tve_event){kind, a, b, c};
}
static void tve_update_start(void) { tve_event(T_UPDATE_START, 0, 0, 0); }
static void tve_update_end(void) { tve_event(T_UPDATE_END, 0, 0, 0); }
static int tve_pinmux(DAC1_MODE value) { tve_event(T_PINMUX, value, 0, 0); return tve_pinmux_error; }
static void tve_tms(CLOCK_ENA value) { tve_event(T_TMS, value, 0, 0); }
static void tve_reset_chip(CLOCK_RESET value) { tve_event(T_RESET, value, 0, 0); }
static int tve_disp_clock(DISP_ID output, DISP_CLOCK_MODE mode) { tve_event(T_DISP_CLOCK, output, mode, 0); return output == tve_clock_error_output ? tve_disp_clock_error : 0; }
static void tve_hdmi_clock(DISP_CLOCK_MODE mode, TMDS_CLOCK_MODE clock) { tve_event(T_HDMI_CLOCK, mode, clock, 0); }
static int tve_clock_check(unsigned int output, unsigned int mode) { return tve_clock_check_error; }
static int tve_checked_clock(unsigned int output, unsigned int mode, unsigned int hdmi)
{
	int ret = tve_disp_clock(output, mode);
	if (!ret && hdmi) { tve_hdmi_clock(mode, _1x_disp_clk); ret = tve_hdmi_clock_error; }
	return ret;
}
static void tve_out_format(int output, int format) { tve_event(T_OUT_FORMAT, output, format, 0); }
static void tve_video_enable(int output, int enabled) { tve_event(T_VIDEO_ENABLE, output, enabled, 0); }
static void tve_capture_enable(int enabled) { tve_event(T_CAPTURE_ENABLE, enabled, 0, 0); }
static void tve_delay_ms(unsigned int value) { tve_event(T_DELAY_MS, value, 0, 0); }
static void tve_delay_us(unsigned int value) { tve_event(T_DELAY_US, value, 0, 0); }
static int tve_dac(unsigned int dac, unsigned int enabled)
{
 (void)dac; (void)enabled; tve_dac_calls++; return tve_dac_error;
}
static int tve_power(unsigned int output, unsigned int enabled, unsigned int analog)
{
 int ret; tve_power_calls++;
 if(tve_power_error)return tve_power_error;
 if(analog){ret=tve_dac(output?0:1,enabled);if(ret)return ret;}
 if(output)return 0;
 tve_tms(enabled);
 if(enabled){tve_delay_ms(10);tve_reset_chip(_do_reset);tve_delay_ms(30);tve_reset_chip(_do_set);}
 return 0;
}
static unsigned long long tve_jiffies(void) { return tve_ticks++; }
static u32 tve_video_read(unsigned int address)
{
	u32 value;

	if (address >= 128) { tve_state.invalid = 1; return 0; }
	value = tve_state.video[address];
	if (address == DF_STATUS_SWITCH_REG && tve_failure != 2) {
		if (((value >> 13) & 7) == 1) value = (value & ~(7U << 13)) | (2U << 13);
		if (((value >> 29) & 7) == 1) value = (value & ~(7U << 29)) | (2U << 29);
		tve_state.video[address] = value;
	}
	return value;
}
static unsigned int tve_video_write(unsigned int value, unsigned int address)
{
	if (address >= 128) { tve_state.invalid = 1; return 0; }
	tve_event(T_VIDEO_WRITE, address, value, 0);
	if (address == 0x39 && value == (1U << 16))
		for (unsigned int i = 0; i < 2; i++)
			tve_state.published[i] = host2videofw_if->video_display_layer[i].LayerPosition;
	tve_state.video[address] = value;
	return 0;
}
static u32 tve_df_read(unsigned int address)
{
	if (address < DISP_REG_BASE || address >= DISP_REG_BASE + 4096 || address % 4) {
		tve_state.invalid = 1;
		return 0;
	}
	return tve_state.df[(address - DISP_REG_BASE) / 4];
}
static void tve_df_write(unsigned int address, unsigned int value)
{
	if (address < DISP_REG_BASE || address >= DISP_REG_BASE + 4096 || address % 4) {
		tve_state.invalid = 1;
		return;
	}
	tve_event(T_DF_WRITE, address, value, 0);
	tve_state.df[(address - DISP_REG_BASE) / 4] = value;
}
static unsigned char tve_read_byte(unsigned int output, unsigned int address)
{
	if (output > 1 || address >= 256) { tve_state.invalid = 1; return 0; }
	return tve_state.tve[output][address];
}
static void tve_write_byte(unsigned int output, unsigned int address, unsigned char value)
{
	if (output > 1 || address >= 256) { tve_state.invalid = 1; return; }
	tve_event(T_TVE_WRITE, output, address, value);
	tve_state.tve[output][address] = value;
}
static unsigned char tve1_read(unsigned int address) { return tve_read_byte(1, address); }
static void tve1_write(unsigned int address, unsigned char value) { tve_write_byte(1, address, value); }
static unsigned int tve_clock_read(unsigned int address) { return address == 0xb2100100U ? 0x1234abcd : 0; }
#define __df_update_start tve_update_start
#define __df_update_end tve_update_end
#define pinmux_set_dac1mode tve_pinmux
#define clock_tms_clockena tve_tms
#define clock_hdmi_reset tve_reset_chip
#define cnc1800l_display_clock_check tve_clock_check
#define cnc1800l_display_setclock tve_checked_clock
#define cnc1800l_tve_enable tve_power
#define cnc1800l_dac_power tve_dac
#define clock_dispset_clockmode0 tve_disp_clock
#define clock_hdmiset_clockmode tve_hdmi_clock
#define DFSetOutIFVideoFmt tve_out_format
#define DFVideoEna tve_video_enable
#define DFHD2SDCaptureEna tve_capture_enable
#define __video_read tve_video_read
#define __video_write tve_video_write
#define df_read tve_df_read
#define df_write tve_df_write
#define TVE_Read tve_read_byte
#define TVE_Write tve_write_byte
#define __tve1_reg_read tve1_read
#define _tve1_reg_write tve1_write
#define clock_read_fixme tve_clock_read
#undef mdelay
#undef udelay
#define mdelay tve_delay_ms
#define udelay tve_delay_us
#define get_jiffies_64 tve_jiffies
#define DEBUG_PRINTF(...) ((void)0)
