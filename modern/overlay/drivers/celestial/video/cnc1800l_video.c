/****************************************************************************
  * Copyright (C) 2008-2010 Celestial Semiconductor Inc.
  * All rights reserved
  *
  * [RELEASE HISTORY]                           
  * VERSION  DATE       AUTHOR                  DESCRIPTION
  * 0.1      10-03-30       Jia Ma           		Original
  ****************************************************************************
*/

#include <linux/device.h>
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/proc_fs.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/cnc1800l-video.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/unaligned.h>
#include <asm/io.h>
#include <asm/uaccess.h>

#include <mach/cnc1800l_power_clk.h>
#include "../xport/xport_drv1800.h"
#include "video_reg_def_cnc1800l.h"
#include "cnc1800l_video.h"

#ifdef CONFIG_CELESTIAL_VIDEO_DEBUG
#define DEBUG_PRINTF  printk
#else
#define DEBUG_PRINTF(fmt,args...)
#endif

//#define DRV_VIDEO_DEBUG

union video_flags {
	struct {
		unsigned int stillpicture_flag:1;
		unsigned int timecode_irq:1;
		unsigned int timecode_status:1;
		unsigned int decodeerror_irq:1;
		unsigned int decodeerror_status:1;
		unsigned int aspectratio_irq:1;
		unsigned int aspectratio_status:1;
		unsigned int pscancrop_irq:1;
		unsigned int pscancrop_status:1;
		unsigned int sync_irq:1;
		unsigned int sync_status:1;
		unsigned int sync_irq2:1;
		unsigned int underflow_report_irq:1;
		unsigned int underflow_report_status:1;
		unsigned int formatchange_report_irq:1;
		unsigned int formatchange_report_status:1;
		unsigned int srcformatchange_report_irq:1;
		unsigned int srcformatchange_report_status:1;
		unsigned int decode_finished_irq:1;
		unsigned int decode_finished_status:1;
		unsigned int reserved:12;
	} bits;

	unsigned int val;
};
static union video_flags vid_flags;

typedef enum _UART_ID_
{
	_uart_0 	=0,
	_uart_1		=1,
	_uart_2		=2,
	_uart_audio	=3,
	_uart_video	=4,
}UART_ID;
extern int pinmux_enable_uart(UART_ID UART);

extern void clock_coda_reset(CLOCK_RESET ResetOrSet);

typedef enum _I2C_ID_
{
	_i2c_0      =0,
	_i2c_1      =1,
}I2C_ID;
extern int pinmux_enable_i2c(I2C_ID I2C);
extern int pinmux_enable_vib(void);

static volatile unsigned int *vidmcu_base = NULL;
static volatile unsigned int *csm_video_base = NULL;
static volatile unsigned int *vidint_base = NULL;

#define video_write(v,a) do { writel((v), csm_video_base + (a)); udelay(10); } while (0)
#define video_read(a) readl(csm_video_base + (a))

static struct platform_device *video_pdev;
static const struct firmware* video_data_fw=(struct firmware*)NULL;
static const struct firmware* video_text_fw=(struct firmware*)NULL;
static const struct firmware* video_coda_fw=(struct firmware*)NULL;

static unsigned int process_num;
static DEFINE_MUTEX(video_lifecycle_lock);
static DEFINE_MUTEX(video_registration_lock);
static bool video_ready;

DEFINE_SPINLOCK(csm_video_lock);
DEFINE_SPINLOCK(notify_lock);
DECLARE_WAIT_QUEUE_HEAD(notify_queue);

_HOST_FW_IF_t *host2videofw_if = NULL;
EXPORT_SYMBOL(host2videofw_if);

static int __csm_video_release_firmware(void);
static int __video_init(int load_coda_flag);
static int __kernel_load_firmware(int load_coda_flag);
static int cnc_video_reload_firmware(void);

/* A successful transaction pins every register/host mapping until end.
 * Display lock order: feeder control -> video lifecycle -> shared clocks.
 * IRQ callbacks never acquire this sleeping lock; free_irq drains them before
 * any mapping is withdrawn. No lock may be held across proc_remove rundown.
 */
int cnc1800l_video_transaction_begin(void)
{
	mutex_lock(&video_lifecycle_lock);
	if (!video_ready) {
		mutex_unlock(&video_lifecycle_lock);
		return -ENODEV;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(cnc1800l_video_transaction_begin);

void cnc1800l_video_transaction_end(void)
{
	mutex_unlock(&video_lifecycle_lock);
}
EXPORT_SYMBOL_GPL(cnc1800l_video_transaction_end);

unsigned int  __video_write(unsigned int val, unsigned int addr)
{
	lockdep_assert_held(&video_lifecycle_lock);
	video_write(val,addr);
	return video_read(addr);
}

unsigned int __video_read(unsigned int addr)
{
	lockdep_assert_held(&video_lifecycle_lock);
	return video_read(addr);
}

EXPORT_SYMBOL(__video_write);
EXPORT_SYMBOL(__video_read);

static int fix_bug_av_sync = 0;

/* Serialize notification readers/setters while usercopy can fault. IRQ and
 * poll only hold notify_lock, and never wait for this sleeping mutex.
 */
static DEFINE_MUTEX(video_notify_user_lock);

static unsigned int cnc_video_pending_notify(void)
{
	lockdep_assert_held(&notify_lock);
	return (vid_flags.bits.timecode_irq ? VIDEO_NOTIFY_TYPE_TIMECODE : 0) |
		(vid_flags.bits.decodeerror_irq ? VIDEO_NOTIFY_TYPE_DECODERERROR : 0) |
		(vid_flags.bits.aspectratio_irq ? VIDEO_NOTIFY_TYPE_ASPECTRATIO : 0) |
		(vid_flags.bits.pscancrop_irq ? VIDEO_NOTIFY_TYPE_PANSCANCROP : 0) |
		((vid_flags.bits.sync_irq2 || fix_bug_av_sync) ? VIDEO_NOTIFY_TYPE_SYNC1 : 0) |
		(vid_flags.bits.sync_irq ? VIDEO_NOTIFY_TYPE_SYNC2 : 0) |
		(vid_flags.bits.underflow_report_irq ? VIDEO_NOTIFY_TYPE_UNDERFLOW : 0) |
		(vid_flags.bits.formatchange_report_irq ? VIDEO_NOTIFY_TYPE_FORMATCHANGE : 0) |
		(vid_flags.bits.srcformatchange_report_irq ? VIDEO_NOTIFY_TYPE_SRC_FORMATCHANGE : 0) |
		(vid_flags.bits.decode_finished_irq ? VIDEO_NOTIFY_TYPE_DECODE_FINISHED : 0);
}

static int cnc_video_put_u32(unsigned long argument, u32 value)
{
	return put_user(value, (u32 __user *)argument);
}

static int csm_video_ioctl_active(struct inode *inode, struct file *file,unsigned int cmd, unsigned long arg)
{
	unsigned long flags;

	switch (cmd){
		case CSVID_IOC_GET_VIDEO_NUM:
			return cnc_video_put_u32(arg, VIDEO_NUM);
		case CSVID_IOC_GET_VIDEO_CPB_ADDR:
			return cnc_video_put_u32(arg, VIDEO_CPB_REGION);
		case CSVID_IOC_GET_VIDEO_CPB_SIZE:
			return cnc_video_put_u32(arg, VIDEO_CPB_SIZE);
		case CSVID_IOC_GET_VIDEO_CPB_DIR_ADDR:
			return cnc_video_put_u32(arg, VIDEO_CPB_DIR_REGION);
		case CSVID_IOC_GET_VIDEO_CPB_DIR_SIZE:
			return cnc_video_put_u32(arg, VIDEO_CPB_DIR_SIZE);
		case CSVID_IOC_GET_VIDEO_HOST_IF_ADDR:
			return cnc_video_put_u32(arg, VIDEO_HOST_IF_REGION);
		case CSVID_IOC_GET_VIDEO_HOST_IF_SIZE:
			return cnc_video_put_u32(arg, VIDEO_HOST_IF_SIZE);
		case CSVID_IOC_GET_VIDEO_REG_ADDR:
			return cnc_video_put_u32(arg, CSM_VIDEO_REG_BASE);
		case CSVID_IOC_GET_VIDEO_REG_SIZE:
			return cnc_video_put_u32(arg, CSM_VIDEO_REG_SIZE);
		case CSVID_IOC_GET_XPORT_VIDEO:
			return cnc_video_put_u32(arg, MIPS_EXTERNAL_BASE_ADDR);
		case CSVID_IOC_GET_VIDEO_UD_ADDR:
			return cnc_video_put_u32(arg, VIDEO_USER_DATA_REGION);
		case CSVID_IOC_GET_VIDEO_UD_SIZE:
			return cnc_video_put_u32(arg, VIDEO_USER_DATA_SIZE);

		case CSVID_IOC_SET_VIDEO_START:
//			printk("mips start\n");
			video_write(VIDEO_MCU_REGION >> 3, MIPS_RESET_OFFSET);
			break;

		case CSVID_IOC_GET_NOTIFY_TYPE:
		{
			#ifdef DRV_VIDEO_TESTCTL
			printk("\n--CSVID_IOC_GET_NOTIFY_TYPE--\n");
			#endif
			union video_flags previous, pending_mask = { .bits = {
				.timecode_irq = 1, .decodeerror_irq = 1, .aspectratio_irq = 1,
				.pscancrop_irq = 1, .sync_irq = 1, .sync_irq2 = 1,
				.underflow_report_irq = 1, .formatchange_report_irq = 1,
				.srcformatchange_report_irq = 1, .decode_finished_irq = 1,
			} };
			int tempval, previous_sync, ret;

			if (mutex_lock_interruptible(&video_notify_user_lock))
				return -ERESTARTSYS;
                     spin_lock_irqsave(&notify_lock, flags);
			previous = vid_flags;
			previous_sync = fix_bug_av_sync;
			tempval = cnc_video_pending_notify();
			if (vid_flags.bits.timecode_irq) {
				vid_flags.bits.timecode_status = 0;
                            vid_flags.bits.timecode_irq = 0;
			}
			if (vid_flags.bits.decodeerror_irq) {
				vid_flags.bits.decodeerror_status = 1;
                            vid_flags.bits.decodeerror_irq = 0;
			}
                     if (vid_flags.bits.aspectratio_irq) {
				vid_flags.bits.aspectratio_status = 1;
                            vid_flags.bits.aspectratio_irq = 0;
			}
                     if (vid_flags.bits.pscancrop_irq) {
				vid_flags.bits.pscancrop_status = 1;
                            vid_flags.bits.pscancrop_irq = 0;
			}
			if ((vid_flags.bits.sync_irq2 == 1)||(fix_bug_av_sync)) {
				vid_flags.bits.sync_status = 1;
                            vid_flags.bits.sync_irq2 = 0;
				if(fix_bug_av_sync)
					fix_bug_av_sync = 0;
			}
			if(vid_flags.bits.sync_irq == 1){
				vid_flags.bits.sync_status = 1;
                            vid_flags.bits.sync_irq = 0;
			}
			if (vid_flags.bits.underflow_report_irq) {
				vid_flags.bits.underflow_report_status = 1;
				vid_flags.bits.underflow_report_irq = 0;
			}

			if (vid_flags.bits.formatchange_report_irq) {
				vid_flags.bits.formatchange_report_status = 1;
				vid_flags.bits.formatchange_report_irq = 0;
			}

			if (vid_flags.bits.srcformatchange_report_irq) {
				vid_flags.bits.srcformatchange_report_status = 1;
				vid_flags.bits.srcformatchange_report_irq = 0;
			}

			if (vid_flags.bits.decode_finished_irq) {
				vid_flags.bits.decode_finished_status = 1;
				vid_flags.bits.decode_finished_irq = 0;
			}

			spin_unlock_irqrestore(&notify_lock, flags);
			ret = cnc_video_put_u32(arg, tempval);
			if (ret) {
				spin_lock_irqsave(&notify_lock, flags);
				/* Restore the consumed events and their one-shot enable
				 * state without discarding IRQs arriving during usercopy.
				 * Other userspace GET/SET operations hold the same mutex.
				 */
				vid_flags.val = (previous.val & ~pending_mask.val) |
					((vid_flags.val | previous.val) & pending_mask.val);
				fix_bug_av_sync |= previous_sync;
				spin_unlock_irqrestore(&notify_lock, flags);
				wake_up_all(&notify_queue);
			}
			mutex_unlock(&video_notify_user_lock);
			return ret;
		}

		case CSVID_IOC_SET_NOTIFY_TYPE:
		{
			int type_val = 0;
			int enable_bit = 0;
#ifdef DRV_VIDEO_DEBUG
			printk("CSVID_IOC_SET_NOTIFY_TYPE!\n");
#endif		
			if (mutex_lock_interruptible(&video_notify_user_lock))
				return -ERESTARTSYS;
			spin_lock_irqsave(&notify_lock, flags);

			type_val = arg&(~VIDEO_NOTIFY_TYPE_ENABLE);
			enable_bit = arg>>31;
#ifdef DRV_VIDEO_DEBUG
			printk("type_val = 0x%x, enable_bit = %d\n",type_val,enable_bit);
#endif
			switch(type_val){
				case VIDEO_NOTIFY_TYPE_TIMECODE:
					vid_flags.bits.timecode_status = enable_bit;
        				break;

				case VIDEO_NOTIFY_TYPE_DECODERERROR:
					vid_flags.bits.decodeerror_status = enable_bit;
					break;

				case VIDEO_NOTIFY_TYPE_ASPECTRATIO:
					vid_flags.bits.aspectratio_status = enable_bit;
					vid_flags.bits.aspectratio_irq = 0;
			//		printk();
					break;

				case VIDEO_NOTIFY_TYPE_PANSCANCROP:
					vid_flags.bits.pscancrop_status = enable_bit;
					vid_flags.bits.pscancrop_irq = 0;
					break;

				case VIDEO_NOTIFY_TYPE_SYNC1:
					vid_flags.bits.sync_status = enable_bit;
					vid_flags.bits.sync_irq = 0;
		  			vid_flags.bits.sync_irq2 = 0;
					break;

				case VIDEO_NOTIFY_TYPE_SYNC2:
					break;

				case VIDEO_NOTIFY_TYPE_UNDERFLOW:
					vid_flags.bits.underflow_report_status = enable_bit;
					break;

				case VIDEO_NOTIFY_TYPE_FORMATCHANGE:
					vid_flags.bits.formatchange_report_status = enable_bit;
					vid_flags.bits.formatchange_report_irq = 0;
					break;

				case VIDEO_NOTIFY_TYPE_SRC_FORMATCHANGE:
					vid_flags.bits.srcformatchange_report_status = enable_bit;
					vid_flags.bits.srcformatchange_report_irq = 0;
					break;

				case VIDEO_NOTIFY_TYPE_DECODE_FINISHED:
					vid_flags.bits.decode_finished_status = enable_bit;
					vid_flags.bits.decode_finished_irq = 0;
					printk("Set VIDEO_NOTIFY_TYPE_DECODE_FINISHED!\n");
					break;
			}
			
			spin_unlock_irqrestore(&notify_lock, flags);
			mutex_unlock(&video_notify_user_lock);
			break;
		}

		case CSVID_IOC_SET_VIB_PINMUX:
		{
			int ret;

			if (arg > 1)
				return -EINVAL;
			if(arg == 1){
				ret = pinmux_enable_i2c(_i2c_0);
				if (ret)
					return ret;
				ret = pinmux_enable_vib();
				if (ret)
					return ret;
			}
			else{
				/* need do something here. */
			}

			clock_vib_reset(0);
			udelay(10);
			clock_vib_reset(1);
			break;
		}

		case CSVID_IOC_RELOAD_FIRMWARE:
			return cnc_video_reload_firmware();

		default:
			return -EINVAL; 
	}

	return 0;
}

static int csm_video_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	int ret;

	/* Reload owns the same lifecycle lock, including readiness admission. */
	if (cmd == CSVID_IOC_RELOAD_FIRMWARE)
		return cnc_video_reload_firmware();
	if (mutex_lock_interruptible(&video_lifecycle_lock))
		return -ERESTARTSYS;
	ret = video_ready ? csm_video_ioctl_active(inode, file, cmd, arg) : -ENODEV;
	mutex_unlock(&video_lifecycle_lock);
	return ret;
}

static int csm_video_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	char operation[16] = {}, word[24] = {}, extra;
	u32 offset;
	int ret = -EINVAL;

	mutex_lock(&video_lifecycle_lock);
	if (!video_ready) { ret = -ENODEV; goto out; }
	if (!count || count > 127 || memchr(buffer, '\0', count))
		goto out;
	if (sscanf(buffer, "%15s %23s %c", operation, word, &extra) != 2 ||
	    strcmp(operation, "rl") || kstrtou32(word, 16, &offset) ||
	    offset >= CSM_VIDEO_REG_SIZE / sizeof(u32))
		goto out;
	/* Keep the SDK word-offset convention inside the owned aperture. */
	pr_info("video[0x%x] = 0x%x\n", offset, video_read(offset));
	ret = count;
out:
	mutex_unlock(&video_lifecycle_lock);
	return ret;
}

static int cnc_video_check_firmware(const struct firmware *text,
		const struct firmware *data, const struct firmware *coda, bool need_coda)
{
	if (!text || !data || (need_coda && !coda))
		return -ENODATA;
	if (text->size < INST_OUT_MEM_SIZE || text->size > VIDEO_MCU_SIZE ||
	    text->size % sizeof(u32) || !data->size || data->size > MIPS_DSRAM_MEM_SIZE ||
	    data->size % sizeof(u32) || (need_coda && (!coda->size || coda->size > BIT_CODE_SIZE)))
		return -EINVAL;
	return 0;
}

static void cnc_video_free_firmware(void)
{
	release_firmware(video_text_fw);
	release_firmware(video_data_fw);
	release_firmware(video_coda_fw);
	video_text_fw = NULL;
	video_data_fw = NULL;
	video_coda_fw = NULL;
}

static int __video_firmware_to_mips(int load_coda_flag)
{
	u8 __iomem *mcu = (u8 __iomem *)vidmcu_base;
	u8 __iomem *isram = (u8 __iomem *)(csm_video_base + MIPS_ISRAM_OFFSET);
	u8 __iomem *dsram = (u8 __iomem *)(csm_video_base + MIPS_DSRAM_OFFSET);
	size_t offset, bytes;
	int ret;

	ret = cnc_video_check_firmware(video_text_fw, video_data_fw, video_coda_fw, load_coda_flag);
	if (ret)
		return ret;

	/* Preserve the SDK split: skip the first 1 KiB for instruction DDR,
	 * copy up to 9 KiB to ISRAM, and append four zero words to the DDR tail.
	 */
	memset_io(mcu, 0, VIDEO_MCU_SIZE);
	for (offset = INST_OUT_MEM_SIZE; offset < video_text_fw->size; offset += sizeof(u32))
		writel(get_unaligned_le32(video_text_fw->data + offset),
			mcu + offset - INST_OUT_MEM_SIZE);
	memset_io(mcu + video_text_fw->size - INST_OUT_MEM_SIZE, 0, 4 * sizeof(u32));

	memset_io(isram, 0, MIPS_ISRAM_MEM_SIZE);
	bytes = min_t(size_t, video_text_fw->size, MIPS_ISRAM_MEM_SIZE);
	for (offset = 0; offset < bytes; offset += sizeof(u32))
		writel(get_unaligned_le32(video_text_fw->data + offset), isram + offset);
	memset_io(dsram, 0, MIPS_DSRAM_MEM_SIZE);
	for (offset = 0; offset < video_data_fw->size; offset += sizeof(u32))
		writel(get_unaligned_le32(video_data_fw->data + offset), dsram + offset);

	if (load_coda_flag)
		memcpy_toio(vidmcu_base + VIDEO_CODA_OFFSET, video_coda_fw->data, video_coda_fw->size);
	return 0;
}

static int __video_init(int load_coda_flag)
{
	int ret;

	ret = cnc_video_check_firmware(video_text_fw, video_data_fw, video_coda_fw, load_coda_flag);
	if (ret)
		return ret;
	clock_video_clockena(_clock_enable);
	clock_vib_clockena(_clock_enable);
	video_write(0, MIPS_STATUS_REG);
	video_write(0xffffffff, MIPS_RESET_OFFSET);
	udelay(5);
	/* Starting the MCU remains owned by the SDK userspace start ioctl. */
	return __video_firmware_to_mips(load_coda_flag);
}

static int __kernel_load_firmware(int load_coda_flag)
{
	const struct firmware *text = video_text_fw, *data = video_data_fw, *coda = video_coda_fw;
	int ret;

	if (!text) {
		ret = request_firmware(&text, "video_fw_text.bin", &video_pdev->dev);
		if (ret)
			goto failed;
	}
	if (!data) {
		ret = request_firmware(&data, "video_fw_data.bin", &video_pdev->dev);
		if (ret)
			goto failed;
	}
	if (load_coda_flag && !coda) {
		ret = request_firmware(&coda, "video_fw_coda.bin", &video_pdev->dev);
		if (ret)
			goto failed;
	}
	ret = cnc_video_check_firmware(text, data, coda, load_coda_flag);
	if (ret)
		goto failed;
	/* Publish the complete requested set only after every load/check passes. */
	video_text_fw = text;
	video_data_fw = data;
	video_coda_fw = coda;
	return 0;
failed:
	if (text != video_text_fw)
		release_firmware(text);
	if (data != video_data_fw)
		release_firmware(data);
	if (coda != video_coda_fw)
		release_firmware(coda);
	return ret;
}

static int csm_video_open(struct inode *inode, struct file *file)
{
	int ret = 0;

	mutex_lock(&video_lifecycle_lock);
	if (!video_ready) { ret = -ENODEV; goto out; }
	if (process_num == UINT_MAX) {
		ret = -EMFILE;
		goto out;
	}
	if (!process_num) {
		ret = __kernel_load_firmware(1);
		if (ret)
			goto out;
		memset_io(vidmcu_base, 0xff, VIDEO_STUFF_SIZE);
		memset_io((void __iomem *)host2videofw_if, 0, sizeof(*host2videofw_if));
		writel(0, (void __iomem *)&host2videofw_if->channel_num);
		writel(VIDEO_CODA_REGION, (void __iomem *)&host2videofw_if->coda_bit_code_addr);
		writel(VIDEO_DPB_REGION, (void __iomem *)&host2videofw_if->dpb_region);
		writel(VIDEO_DPB_SIZE, (void __iomem *)&host2videofw_if->dpb_size);
		ret = __video_init(1);
		if (ret) {
			cnc_video_free_firmware();
			goto out;
		}
	}
	/* A VFS file owns one use; duplicated descriptors share that file. */
	process_num++;
out:
	mutex_unlock(&video_lifecycle_lock);
	return ret;
}

static int cnc_video_reload_firmware(void)
{
	int ret;

	mutex_lock(&video_lifecycle_lock);
	if (!video_ready) { ret = -ENODEV; goto out; }
	if (!process_num) {
		ret = -ENODEV;
		goto out;
	}
	ret = __kernel_load_firmware(0);
	if (ret)
		goto out;
	ret = __video_init(0);
	if (ret)
		goto out;
	video_write(0, HOST_DPB_STATUS);
	video_write(0, MIPS_DPB_STATUS);
	video_write(VIDEO_MCU_REGION >> 3, MIPS_RESET_OFFSET);
out:
	mutex_unlock(&video_lifecycle_lock);
	return ret;
}

static int __csm_video_release_firmware(void)
{
	int i = 0, ch = 0;
	unsigned int cmd = 0;
	unsigned int reg = 0;

	printk("CSM VIDEO has been released\n");

#if 1
	/* stop video */
	for (ch = 0; ch < MAX_CHANNEL_NUM; ch++){
		printk("channel %d \n", ch);
		if (host2videofw_if->channel_num & (1 << ch)){ // current channel enable, send stop cmd 
			i = 0;
			while (video_read(HOST_CMD_REG) >> 31){ // wait last cmd ack
				i++;
				udelay(100);

				if(1000 == i)
					break;
			}

			i = 0;
			cmd = (ch << 24) | 2; // 2: send stop cmd
			video_write(cmd|0x80000000, HOST_CMD_REG);

			do{
				if((video_read(HOST_CMD_REG) >> 31) == 0x0)
					break;

				udelay(100);
				i++;

				//printk("CSM VIDEO release failed %d!\n", i);

				if (1000 == i)
					break; 
			}while(1);

			printk("CSM VIDEO %d release success!\n", ch);
		}
	}

	// close interrupt
	reg = readl(vidint_base + VID_RISC_ENA);
	//    printk("HOST_INT_ENABLE = 0x%08x\n", reg);
	reg |= (1 << 31);
	writel(reg, vidint_base + VID_RISC_ENA);
	//    printk("HOST_INT_ENABLE = 0x%08x\n", reg);
	writel(BIT(31), vidint_base + VID_RISC_INT);

	i = 0;
	do{
		reg = readl(vidint_base + VID_RISC_INT);
		//        printk("HOST_INT_FORCE = 0x%08x\n", reg);
		if(video_read(0x3d) == 0x1004e)
			break;

		i++;	
		if(1000 == i)
			break;

		udelay(100);

	}while (1);
#endif

	/* reset mcu */
	video_write(0xffffffff, MIPS_RESET_OFFSET);

	cnc_video_free_firmware();

	// coda reset
	printk("start code clock reset!\n");
//	clock_coda_reset(_do_reset);
//	mdelay(3);
	printk("reset code step 1 done\n");
//	clock_coda_reset(_do_set);
	printk("reset step 2 done\n");

	//video_write(0xf, 0x15C>>2);//video clock disable
//	clock_video_clockena(_clock_disable);
//	clock_vib_clockena(_clock_disable);
//	clock_coda_clockena(_clock_disable);

	return 0;
}

static int csm_video_release(struct inode *inode, struct file *file)
{
	int ret = 0;

	mutex_lock(&video_lifecycle_lock);
	if (!process_num)
		ret = -EINVAL;
	else if (!--process_num && video_ready)
		ret = __csm_video_release_firmware();
	mutex_unlock(&video_lifecycle_lock);
	return ret;
}

static unsigned int csm_video_poll(struct file *filp, poll_table *wait)
{
	unsigned long flags;
	unsigned int mask;

	poll_wait(filp, &notify_queue, wait);
	spin_lock_irqsave(&notify_lock, flags);
	mask = !READ_ONCE(video_ready) ? POLLERR | POLLHUP :
		cnc_video_pending_notify() ? POLLIN | POLLWRNORM : 0;
	spin_unlock_irqrestore(&notify_lock, flags);
	return mask;
}

static struct class *csm_video_class;
static struct proc_dir_entry *csm_video_proc_entry = NULL;
CNC_IOCTL_WRAPPER(csm_video_ioctl);

static struct file_operations csm_video_fops = {
	.owner	= THIS_MODULE,
	.open	=  csm_video_open,
	.release	= csm_video_release,
	.unlocked_ioctl = csm_video_ioctl_unlocked,
	.poll		= csm_video_poll,
};

#define VID_INT_CMDACCEPT       0x1
#define VID_INT_NEWVIDEOFORMAT       0x2
#define VID_INT_NEWASPECTRATIO       0x4
#define VID_INT_STARTSENDCMDTODF       0x8
#define VID_INT_NEWTIMECODE       0x10
#define VID_INT_FINDUSERDATA       0x20
#define VID_INT_ADDFRMTOSWFIFO       0x40
#define VID_INT_FINDDECODERERROR       0x80
#define VID_INT_DPB_SIZE_SCANTY	0x100
#define VID_INT_M2VDRESET       0x200
#define VID_INT_VIBERROR       0x400
#define VID_INT_UD_EXCEED	0x800
#define VID_INT_DF0       0x1000
#define VID_INT_DF1       0x2000
#define VID_INT_SRCFORMAT	0x4000
#define VID_INT_UNDERFLOW      0x8000
#define VID_INT_YUVADDRALLOCATED      0x10000
#define VID_INT_FILEPLAYERROR      0x20000
#define VID_INT_CODA_RESET	   0x80000
#define VID_INT_DECODE_FINISH      0x100000

irqreturn_t csm_vid_irq(int irq, void *dev_id)
{
	unsigned long flag;
	unsigned int irq_reg = 0;
	unsigned int temp_val = 0;
	unsigned int channel_id = 0;

#ifdef DRV_VIDEO_DEBUG
		printk("csm_vid_irq!\n");
#endif
	irq_reg = video_read(VID_INT_TYPE_REG);
#ifdef DRV_VIDEO_DEBUG
		printk("irq_reg = 0x%x\n",irq_reg);
#endif
	channel_id = irq_reg>>28;

        if(irq_reg&VID_INT_CMDACCEPT){
#ifdef DRV_VIDEO_DEBUG
		printk("command accept!\n");
#endif
        }

	if(irq_reg&VID_INT_NEWVIDEOFORMAT){
#ifdef DRV_VIDEO_DEBUG
		printk("new video format!\n");
#endif
		spin_lock_irqsave(&notify_lock,flag);
		if(vid_flags.bits.formatchange_report_status){
			vid_flags.bits.formatchange_report_irq = 1;
			wake_up(&notify_queue);
		}
#ifdef DRV_VIDEO_DEBUG
		if (READ_ONCE(host2videofw_if) && channel_id < MAX_CHANNEL_NUM)
			printk("vid_dint_format = 0x%x(stc = 0x%08x)\n",host2videofw_if->video_channel_para[channel_id].vid_dint_format, video_read(VID_STC0));
#endif
		spin_unlock_irqrestore(&notify_lock,flag);
       }

	if(irq_reg&VID_INT_NEWASPECTRATIO){
#ifdef DRV_VIDEO_DEBUG
		printk("new aspect ratio!\n");
#endif
                spin_lock_irqsave(&notify_lock,flag);
                if((vid_flags.bits.aspectratio_status)||(vid_flags.bits.pscancrop_status)){
                    if(vid_flags.bits.aspectratio_status)vid_flags.bits.aspectratio_irq = 1;
                    if(vid_flags.bits.pscancrop_status)vid_flags.bits.pscancrop_irq = 1;
		    wake_up(&notify_queue);
                }
#ifdef DRV_VIDEO_DEBUG
		if (READ_ONCE(host2videofw_if) && channel_id < MAX_CHANNEL_NUM)
			printk("vid_aspect_ratio = 0x%x(stc = 0x%08x)\n",host2videofw_if->video_channel_para[channel_id].vid_aspect_ratio, video_read(VID_STC0));
#endif
                spin_unlock_irqrestore(&notify_lock,flag);
       }

	/* Only this event indexes channel storage. Keep channel-independent
	 * events (including CODA reset) usable even without a channel record.
	 */
	if ((irq_reg & VID_INT_STARTSENDCMDTODF) && READ_ONCE(host2videofw_if) &&
	    channel_id < MAX_CHANNEL_NUM) {
#ifdef DRV_VIDEO_DEBUG
	printk("host2videofw_if->video_channel_para[channel_id].vid_display_info = 0x%x\n",host2videofw_if->video_channel_para[channel_id].vid_display_info);
#endif

                spin_lock_irqsave(&notify_lock,flag);
		  if(vid_flags.bits.sync_status){
//			temp_val = video_read(HOST_IF_VID_MIPS_MAILBOX_3);
			temp_val = readl((void __iomem *)&host2videofw_if->video_channel_para[channel_id].vid_display_info);
			if(temp_val >>16){
				fix_bug_av_sync = 1;
				vid_flags.bits.sync_irq2 = 1;
		       	wake_up(&notify_queue);
			}
			else if(temp_val){
				vid_flags.bits.sync_irq = 1;
		       	wake_up(&notify_queue);
			}
			else{
				vid_flags.bits.sync_irq = 1;
		       	wake_up(&notify_queue);
			}
                }
		spin_unlock_irqrestore(&notify_lock,flag);
#ifdef DRV_VIDEO_DEBUG
		printk("kernel: start send command to DF!\n");
		printk("kernel: syncirq = %d, sync_irq2 = %d\n",vid_flags.bits.sync_irq,vid_flags.bits.sync_irq2);
#endif
       }

	if(irq_reg&VID_INT_NEWTIMECODE){
		spin_lock_irqsave(&notify_lock,flag);
                if(vid_flags.bits.timecode_status){
		        vid_flags.bits.timecode_irq = 1;
		        wake_up(&notify_queue);
                }
		spin_unlock_irqrestore(&notify_lock,flag);
#ifdef DRV_VIDEO_DEBUG
		printk("new time code!\n");
#endif
       }

	if(irq_reg&VID_INT_FINDUSERDATA){
#ifdef DRV_VIDEO_DEBUG
		printk("found user data!\n");
#endif
       }

	if(irq_reg&VID_INT_ADDFRMTOSWFIFO){
#ifdef DRV_VIDEO_DEBUG
		printk("AddFrmToSWFIFO!\n");
#endif
       }
 
	if(irq_reg&VID_INT_FINDDECODERERROR){
		spin_lock_irqsave(&notify_lock,flag);
                if(vid_flags.bits.decodeerror_status){
		        vid_flags.bits.decodeerror_irq = 1;
		        wake_up(&notify_queue);
                }
		spin_unlock_irqrestore(&notify_lock,flag);
#ifdef DRV_VIDEO_DEBUG
		printk("found decode error!\n");
#endif

       }

        if (irq_reg&VID_INT_UNDERFLOW){
	    spin_lock_irqsave(&notify_lock,flag);
	    if(vid_flags.bits.underflow_report_status){
		vid_flags.bits.underflow_report_irq = 1;
		wake_up(&notify_queue);
	    }
	    spin_unlock_irqrestore(&notify_lock,flag);
#ifdef DRV_VIDEO_DEBUG
	    printk("found video data underflow!\n");
#endif
	}

        if(irq_reg&VID_INT_M2VDRESET){
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_M2VDRESET IN!\n");
#endif

//        __video_init(vid_stream_types[CPB_CHANNEL_0]);
//     udelay(10);
//        __video_ctrl_cmd(VID_CMD_START, 0);
        
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_M2VDRESET OUT!\n");
#endif
       }

	if(irq_reg&VID_INT_VIBERROR){
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_VIBERROR!\n");
#endif
//	__VIB_Reset();
//	__video_ctrl_cmd(VID_CMD_START, 0);
	}

	if(irq_reg&VID_INT_SRCFORMAT){
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_SRCFORMAT!\n");
#endif
		spin_lock_irqsave(&notify_lock,flag);
		if(vid_flags.bits.srcformatchange_report_status){
			vid_flags.bits.srcformatchange_report_irq = 1;
			wake_up(&notify_queue);
		}
#ifdef DRV_VIDEO_DEBUG
		if (READ_ONCE(host2videofw_if) && channel_id < MAX_CHANNEL_NUM)
			printk("vid_src_format = 0x%x(stc = 0x%08x)\n",host2videofw_if->video_channel_para[channel_id].vid_src_format, video_read(VID_STC0));
#endif
		spin_unlock_irqrestore(&notify_lock,flag);
	}

	if(irq_reg&VID_INT_YUVADDRALLOCATED){
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_YUVADDRALLOCATED!\n");
#endif
	}
	if(irq_reg&VID_INT_FILEPLAYERROR){
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_FILEPLAYERROR!\n");
#endif
	}

	if (irq_reg&VID_INT_CODA_RESET){
//		unsigned int temp_val;

#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_CODA_RESET!\n");
#endif

#if 0
		temp_val = *(vid_reset_base + HOST_IF_VID_RESET);
		temp_val = temp_val & (~(1<<18));
		*(vid_reset_base + HOST_IF_VID_RESET) = temp_val;
		mdelay(1);						// step 1, set reset bit to 0, and wait it stable

//		printk("reset code step 1 done\n");
		temp_val = *(vid_reset_base + HOST_IF_VID_RESET);
		temp_val = temp_val | (1<<18);
		*(vid_reset_base + HOST_IF_VID_RESET) = temp_val;	// step 2, set reset bit to 1, and wait to stable 
		mdelay(2);
//		printk("reset step 2 done\n");
#else
#if 1
		clock_coda_reset(_do_reset);
		mdelay(3);
		clock_coda_reset(_do_set);
#endif
#endif
		video_write(0xf0f0f0f0, MIPS_STATUS_REG);
		printk("reset coda done\n");
	}

	if(irq_reg&VID_INT_DECODE_FINISH){
		spin_lock_irqsave(&notify_lock, flag);
		if (vid_flags.bits.decode_finished_status) {
			vid_flags.bits.decode_finished_irq = 1;
			wake_up(&notify_queue);
		}
		spin_unlock_irqrestore(&notify_lock, flag);
#ifdef DRV_VIDEO_DEBUG
		printk("VID_INT_DECODE_FINISH!  0x%x\n",video_read(VID_MIPS_MAILBOX_56));
#endif
	}
	
	{
		unsigned int temp_val = 0;
		temp_val = video_read(VID_INT_TYPE_REG);
		temp_val = temp_val^irq_reg;
		video_write(temp_val, VID_INT_TYPE_REG);
	}

	writel(0, vidint_base + VID_HOST_INT);
	udelay(10);

	return IRQ_HANDLED;
}

static int __video_mem_initialize(void)
{
	int ret;

	if (!request_mem_region(CSM_VIDEO_REG_BASE, CSM_VIDEO_REG_SIZE, "CNC1800L Video"))
		return -EBUSY;
	csm_video_base = ioremap(CSM_VIDEO_REG_BASE, CSM_VIDEO_REG_SIZE);
	if (!csm_video_base) {
		ret = -ENOMEM;
		goto release_registers;
	}
	if (!request_mem_region(VIDEO_STUFF_REGION, VIDEO_STUFF_SIZE, "MCU Video")) {
		ret = -EBUSY;
		goto unmap_registers;
	}
	vidmcu_base = ioremap(VIDEO_STUFF_REGION, VIDEO_STUFF_SIZE);
	if (!vidmcu_base) {
		ret = -ENOMEM;
		goto release_mcu;
	}
	if (!request_mem_region(RISC_INT_ADDR_BASE, RISC_INT_ADDR_SIZE, "Video INT")) {
		ret = -EBUSY;
		goto unmap_mcu;
	}
	vidint_base = ioremap(RISC_INT_ADDR_BASE, RISC_INT_ADDR_SIZE);
	if (!vidint_base) {
		ret = -ENOMEM;
		goto release_interrupts;
	}
	return 0;
release_interrupts:
	release_mem_region(RISC_INT_ADDR_BASE, RISC_INT_ADDR_SIZE);
unmap_mcu:
	iounmap((void __iomem *)vidmcu_base);
	vidmcu_base = NULL;
release_mcu:
	release_mem_region(VIDEO_STUFF_REGION, VIDEO_STUFF_SIZE);
unmap_registers:
	iounmap((void __iomem *)csm_video_base);
	csm_video_base = NULL;
release_registers:
	release_mem_region(CSM_VIDEO_REG_BASE, CSM_VIDEO_REG_SIZE);
	return ret;
}

static void __video_mem_destroy(void)
{
	/* All admitted controls and IRQ handlers have drained. */
	WRITE_ONCE(host2videofw_if, NULL);
	iounmap((void __iomem *)vidint_base);
	release_mem_region(RISC_INT_ADDR_BASE, RISC_INT_ADDR_SIZE);
	iounmap((void __iomem *)vidmcu_base);
	release_mem_region(VIDEO_STUFF_REGION, VIDEO_STUFF_SIZE);
	iounmap((void __iomem *)csm_video_base);
	release_mem_region(CSM_VIDEO_REG_BASE, CSM_VIDEO_REG_SIZE);
	vidint_base = vidmcu_base = csm_video_base = NULL;
	host2videofw_if = NULL;
}

#define BACKGROUND_SIZE (0x6000) //1024x16x1.5
#define DIRWPRP_SIZE (0) // 4*2*8
static unsigned int video_irq;
static bool video_memory_owned, video_irq_registered;
static bool video_character_registered, video_node_created;

static void cnc_video_destroy(void)
{
	/* Registration ownership is serialized separately from operations. */
	mutex_lock(&video_lifecycle_lock);
	WRITE_ONCE(video_ready, false);
	if (video_text_fw || video_data_fw || video_coda_fw)
		__csm_video_release_firmware();
	mutex_unlock(&video_lifecycle_lock);
	wake_up_interruptible(&notify_queue);
	if (csm_video_proc_entry) {
		cnc_proc_remove("video_io", NULL);
		csm_video_proc_entry = NULL;
	}
	if (video_node_created) {
		device_destroy(csm_video_class, MKDEV(VIDEO_MAJOR, 0));
		video_node_created = false;
	}
	if (csm_video_class) {
		class_destroy(csm_video_class);
		csm_video_class = NULL;
	}
	if (video_character_registered) {
		unregister_chrdev(VIDEO_MAJOR, "cnc_1800l_video");
		video_character_registered = false;
	}
	if (video_irq_registered) {
		free_irq(video_irq, NULL);
		video_irq_registered = false;
	}
	if (video_pdev) {
		platform_device_unregister(video_pdev);
		video_pdev = NULL;
	}
	mutex_lock(&video_lifecycle_lock);
	if (video_memory_owned) {
		__video_mem_destroy();
		video_memory_owned = false;
	}
	mutex_unlock(&video_lifecycle_lock);
}

static int __init csm_video_init(void)
{
	struct device *node;
	unsigned long flags;
	int ret;

	BUILD_BUG_ON(VIDEO_HOST_OFFSET * sizeof(u32) + BACKGROUND_SIZE + DIRWPRP_SIZE +
		     sizeof(*host2videofw_if) > VIDEO_STUFF_SIZE);
	mutex_lock(&video_registration_lock);
	mutex_lock(&video_lifecycle_lock);
	ret = video_ready || video_memory_owned || process_num ? -EBUSY : 0;
	mutex_unlock(&video_lifecycle_lock);
	if (ret) goto out;
	ret = __video_mem_initialize();
	if (ret) goto out;
	video_memory_owned = true;
	/* IRQ callbacks can use this pointer immediately after request_irq.
	 * Feeder transactions and VFS opens remain gated until publication ends.
	 */
	host2videofw_if = (_HOST_FW_IF_t *)(vidmcu_base + VIDEO_HOST_OFFSET +
				(BACKGROUND_SIZE + DIRWPRP_SIZE) / sizeof(u32));
	video_pdev = platform_device_register_simple("cnc_1800l_video", 0, NULL, 0);
	if (IS_ERR(video_pdev)) {
		ret = PTR_ERR(video_pdev); video_pdev = NULL; goto fail;
	}
	video_irq = cnc_irq_map(20);
	if (!video_irq) { ret = -ENXIO; goto fail; }
	ret = request_irq(video_irq, csm_vid_irq, 0, "cnc_video", NULL);
	if (ret) goto fail;
	video_irq_registered = true;
	ret = register_chrdev(VIDEO_MAJOR, "cnc_1800l_video", &csm_video_fops);
	if (ret < 0) goto fail;
	video_character_registered = true;
	csm_video_class = class_create("cnc_1800l_video");
	if (IS_ERR(csm_video_class)) {
		ret = PTR_ERR(csm_video_class); csm_video_class = NULL; goto fail;
	}
	node = device_create(csm_video_class, NULL, MKDEV(VIDEO_MAJOR, 0), NULL, "cnc_1800l_video");
	if (IS_ERR(node)) { ret = PTR_ERR(node); goto fail; }
	video_node_created = true;
	csm_video_proc_entry = cnc_proc_create("video_io", 0, NULL, NULL, csm_video_proc_write, NULL);
	if (!csm_video_proc_entry) { ret = -ENOMEM; goto fail; }
	mutex_lock(&video_lifecycle_lock);
	spin_lock_irqsave(&notify_lock, flags);
	vid_flags.val = 0; fix_bug_av_sync = 0;
	spin_unlock_irqrestore(&notify_lock, flags);
	WRITE_ONCE(video_ready, true);
	mutex_unlock(&video_lifecycle_lock);
	pr_info("CNC1800L video interface initialized\n");
	goto out;
fail:
	cnc_video_destroy();
out:
	mutex_unlock(&video_registration_lock);
	return ret;
}

static void __exit csm_video_exit(void)
{
	mutex_lock(&video_registration_lock);
	cnc_video_destroy();
	mutex_unlock(&video_registration_lock);
}

module_init(csm_video_init);
module_exit(csm_video_exit);
MODULE_AUTHOR("Jia Ma, <jia.ma@caviumnetworks.com>");
MODULE_DESCRIPTION("Celestial Semiconductor Video sub-system");
MODULE_LICENSE("GPL");

