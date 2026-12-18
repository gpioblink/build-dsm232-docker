#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <asm/io.h>
#include <linux/ioport.h>
#include <linux/types.h>
#include <linux/poll.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <mach/cnc1800l_df.h>

#include "hdmi_api.h"
#include "TypeDefs.h"
#include "SiIIIC.h"
#include "SiITX.h"
#include "SiITXInfoPkts.h"
#include "SiITXDefs.h"
#include "EDID.h"
#include "si_apiCEC.h"
#include "hdmi_sw_hw_if.h"
#include "SiITXHDCP.h"
#include "si_cec_enums.h"

#define HDMI_MAJOR 222
#define HDMI_MINOR 0

static int hdmi_main(void *);
static int HDMISecureChip(void);

/* The shipped libcstvout controls this transmitter through /dev/mem.
 * Do not run a competing kernel control thread while that application runs.
 * The fully compiled kernel transmitter implementation remains opt-in.
 */
static bool hdmi_kernel_control;
module_param_named(kernel_control, hdmi_kernel_control, bool, 0444);
MODULE_PARM_DESC(kernel_control, "Control HDMI in kernel instead of legacy libcstvout");

void volatile __iomem *hdmi_reg_addr;

static unsigned int timingvideomode             = 0;
unsigned int PictureAspectRatio                 = 1;
static unsigned int siiTXInputAudioFs           = HDMI_AUDIO_48KHz; // default = 48kHz;//0:44.1kHZ//3:32kH
static unsigned int siiTXInputAudioType         = 1;
static unsigned int siiTXInputAudioSampleLength = 0xb;
static unsigned int siiTXInputAudioChannel      = 0x1;
static unsigned int timingvideomode_current     = 0;
static unsigned int siiTXHDCPEnable             = 0;
static unsigned int hdmi_events = 0;
static DEFINE_MUTEX(hdmi_lock);
/* Hotplug/CEC callbacks also run inside the transmitter transaction. Event
 * publication must not recursively acquire hdmi_lock.
 */
static DEFINE_SPINLOCK(hdmi_event_lock);
static bool hdmi_ready;
unsigned int rgb_limited_range = 1;
static int hdmi_wakeup_flag = 0;
BYTE EDID_ERROR;

extern int outputmode;

extern BYTE *EDID_Raw_Data;
extern int EDID_Raw_Data_Length;
extern CSTVOUT_HDMI_CEC_RECEIVE_MESSAGE cec_recv_msg;

extern void siiTXSetVendorSpecificInfoFramePacket( int Format_3D);

static struct class *hdmi_class;
HDMI_DEV *hdmi_dev;
DECLARE_WAIT_QUEUE_HEAD(hdmi_wait_queue);

struct HDMI_VIC_AR
{
	int timing;
	int ar;
};

static bool hdmi_audio_valid(const struct HDMI_Audio_Param *audio)
{
	/* Keep the SDK's 0xffffffff "leave unchanged" value for each field. */
	u32 fs = audio->AudioFsId, length = audio->AudioLenId;

	if (fs != U32_MAX && fs != 0 && fs != 2 && fs != 3 && fs != 8 &&
	    fs != 9 && fs != 0xa && fs != 0xc && fs != 0xe)
		return false;
	if (length != U32_MAX && length != 2 && length != 5 && length != 8 &&
	    length != 9 && length != 0xa && length != 0xb && length != 0xd)
		return false;
	return (audio->AudioTypeId == U32_MAX || audio->AudioTypeId <= HDMI_AUDIO_HBR) &&
		(audio->AudioChannelId == U32_MAX ||
		 (audio->AudioChannelId >= HDMI_AUDIO_2_CHANNEL && audio->AudioChannelId <= HDMI_AUDIO_8_CHANNEL));
}

static int hdmi_boot_mode(int boot, unsigned int *timing, unsigned int *aspect)
{
	/* TVOUT_MODE, public HDMI IDs and VModeTables indices are distinct.
	 * Keep the SDK's SD variants and RGB-1080P30 alias (the DF table/clock
	 * actually select 60 Hz). 1080p25 has its own existing CEA table row.
	 */
	static const unsigned char modes[][2] = {
		[TVOUT_MODE_576I] = {6, 0}, [TVOUT_MODE_480I] = {4, 0},
		[TVOUT_MODE_576P] = {8, 0}, [TVOUT_MODE_480P] = {2, 0},
		[TVOUT_MODE_720P50] = {10, 1}, [TVOUT_MODE_720P60] = {11, 1},
		[TVOUT_MODE_1080I25] = {12, 1}, [TVOUT_MODE_1080I30] = {13, 1},
		[TVOUT_MODE_SECAM] = {6, 0}, [TVOUT_MODE_PAL_M] = {4, 0},
		[TVOUT_MODE_PAL_N] = {6, 0}, [TVOUT_MODE_PAL_CN] = {6, 0},
		[TVOUT_MODE_1080P24] = {16, 1}, [TVOUT_MODE_1080P25] = {29, 1},
		[TVOUT_MODE_1080P30] = {28, 1}, [TVOUT_MODE_1080P50] = {14, 1},
		[TVOUT_MODE_1080P60] = {15, 1},
		[TVOUT_RGB_640X480_60FPS] = {1, 0}, [TVOUT_RGB_800X600_60FPS] = {17, 0},
		[TVOUT_RGB_1024X768_60FPS] = {18, 0}, [TVOUT_RGB_1280X720_60FPS] = {19, 1},
		[TVOUT_RGB_800X480_60FPS] = {20, HDMI_ASPECT_NONE},
		[TVOUT_RGB_1440X900_60FPS] = {21, HDMI_ASPECT_NONE},
		[TVOUT_RGB_1280X1024_60FPS] = {22, HDMI_ASPECT_NONE},
		[TVOUT_RGB_1360X768_60FPS] = {23, 1}, [TVOUT_RGB_1920X1080P30] = {24, 1},
		[TVOUT_RGB_1920X1080P60] = {25, 1}, [TVOUT_RGB_1920X1080I30] = {26, 1},
		[TVOUT_RGB_1366X768_60FPS] = {27, 1},
	};

	/* DF's no-boot-mode initialization explicitly selects 720p60. */
	if (boot == -1) boot = TVOUT_MODE_720P60;
	if (boot < 0 || boot >= ARRAY_SIZE(modes)) return -EINVAL;
	*timing = modes[boot][0]; *aspect = modes[boot][1];
	return 0;
}

static int hdmi_open(struct inode *inode, struct file *file)
{
	int ret;

	mutex_lock(&hdmi_lock);
	ret = hdmi_ready ? 0 : -ENODEV;
	mutex_unlock(&hdmi_lock);
	return ret;
}

static int hdmi_release(struct inode *inode, struct file *file)
{
	return 0;
}

static __poll_t hdmi_poll(struct file *file, poll_table *wait)
{
	unsigned long flags;
	__poll_t mask;

	/* Install the waiter before sampling, including an event arriving while
	 * poll_wait registers it. Teardown wakes existing poll/epoll waiters.
	 */
	poll_wait(file, &hdmi_wait_queue, wait);
	spin_lock_irqsave(&hdmi_event_lock, flags);
	mask = !hdmi_ready ? EPOLLERR | EPOLLHUP :
		hdmi_events ? EPOLLIN | EPOLLRDNORM : 0;
	spin_unlock_irqrestore(&hdmi_event_lock, flags);
	return mask;
}

static int hdmi_ioctl(struct inode *inode, struct file *file,
		      unsigned int cmd, unsigned long arg)
{
	void __user *user = (void __user *)arg;
	struct HDMI_VIC_AR mode;
	struct HDMI_Audio_Param audio;
	CSTVOUT_HDMI_CEC_SEND_MESSAGE message;
	unsigned long flags;
	unsigned int events;
	unsigned char logical, capture[2];
	int value, ret = 0;

	if (mutex_lock_interruptible(&hdmi_lock))
		return -ERESTARTSYS;
	if (!hdmi_ready) {
		ret = -ENODEV;
		goto out;
	}
	switch (cmd) {
	case HDMI_ENA:
		if (copy_from_user(&value, user, sizeof(value))) { ret = -EFAULT; break; }
		if (!!value != hdmi_dev->task_running) {
			hdmi_dev->task_running = !!value;
			if (value)
				hdmi_wakeup_flag = 1;
			else
				siiTXWakeUp(OFF);
		}
		break;
	case HDMI_SET_AUDIO:
		if (copy_from_user(&audio, user, sizeof(audio))) { ret = -EFAULT; break; }
		if (!hdmi_audio_valid(&audio)) { ret = -EINVAL; break; }
		HDMISetAudio(audio.AudioFsId, audio.AudioTypeId,
			     audio.AudioLenId, audio.AudioChannelId);
		break;
	case HDMI_SETMODE:
		if (copy_from_user(&mode, user, sizeof(mode))) { ret = -EFAULT; break; }
		/* The SDK transmitter maps timing IDs 1..28 and has a mode-0
		 * fallback. Keep those IDs, including its 1080p30 extension.
		 */
		if (mode.timing < 0 || mode.timing > sii9030_V1920x1080p_25Hz ||
		    mode.ar < HDMI_ASPECT_4x3 || mode.ar > HDMI_ASPECT_NONE) {
			ret = -EINVAL; break;
		}
		timingvideomode = mode.timing;
		PictureAspectRatio = mode.ar;
		break;
	case HDMI_CHECKEVENT:
		/* Pop before usercopy: a newly posted equal bit must survive this
		 * read. Restore the snapshot on EFAULT without erasing new bits.
		 */
		spin_lock_irqsave(&hdmi_event_lock, flags);
		events = hdmi_events;
		hdmi_events = 0;
		spin_unlock_irqrestore(&hdmi_event_lock, flags);
		if (copy_to_user(user, &events, sizeof(events))) {
			hdmi_wake_up(events);
			ret = -EFAULT;
		}
		break;
	case HDMI_GETEDIDDATALEN:
	case HDMI_GETEDIDDATA:
		/* EDID's byte extension count reserves 0xff for a read error;
		 * the allocator uses (extensions + 1) * 128. Share hdmi_lock.
		 */
		if (EDID_Raw_Data_Length < 0 || EDID_Raw_Data_Length > 255 * 128 ||
		    (EDID_Raw_Data_Length && !EDID_Raw_Data)) { ret = -EIO; break; }
		if (cmd == HDMI_GETEDIDDATALEN)
			ret = copy_to_user(user, &EDID_Raw_Data_Length, sizeof(int)) ? -EFAULT : 0;
		else if (EDID_Raw_Data_Length)
			ret = copy_to_user(user, EDID_Raw_Data, EDID_Raw_Data_Length) ? -EFAULT : 0;
		break;
	case HDMI_CEC_ENABLE:
		if (get_user(value, (int __user *)user)) { ret = -EFAULT; break; }
		if (value) { SI_CecInit(); EnableCECSupport(); }
		else { clear_capture_id(); DisableCECSupport(); }
		break;
	case HDMI_ENA_VENDORSPECIFICIF:
		if (copy_from_user(&value, user, sizeof(value))) { ret = -EFAULT; break; }
		if (!HDMI_Enable_VendorSpecificIF(value)) ret = -EIO;
		break;
	case HDMI_DIS_VENDORSPECIFICIF:
		if (!HDMI_Disable_VendorSpecificIF()) ret = -EIO;
		break;
	case HDMI_CHECKCECSUPPORT:
		value = CECIsSupported();
		ret = copy_to_user(user, &value, sizeof(value)) ? -EFAULT : 0;
		break;
	case HDMI_CHECKCECSTATUS:
		value = si_CecCheckTaskStatus();
		ret = copy_to_user(user, &value, sizeof(value)) ? -EFAULT : 0;
		break;
	case HDMI_CEC_ONETOUCHPLAY:
		if (!SI_CecOneTouchPlay()) ret = -EIO;
		break;
	case HDMI_CEC_SETLA:
		if (copy_from_user(&logical, user, sizeof(logical))) { ret = -EFAULT; break; }
		if (logical > 0xf) { ret = -EINVAL; break; }
		SI_CecSetSrcLA(logical);
		break;
	case HDMI_CEC_SETCAPTUREID:
		if (copy_from_user(capture, user, sizeof(capture))) { ret = -EFAULT; break; }
		SI_CecSetCaptureID(capture);
		break;
	case HDMI_CEC_GETACKSTATUS:
		value = si_CecGetACKStatus();
		ret = copy_to_user(user, &value, sizeof(value)) ? -EFAULT : 0;
		break;
	case HDMI_CEC_CLEARACKSTATUS:
		si_CecClearTxStatus();
		break;
	case HDMI_CEC_SENDMESSAGE:
		if (copy_from_user(&message, user, sizeof(message))) { ret = -EFAULT; break; }
		/* The SDK ABI has 16 bytes, but CPI's operand count is 4 bits. */
		if (message.arg_count > 0xf || message.arg_count > sizeof(message.args) ||
		    (unsigned int)message.dst_la > 0xf || (unsigned int)message.opcode > 0xff) {
			ret = -EINVAL; break;
		}
		si_CecSendMessage_api(message.opcode, message.dst_la, message.arg_count, message.args);
		break;
	case HDMI_CEC_READMESSAGE:
		ret = copy_to_user(user, &cec_recv_msg, sizeof(cec_recv_msg)) ? -EFAULT : 0;
		break;
	default:
		ret = -ENOTTY;
	}
out:
	mutex_unlock(&hdmi_lock);
	return ret;
}

CNC_IOCTL_WRAPPER(hdmi_ioctl);

static struct file_operations hdmi_fops = {
	.owner = THIS_MODULE,
	.open = hdmi_open,
	.release = hdmi_release,
	.unlocked_ioctl = hdmi_ioctl_unlocked,
	.poll = hdmi_poll,
};

/* Caller owns hdmi_lock; poll/event callbacks use the separate spinlock. */
static void hdmi_set_ready(bool ready)
{
	unsigned long flags;

	spin_lock_irqsave(&hdmi_event_lock, flags);
	hdmi_events = 0;
	hdmi_ready = ready;
	spin_unlock_irqrestore(&hdmi_event_lock, flags);
	if (!ready)
		wake_up_interruptible(&hdmi_wait_queue);
}

static int __init cnc_hdmi_init(void)
{
	struct device *device;
	int ret;

	if (!hdmi_kernel_control) {
		pr_info("CNC1800L HDMI: retained legacy userspace control mode\n");
		return 0;
	}
	mutex_lock(&hdmi_lock);
	if (hdmi_dev) { ret = -EBUSY; goto out; }
	hdmi_set_ready(false);
	ret = hdmi_boot_mode(outputmode, &timingvideomode, &PictureAspectRatio);
	if (ret) goto out;
	hdmi_dev = kzalloc(sizeof(*hdmi_dev), GFP_KERNEL);
	if (!hdmi_dev) { ret = -ENOMEM; goto out; }
	hdmi_reg_addr = (__iomem char *)VA_HDMI_BASE;
	ret = register_chrdev(HDMI_MAJOR, "cnc1800l_hdmi", &hdmi_fops);
	if (ret < 0)
		goto err_state;
	hdmi_class = class_create("cnc1800l_hdmi");
	if (IS_ERR(hdmi_class)) {
		ret = PTR_ERR(hdmi_class); hdmi_class = NULL;
		goto err_chrdev;
	}
	device = device_create(hdmi_class, NULL, MKDEV(HDMI_MAJOR, HDMI_MINOR), NULL, "cnc_hdmi");
	if (IS_ERR(device)) { ret = PTR_ERR(device); goto err_class; }
	ret = HDMISecureChip();
	if (ret < 0)
		goto err_device;
	siiTXHDCPEnable = ret > 0;
	hdmi_wakeup_flag = 0;
	siiTXInputAudioFs = HDMI_AUDIO_48KHz;
	siiTXInputAudioType = HDMI_AUDIO_I2S;
	siiTXInputAudioSampleLength = HDMI_AUDIO_24BIT;
	siiTXInputAudioChannel = HDMI_AUDIO_2_CHANNEL;
	timingvideomode_current = timingvideomode;
	siiTX.is_first_time = outputmode != -1;
	/* Initialize before publishing: early ioctls must not be overwritten by
	 * a worker starting after the caller has set its audio/video format.
	 */
	siiTXInitParameter();
	ChangeInitVideoMode(timingvideomode);
	siiTX.siiTXHDCPEnable = siiTXHDCPEnable;
	hdmi_dev->task_running = 1;
	hdmi_dev->task = kthread_create(hdmi_main, NULL, "cnc1800l_hdmi");
	if (IS_ERR(hdmi_dev->task)) {
		ret = PTR_ERR(hdmi_dev->task); hdmi_dev->task = NULL;
		goto err_device;
	}
	hdmi_set_ready(true);
	wake_up_process(hdmi_dev->task);
	ret = 0;
	goto out;
err_device:
	device_destroy(hdmi_class, MKDEV(HDMI_MAJOR, HDMI_MINOR));
err_class:
	class_destroy(hdmi_class); hdmi_class = NULL;
err_chrdev:
	unregister_chrdev(HDMI_MAJOR, "cnc1800l_hdmi");
err_state:
	hdmi_reg_addr = NULL;
	kfree(hdmi_dev); hdmi_dev = NULL;
out:
	mutex_unlock(&hdmi_lock);
	return ret;
}

static void __exit cnc_hdmi_exit(void)
{
	struct task_struct *task;

	mutex_lock(&hdmi_lock);
	if (!hdmi_dev) { mutex_unlock(&hdmi_lock); return; }
	hdmi_set_ready(false);
	hdmi_dev->task_running = 0;
	task = hdmi_dev->task;
	mutex_unlock(&hdmi_lock);
	/* The worker also takes hdmi_lock. Never join it while holding it. */
	kthread_stop(task);
	mutex_lock(&hdmi_lock);
	siiTXWakeUp(OFF);
	device_destroy(hdmi_class, MKDEV(HDMI_MAJOR, HDMI_MINOR));
	class_destroy(hdmi_class); hdmi_class = NULL;
	unregister_chrdev(HDMI_MAJOR, "cnc1800l_hdmi");
	hdmi_reg_addr = NULL;
	kfree(hdmi_dev); hdmi_dev = NULL;
	kfree(EDID_Raw_Data); EDID_Raw_Data = NULL;
	EDID_Raw_Data_Length = 0;
	mutex_unlock(&hdmi_lock);
}

int HDMISetVideo(unsigned int VideoTimingId,unsigned int PictureAspectId)
{
	timingvideomode          = VideoTimingId;
	PictureAspectRatio       = PictureAspectId;
	siiTX.is_first_time = 0;
	printk("HDMISetVideo: timingvideomode = %d, PictureAspectRatio = %d\n",timingvideomode,PictureAspectRatio);
	return 1;
}

int HDMISetAudio(unsigned int AudioFsId,unsigned int AudioTypeId,unsigned int AudioLenId,unsigned int AudioChannelId)
{

	// Parameters changed if different than 0xFFFFFFFF. Thus, you do not need to know the correct value of all parameters
	// to change a specific parameter
	if(AudioFsId != 0xFFFFFFFF)         siiTXInputAudioFs           =AudioFsId;
	if(AudioTypeId != 0xFFFFFFFF)       siiTXInputAudioType         =AudioTypeId;
	if(AudioLenId != 0xFFFFFFFF)        siiTXInputAudioSampleLength =AudioLenId;
	if(AudioChannelId != 0xFFFFFFFF)    siiTXInputAudioChannel      =AudioChannelId;
#if 0
	printk("HDMISetAudio : siiTXOutputMode = %d\n",siiTX.siiTXOutputMode);
	if((siiTXInputAudioFs != siiTX.siiTXInputAudioFs)
			|| (siiTXInputAudioType != siiTX.siiTXInputAudioType)
			|| (siiTXInputAudioSampleLength != siiTX.siiTXInputAudioSampleLength)
			|| (siiTXInputAudioChannel != siiTX.siiTXInputAudioChannel))
	{
		printk("HDMISetAudio   : %d,%d,%d,%d\n",siiTXInputAudioFs,siiTX.siiTXInputAudioFs,siiTXInputAudioType,siiTX.siiTXInputAudioType);
		printk(".................................................\n");
		printk("HDMISetAudio    :%d,%d,%d,%d\n",siiTXInputAudioSampleLength,siiTX.siiTXInputAudioSampleLength,siiTXInputAudioChannel,siiTX.siiTXInputAudioChannel);
		printk(".....change Audio Format.......................\n");
		printk(".................................................\n");
		siiTX.siiTXInputAudioFs           = siiTXInputAudioFs;
		siiTX.siiTXInputAudioType         = siiTXInputAudioType;
		siiTX.siiTXInputAudioSampleLength = siiTXInputAudioSampleLength;
		siiTX.siiTXInputAudioChannel      = siiTXInputAudioChannel;

		siiTXInitAudioPart();
		siiTXSetAudioPath();
	}
#endif
	DEBUG_PRINTK("6666666666666666666666666666666666666666666666666666666666    :siiTXInputAudioFs = %d\n",siiTXInputAudioFs);
	return 1;
}

//extern hpd_callback_function hpd_callback;
//CSTVOUT_HDMI_HPD_NOTIFYEVENT actual_event;
//char plugging;

int HDMI_Enable_VendorSpecificIF(int format)
{
	siiTXSetVendorSpecificInfoFramePacket(format);

	return siiTXEnableInfoFrame(VENDORSPEC_TYPE);
}

int HDMI_Disable_VendorSpecificIF(void)
{
	return siiTXDisableInfoFrame(VENDORSPEC_TYPE);
}

/* The caller serializes transmitter algorithms and EDID ownership with ioctls. */
static void hdmi_step_locked(void)
{
    unsigned int timingvideomode_temp;
    unsigned int siiTXInputAudioFs_temp, siiTXInputAudioType_temp;
    unsigned int siiTXInputAudioSampleLength_temp, siiTXInputAudioChannel_temp;

    lockdep_assert_held(&hdmi_lock);
    if (!hdmi_ready || !hdmi_dev->task_running)
        return;
		siiTX.siiTXHDCPEnable=siiTXHDCPEnable;
		siiTXTaskHandler();

#if 0
		if(hpd_callback != NULL){
			plugging = plug_check;
			plug_check = (siiTX.siiTXOutputState>0)?1:0;
			//		printk("\nHDMI cable plugged , plug_check = %d, plugging = %d, pid 0x%x\n",plug_check, plugging,getpid());
			if(plugging^plug_check){
				if(plug_check==1 ){
					actual_event = CSTVOUT_HDMI_PLUG_IN;
					printk("\nHDMI cable plugged in, plug_check = %d, plugging = %d, pid 0x%x\n",plug_check, plugging,getpid());
					hpd_callback(&actual_event);
				}else{
					actual_event = CSTVOUT_HDMI_PLUG_OUT;
					printk("\nHDMI cable plugged out, plug_check = %d, plugging = %d, pid 0x%x\n",plug_check, plugging,getpid());
					hpd_callback(&actual_event);
				}
			}
		}
#endif

		timingvideomode_temp             = timingvideomode;
		siiTXInputAudioType_temp         = siiTXInputAudioType;
		siiTXInputAudioFs_temp           = siiTXInputAudioFs;
		siiTXInputAudioSampleLength_temp = siiTXInputAudioSampleLength;
		siiTXInputAudioChannel_temp      = siiTXInputAudioChannel;

		//When change HDMI output video resolution,
		//we must set "siiTX.siiTXInputVideoMode" firstly, then call function "siiTX_HDMI_Init()"

		if((timingvideomode_temp != timingvideomode_current)||(hdmi_wakeup_flag))
		{
			DEBUG_PRINTK("timingvideomode_temp = %d,timingvideomode_current = %d\n",timingvideomode_temp,timingvideomode_current);
			DEBUG_PRINTK("................................................\n");
			DEBUG_PRINTK(".....change timingvideomode......:\n");
			DEBUG_PRINTK("................................................\n");
			hdmi_wakeup_flag = 0;
			if(siiTX.siiTXOutputState != CABLE_UNPLUG_){
				siiTXWakeUp( OFF );
				timingvideomode_current = timingvideomode_temp;
				ChangeInitVideoMode(timingvideomode_current);
				siiTX_HDMI_Init();
			}
		}

		if((siiTX.siiTXOutputMode == HDMI_Mode) &&
				((siiTXInputAudioFs_temp != siiTX.siiTXInputAudioFs)
				 || (siiTXInputAudioType_temp!=siiTX.siiTXInputAudioType)
				 || (siiTXInputAudioSampleLength_temp!=siiTX.siiTXInputAudioSampleLength)
				 || (siiTXInputAudioChannel_temp!=siiTX.siiTXInputAudioChannel)))
		{
			DEBUG_PRINTK("change Audio Format : %d,%d,%d,%d\n",siiTXInputAudioFs_temp,siiTX.siiTXInputAudioFs,siiTXInputAudioType_temp,siiTX.siiTXInputAudioType);
			DEBUG_PRINTK(".................................................\n");
			DEBUG_PRINTK("change Audio Format :%d,%d,%d,%d\n",siiTXInputAudioSampleLength_temp,siiTX.siiTXInputAudioSampleLength,siiTXInputAudioChannel_temp,siiTX.siiTXInputAudioChannel);
			DEBUG_PRINTK(".....change Audio Format.......................\n");
			DEBUG_PRINTK(".................................................\n");
			siiTX.siiTXInputAudioFs           = siiTXInputAudioFs_temp;
			siiTX.siiTXInputAudioType         = siiTXInputAudioType_temp;
			siiTX.siiTXInputAudioSampleLength = siiTXInputAudioSampleLength_temp;
			siiTX.siiTXInputAudioChannel      = siiTXInputAudioChannel_temp;

			DEBUG_PRINTK("siiTXInputAudioFs_temp = %d\n",siiTXInputAudioFs_temp);
			DEBUG_PRINTK("siiTXInputAudioType_temp = %d\n",siiTXInputAudioType_temp);
			DEBUG_PRINTK("siiTXInputAudioSampleLength_temp = %d\n",siiTXInputAudioSampleLength_temp);
			DEBUG_PRINTK("siiTXInputAudioChannel_temp = %d\n",siiTXInputAudioChannel_temp);

			siiTXInitAudioPart();
			siiTXSetAudioPath();
			siiTXSetAudioInfoFramePacket();
		}

}

static int hdmi_main(void *unused)
{
    while (!kthread_should_stop()) {
        mutex_lock(&hdmi_lock);
        hdmi_step_locked();
        mutex_unlock(&hdmi_lock);
        msleep(10);
    }
    return 0;
}

#define SECURITY_CFG_ADDR         0xFFFFF010
#define SECURITY_CFG_UID_OFFSET   0x4

// Determine whether the chip has HDCP 1.x security.
//
// This is kind of a kludge, but all chips that have a
// Unique ID programmed also have HDCP 1.x keys.
static int HDMISecureChip(void)
{
    void __iomem *address;
    u32 value;

    if (!request_mem_region(SECURITY_CFG_ADDR, 0x10, "security mem"))
        return -EBUSY;
    address = ioremap(SECURITY_CFG_ADDR, 0x10);
    if (!address) {
        release_mem_region(SECURITY_CFG_ADDR, 0x10);
        return -ENOMEM;
    }
    value = readl(address + SECURITY_CFG_UID_OFFSET);
    iounmap(address);
    release_mem_region(SECURITY_CFG_ADDR, 0x10);
    return value != 0;
}

int HDMIEnableHDCP(unsigned int Ena)
{
	if(Ena)
	{
		siiTXHDCPEnable =1;
	}
	else
	{
		siiTXHDCPEnable =0;
	}
	return 0;
}
#if 1
void HDMI_PowerDown(void)
{
	siiTXWakeUp( OFF );

	udelay(1000);
}
#endif

void hdmi_wake_up(int flag)
{
    unsigned long irqflags;
    bool posted = false;

    flag &= HDMI_EVENT_HPD_HIGH | HDMI_EVENT_HPD_LOW | HDMI_EVENT_CEC_MSG;
    spin_lock_irqsave(&hdmi_event_lock, irqflags);
    if (hdmi_ready && flag) {
        hdmi_events |= flag;
        posted = true;
    }
    spin_unlock_irqrestore(&hdmi_event_lock, irqflags);
    if (posted)
        wake_up_interruptible(&hdmi_wait_queue);
}

module_init(cnc_hdmi_init);
module_exit(cnc_hdmi_exit);

MODULE_AUTHOR("peng.xu@caviumnetworks.com");
MODULE_DESCRIPTION("HDMI driver for CNC1800L");
MODULE_VERSION("1.0.0");
MODULE_LICENSE("GPL");

