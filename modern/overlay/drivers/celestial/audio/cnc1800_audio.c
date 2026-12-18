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
#include <linux/cnc1800l-clock.h>
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/proc_fs.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/limits.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/unaligned.h>
#include <asm/io.h>
#include <asm/uaccess.h>

#include <mach/cnc1800l.h>

#include "../xport/xport_drv1800.h"
#include "audio_reg_def.h"
#include "cnc1800_audio.h"

typedef enum _UART_ID_
{
	_uart_0 	=0,
	_uart_1		=1,
	_uart_2		=2,
	_uart_audio	=3,
	_uart_video	=4,
}UART_ID;

#ifdef CONFIG_CELESTIAL_AUDIO_DEBUG
#define DEBUG_PRINTF  printk
#else
#define DEBUG_PRINTF(fmt,args...)
#endif
extern int pinmux_enable_uart(UART_ID UART);
extern void power_audio_on(POWER_MODE PowerMode);

static struct platform_device *audio_pdev;
static const struct firmware* audio_data_fw=(struct firmware*)NULL;
static const struct firmware* audio_text_fw=(struct firmware*)NULL;
static const struct firmware* audio_ext_fw=(struct firmware*)NULL;

volatile unsigned char *audmcu_base = NULL;
volatile unsigned char *cnc_audio_reg_base = NULL;

#define audio_writew(a,v)	writew(v,(cnc_audio_reg_base+((a)&0xfffff)))
#define audio_writel(a,v)	writel(v,(cnc_audio_reg_base+((a)&0xfffff)))
#define audio_readw(a)	readw(cnc_audio_reg_base+((a)&0xfffff))
#define audio_readl(a)	readl(cnc_audio_reg_base+((a)&0xfffff))

unsigned int irq_audio_samplerate_change = 0;
unsigned int irq_audio_silence_detection = 0;
AUDIO_CLOCK_MODE audio_clock_mode = _AUDIO_48KHz;

/* One firmware instance is shared by all VFS files, including dup/fork.
 * Current misc_open supplies its own private_data before calling ->open;
 * it is never an allocated legacy per-file instance counter.
 */
static unsigned int process_num;
static DEFINE_MUTEX(audio_lifecycle_lock);
static bool audio_ready;

#define AUDIO_IO_IDLE_TIMEOUT_US 1000000
/* Do not let a data upload reach the following RISC control register bank. */
#define AUDIO_DSRAM_WINDOW_SIZE (CSM1800_AUDIO_RISC_CTRL - CSM1800_AUD_DSRAM_BASE)

DEFINE_SPINLOCK(cnc_audio_lock);
DECLARE_WAIT_QUEUE_HEAD(audio_notify_queue);
//static DECLARE_WAIT_QUEUE_HEAD(cnc_audio_queue);
//static DEFINE_SPINLOCK(cnc_audio_queue_lock);

static void __load_audio_firmware(volatile void __iomem *destination, const u8 *source,
				  size_t bytes)
{
	size_t offset;

	/* The SDK packs little-endian 32-bit words. Keep that width explicit
	 * and use ordered I/O writes for both SRAM and the reserved DDR map.
	 */
	for (offset = 0; offset < bytes; offset += sizeof(u32))
		writel(get_unaligned_le32(source + offset), destination + offset);
}

static void audio_load_firmware(void)
{

	/************* load 32K to ICACHE *************/
	__load_audio_firmware(cnc_audio_reg_base+(CSM1800_AUD_ICACHE_BASE&0xfffff), (unsigned char *)audio_text_fw->data, 0x8000);

	/************* load text to DDR ****************/
	__load_audio_firmware(audmcu_base+AUDIO_INS_OFFSET, (unsigned char *)audio_text_fw->data, audio_text_fw->size);

	/************* load data to DCACHE ************/
	__load_audio_firmware(cnc_audio_reg_base+(CSM1800_AUD_DSRAM_BASE&0xfffff) , (unsigned char *)audio_data_fw->data, audio_data_fw->size);

	/************* load ext data to DDR ************/
	__load_audio_firmware(audmcu_base + AUDIO_DATA_OFFSET, (unsigned char *)audio_ext_fw->data, audio_ext_fw->size);

	audio_writel(CSM1800_AUD_MAILBOX5, AUDIO_DATA_REGION);

	return;
}

static int audio_fw_reset(void)
{
	u32 status;
	int ret;

	/* Preserve the vendor CNC1800L stop-I/O, wait-idle, reset sequence. */
	audio_writel(CSM1800_RISC_IO_PROT, 0x0);
	ret = read_poll_timeout(audio_readl, status, !(status & 0x100),
				10, AUDIO_IO_IDLE_TIMEOUT_US, false, CSM1800_RISC_IO_PROT);
	if (ret)
		return ret;
	audio_writel(CSM1800_AUDIO_RISC_CTRL, 1<<25);
	audio_load_firmware();
	audio_writel(CSM1800_RISC_IO_PROT, 1);
	return 0;
}

unsigned int audio_irq_type = 0;
#define AUDIO_IRQ_TYPE_SAMPLERATE_CHANGE 0x1
#define AUDIO_IRQ_TYPE_SILENCE_DETECTION 0x2

static int cnc_audio_put_u32(unsigned long argument, u32 value)
{
	return put_user(value, (u32 __user *)argument);
}

static int cnc_audio_ioctl_active(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	unsigned long flags;
	unsigned int set_dac_val, i2s_ctl_val, dac_mask, events, mode;
	int ret;

	switch (cmd) {
	case CSAUD_IOC_GET_AUDIO_REG_ADDR:
		return cnc_audio_put_u32(arg, CSM_AUDIO_REG_BASE);
	case CSAUD_IOC_GET_AUDIO_REG_SIZE:
		return cnc_audio_put_u32(arg, CSM_AUDIO_REG_SIZE);
	case CSAUD_IOC_GET_AUDIO_CAB_ADDR:
		return cnc_audio_put_u32(arg, AUDIO_CAB_REGION);
	case CSAUD_IOC_GET_AUDIO_CAB_SIZE:
		return cnc_audio_put_u32(arg, AUDIO_CAB_SIZE);
	case CSAUD_IOC_GET_AUDIO_HOST_IF_ADDR:
		return cnc_audio_put_u32(arg, AUDIO_HOST_FW_IF_REGION);
	case CSAUD_IOC_GET_AUDIO_HOST_IF_SIZE:
		return cnc_audio_put_u32(arg, AUDIO_HOST_FW_IF_SIZE);
	case CSAUD_IOC_GET_AUDIO_MIXER_ADDR:
		return cnc_audio_put_u32(arg, AUDIO_MIX_REGION);
	case CSAUD_IOC_GET_AUDIO_MIXER_IF_SIZE:
		return cnc_audio_put_u32(arg, AUDIO_MIX_SIZE);
	case CSAUD_IOC_GET_AUDIO_INS_ADDR:
		return cnc_audio_put_u32(arg, AUDIO_INS_REGION);
	case CSAUD_IOC_GET_AUDIO_PTS_ADDR:
		return cnc_audio_put_u32(arg, AUDIO_PTS_REGION);
	case CSAUD_IOC_GET_AUDIO_PTS_SIZE:
		return cnc_audio_put_u32(arg, AUDIO_PTS_SIZE);
	case CSAUD_IOC_GET_XPORT_AUDIO:
		return cnc_audio_put_u32(arg, MIPS_EXTERNAL_BASE_ADDR+512);
	case CSAUD_IOC_GET_AUDIO_NUM:
		return cnc_audio_put_u32(arg, AUDIO_NUM);
	case CSAUD_IOC_SET_SAMPLE_RATE:
		if (arg > _AUDIO_8KHz)
			return -EINVAL;
		return cnc1800l_audio_setclock(arg);
	case CSAUD_IOC_GET_SAMPLE_RATE:
		spin_lock_irqsave(&cnc_audio_lock, flags);
		mode = audio_clock_mode;
		spin_unlock_irqrestore(&cnc_audio_lock, flags);
		return cnc_audio_put_u32(arg, mode);
	case CSAUD_IOC_GET_IRQ_TYPE:
		/* Consume the snapshot before faultable usercopy. Events arriving
		 * during that copy, including the same type, remain pending.
		 */
		spin_lock_irqsave(&cnc_audio_lock, flags);
		events = audio_irq_type;
		audio_irq_type = 0;
		irq_audio_samplerate_change = 0;
		irq_audio_silence_detection = 0;
		spin_unlock_irqrestore(&cnc_audio_lock, flags);
		ret = cnc_audio_put_u32(arg, events);
		if (ret && events) {
			spin_lock_irqsave(&cnc_audio_lock, flags);
			audio_irq_type |= events;
			irq_audio_samplerate_change |= !!(events & AUDIO_IRQ_TYPE_SAMPLERATE_CHANGE);
			irq_audio_silence_detection |= !!(events & AUDIO_IRQ_TYPE_SILENCE_DETECTION);
			spin_unlock_irqrestore(&cnc_audio_lock, flags);
			wake_up_interruptible(&audio_notify_queue);
		}
		return ret;
	case CSAUD_IOC_ENA_AUDIO_DAC:
	case CSAUD_IOC_DIS_AUDIO_DAC:
		if (get_user(set_dac_val, (u32 __user *)arg))
			return -EFAULT;
		/* Preserve the SDK fallback: other values select both channels. */
		dac_mask = set_dac_val == AUD_DAC_TYPE_RIGHT ? BIT(30) :
			set_dac_val == AUD_DAC_TYPE_LEFT ? BIT(29) : 3U << 29;
		spin_lock_irqsave(&cnc_audio_lock, flags);
		if (cmd == CSAUD_IOC_ENA_AUDIO_DAC)
			power_audio_on(1);
		i2s_ctl_val = audio_readl(CSM1800_AUD_I2S_CNTL);
		audio_writel(CSM1800_AUD_I2S_CNTL, cmd == CSAUD_IOC_ENA_AUDIO_DAC ?
			i2s_ctl_val | dac_mask : i2s_ctl_val & ~dac_mask);
		if (cmd == CSAUD_IOC_DIS_AUDIO_DAC &&
		    !(audio_readl(CSM1800_AUD_I2S_CNTL) & BIT(29)) &&
		    !(audio_readl(CSM1800_AUD_I2S_CNTL) & BIT(30)))
			power_audio_on(0);
		spin_unlock_irqrestore(&cnc_audio_lock, flags);
		return 0;
	default:
		return -EINVAL;
	}
	return 0;
}
static int cnc_audio_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	int ret;

	if (mutex_lock_interruptible(&audio_lifecycle_lock))
		return -ERESTARTSYS;
	ret = audio_ready ? cnc_audio_ioctl_active(inode, file, cmd, arg) : -ENODEV;
	mutex_unlock(&audio_lifecycle_lock);
	return ret;
}

static int cnc_audio_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	char operation[8], word[24], extra;
	unsigned int address, offset;
	int fields, ret = -EINVAL;

	if (!count)
		return -EINVAL;
	if (count > 127)
		return -E2BIG;
	if (memchr(buffer, '\0', count))
		return -EINVAL;
	fields = sscanf(buffer, "%7s %23s %c", operation, word, &extra);
	if (mutex_lock_interruptible(&audio_lifecycle_lock))
		return -ERESTARTSYS;
	if (!audio_ready) { ret = -ENODEV; goto out; }
	if (fields == 1 && !strcmp(operation, "print")) { ret = -EOPNOTSUPP; goto out; }
	if (fields != 2 || strcmp(operation, "rl") || kstrtouint(word, 16, &address))
		goto out;
	if (address >= CSM_AUDIO_REG_BASE && address < CSM_AUDIO_REG_BASE + CSM_AUDIO_REG_SIZE)
		offset = address - CSM_AUDIO_REG_BASE;
	else if (address < CSM_AUDIO_REG_SIZE)
		offset = address;
	else
		goto out;
	if (offset % sizeof(u32))
		goto out;
	pr_info("audio[0x%08x] = 0x%08x\n", CSM_AUDIO_REG_BASE + offset,
		audio_readl(CSM_AUDIO_REG_BASE + offset));
	ret = count;
out:
	mutex_unlock(&audio_lifecycle_lock);
	return ret;
}

static void cnc_audio_release_firmware(void)
{
	release_firmware(audio_text_fw);
	release_firmware(audio_data_fw);
	release_firmware(audio_ext_fw);
	audio_text_fw = NULL;
	audio_data_fw = NULL;
	audio_ext_fw = NULL;
}

static int __kernel_load_audio_firmware(void)
{
	int ret;

	ret = request_firmware(&audio_text_fw, "audio_fw_text.bin", &audio_pdev->dev);
	if (ret)
		goto failed;
	if (!audio_text_fw || audio_text_fw->size < 0x8000 ||
	    audio_text_fw->size > AUDIO_INS_SIZE || audio_text_fw->size % sizeof(u32)) {
		ret = -EINVAL;
		goto failed;
	}
	ret = request_firmware(&audio_data_fw, "audio_fw_data.bin", &audio_pdev->dev);
	if (ret)
		goto failed;
	if (!audio_data_fw || !audio_data_fw->size ||
	    audio_data_fw->size > AUDIO_DSRAM_WINDOW_SIZE || audio_data_fw->size % sizeof(u32)) {
		ret = -EINVAL;
		goto failed;
	}
	ret = request_firmware(&audio_ext_fw, "audio_fw_ext_data.bin", &audio_pdev->dev);
	if (ret)
		goto failed;
	if (!audio_ext_fw || !audio_ext_fw->size ||
	    audio_ext_fw->size > AUDIO_DATA_SIZE || audio_ext_fw->size % sizeof(u32)) {
		ret = -EINVAL;
		goto failed;
	}
	return 0;
failed:
	cnc_audio_release_firmware();
	return ret;
}

static int cnc_audio_open(struct inode *inode, struct file *file)
{
	int ret = 0;

	mutex_lock(&audio_lifecycle_lock);
	if (!audio_ready) {
		ret = -ENODEV;
		goto out;
	}
	if (process_num == UINT_MAX) {
		ret = -EMFILE;
		goto out;
	}
	if (!process_num) {
		ret = __kernel_load_audio_firmware();
		if (ret)
			goto out;
		ret = audio_fw_reset();
		if (ret) {
			cnc_audio_release_firmware();
			goto out;
		}
		if (!(audio_readl(CSM1800_AUD_I2S_CNTL) & (3U << 29)))
			power_audio_on(0);
	}
	/* A VFS file opens/releases once; dup and fork share that reference.
	 * Leave misc_open's descriptor in private_data and never free it.
	 */
	process_num++;
out:
	mutex_unlock(&audio_lifecycle_lock);
	return ret;
}

typedef enum _BIT_CMD_STATE
{
	DRV_NO_CMD = 0,
	DRV_NEW_CMD = 1,
}eBIT_CMD_STATE;

#define INIT_TRIGGER_BIT        0x1
#define INIT_TYPE_MASK_OFFSET   0x0
#define INIT_TYPE_MASK_WIDTH    0x5
#define INIT_TYPE_MASK          (((1<<INIT_TYPE_MASK_WIDTH)-1) << INIT_TYPE_MASK_OFFSET)

#define MUTE_TRIGGER_BIT	    0x2
#define MUTE_MASK_OFFSET	    (INIT_TYPE_MASK_OFFSET + INIT_TYPE_MASK_WIDTH)
#define MUTE_MASK_WIDTH         0x1
#define MUTE_MASK			    (((1<<MUTE_MASK_WIDTH)-1) << MUTE_MASK_OFFSET)

#define VOLUME_TRIGGER_BIT	    0x4
#define VOLUME_MASK_OFFSET	    (MUTE_MASK_OFFSET + MUTE_MASK_WIDTH)
#define VOLUME_MASK_WIDTH       0x7
#define VOLUME_MASK			    (((1<<VOLUME_MASK_WIDTH)-1) << VOLUME_MASK_OFFSET)

#define RUN_STATE_TRIGGER_BIT   0x8
#define RUN_STATE_MASK_OFFSET   (VOLUME_MASK_OFFSET + VOLUME_MASK_WIDTH)
#define RUN_STATE_MASK_WIDTH    0x2
#define RUN_STATE_MASK          (((1<<RUN_STATE_MASK_WIDTH)-1) << RUN_STATE_MASK_OFFSET)

typedef enum{
	CMD_STOP = 0,   // set by playmode trigger.
	CMD_PLAY = 1,   // set by playmode trigger.
	CMD_PAUSE = 2,  // set by playmode trigger.
	CMD_RESUME = 3, // set by playmode trigger.

	CMD_INIT = 4,   // got by init trigger.
	CMD_IDLE = 5,   // set by audio firmware.
}eDRIVER_CODER_STATE;

/* 
    register driver bit position
*/
#define TOP_INFO_WIDTH 4
#define TOP_INFO_MASK 0xf

/* mailbox2 */
#define TOP_INUSE_BIT_OFFSET    0
//#define TOP_HOST_LOCK_BIT_OFFSET     1
#define TOP_NEWCMD_BIT_OFFSET   2

unsigned int *audio_handshake_addr;
static int try_lock_host_driver(int channel, int wait_times)
{
	unsigned int holock = audio_readl(CSM1800_AUD_MAILBOX0);
	unsigned int mask = 1 << channel;;

	/* wait fw until unlock */
	while(audio_readl(CSM1800_AUD_MAILBOX1) & (1 << channel)){
		wait_times--;
		udelay(500);
		if (wait_times <= 0){
			return -1;
		}
	}

	/* lock host driver */
	audio_writel(CSM1800_AUD_MAILBOX0, holock | mask);

	/* wait fw lock until unlock */
	if (audio_readl(CSM1800_AUD_MAILBOX1) & (1 << channel)){
		/* release host driver */
		holock = audio_readl(CSM1800_AUD_MAILBOX0);
		mask = 1 << channel;
		mask = ~mask;
		audio_writel(CSM1800_AUD_MAILBOX0, holock & mask);
		return -1;
	}

	return 0;
}

static void get_driver_cmd(int channel, unsigned int *trigger, unsigned int *status,unsigned int which_status)
{	
	if (-1 == try_lock_host_driver(channel, 1000)){
		printk("%s : %s in line %d\n",__FILE__,__FUNCTION__,__LINE__);
		udelay(10);
	}

	*trigger = *(audio_handshake_addr + channel*4);
	*status = *(audio_handshake_addr + channel*4 + which_status);

	return;
}

static void send_driver_cmd(int channel, unsigned int trigger, unsigned int status, unsigned int which_status)
{
	unsigned int holock = audio_readl(CSM1800_AUD_MAILBOX0);
	unsigned int mask = 1 << channel;
	unsigned int top_cmd;

	/* write host to fw driver information*/
	*(audio_handshake_addr + channel*4) = trigger;
	*(audio_handshake_addr + channel*4 + which_status) = status;

	/* write new command */
	top_cmd = audio_readl(CSM1800_AUD_MAILBOX2);
	top_cmd = top_cmd | (DRV_NEW_CMD<<(TOP_NEWCMD_BIT_OFFSET+channel*TOP_INFO_WIDTH));
	audio_writel(CSM1800_AUD_MAILBOX2, top_cmd);

	/* release host driver */
	holock = audio_readl(CSM1800_AUD_MAILBOX0);
	mask = 1 << channel;
	mask = ~mask;
	audio_writel(CSM1800_AUD_MAILBOX0, holock & mask);

	return;
}

static void cnc_audio_send_stop_cmd(int channel)
{
	unsigned int trigger, status, counter = 0;

	printk(KERN_DEBUG "1trigger = 0x%x, status= 0x%x\n",*(audio_handshake_addr + channel*4), *(audio_handshake_addr + channel*4+1));
	get_driver_cmd(channel, &trigger, &status, 1);
	printk(KERN_DEBUG "2trigger = 0x%x, status= 0x%x\n",*(audio_handshake_addr + channel*4), *(audio_handshake_addr + channel*4+1));
	
	trigger = trigger | RUN_STATE_TRIGGER_BIT;
	status = (status & (~RUN_STATE_MASK)) | (CMD_STOP<< RUN_STATE_MASK_OFFSET);

	send_driver_cmd(channel, trigger, status, 1);
	printk(KERN_DEBUG "3trigger = 0x%x, status= 0x%x\n",*(audio_handshake_addr + channel*4), *(audio_handshake_addr + channel*4+1));
	
	while((*(audio_handshake_addr + channel*4))&RUN_STATE_TRIGGER_BIT){
		if(counter > 200){
			printk(KERN_DEBUG "4trigger = 0x%x, status= 0x%x\n",*(audio_handshake_addr + channel*4), *(audio_handshake_addr + channel*4+1));
	
			printk("%s : %s in line %d\n",__FILE__,__FUNCTION__,__LINE__);
			break;
		}
		counter ++;
		udelay(500);
	}

	return;
}

static int cnc_audio_release(struct inode *inode, struct file *file)
{
	mutex_lock(&audio_lifecycle_lock);
	if (!process_num) {
		mutex_unlock(&audio_lifecycle_lock);
		return -EINVAL;
	}
	if (!--process_num) {
		if (audio_ready) {
			audio_handshake_addr = (unsigned int *)(audmcu_base + AUDIO_HOST_FW_IF_OFFSET);
			cnc_audio_send_stop_cmd(0);
			cnc_audio_send_stop_cmd(1);
			audio_writel(CSM1800_AUDIO_RISC_CTRL, 1 << 25);
		}
		cnc_audio_release_firmware();
	}
	mutex_unlock(&audio_lifecycle_lock);
	return 0;
}

static unsigned int cnc_audio_poll(struct file *file, poll_table *wait)
{
	unsigned long flags;
	unsigned int mask;

	/* Register before testing readiness. Poll observes the shared pending
	 * types; GET_IRQ_TYPE acknowledges them after a successful usercopy.
	 */
	poll_wait(file, &audio_notify_queue, wait);
	spin_lock_irqsave(&cnc_audio_lock, flags);
	mask = !READ_ONCE(audio_ready) ? POLLERR | POLLHUP :
		audio_irq_type ? POLLIN | POLLWRNORM : 0;
	spin_unlock_irqrestore(&cnc_audio_lock, flags);
	return mask;
}
static struct class *cnc_audio_class;
static struct proc_dir_entry *cnc_audio_proc_entry = NULL;
CNC_IOCTL_WRAPPER(cnc_audio_ioctl);

static struct file_operations cnc_audio_fops = {
	.owner	= THIS_MODULE,
	.open	=  cnc_audio_open,
	.release	= cnc_audio_release,
	.unlocked_ioctl = cnc_audio_ioctl_unlocked,
	.poll 	= cnc_audio_poll,
};
static struct miscdevice csdrv_audio_miscdev = {
	        MISC_DYNAMIC_MINOR,
	        "cnc_audio",
	        &cnc_audio_fops
};

#if 1
#define AUD_SAMPLE_RATE_INT     		0xf0000002
#define AUD_SILENCE_DETECTION_INT     		0xf0000003
irqreturn_t cnc_audio_irq(int irq, void *dev_id)
{
	unsigned int flags = 0;
	unsigned long flags1;
	unsigned int irq_reg;
	AUDIO_CLOCK_MODE requested_mode;

	irq_reg = audio_readl(CSM1800_AUD_MAILBOX4);
	printk(KERN_INFO "cnc_audio_irq : interrupt:  0x%x\n", irq_reg);

	if (AUD_SAMPLE_RATE_INT == irq_reg) {
		flags = audio_readl(CSM1800_AUD_MAILBOX5);
		printk(KERN_INFO "AUD_SAMPLE_RATE_INT:  0x%x\n", flags);
		switch(flags){
			case 192000:
				requested_mode = _AUDIO_192KHz;
				break;
			case 96000:
				requested_mode = _AUDIO_96KHz;
				break;
			case 88200:
				requested_mode = _AUDIO_88_2KHz;
				break;
			case 64000:
				requested_mode = _AUDIO_64KHz;
				break;
			case 48000:
				requested_mode = _AUDIO_48KHz;
				break;
			case 44100:
				requested_mode = _AUDIO_44_1KHz;
				break;
			case 32000:
				requested_mode = _AUDIO_32KHz;
				break;
			case 24000:
				requested_mode = _AUDIO_24KHz;
				break;
			case 22050:
				requested_mode = _AUDIO_22_05KHz;
				break;
			case 16000:
				requested_mode = _AUDIO_16KHz;
				break;
			case 12000:
				requested_mode = _AUDIO_12KHz;
				break;
			case 11025:
				requested_mode = _AUDIO_11_025KHz;
				break;
			case 8000:
				requested_mode = _AUDIO_8KHz;
				break;
			default:
				requested_mode = _AUDIO_48KHz;
				break;
		}
		if (cnc1800l_audio_setclock(requested_mode)) {
			pr_warn_ratelimited("cs_audio: sample-rate clock programming failed\n");
			goto acknowledge;
		}

		spin_lock_irqsave(&cnc_audio_lock, flags1);
		audio_clock_mode = requested_mode;
		irq_audio_samplerate_change = 1;
		audio_irq_type|=AUDIO_IRQ_TYPE_SAMPLERATE_CHANGE;
		wake_up(&audio_notify_queue);
		spin_unlock_irqrestore(&cnc_audio_lock, flags1);
	}
	else if (AUD_SILENCE_DETECTION_INT & irq_reg){
		printk(KERN_INFO "AUD_SILENCE_DETECTION_INT:  0x%x\n", flags);
		spin_lock_irqsave(&cnc_audio_lock, flags1);
		irq_audio_silence_detection = 1;
		audio_irq_type|=AUDIO_IRQ_TYPE_SILENCE_DETECTION;
		wake_up(&audio_notify_queue);
		spin_unlock_irqrestore(&cnc_audio_lock, flags1);
	}
	else{
		printk("interrupt: Unknow type 0x%x\n", irq_reg);
		irq_reg = audio_readl(CSM1800_AUD_MAILBOX5);
		printk("interrupt:  0x%x\n", irq_reg);
	}

acknowledge:
	irq_reg = audio_readl(CSM1800_AUD_INT);
	audio_writel(CSM1800_AUD_INT, irq_reg & 0xfffffffe);

	return IRQ_HANDLED;
}
#endif

/* Resource publication is separate from the firmware/file lifetime lock.
 * In particular, misc_open may call ->open while registration holds its
 * own mutex; never hold audio_lifecycle_lock across misc registration.
 */
static DEFINE_MUTEX(audio_registration_lock);
static bool audio_region_claimed[2], audio_misc_registered, audio_irq_requested;
static unsigned int audio_irq;

static void __audio_mem_destroy(void)
{
	if (audmcu_base) {
		iounmap((void __iomem *)audmcu_base);
		audmcu_base = NULL;
	}
	if (audio_region_claimed[1]) {
		release_mem_region(AUDIO_STUFF_REGION, AUDIO_STUFF_SIZE);
		audio_region_claimed[1] = false;
	}
	if (cnc_audio_reg_base) {
		iounmap((void __iomem *)cnc_audio_reg_base);
		cnc_audio_reg_base = NULL;
	}
	if (audio_region_claimed[0]) {
		release_mem_region(CSM_AUDIO_REG_BASE, CSM_AUDIO_REG_SIZE);
		audio_region_claimed[0] = false;
	}
}

static int __audio_mem_initialize(void)
{
	int ret = -ENOMEM;

	if (!request_mem_region(CSM_AUDIO_REG_BASE, CSM_AUDIO_REG_SIZE, "CNC Audio"))
		return -EBUSY;
	audio_region_claimed[0] = true;
	cnc_audio_reg_base = ioremap(CSM_AUDIO_REG_BASE, CSM_AUDIO_REG_SIZE);
	if (!cnc_audio_reg_base)
		goto fail;
	if (!request_mem_region(AUDIO_STUFF_REGION, AUDIO_STUFF_SIZE, "MCU Audio")) {
		ret = -EBUSY;
		goto fail;
	}
	audio_region_claimed[1] = true;
	audmcu_base = ioremap(AUDIO_STUFF_REGION, AUDIO_STUFF_SIZE);
	if (!audmcu_base)
		goto fail;
	return 0;
fail:
	__audio_mem_destroy();
	return ret;
}

/* Caller holds audio_registration_lock. */
static void cnc_audio_destroy(void)
{
	bool stop_firmware;
	unsigned int status;

	mutex_lock(&audio_lifecycle_lock);
	WRITE_ONCE(audio_ready, false);
	stop_firmware = audio_text_fw != NULL;
	mutex_unlock(&audio_lifecycle_lock);
	wake_up_all(&audio_notify_queue);

	/* Proc rundown and misc_open can wait for callbacks taking the
	 * lifecycle mutex. Remove publication without holding that mutex.
	 */
	if (cnc_audio_proc_entry) {
		cnc_proc_remove("audio_io", NULL);
		cnc_audio_proc_entry = NULL;
	}
	if (audio_misc_registered) {
		misc_deregister(&csdrv_audio_miscdev);
		audio_misc_registered = false;
	}
	mutex_lock(&audio_lifecycle_lock);
	if (stop_firmware && audmcu_base && cnc_audio_reg_base) {
		audio_handshake_addr = (unsigned int *)(audmcu_base + AUDIO_HOST_FW_IF_OFFSET);
		cnc_audio_send_stop_cmd(0);
		cnc_audio_send_stop_cmd(1);
	}
	if (cnc_audio_reg_base && audio_irq_requested) {
		/* Retain the SDK reset/host-ack operations. The read flushes the
		 * reset write; physical MCU/DMA quiescence still needs validation.
		 */
		audio_writel(CSM1800_AUDIO_RISC_CTRL, BIT(25));
		audio_readl(CSM1800_AUDIO_RISC_CTRL);
		status = audio_readl(CSM1800_AUD_INT);
		audio_writel(CSM1800_AUD_INT, status & ~BIT(0));
	}
	if (audio_irq_requested) {
		free_irq(audio_irq, NULL);
		audio_irq_requested = false;
	}
	audio_irq = 0;
	cnc_audio_release_firmware();
	audio_handshake_addr = NULL;
	if (cnc_audio_class) {
		class_destroy(cnc_audio_class);
		cnc_audio_class = NULL;
	}
	if (audio_pdev) {
		platform_device_unregister(audio_pdev);
		audio_pdev = NULL;
	}
	__audio_mem_destroy();
	mutex_unlock(&audio_lifecycle_lock);
}

static int __init cnc_audio_init(void)
{
	unsigned long flags;
	int ret;

	mutex_lock(&audio_registration_lock);
	mutex_lock(&audio_lifecycle_lock);
	/* A stopped file must close before a new backend can reuse the
	 * global SDK interface and its unchanged misc private_data.
	 */
	ret = audio_ready || process_num ? -EBUSY : 0;
	mutex_unlock(&audio_lifecycle_lock);
	if (ret)
		goto out;
	ret = __audio_mem_initialize();
	if (ret)
		goto out;
	audio_pdev = platform_device_register_simple("audio_device", 0, NULL, 0);
	if (IS_ERR(audio_pdev)) {
		ret = PTR_ERR(audio_pdev);
		audio_pdev = NULL;
		goto fail;
	}
	cnc_audio_class = class_create("cnc_audio");
	if (IS_ERR(cnc_audio_class)) {
		ret = PTR_ERR(cnc_audio_class);
		cnc_audio_class = NULL;
		goto fail;
	}
	spin_lock_irqsave(&cnc_audio_lock, flags);
	audio_irq_type = irq_audio_samplerate_change = irq_audio_silence_detection = 0;
	audio_clock_mode = _AUDIO_48KHz;
	spin_unlock_irqrestore(&cnc_audio_lock, flags);
	audio_irq = cnc_irq_map(21);
	if (!audio_irq) {
		ret = -ENXIO;
		goto fail;
	}
	ret = request_irq(audio_irq, cnc_audio_irq, 0, "cs_audio", NULL);
	if (ret)
		goto fail;
	audio_irq_requested = true;
	csdrv_audio_miscdev.minor = MISC_DYNAMIC_MINOR;
	ret = misc_register(&csdrv_audio_miscdev);
	if (ret)
		goto fail;
	audio_misc_registered = true;
	cnc_audio_proc_entry = cnc_proc_create("audio_io", 0, NULL, NULL, cnc_audio_proc_write, NULL);
	if (!cnc_audio_proc_entry) {
		ret = -ENOMEM;
		goto fail;
	}
	mutex_lock(&audio_lifecycle_lock);
	WRITE_ONCE(audio_ready, true);
	mutex_unlock(&audio_lifecycle_lock);
	pr_info("CNC1800L audio interface initialized\n");
	goto out;
fail:
	cnc_audio_destroy();
out:
	mutex_unlock(&audio_registration_lock);
	return ret;
}

static void __exit cnc_audio_exit(void)
{
	mutex_lock(&audio_registration_lock);
	cnc_audio_destroy();
	mutex_unlock(&audio_registration_lock);
}

module_init(cnc_audio_init);
module_exit(cnc_audio_exit);
MODULE_AUTHOR("Jia Ma, <jia.ma@celestialsemi.com>");
MODULE_DESCRIPTION("Celestial Semiconductor Audio sub-system");
MODULE_LICENSE("GPL");
