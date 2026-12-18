/****************************************************************************
  * Copyright (C) 2008-2010 Celestial Semiconductor Inc.
  * All rights reserved
  *
  * [RELEASE HISTORY]                           
  * VERSION  DATE       AUTHOR                  DESCRIPTION
  * 0.1      10-03-10   Jia Ma           			Original
  ****************************************************************************
*/

/* Shared 32-bit syscon access; retain the SDK's clock values and delays.
 * Public void helpers keep their ABI. Checked implementations back the
 * diagnostic interfaces; a failed step stops without inventing success.
 */
#include <linux/delay.h>
#include <linux/cnc1800l-clock.h>
#include <linux/fs.h>
#include <linux/mfd/syscon.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/regmap.h>
#include <mach/cnc1800l_power_clk.h>

static struct regmap *clock_regs;

/* The SDK header omits several exported declarations. Preserve their ABI. */
void clock_disp_reset(DISP_ID ID,CLOCK_RESET ResetOrSet);
int clock_dispset_clockmode0(DISP_ID ID,DISP_CLOCK_MODE DispName);
int clock_dispset_clockmode1(DISP_ID ID,DISP_CLOCK_MODE DispName);
int clock_dispset_clockmode2(DISP_ID ID,DISP_CLOCK_MODE DispName);
void clock_disptve_pllmode(POWER_MODE PowerMode);
void clock_dispsys_pllmode(POWER_MODE PowerMode);
int clock_dispset_clockmoderaw(DISP_ID ID,DISP_CLOCK_MODE DispName,DISP_CLOCK_SOURCE ClockSource);
void clock_dispset_dac0mode(POWER_MODE PowerMode);
void clock_dispset_dac1mode(POWER_MODE PowerMode);
void clock_hdmiset_clockmode(DISP_CLOCK_MODE DispMode,TMDS_CLOCK_MODE ClockMode);
void clock_ddcset_clockmode(DDC_CLOCK_MODE ClockMode);
void clock_cecset_clockmode(Cec_CLOCK_MODE ClockMode);
void clock_audio_setclock(AUDIO_CLOCK_MODE AudioClockMode);
void clock_audio_clockena(CLOCK_ENA ClockEna);
void clock_xportInput_clocksel(int ClockSel);
void clock_video_setClock(VIDEO_CLOCK_MODE ClockMode);
void power_usb0phy_down(POWER_MODE PowerMode);
void power_usb1phy_down(POWER_MODE PowerMode);
void clock_xport_down(POWER_MODE PowerMode);
void clock_vib_down(POWER_MODE PowerMode);
void clock_aud_down(POWER_MODE PowerMode);
void clock_crypto_down(POWER_MODE PowerMode);
void clock_graphics_down(POWER_MODE PowerMode);
void clock_df_down(POWER_MODE PowerMode);
void clock_videcode_down(POWER_MODE PowerMode);
void clock_auddacif_down(POWER_MODE PowerMode);
void clock_audpll_down(POWER_MODE PowerMode);
void clock_sd_down(POWER_MODE PowerMode);
void clock_tve1_down(POWER_MODE PowerMode);
void clock_tve0_down(POWER_MODE PowerMode);
void power_audio_on(POWER_MODE PowerMode);
void clock_usb1phy_bypassenable(void);
void clock_usb1phy_bypassdisable(void);
void clock_ddr_reset(CLOCK_RESET ResetOrSet);
void clock_audio_reset(CLOCK_RESET ResetOrSet);
void clock_hdmi_reset(CLOCK_RESET ResetOrSet);
void clock_coda_reset(CLOCK_RESET ResetOrSet);
void clock_usbphy_reset(CLOCK_RESET ResetOrSet);
void clock_vib_reset(CLOCK_RESET ResetOrSet);
void clock_tve0_reset(CLOCK_RESET ResetOrSet);
void clock_tve1_reset(CLOCK_RESET ResetOrSet);
void clock_disp0_reset(CLOCK_RESET ResetOrSet);
void clock_disp1_reset(CLOCK_RESET ResetOrSet);
void clock_df_reset(CLOCK_RESET ResetOrSet);
void clock_gfx_reset(CLOCK_RESET ResetOrSet);
void clock_video_reset(CLOCK_RESET ResetOrSet);
void clock_crypto_reset(CLOCK_RESET ResetOrSet);
void clock_usb_reset(CLOCK_RESET ResetOrSet);
void clock_ether_reset(CLOCK_RESET ResetOrSet);
void clock_xport_reset(CLOCK_RESET ResetOrSet);
void clock_video_clockena(CLOCK_ENA ClockEna);
void clock_vib_clockena(CLOCK_ENA ClockEna);
void clock_coda_clockena(CLOCK_ENA ClockEna);
void clock_gfx_clockena(CLOCK_ENA ClockEna);
void clock_crypto_clockena(CLOCK_ENA ClockEna);
void clock_tms_clockena(CLOCK_ENA ClockEna);
void clock_cec_clockena(CLOCK_ENA ClockEna);
void clock_df_clockena(CLOCK_ENA ClockEna);
unsigned int clock_read_fixme(unsigned int idcs_reg_addr);

static DEFINE_MUTEX(clock_program_lock);
/* Firmware sample-rate interrupts and legacy ioctls share the audio PLL.
 * Keep its complete short write/delay sequence safe in hard IRQ context.
 */
static DEFINE_SPINLOCK(clock_audio_program_lock);
static bool clock_audio_needs_gate;
static DEFINE_MUTEX(clock_frontend_lock);
static bool clock_ready, clock_misc_registered;
static struct proc_dir_entry *power_proc_entry;

static int cnc_clock_offset(unsigned int address)
{
	if (address < CLOCK_REG_BASE || address >= CLOCK_REG_BASE + CLOCK_REG_SIZE || address % 4)
		return -EINVAL;
	return address - CLOCK_REG_BASE;
}
static int cnc_clock_read(unsigned int address, unsigned int *value)
{
	struct regmap *map = READ_ONCE(clock_regs);
	int offset = cnc_clock_offset(address);
	if (offset < 0) return offset;
	return map ? regmap_read(map, offset, value) : -ENODEV;
}
static int cnc_clock_update(unsigned int address, unsigned int mask, unsigned int value)
{
	struct regmap *map = READ_ONCE(clock_regs);
	int offset = cnc_clock_offset(address);
	if (offset < 0) return offset;
	/* Force the SDK's explicit write, including repeated reset/gate writes. */
	return map ? regmap_write_bits(map, offset, mask, value) : -ENODEV;
}
static int cnc_clock_write(unsigned int address, unsigned int value)
{
	struct regmap *map = READ_ONCE(clock_regs);
	int offset = cnc_clock_offset(address);
	if (offset < 0) return offset;
	return map ? regmap_write(map, offset, value) : -ENODEV;
}
static int cnc_clock_toggle(unsigned int address, unsigned int mask, unsigned int on)
{
	if (on > 1) return -EINVAL;
	return cnc_clock_update(address, mask, on ? mask : 0);
}
#define CLOCK_TRY(call) do { int error = (call); if (error) return error; } while (0)

typedef struct _DISP_PLL_CFG_
{
  DISP_CLOCK_MODE mode;
  double          frequency;
  unsigned int    tve_sys_divider;
  unsigned int    tve_m;
  unsigned int    tve_fb;
}DISP_PLL_CFG;

static DISP_PLL_CFG disp_pll_cfg[] = {
	{_YUV_NTSC                   , 27000000  , 7  , 4  , 15} , 
	{_YUV_PAL                    , 27000000  , 7  , 4  , 15} , 
	{_YUV_480P                   , 27000000  , 7  , 4  , 15} , 
	{_YUV_576P                   , 27000000  , 7  , 4  , 15} , 
	{_YUV_720P_50Hz              , 74250000  , 0  , 2  , 21} , 
	{_YUV_720P_60Hz              , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080I_50Hz             , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080I_60Hz             , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080I_50Hz_1250_Total  , 72000000  , 0  , 0  , 0}  , 
	{_YUV_1080P_24Hz             , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080P_25Hz             , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080P_30Hz             , 74250000  , 0  , 2  , 21} , 
	{_YUV_1080P_50Hz             , 148500000 , 0  , 2  , 21} , 
	{_YUV_1080P_60Hz             , 148500000 , 0  , 2  , 21} , 
	{_RGB_DMT_640x350_85Hz       , 31500000  , 12 , 9  , 20} , 
	{_RGB_DMT_640x400_85Hz       , 31500000  , 12 , 9  , 20} , 
	{_RGB_DMT_720x400_85Hz       , 35500000  , 0  , 8  , 20} , 
	{_RGB_DMT_640x480_60Hz       , 25175000  , 15 , 15 , 27} , 
	{_RGB_DMT_640x480_72Hz       , 31500000  , 12 , 9  , 20} , 
	{_RGB_DMT_640x480_75Hz       , 31500000  , 12 , 9  , 20} , 
	{_RGB_DMT_640x480_85Hz       , 36000000  , 0  , 6  , 15} , 
	{_RGB_DMT_800x600_56Hz       , 36000000  , 0  , 6  , 15} , 
	{_RGB_DMT_800x600_60Hz       , 40000000  , 0  , 0  , 0}  , 
	{_RGB_DMT_800x600_72Hz       , 50000000  , 0  , 7  , 25} , 
	{_RGB_DMT_800x600_75Hz       , 49500000  , 0  , 6  , 21} , 
	{_RGB_DMT_800x600_85Hz       , 56250000  , 0  , 6  , 24} , 
	{_RGB_DMT_848x480_60Hz       , 33750000  , 0  , 6  , 14} , 
	{_RGB_DMT_1024x768_43Hz      , 44900000  , 0  , 6  , 19} , 
	{_RGB_DMT_1024x768_60Hz      , 65000000  , 0  , 5  , 23} , 
	{_RGB_DMT_1024x768_70Hz      , 75000000  , 0  , 0  , 0}  , 
	{_RGB_DMT_1024x768_75Hz      , 78750000  , 0  , 5  , 28} , 
	{_RGB_DMT_1024x768_85Hz      , 94500000  , 4  , 3  , 20} , 
	{_RGB_DMT_1152x864_75Hz      , 108000000 , 0  , 2  , 15} , 
	{_RGB_DMT_1280x768_60Hz_RED  , 68250000  , 0  , 0  , 0}  , 
	{_RGB_DMT_1280x768_60Hz      , 79500000  , 0  , 0  , 0}  , 
	{_RGB_DMT_1280x768_75Hz      , 102250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1280x768_85Hz      , 157500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1280x960_60Hz      , 108000000 , 0  , 2  , 15} , 
	{_RGB_DMT_1280x960_85Hz      , 148500000 , 0  , 2  , 21} , 
	{_RGB_DMT_1280x1024_60Hz     , 108000000 , 0  , 2  , 15} , 
	{_RGB_DMT_1280x1024_75Hz     , 135000000 , 0  , 2  , 19} , 
	{_RGB_DMT_1280x1024_85Hz     , 157500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1360x768_60Hz      , 85500000  , 0  , 3  , 18} , 
	{_RGB_DMT_1400x1050_60Hz_RED , 101000000 , 0  , 2  , 14} , 
	{_RGB_DMT_1400x1050_60Hz     , 121750000 , 0  , 2  , 17} , 
	{_RGB_DMT_1400x1050_75Hz     , 156000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1400x1050_85Hz     , 179500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1440x900_60Hz_RED  , 88750000  , 0  , 0  , 0}  , 
	{_RGB_DMT_1440x900_60Hz      , 106500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1440x900_75Hz      , 136750000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1440x900_85Hz      , 157000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1600x1200_60Hz     , 162000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1600x1200_65Hz     , 175500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1600x1200_70Hz     , 189000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1600x1200_75Hz     , 202500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1600x1200_85Hz     , 229500000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1680x1050_60Hz_RED , 119000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1680x1050_60Hz     , 146250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1680x1050_75Hz     , 187000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1680x1050_85Hz     , 214750000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1792x1344_60Hz     , 204750000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1792x1344_75Hz     , 261000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1856x1392_60Hz     , 218250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1856x1392_75Hz     , 288000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1200_60Hz_RED , 154000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1200_60Hz     , 193250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1200_75Hz     , 245250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1200_85Hz     , 281250000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1440_60Hz     , 234000000 , 0  , 0  , 0}  , 
	{_RGB_DMT_1920x1440_75Hz     , 297000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_640x480_50Hz       , 19750000  , 19 , 13 , 18} , 
	{_RGB_CVT_640x480_60Hz       , 23875000  , 16 , 13 , 22} , 
	{_RGB_CVT_640x480_75Hz       , 30625000  , 0  , 11 , 24} , 
	{_RGB_CVT_640x480_85Hz       , 35625000  , 0  , 11 , 28} , 
	{_RGB_CVT_800x600_50Hz       , 31125000  , 12 , 10 , 22} , 
	{_RGB_CVT_800x600_60Hz       , 38125000  , 10 , 6  , 16} , 
	{_RGB_CVT_800x600_75Hz       , 48875000  , 0  , 8  , 28} , 
	{_RGB_CVT_800x600_85Hz       , 56500000  , 0  , 5  , 20} , 
	{_RGB_CVT_1024x768_50Hz      , 51750000  , 0  , 6  , 22} , 
	{_RGB_CVT_1024x768_60Hz      , 64125000  , 0  , 4  , 18} , 
	{_RGB_CVT_1024x768_75Hz      , 81750000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1024x768_85Hz      , 94250000  , 4  , 3  , 20} , 
	{_RGB_CVT_1280x960_50Hz      , 83000000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x960_60Hz      , 102000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x960_75Hz      , 129875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x960_85Hz      , 149375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1400x1050_50Hz     , 99750000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1400x1050_60Hz     , 122500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1400x1050_75Hz     , 155875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1400x1050_85Hz     , 179125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1200_50Hz     , 132375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1200_60Hz     , 160875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1200_75Hz     , 205875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1200_85Hz     , 234625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1800x1350_50Hz     , 168250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1800x1350_60Hz     , 204500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1800x1350_75Hz     , 261250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1800x1350_85Hz     , 299625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1536_50Hz     , 218625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1536_60Hz     , 267000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1536_75Hz     , 340500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1536_85Hz     , 388125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1920_50Hz     , 346000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1920_60Hz     , 421375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1920_75Hz     , 533750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1920_85Hz     , 611125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x1024_50Hz     , 89375000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x1024_60Hz     , 108875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x1024_75Hz     , 138500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x1024_85Hz     , 159375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_640x360_50Hz       , 14750000  , 26 , 22 , 23} , 
	{_RGB_CVT_640x360_60Hz       , 17875000  , 21 , 22 , 28} , 
	{_RGB_CVT_640x360_75Hz       , 22500000  , 17 , 9  , 14} , 
	{_RGB_CVT_640x360_85Hz       , 25750000  , 0  , 11 , 20} , 
	{_RGB_CVT_848x480_50Hz       , 26000000  , 0  , 14 , 26} , 
	{_RGB_CVT_848x480_60Hz       , 31500000  , 12 , 9  , 20} , 
	{_RGB_CVT_848x480_75Hz       , 40875000  , 0  , 5  , 14} , 
	{_RGB_CVT_848x480_85Hz       , 47250000  , 8  , 6  , 20} , 
	{_RGB_CVT_1024x576_50Hz      , 37875000  , 10 , 10 , 27} , 
	{_RGB_CVT_1024x576_60Hz      , 46875000  , 8  , 6  , 20} , 
	{_RGB_CVT_1024x576_75Hz      , 60625000  , 0  , 4  , 17} , 
	{_RGB_CVT_1024x576_85Hz      , 69125000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x720_50Hz      , 60375000  , 0  , 4  , 17} , 
	{_RGB_CVT_1280x720_60Hz      , 74375000  , 0  , 4  , 21} , 
	{_RGB_CVT_1280x720_75Hz      , 95625000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x720_85Hz      , 110000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x900_50Hz      , 97000000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x900_60Hz      , 118875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x900_75Hz      , 152125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x900_85Hz      , 174750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1080_50Hz     , 141375000 , 0  , 2  , 20} , 
	{_RGB_CVT_1920x1080_60Hz     , 172750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1080_75Hz     , 220500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1080_85Hz     , 252875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1152_50Hz     , 162125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1152_60Hz     , 198000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1152_75Hz     , 252500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1152_85Hz     , 289500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1440_50Hz     , 256000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1440_60Hz     , 311750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1440_75Hz     , 396750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1440_85Hz     , 454250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_640x400_50Hz       , 16375000  , 23 , 14 , 16} , 
	{_RGB_CVT_640x400_60Hz       , 19875000  , 19 , 19 , 27} , 
	{_RGB_CVT_640x400_75Hz       , 25000000  , 15 , 14 , 25} , 
	{_RGB_CVT_640x400_85Hz       , 29125000  , 13 , 13 , 27} , 
	{_RGB_CVT_768x480_50Hz       , 23625000  , 16 , 12 , 20} , 
	{_RGB_CVT_768x480_60Hz       , 28625000  , 13 , 8  , 16} , 
	{_RGB_CVT_768x480_75Hz       , 37250000  , 0  , 8  , 21} , 
	{_RGB_CVT_768x480_85Hz       , 42500000  , 0  , 7  , 21} , 
	{_RGB_CVT_1024x640_50Hz      , 42625000  , 0  , 6  , 18} , 
	{_RGB_CVT_1024x640_60Hz      , 52750000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1024x640_75Hz      , 67375000  , 0  , 3  , 14} , 
	{_RGB_CVT_1024x640_85Hz      , 77625000  , 0  , 4  , 22} , 
	{_RGB_CVT_1280x800_50Hz      , 68500000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x800_60Hz      , 83375000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x800_75Hz      , 107250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x800_85Hz      , 123375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1000_50Hz     , 108625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1000_60Hz     , 133125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1000_75Hz     , 169125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1000_85Hz     , 194125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1200_50Hz     , 158000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1200_60Hz     , 193125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1200_75Hz     , 246500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1200_85Hz     , 282625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1280_50Hz     , 181125000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1280_60Hz     , 221250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1280_75Hz     , 280500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1280_85Hz     , 321625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1600_50Hz     , 285750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1600_60Hz     , 348000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1600_75Hz     , 442750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1600_85Hz     , 507000000 , 0  , 0  , 0}  , 
	{_RGB_CVT_640x480_60Hz_RED   , 22750000  , 0  , 16 , 26} , 
	{_RGB_CVT_800x600_60Hz_RED   , 34375000  , 11 , 11 , 27} , 
	{_RGB_CVT_1024x768_60Hz_RED  , 54500000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x960_60Hz_RED  , 83375000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1400x1050_60Hz_RED , 99000000  , 0  , 3  , 21} , 
	{_RGB_CVT_1600x1200_60Hz_RED , 128000000 , 0  , 2  , 18} , 
	{_RGB_CVT_1800x1350_60Hz_RED , 160625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1536_60Hz_RED , 206250000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1920_60Hz_RED , 318500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1280x1024_60Hz_RED , 89000000  , 0  , 0  , 0}  , 
	{_RGB_CVT_640x360_60Hz_RED   , 17000000  , 22 , 23 , 28} , 
	{_RGB_CVT_848x480_60Hz_RED   , 28875000  , 13 , 7  , 14} , 
	{_RGB_CVT_1024x576_60Hz_RED  , 40875000  , 0  , 5  , 14} , 
	{_RGB_CVT_1280x720_60Hz_RED  , 62500000  , 0  , 5  , 22} , 
	{_RGB_CVT_1600x900_60Hz_RED  , 96000000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1080_60Hz_RED , 136500000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1152_60Hz_RED , 154625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1440_60Hz_RED , 238750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_640x400_60Hz_RED   , 18875000  , 20 , 15 , 20} , 
	{_RGB_CVT_768x480_60Hz_RED   , 26500000  , 0  , 15 , 28} , 
	{_RGB_CVT_1024x640_60Hz_RED  , 45500000  , 0  , 8  , 26} , 
	{_RGB_CVT_1280x800_60Hz_RED  , 69500000  , 0  , 0  , 0}  , 
	{_RGB_CVT_1600x1000_60Hz_RED , 106625000 , 0  , 0  , 0}  , 
	{_RGB_CVT_1920x1200_60Hz_RED , 151750000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2048x1280_60Hz_RED , 171875000 , 0  , 0  , 0}  , 
	{_RGB_CVT_2560x1600_60Hz_RED , 265375000 , 0  , 0  , 0}  , 
	{_RGB_CVT_800x480_60Hz,295000000,13,11,23},
	{_RGB_CVT_1366x768_60Hz,70200000,0,5,25},
};

typedef struct _AUDIO_PLL_CFG_ {
    AUDIO_CLOCK_MODE ClockMode;
    unsigned int Freq;
    unsigned int HPD;
    unsigned int Jitter;
} AUDIO_PLL_CFG;


static AUDIO_PLL_CFG audio_pll_cfg []= {
    {_AUDIO_192KHz		,	0x67f	,	1	,	0x5f370+0x90+0xa48	},
    {_AUDIO_96KHz		,	1920	,	3	,	0x656d0	},
    {_AUDIO_88_2KHz		,	1764	,	4	,	0x146d0	},
    {_AUDIO_64KHz		,	1280	,	5	,	0x3d6d0	},
    {_AUDIO_44_1KHz		,	882		,	8	,	0x146d0	},
    {_AUDIO_48KHz		,	960		,	7	,	0x296d0	},
    {_AUDIO_32KHz		,	640		,	11	,	0x156d0	},
    {_AUDIO_24KHz		,	480		,	15	,	0x0b6d0	},
    {_AUDIO_22_05KHz 	,	441		,	16	,	0x146d0	},
    {_AUDIO_16KHz		,	320		,	23	,	0x16d0	},
    {_AUDIO_12KHz		,	240		,	30	,	0xb6d0	},
    {_AUDIO_11_025KHz	,	220		,	33	,	0x6a50	},
    {_AUDIO_8KHz 		,	160		,	46	,	0x16d0	},

};

static int cnc_clock_disp_reset(DISP_ID ID,CLOCK_RESET ResetOrSet);
static int cnc_clock_dispset_clockmode0(DISP_ID ID,DISP_CLOCK_MODE DispName);
static int cnc_clock_dispset_clockmode1(DISP_ID ID,DISP_CLOCK_MODE DispName);
static int cnc_clock_dispset_clockmode2(DISP_ID ID,DISP_CLOCK_MODE DispName);
static int cnc_clock_dispclock_gating(DISP_ID ID);
static int cnc_clock_disptve_pllmode(POWER_MODE PowerMode);
static int cnc_clock_dispsys_pllmode(POWER_MODE PowerMode);
static int cnc_clock_dispset_clockmoderaw(DISP_ID ID,DISP_CLOCK_MODE DispName,DISP_CLOCK_SOURCE ClockSource);
static int cnc_clock_dispset_dac0mode(POWER_MODE PowerMode);
static int cnc_clock_dispset_dac1mode(POWER_MODE PowerMode);
static int cnc_clock_hdmiset_clockmode(DISP_CLOCK_MODE DispMode,TMDS_CLOCK_MODE ClockMode);
static int cnc_clock_ddcset_clockmode(DDC_CLOCK_MODE ClockMode);
static int cnc_clock_cecset_clockmode(Cec_CLOCK_MODE ClockMode);
static int cnc_clock_audio_setclock(AUDIO_CLOCK_MODE AudioClockMode);
static int cnc_clock_audio_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_xportInput_clocksel(int ClockSel);
static int cnc_clock_video_setClock(VIDEO_CLOCK_MODE ClockMode);
static int cnc_power_usb0phy_down(POWER_MODE PowerMode);
static int cnc_power_usb1phy_down(POWER_MODE PowerMode);
static int cnc_clock_xport_down(POWER_MODE PowerMode);
static int cnc_clock_vib_down(POWER_MODE PowerMode);
static int cnc_clock_aud_down(POWER_MODE PowerMode);
static int cnc_clock_crypto_down(POWER_MODE PowerMode);
static int cnc_clock_graphics_down(POWER_MODE PowerMode);
static int cnc_clock_df_down(POWER_MODE PowerMode);
static int cnc_clock_videcode_down(POWER_MODE PowerMode);
static int cnc_clock_auddacif_down(POWER_MODE PowerMode);
static int cnc_clock_audpll_down(POWER_MODE PowerMode);
static int cnc_clock_sd_down(POWER_MODE PowerMode);
static int cnc_clock_tve1_down(POWER_MODE PowerMode);
static int cnc_clock_tve0_down(POWER_MODE PowerMode);
static int cnc_power_audio_on(POWER_MODE PowerMode);
static int cnc_clock_usb1phy_bypassenable(void);
static int cnc_clock_usb1phy_bypassdisable(void);
static int cnc_clock_ddr_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_audio_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_hdmi_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_coda_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_usbphy_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_vib_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_tve0_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_tve1_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_disp0_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_disp1_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_df_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_gfx_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_video_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_crypto_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_usb_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_ether_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_xport_reset(CLOCK_RESET ResetOrSet);
static int cnc_clock_video_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_vib_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_coda_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_gfx_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_crypto_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_tms_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_cec_clockena(CLOCK_ENA ClockEna);
static int cnc_clock_df_clockena(CLOCK_ENA ClockEna);

static int cnc_clock_disp_reset(DISP_ID ID, CLOCK_RESET ResetOrSet)
{
	if ((unsigned int)ID > 1) return -EINVAL;
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(12 + ID), ResetOrSet);
}

static int cnc_clock_audio_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(22), ClockEna);
}

static int cnc_power_usb0phy_down(POWER_MODE PowerMode)
{
	if ((unsigned int)PowerMode > 1) return -EINVAL;
	return cnc_clock_toggle(CLOCK_USB_ULPI_BYPASS, BIT(2), !PowerMode);
}

static int cnc_power_usb1phy_down(POWER_MODE PowerMode)
{
	if ((unsigned int)PowerMode > 1) return -EINVAL;
	return cnc_clock_toggle(CLOCK_USB_ULPI_BYPASS, BIT(3), !PowerMode);
}

static int cnc_clock_xport_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(21), PowerMode);
}

static int cnc_clock_vib_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(28), PowerMode);
}

static int cnc_clock_aud_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(22), PowerMode);
}

static int cnc_clock_crypto_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(20), PowerMode);
}

static int cnc_clock_graphics_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(18), PowerMode);
}

static int cnc_clock_df_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(17), PowerMode);
}

static int cnc_clock_videcode_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(16), PowerMode);
}

static int cnc_clock_auddacif_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(9), PowerMode);
}

static int cnc_clock_audpll_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(8), PowerMode);
}

static int cnc_clock_sd_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(7), PowerMode);
}

static int cnc_clock_tve1_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(5), PowerMode);
}

static int cnc_clock_tve0_down(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_LOW_POWER_CTL, BIT(4), PowerMode);
}

static int cnc_power_audio_on(POWER_MODE PowerMode)
{
	return cnc_clock_toggle(CLOCK_AUD_POWER_ON, BIT(0), PowerMode);
}

static int cnc_clock_ddr_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(0), ResetOrSet);
}

static int cnc_clock_audio_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(3), ResetOrSet);
}

static int cnc_clock_hdmi_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(19), ResetOrSet);
}

static int cnc_clock_coda_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(18), ResetOrSet);
}

static int cnc_clock_usbphy_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(17), ResetOrSet);
}

static int cnc_clock_vib_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(16), ResetOrSet);
}

static int cnc_clock_tve0_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(14), ResetOrSet);
}

static int cnc_clock_tve1_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(15), ResetOrSet);
}

static int cnc_clock_disp0_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(12), ResetOrSet);
}

static int cnc_clock_disp1_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(13), ResetOrSet);
}

static int cnc_clock_df_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(11), ResetOrSet);
}

static int cnc_clock_gfx_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(7), ResetOrSet);
}

static int cnc_clock_video_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(6), ResetOrSet);
}

static int cnc_clock_crypto_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(5), ResetOrSet);
}

static int cnc_clock_usb_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(4), ResetOrSet);
}

static int cnc_clock_ether_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(2), ResetOrSet);
}

static int cnc_clock_xport_reset(CLOCK_RESET ResetOrSet)
{
	return cnc_clock_toggle(CLOCK_SOFT_RESET, BIT(1), ResetOrSet);
}

static int cnc_clock_video_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(23), ClockEna);
}

static int cnc_clock_vib_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(28), ClockEna);
}

static int cnc_clock_coda_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(16), ClockEna);
}

static int cnc_clock_gfx_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(18), ClockEna);
}

static int cnc_clock_crypto_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(20), ClockEna);
}

static int cnc_clock_tms_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(6), ClockEna);
}

static int cnc_clock_cec_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(26), ClockEna);
}

static int cnc_clock_df_clockena(CLOCK_ENA ClockEna)
{
	return cnc_clock_toggle(CLOCK_PLL_CLK_EN, BIT(17), ClockEna);
}

static int cnc_clock_dispclock_gating(DISP_ID ID)
{
	if ((unsigned int)ID > 1) return -EINVAL;
	return cnc_clock_update(CLOCK_PLL_CLK_EN, ID ? 0x20 : 0x50, 0);
}

static int cnc_clock_dispsys_pllmode(POWER_MODE PowerMode)
{
	/* SDK mode 0 uses the already configured fixed system PLL. */
	return (unsigned int)PowerMode > 1 ? -EINVAL : 0;
}

static int cnc_clock_disptve_pllmode(POWER_MODE PowerMode)
{
	if ((unsigned int)PowerMode > 1) return -EINVAL;
	if (PowerMode == _clock_wake) {
		CLOCK_TRY(cnc_clock_update(CLOCK_PLL_SLEEP_N, 1, 1));
		udelay(100);
		return cnc_clock_update(CLOCK_PLL_SLEEP_N, 2, 2);
	}
	CLOCK_TRY(cnc_clock_update(CLOCK_PLL_SLEEP_N, 2, 0));
	udelay(10);
	return cnc_clock_update(CLOCK_PLL_SLEEP_N, 1, 0);
}

static int cnc_clock_dispset_dac0mode(POWER_MODE PowerMode)
{
	if ((unsigned int)PowerMode > 1) return -EINVAL;
	return cnc_clock_update(CLOCK_DAC_POWER_DOWN, 7, PowerMode ? 0 : 7);
}

static int cnc_clock_dispset_dac1mode(POWER_MODE PowerMode)
{
	if ((unsigned int)PowerMode > 1) return -EINVAL;
	return cnc_clock_update(CLOCK_DAC_POWER_DOWN, 56, PowerMode ? 0 : 56);
}

static int cnc_clock_usb1phy_bypassenable(void)
{
	return cnc_clock_update(CLOCK_USB_ULPI_BYPASS, 3, 3);
}

static int cnc_clock_usb1phy_bypassdisable(void)
{
	return cnc_clock_update(CLOCK_USB_ULPI_BYPASS, 1, 1);
}

static int cnc_clock_xportInput_clocksel(int ClockSel)
{
	if ((unsigned int)ClockSel > 1) return -EINVAL;
	/* The SDK assigns the complete selector word. */
	return cnc_clock_write(CLOCK_XPORT_CLK_SEL, ClockSel);
}

static int cnc_clock_video_setClock(VIDEO_CLOCK_MODE ClockMode)
{
	if ((unsigned int)ClockMode > _VIDEO_108M) return -EINVAL;
	CLOCK_TRY(cnc_clock_update(CLOCK_PLL_AVS_DIV, 0xf, 0));
	return cnc_clock_update(CLOCK_PLL_AVS_DIV, 0xf, 4 + ClockMode);
}

static int cnc_clock_ddcset_clockmode(DDC_CLOCK_MODE ClockMode)
{
	static const unsigned int div[] = {10, 12, 14};
	if ((unsigned int)ClockMode >= ARRAY_SIZE(div)) return -EINVAL;
	CLOCK_TRY(cnc_clock_update(CLOCK_CLK_GEN_DIV, 0x1f << 16, 0));
	return cnc_clock_update(CLOCK_CLK_GEN_DIV, 0x1f << 16, div[ClockMode] << 16);
}

static int cnc_clock_cecset_clockmode(Cec_CLOCK_MODE ClockMode)
{
	static const unsigned int div[] = {3, 0xb3, 0xfe};
	if ((unsigned int)ClockMode >= ARRAY_SIZE(div)) return -EINVAL;
	return cnc_clock_update(CLOCK_CLK_GEN_DIV, 0xff, div[ClockMode]);
}

static int cnc_clock_audio_setclock_raw(AUDIO_CLOCK_MODE AudioClockMode)
{
	unsigned int freq, hpd, jitter;
	const AUDIO_PLL_CFG *cfg;
	int ret;
	if ((unsigned int)AudioClockMode >= ARRAY_SIZE(audio_pll_cfg)) return -EINVAL;
	cfg = &audio_pll_cfg[AudioClockMode];
	CLOCK_TRY(cnc_clock_read(CLOCK_AUD_FREQ, &freq));
	CLOCK_TRY(cnc_clock_read(CLOCK_AUD_HPD, &hpd));
	CLOCK_TRY(cnc_clock_read(CLOCK_AUD_JITTER, &jitter));
	if (freq == cfg->Freq && hpd == cfg->HPD && jitter == cfg->Jitter) {
		if (clock_audio_needs_gate) goto enable;
		return 0;
	}
	/* If the final gate access fails, matching PLL words on retry are not
	 * proof that its enable step succeeded. Keep that step pending.
	 */
	clock_audio_needs_gate = true;
	CLOCK_TRY(cnc_clock_write(CLOCK_AUD_FREQ, cfg->Freq));
	CLOCK_TRY(cnc_clock_write(CLOCK_AUD_HPD, cfg->HPD));
	CLOCK_TRY(cnc_clock_write(CLOCK_AUD_JITTER, cfg->Jitter));
	udelay(50);
enable:
	ret = cnc_clock_audio_clockena(_clock_enable);
	if (!ret) clock_audio_needs_gate = false;
	return ret;
}

static int cnc_clock_audio_setclock(AUDIO_CLOCK_MODE mode)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&clock_audio_program_lock, flags);
	ret = cnc_clock_audio_setclock_raw(mode);
	spin_unlock_irqrestore(&clock_audio_program_lock, flags);
	return ret;
}

static int cnc_clock_hdmiset_clockmode(DISP_CLOCK_MODE DispMode, TMDS_CLOCK_MODE ClockMode)
{
	unsigned int divider;
	if ((unsigned int)DispMode >= ARRAY_SIZE(disp_pll_cfg) ||
	    (ClockMode != _1x_disp_clk && ClockMode != _2x_disp_clk && ClockMode != _4x_disp_clk)) return -EINVAL;
	CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0xf << 12, 0));
	CLOCK_TRY(cnc_clock_update(CLOCK_PLL_CLK_EN, BIT(6), 0));
	switch (DispMode) {
	case _YUV_NTSC: case _YUV_PAL: case _YUV_480P: case _YUV_576P:
		divider = ClockMode == _1x_disp_clk ? 4 : ClockMode == _2x_disp_clk ? 2 : 1;
		break;
	case _YUV_720P_50Hz: case _YUV_720P_60Hz: case _YUV_1080I_50Hz:
	case _YUV_1080I_60Hz: case _YUV_1080P_24Hz: case _YUV_1080P_25Hz: case _YUV_1080P_30Hz:
		CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0xf << 12, 0));
		divider = 4;
		break;
	default:
		CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0xf << 12, 0));
		divider = 2;
	}
	CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0xf << 12, divider << 12));
	udelay(1);
	return cnc_clock_update(CLOCK_PLL_CLK_EN, BIT(6), BIT(6));
}

static int cnc_clock_display_check(unsigned int output, unsigned int mode,
				   unsigned int source)
{
	const DISP_PLL_CFG *cfg;

	if (output > 1 || mode >= ARRAY_SIZE(disp_pll_cfg) || source > 1)
		return -EINVAL;
	cfg = &disp_pll_cfg[mode];
	return (source == _sys_pll ? !cfg->tve_sys_divider :
		!cfg->tve_fb || !cfg->tve_m) ? -EINVAL : 0;
}

int cnc1800l_display_clock_check(unsigned int output, unsigned int mode)
{
	return cnc_clock_display_check(output, mode, output == _disp0 ? _tve_pll : _sys_pll);
}
EXPORT_SYMBOL_GPL(cnc1800l_display_clock_check);

static int cnc_clock_dispset_clockmoderaw(DISP_ID ID, DISP_CLOCK_MODE DispName, DISP_CLOCK_SOURCE ClockSource)
{
	const DISP_PLL_CFG *cfg;
	unsigned int disp, tve0 = 2, tve6 = 4, hdmi;

	CLOCK_TRY(cnc_clock_display_check(ID, DispName, ClockSource));
	cfg = &disp_pll_cfg[DispName];
	CLOCK_TRY(cnc_clock_dispclock_gating(ID));
	if (ClockSource == _sys_pll) {
		CLOCK_TRY(cnc_clock_dispsys_pllmode(_clock_sleep));
	} else {
		udelay(200);
		CLOCK_TRY(cnc_clock_disptve_pllmode(_clock_sleep));
	}
	CLOCK_TRY(cnc_clock_disp_reset(ID, _do_reset));
	if (ID == _disp0)
		CLOCK_TRY(cnc_clock_update(CLOCK_PLL_TVE_DIV, 0xffff, cfg->tve_m | (cfg->tve_fb << 8) | 0x8000));
	else
		CLOCK_TRY(cnc_clock_update(CLOCK_CLK_GEN_DIV, 0x1f00, cfg->tve_sys_divider << 8));
	udelay(500);
	CLOCK_TRY(ClockSource == _sys_pll ? cnc_clock_dispsys_pllmode(_clock_wake) : cnc_clock_disptve_pllmode(_clock_wake));
	switch (DispName) {
	case _YUV_NTSC: case _YUV_PAL:
		disp = hdmi = 4; break;
	case _YUV_480P: case _YUV_576P:
		disp = hdmi = 4; tve6 = 2; break;
	case _YUV_1080I_50Hz: case _YUV_1080I_60Hz: case _YUV_720P_50Hz:
	case _YUV_720P_60Hz: case _YUV_1080P_24Hz: case _YUV_1080P_25Hz:
	case _YUV_1080P_30Hz: case _YUV_1080I_50Hz_1250_Total:
		disp = hdmi = 4; break;
	default:
		disp = hdmi = 2;
	}
	if (ID == _disp0)
		CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0xffff, (hdmi << 12) | (disp << 8) | (tve6 << 4) | tve0));
	else
		CLOCK_TRY(cnc_clock_update(CLOCK_TVE_DIV_N, 0x0fff0000, (disp << 24) | (tve6 << 20) | (tve0 << 16)));
	CLOCK_TRY(cnc_clock_disp_reset(ID, _do_set));
	udelay(50);
	return cnc_clock_update(CLOCK_PLL_CLK_EN, ID ? 0x20 : 0x50, ID ? 0x20 : 0x50);
}

static int cnc_clock_dispset_clockmode0(DISP_ID ID, DISP_CLOCK_MODE DispName)
{
	return cnc_clock_dispset_clockmoderaw(ID, DispName, ID == _disp0 ? _tve_pll : _sys_pll);
}

static int cnc_clock_dispset_clockmode1(DISP_ID ID, DISP_CLOCK_MODE DispName)
{
	return cnc_clock_dispset_clockmoderaw(ID, DispName, ID == _disp0 ? _sys_pll : _tve_pll);
}

static int cnc_clock_dispset_clockmode2(DISP_ID ID, DISP_CLOCK_MODE DispName)
{
	return cnc_clock_dispset_clockmoderaw(ID, DispName, _tve_pll);
}

int cnc1800l_display_setclock(unsigned int output, unsigned int mode, bool hdmi)
{
	int ret = cnc1800l_display_clock_check(output, mode);

	if (ret)
		return ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispset_clockmode0(output, mode);
	if (!ret && hdmi)
		ret = cnc_clock_hdmiset_clockmode(mode, _1x_disp_clk);
	mutex_unlock(&clock_program_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(cnc1800l_display_setclock);

static int cnc_tve_enable(unsigned int output, bool enable, bool analog)
{
 int ret;

 if (analog) {
  ret = output ? cnc_clock_dispset_dac0mode(enable ? _clock_wake : _clock_sleep) :
                 cnc_clock_dispset_dac1mode(enable ? _clock_wake : _clock_sleep);
  if (ret) return ret;
 }
 if (output) return 0;
 ret = cnc_clock_tms_clockena(enable ? _clock_enable : _clock_disable);
 if (ret || !enable) return ret;
 mdelay(10);
 ret = cnc_clock_hdmi_reset(_do_reset);
 if (ret) return ret;
 mdelay(30);
 return cnc_clock_hdmi_reset(_do_set);
}

int cnc1800l_tve_enable(unsigned int output, bool enable, bool analog)
{
 int ret;

 if (output > 1) return -EINVAL;
 mutex_lock(&clock_program_lock);
 ret = cnc_tve_enable(output, enable, analog);
 mutex_unlock(&clock_program_lock);
 return ret;
}
EXPORT_SYMBOL_GPL(cnc1800l_tve_enable);

int cnc1800l_dac_power(unsigned int dac, bool enable)
{
 int ret;

 if (dac > 1) return -EINVAL;
 mutex_lock(&clock_program_lock);
 ret = dac ? cnc_clock_dispset_dac1mode(enable ? _clock_wake : _clock_sleep) :
             cnc_clock_dispset_dac0mode(enable ? _clock_wake : _clock_sleep);
 mutex_unlock(&clock_program_lock);
 return ret;
}
EXPORT_SYMBOL_GPL(cnc1800l_dac_power);

void clock_disp_reset(DISP_ID ID,CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_disp_reset(ID, ResetOrSet);
}

int clock_dispset_clockmode0(DISP_ID ID,DISP_CLOCK_MODE DispName)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispset_clockmode0(ID, DispName);
	mutex_unlock(&clock_program_lock);
	return ret;
}

int clock_dispset_clockmode1(DISP_ID ID,DISP_CLOCK_MODE DispName)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispset_clockmode1(ID, DispName);
	mutex_unlock(&clock_program_lock);
	return ret;
}

int clock_dispset_clockmode2(DISP_ID ID,DISP_CLOCK_MODE DispName)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispset_clockmode2(ID, DispName);
	mutex_unlock(&clock_program_lock);
	return ret;
}

void clock_disptve_pllmode(POWER_MODE PowerMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_disptve_pllmode(PowerMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

void clock_dispsys_pllmode(POWER_MODE PowerMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispsys_pllmode(PowerMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

int clock_dispset_clockmoderaw(DISP_ID ID,DISP_CLOCK_MODE DispName,DISP_CLOCK_SOURCE ClockSource)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_dispset_clockmoderaw(ID, DispName, ClockSource);
	mutex_unlock(&clock_program_lock);
	return ret;
}

void clock_dispset_dac0mode(POWER_MODE PowerMode)
{
	(void)cnc_clock_dispset_dac0mode(PowerMode);
}

void clock_dispset_dac1mode(POWER_MODE PowerMode)
{
	(void)cnc_clock_dispset_dac1mode(PowerMode);
}

void clock_hdmiset_clockmode(DISP_CLOCK_MODE DispMode,TMDS_CLOCK_MODE ClockMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_hdmiset_clockmode(DispMode, ClockMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

void clock_ddcset_clockmode(DDC_CLOCK_MODE ClockMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_ddcset_clockmode(ClockMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

void clock_cecset_clockmode(Cec_CLOCK_MODE ClockMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_cecset_clockmode(ClockMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

int cnc1800l_audio_setclock(unsigned int mode)
{
	return cnc_clock_audio_setclock(mode);
}
EXPORT_SYMBOL_GPL(cnc1800l_audio_setclock);

void clock_audio_setclock(AUDIO_CLOCK_MODE AudioClockMode)
{
	/* Preserve the historical void ABI, including atomic-context callers. */
	(void)cnc1800l_audio_setclock(AudioClockMode);
}

void clock_audio_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_audio_clockena(ClockEna);
}

void clock_xportInput_clocksel(int ClockSel)
{
	(void)cnc_clock_xportInput_clocksel(ClockSel);
}

void clock_video_setClock(VIDEO_CLOCK_MODE ClockMode)
{
	int ret;
	mutex_lock(&clock_program_lock);
	ret = cnc_clock_video_setClock(ClockMode);
	mutex_unlock(&clock_program_lock);
	/* Historical void ABI cannot report a failed step. */
	(void)ret;
}

void power_usb0phy_down(POWER_MODE PowerMode)
{
	(void)cnc_power_usb0phy_down(PowerMode);
}

void power_usb1phy_down(POWER_MODE PowerMode)
{
	(void)cnc_power_usb1phy_down(PowerMode);
}

void clock_xport_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_xport_down(PowerMode);
}

void clock_vib_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_vib_down(PowerMode);
}

void clock_aud_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_aud_down(PowerMode);
}

void clock_crypto_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_crypto_down(PowerMode);
}

void clock_graphics_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_graphics_down(PowerMode);
}

void clock_df_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_df_down(PowerMode);
}

void clock_videcode_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_videcode_down(PowerMode);
}

void clock_auddacif_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_auddacif_down(PowerMode);
}

void clock_audpll_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_audpll_down(PowerMode);
}

void clock_sd_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_sd_down(PowerMode);
}

void clock_tve1_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_tve1_down(PowerMode);
}

void clock_tve0_down(POWER_MODE PowerMode)
{
	(void)cnc_clock_tve0_down(PowerMode);
}

void power_audio_on(POWER_MODE PowerMode)
{
	(void)cnc_power_audio_on(PowerMode);
}

void clock_usb1phy_bypassenable(void)
{
	(void)cnc_clock_usb1phy_bypassenable();
}

void clock_usb1phy_bypassdisable(void)
{
	(void)cnc_clock_usb1phy_bypassdisable();
}

void clock_ddr_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_ddr_reset(ResetOrSet);
}

void clock_audio_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_audio_reset(ResetOrSet);
}

void clock_hdmi_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_hdmi_reset(ResetOrSet);
}

void clock_coda_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_coda_reset(ResetOrSet);
}

void clock_usbphy_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_usbphy_reset(ResetOrSet);
}

void clock_vib_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_vib_reset(ResetOrSet);
}

void clock_tve0_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_tve0_reset(ResetOrSet);
}

void clock_tve1_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_tve1_reset(ResetOrSet);
}

void clock_disp0_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_disp0_reset(ResetOrSet);
}

void clock_disp1_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_disp1_reset(ResetOrSet);
}

void clock_df_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_df_reset(ResetOrSet);
}

void clock_gfx_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_gfx_reset(ResetOrSet);
}

void clock_video_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_video_reset(ResetOrSet);
}

void clock_crypto_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_crypto_reset(ResetOrSet);
}

void clock_usb_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_usb_reset(ResetOrSet);
}

void clock_ether_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_ether_reset(ResetOrSet);
}

void clock_xport_reset(CLOCK_RESET ResetOrSet)
{
	(void)cnc_clock_xport_reset(ResetOrSet);
}

void clock_video_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_video_clockena(ClockEna);
}

void clock_vib_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_vib_clockena(ClockEna);
}

void clock_coda_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_coda_clockena(ClockEna);
}

void clock_gfx_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_gfx_clockena(ClockEna);
}

void clock_crypto_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_crypto_clockena(ClockEna);
}

void clock_tms_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_tms_clockena(ClockEna);
}

void clock_cec_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_cec_clockena(ClockEna);
}

void clock_df_clockena(CLOCK_ENA ClockEna)
{
	(void)cnc_clock_df_clockena(ClockEna);
}

unsigned int clock_read_fixme(unsigned int address)
{
	unsigned int value = 0;
	cnc_clock_read(address, &value);
	return value;
}

EXPORT_SYMBOL( clock_read_fixme);
EXPORT_SYMBOL( clock_disp_reset);
EXPORT_SYMBOL( clock_dispset_clockmode0);
EXPORT_SYMBOL( clock_dispset_clockmode1);
EXPORT_SYMBOL( clock_dispset_clockmode2);
EXPORT_SYMBOL( clock_disptve_pllmode);
EXPORT_SYMBOL( clock_dispsys_pllmode);
EXPORT_SYMBOL( clock_dispset_clockmoderaw);
EXPORT_SYMBOL( clock_dispset_dac0mode);
EXPORT_SYMBOL( clock_dispset_dac1mode);
EXPORT_SYMBOL( clock_hdmiset_clockmode);
EXPORT_SYMBOL( clock_ddcset_clockmode);
EXPORT_SYMBOL( clock_cecset_clockmode);
EXPORT_SYMBOL( clock_audio_setclock);
EXPORT_SYMBOL( clock_video_setClock);
EXPORT_SYMBOL( clock_xportInput_clocksel);
EXPORT_SYMBOL( power_usb0phy_down);
EXPORT_SYMBOL( power_usb1phy_down);
EXPORT_SYMBOL( clock_usb1phy_bypassenable);
EXPORT_SYMBOL( clock_usb1phy_bypassdisable);
EXPORT_SYMBOL( clock_ddr_reset);
EXPORT_SYMBOL( clock_audio_reset);
EXPORT_SYMBOL( clock_hdmi_reset);
EXPORT_SYMBOL( clock_coda_reset);
EXPORT_SYMBOL( clock_usbphy_reset);
EXPORT_SYMBOL( clock_vib_reset);
EXPORT_SYMBOL( clock_tve0_reset);
EXPORT_SYMBOL( clock_tve1_reset);
EXPORT_SYMBOL( clock_disp0_reset);
EXPORT_SYMBOL( clock_disp1_reset);
EXPORT_SYMBOL( clock_df_reset);
EXPORT_SYMBOL( clock_gfx_reset);
EXPORT_SYMBOL( clock_video_reset);
EXPORT_SYMBOL( clock_crypto_reset);
EXPORT_SYMBOL( clock_usb_reset);
EXPORT_SYMBOL( clock_ether_reset);
EXPORT_SYMBOL( clock_xport_reset);
EXPORT_SYMBOL( clock_audio_clockena);
EXPORT_SYMBOL( clock_video_clockena);
EXPORT_SYMBOL( clock_vib_clockena);
EXPORT_SYMBOL( clock_coda_clockena);
EXPORT_SYMBOL( clock_gfx_clockena);
EXPORT_SYMBOL( clock_crypto_clockena);
EXPORT_SYMBOL( power_audio_on);
EXPORT_SYMBOL( clock_cec_clockena);
EXPORT_SYMBOL( clock_tms_clockena);
EXPORT_SYMBOL( clock_df_clockena);

/* The diagnostic frontend is optional to the shared syscon lifetime. */
static int cnc_clock_backend_init(void)
{
	struct regmap *map;
	if (READ_ONCE(clock_regs)) return 0;
	map = syscon_regmap_lookup_by_compatible("celestial,cnc1800l-clock-syscon");
	if (IS_ERR(map)) return PTR_ERR(map);
	if (regmap_get_val_bytes(map) != 4) return -EINVAL;
	WRITE_ONCE(clock_regs, map);
	return 0;
}
postcore_initcall(cnc_clock_backend_init);

static int cs_pwr_open(struct inode *inode, struct file *file)
{
	return READ_ONCE(clock_ready) ? 0 : -ENODEV;
}
static int cs_pwr_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	int ret = -EINVAL;
	mutex_lock(&clock_frontend_lock);
	if (!clock_ready) { ret = -ENODEV; goto out; }
	if (arg > 1) goto out;
	switch (cmd) {
	case USB_POWER_DOWN: ret = cnc_power_usb0phy_down(arg); break;
	case XPORT_CLK_DOWN: ret = cnc_clock_xport_down(arg); break;
	case VIB_CLK_DOWN: ret = cnc_clock_vib_down(arg); break;
	case AUD_CLK_DOWN: ret = cnc_clock_aud_down(arg); break;
	case CRYPTO_CLK_DOWN: ret = cnc_clock_crypto_down(arg); break;
	case GRAPHICS_CLK_DOWN: ret = cnc_clock_graphics_down(arg); break;
	case DF_CLK_DOWN: ret = cnc_clock_df_down(arg); break;
	case VIDECOD_CLK_DOWN: ret = cnc_clock_videcode_down(arg); break;
	case AUDDACIF_CLK_DOWN: ret = cnc_clock_auddacif_down(arg); break;
	case SD_CLK_DOWN: ret = cnc_clock_sd_down(arg); break;
	case TVE1_CLK_DOWN: ret = cnc_clock_tve1_down(arg); break;
	case TVE0_CLK_DOWN: ret = cnc_clock_tve0_down(arg); break;
	case AUD_POWER_DOWN: ret = cnc_power_audio_on(arg); break;
	case VID_POWER_DOWN:
		ret = cnc_clock_dispset_dac0mode(arg);
		if (!ret) ret = cnc_clock_dispset_dac1mode(arg);
		break;
	case AUD_PLLCLK_DOWN: ret = cnc_clock_audpll_down(arg); break;
	case VDAC0_POWER_DOWN: ret = cnc_clock_dispset_dac0mode(arg); break;
	case VDAC1_POWER_DOWN: ret = cnc_clock_dispset_dac1mode(arg); break;
	}
out:
	mutex_unlock(&clock_frontend_lock);
	return ret;
}
CNC_IOCTL_WRAPPER(cs_pwr_ioctl);
static const struct file_operations pwr_fops = {
	.owner = THIS_MODULE, .open = cs_pwr_open, .unlocked_ioctl = cs_pwr_ioctl_unlocked,
};
static struct miscdevice pwr_miscdev = {
	.name = "cs_pwr", .minor = MISC_DYNAMIC_MINOR, .fops = &pwr_fops,
};

static const struct { const char *name; unsigned int args; } clock_commands[] = {
	[1] = {"clock_disp_reset", 2},
	[2] = {"clock_dispset_clockmode0", 2},
	[3] = {"clock_dispset_clockmode1", 2},
	[4] = {"clock_dispset_clockmode2", 2},
	[6] = {"clock_disptve_pllmode", 1},
	[7] = {"clock_dispsys_pllmode", 1},
	[8] = {"clock_dispset_dac0mode", 1},
	[9] = {"clock_dispset_dac1mode", 1},
	[10] = {"clock_hdmiset_clockmode", 2},
	[11] = {"clock_ddcset_clockmode", 1},
	[12] = {"clock_xportInput_clocksel", 1},
	[13] = {"clock_video_setClock", 1},
	[14] = {"clock_video_clockena", 1},
	[15] = {"clock_audio_clockena", 1},
	[16] = {"clock_audio_setclock", 1},
	[17] = {"clock_usb1phy_bypassenable", 0},
	[18] = {"clock_usb1phy_bypassdisable", 0},
	[19] = {"clock_ddr_reset", 1},
	[20] = {"clock_audio_reset", 1},
	[21] = {"clock_hdmi_reset", 1},
	[22] = {"clock_coda_reset", 1},
	[23] = {"clock_usbphy_reset", 1},
	[24] = {"clock_vib_reset", 1},
	[25] = {"clock_tve0_reset", 1},
	[26] = {"clock_tve1_reset", 1},
	[27] = {"clock_df_reset", 1},
	[31] = {"clock_crypto_reset", 1},
	[32] = {"clock_video_reset", 1},
	[33] = {"clock_gfx_reset", 1},
	[34] = {"clock_usb_reset", 1},
	[35] = {"clock_ether_reset", 1},
	[36] = {"clock_xport_reset", 1},
	[37] = {"clock_disp0_reset", 1},
	[38] = {"clock_disp1_reset", 1},
};
static int cnc_clock_command(unsigned int id, const unsigned int values[3])
{
	int ret = -EOPNOTSUPP;
	mutex_lock(&clock_program_lock);
	switch (id) {
	case 1: ret = cnc_clock_disp_reset(values[0], values[1]); break;
	case 2: ret = cnc_clock_dispset_clockmode0(values[0], values[1]); break;
	case 3: ret = cnc_clock_dispset_clockmode1(values[0], values[1]); break;
	case 4: ret = cnc_clock_dispset_clockmode2(values[0], values[1]); break;
	case 6: ret = cnc_clock_disptve_pllmode(values[0]); break;
	case 7: ret = cnc_clock_dispsys_pllmode(values[0]); break;
	case 8: ret = cnc_clock_dispset_dac0mode(values[0]); break;
	case 9: ret = cnc_clock_dispset_dac1mode(values[0]); break;
	case 10: ret = cnc_clock_hdmiset_clockmode(values[0], values[1]); break;
	case 11: ret = cnc_clock_ddcset_clockmode(values[0]); break;
	case 12: ret = cnc_clock_xportInput_clocksel(values[0]); break;
	case 13: ret = cnc_clock_video_setClock(values[0]); break;
	case 14: ret = cnc_clock_video_clockena(values[0]); break;
	case 15: ret = cnc_clock_audio_clockena(values[0]); break;
	case 16: ret = cnc_clock_audio_setclock(values[0]); break;
	case 17: ret = cnc_clock_usb1phy_bypassenable(); break;
	case 18: ret = cnc_clock_usb1phy_bypassdisable(); break;
	case 19: ret = cnc_clock_ddr_reset(values[0]); break;
	case 20: ret = cnc_clock_audio_reset(values[0]); break;
	case 21: ret = cnc_clock_hdmi_reset(values[0]); break;
	case 22: ret = cnc_clock_coda_reset(values[0]); break;
	case 23: ret = cnc_clock_usbphy_reset(values[0]); break;
	case 24: ret = cnc_clock_vib_reset(values[0]); break;
	case 25: ret = cnc_clock_tve0_reset(values[0]); break;
	case 26: ret = cnc_clock_tve1_reset(values[0]); break;
	case 27: ret = cnc_clock_df_reset(values[0]); break;
	case 31: ret = cnc_clock_crypto_reset(values[0]); break;
	case 32: ret = cnc_clock_video_reset(values[0]); break;
	case 33: ret = cnc_clock_gfx_reset(values[0]); break;
	case 34: ret = cnc_clock_usb_reset(values[0]); break;
	case 35: ret = cnc_clock_ether_reset(values[0]); break;
	case 36: ret = cnc_clock_xport_reset(values[0]); break;
	case 37: ret = cnc_clock_disp0_reset(values[0]); break;
	case 38: ret = cnc_clock_disp1_reset(values[0]); break;
	}
	mutex_unlock(&clock_program_lock);
	return ret;
}
static int power_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	char words[6][24], extra;
	unsigned int id, values[3] = {0};
	int n, ret = -EINVAL;

	if (!count) return -EINVAL;
	if (count > 255) return -E2BIG;
	if (memchr(buffer, '\0', count)) return -EINVAL;
	n = sscanf(buffer, "%23s %23s %23s %23s %23s %23s %c",
		words[0], words[1], words[2], words[3], words[4], words[5], &extra);
	mutex_lock(&clock_frontend_lock);
	if (!clock_ready) { ret = -ENODEV; goto out; }
	if (n == 2 && !strcmp(words[0], "clockctl") && !strcmp(words[1], "showfuns")) {
		for (id = 1; id < ARRAY_SIZE(clock_commands); id++)
			if (clock_commands[id].name) pr_info("%u: %s\n", id, clock_commands[id].name);
		ret = 0;
	} else if (n >= 3 && n <= 6 && !strcmp(words[0], "clockctl") && !strcmp(words[1], "run")) {
		if (kstrtouint(words[2], 10, &id) || id >= ARRAY_SIZE(clock_commands)) goto out;
		if (!clock_commands[id].name) { ret = -EOPNOTSUPP; goto out; }
		if (n != 3 + clock_commands[id].args) goto out;
		for (unsigned int i = 0; i < clock_commands[id].args; i++)
			if (kstrtouint(words[3+i], 0, &values[i])) goto out;
		ret = cnc_clock_command(id, values);
	} else if (n == 2 && (!strcmp(words[1], "up") || !strcmp(words[1], "down"))) {
		unsigned int on = !strcmp(words[1], "up");
		if (!strcmp(words[0], "usb0")) ret = cnc_power_usb0phy_down(on);
		else if (!strcmp(words[0], "usb1")) ret = cnc_power_usb1phy_down(on);
		else if (!strcmp(words[0], "dac0")) ret = cnc_clock_dispset_dac0mode(on);
		else if (!strcmp(words[0], "dac1")) ret = cnc_clock_dispset_dac1mode(on);
	}
out:
	mutex_unlock(&clock_frontend_lock);
	return ret ? ret : (int)count;
}

static void cnc_clock_frontend_release(void)
{
	mutex_lock(&clock_frontend_lock);
	WRITE_ONCE(clock_ready, false);
	mutex_unlock(&clock_frontend_lock);
	if (power_proc_entry) { cnc_proc_remove("powerctl", NULL); power_proc_entry = NULL; }
	if (clock_misc_registered) { misc_deregister(&pwr_miscdev); clock_misc_registered = false; }
	/* The syscon map also belongs to native USB/SDIO/security users. */
}
static int __init cnc1800l_clock_init(void)
{
	int ret = cnc_clock_backend_init();
	if (ret) return ret;
	ret = misc_register(&pwr_miscdev);
	if (ret) return ret;
	clock_misc_registered = true;
	power_proc_entry = cnc_proc_create("powerctl", 0644, NULL, NULL, power_proc_write, NULL);
	if (!power_proc_entry) { ret = -ENOMEM; goto fail; }
	WRITE_ONCE(clock_ready, true);
	return 0;
fail:
	cnc_clock_frontend_release();
	return ret;
}
static void __exit cnc1800l_clock_exit(void) { cnc_clock_frontend_release(); }
module_init(cnc1800l_clock_init);
module_exit(cnc1800l_clock_exit);
MODULE_AUTHOR("Cavium Celestial SDK team");
MODULE_DESCRIPTION("CNC1800L clock and power compatibility controls");
MODULE_LICENSE("GPL");
