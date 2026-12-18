/* Kbuild supplies generated autoconf definitions. */
#include <linux/module.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/fs.h>
//#include <linux/devfs_fs_kernel.h>
#include <linux/miscdevice.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include <linux/semaphore.h>
#include <linux/mutex.h>
#include <linux/bitmap.h>
#include <linux/lockdep.h>
#include <linux/mm.h>
#include <linux/interrupt.h>
#include <linux/sched.h>
#include <linux/poll.h>
#include <linux/spinlock.h>
#include <linux/delay.h>
#include <linux/sched.h>
#include <linux/interrupt.h>
#include <linux/proc_fs.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/cnc1800l-security.h>
#include <linux/string.h>
#include <linux/platform_device.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <linux/signal.h>
#include <mach/mux.h>


#include <mach/hardware.h>
#include "xport_drv1800.h"
#include "xport_dma1800.h"
#include "xport_mips1800.h"
#include "xport_filter1800.h"


#define MAX_FW_DATA_SIZE 2048*4
#define MAX_FW_TEXT_SIZE  3072*4
#define XPORT_FW_LOAD BIT(0)
#define XPORT_FW_CONFIGURE BIT(1)
#define  TS_SIZE      	188


#define SLEEP_TIMEOUT 2  /* sec*/

void __iomem *xport_regs_base;
void __iomem *xport_mem_base;

#define DEBUG_ON()




static struct class *cnc180x_xport_class;
static struct platform_device *xport_pdev;

static unsigned int irq0_dev_id = XPORT_IRQ0_ID;
static unsigned int irq1_dev_id = XPORT_IRQ1_ID;
static unsigned int xport_irq_numbers[2];

static unsigned int crc_err_idx = 0x0000ffff;
static unsigned int last_crc_error_idx = -1;

/* Lock order: input control, DMA semaphore, MCU transaction mutex. Never
 * retain input control while waiting for ring space or a DMA interrupt.
 */
static DEFINE_MUTEX(xport_input_lock);
static u32 xport_input_generation[XPORT_MAX_CHL_NUM];
static bool xport_input_faulted[XPORT_MAX_CHL_NUM];
static unsigned int xport_input_type[XPORT_MAX_CHL_NUM];
static unsigned int xport_input_packet_size[XPORT_MAX_CHL_NUM] = { TS_SIZE, TS_SIZE };
static bool xport_fw_loaded, xport_fw_ready;
static DECLARE_BITMAP(xport_filter_opened, MAX_FILTER_NUM);


static DECLARE_WAIT_QUEUE_HEAD(crc_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq1_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma1_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma2_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma3_wait_queue);

static wait_queue_head_t filter_wait_queue[MAX_FILTER_NUM];

void xport_writeb(int a,int v)
{
	writeb(v, xport_regs_base + __OFFSET_ADDR__(a)); udelay(5);
}


void xport_writew(int a,int v)
{
	writew(v, xport_regs_base + __OFFSET_ADDR__(a)); udelay(5);
}

void xport_writel(int a,int v)
{
	writel(v, xport_regs_base + __OFFSET_ADDR__(a)); udelay(5);
}

unsigned char xport_readb(int a)
{
	return readb( xport_regs_base    + __OFFSET_ADDR__(a) );
}

unsigned short xport_readw(int a)
{
	return readw( xport_regs_base    + __OFFSET_ADDR__(a) );
}

/*read data from mem mapped from usr space's device to kernel*/
unsigned int xport_readl(int a)
{
	return readl( xport_regs_base    + __OFFSET_ADDR__(a) );
}


EXPORT_SYMBOL(xport_readb);
EXPORT_SYMBOL(xport_readw);
EXPORT_SYMBOL(xport_readl);
EXPORT_SYMBOL(xport_writeb);
EXPORT_SYMBOL(xport_writew);
EXPORT_SYMBOL(xport_writel);


/* Caller owns the transport MCU transaction lock throughout upload. */
static int __xport_load_firmware(bool *changed)
{
	const struct firmware *data = NULL, *text = NULL;
	size_t offset;
	int ret;

	ret = request_firmware(&data, "xport_fw_data.bin", &xport_pdev->dev);
	if (ret)
		goto out;
	if (!data || !data->size || data->size > MAX_FW_DATA_SIZE || data->size % sizeof(u32)) {
		ret = -EINVAL;
		goto out;
	}
	ret = request_firmware(&text, "xport_fw_text.bin", &xport_pdev->dev);
	if (ret)
		goto out;
	if (!text || !text->size || text->size > MAX_FW_TEXT_SIZE || text->size % sizeof(u32)) {
		ret = -EINVAL;
		goto out;
	}
	/* No hardware writes until both images are present and valid. Preserve
	 * the SDK's complete data-RAM padding and exact text transfer length.
	 */
	*changed = true;
	WRITE_ONCE(xport_fw_ready, false);
	xport_writel(MIPS_FW_EN, 1);
	for (offset = 0; offset < data->size; offset += sizeof(u32))
		xport_writel(MIPS_FW_WRITE_DATA + offset, get_unaligned_le32(data->data + offset));
	for (; offset < MAX_FW_DATA_SIZE; offset += sizeof(u32))
		xport_writel(MIPS_FW_WRITE_DATA + offset, 0);
	for (offset = 0; offset < text->size; offset += sizeof(u32))
		xport_writel(MIPS_FW_WRITE_INST + offset, get_unaligned_le32(text->data + offset));
	xport_writel(MIPS_FW_EN, 0);
	xport_fw_loaded = true;
	ret = 0;
out:
	release_firmware(text);
	release_firmware(data);
	return ret;
}

#if 0 // majia add these macro in mem_define.h
/**get buf from mips for xport psi component region**/
#define AUDIO_CAB_REGION	AUDIO_STUFF_REGION
#if (BASE_DDR_ADDR==0x8000000)
#define AUDIO_CAB_SIZE	(0x18000*1)
#define AUDIO_PTS_SIZE	(0x3000*1)
#else
#define AUDIO_CAB_SIZE	(0x18000*4)
#define AUDIO_PTS_SIZE	(0x3000*4)
#endif
#define AUDIO_PTS_REGION	(AUDIO_CAB_REGION + AUDIO_CAB_SIZE)
#endif

static int __xport_config_buf(void)
{
	static const struct { unsigned int command, value; } setup[] = {
		{ MIPS_CHL_BUF_LOW_ADDR(0), VIDEO_CPB_REGION },
		{ MIPS_CHL_BUF_UP_ADDR(0), VIDEO_CPB_REGION + VIDEO_CPB_SIZE/VIDEO_NUM },
		{ MIPS_CHL_DIR_LOW_ADDR(0), VIDEO_CPB_DIR_REGION },
		{ MIPS_CHL_DIR_UP_ADDR(0), VIDEO_CPB_DIR_REGION + VIDEO_CPB_DIR_SIZE/VIDEO_NUM },
		{ MIPS_CHL_BUF_LOW_ADDR(1), VIDEO_CPB_REGION + VIDEO_CPB_SIZE/VIDEO_NUM },
		{ MIPS_CHL_BUF_UP_ADDR(1), VIDEO_CPB_REGION + (VIDEO_CPB_SIZE/VIDEO_NUM)*2 },
		{ MIPS_CHL_DIR_LOW_ADDR(1), VIDEO_CPB_DIR_REGION + VIDEO_CPB_DIR_SIZE/VIDEO_NUM },
		{ MIPS_CHL_DIR_UP_ADDR(1), VIDEO_CPB_DIR_REGION + (VIDEO_CPB_DIR_SIZE/VIDEO_NUM)*2 },
		{ MIPS_CHL_DIR_LOW_ADDR(XPORT_AV_CHNL_NUM), AUDIO_CAB_REGION },
		{ MIPS_CHL_DIR_UP_ADDR(XPORT_AV_CHNL_NUM), AUDIO_CAB_REGION + (AUDIO_CAB_SIZE/AUDIO_NUM) },
		{ MIPS_CHL_BUF_LOW_ADDR(XPORT_AV_CHNL_NUM), AUDIO_PTS_REGION },
		{ MIPS_CHL_BUF_UP_ADDR(XPORT_AV_CHNL_NUM), AUDIO_PTS_REGION + (AUDIO_PTS_SIZE/AUDIO_NUM) },
		{ MIPS_CHL_EXTERNAL_BASE(0), MIPS_EXTERNAL_BASE_ADDR },
	};
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(setup); i++) {
		ret = xport_mips_write_locked(setup[i].command, setup[i].value);
		if (ret)
			return ret;
	}
	return xport_mips_wait_idle_locked();
}

/* The input lock excludes CPU producers and native/raw control operations.
 * The MCU transaction lock also excludes the exported mailbox helpers.
 */
static int xport_firmware_update(unsigned int operation)
{
	bool changed = false, configured = false;
	u32 enabled;
	unsigned int channel;
	int ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;

	if (ret)
		return ret;
	if (!(operation & XPORT_FW_LOAD) && !xport_fw_loaded) {
		ret = -EPIPE;
		goto unlock_input;
	}
	for (channel = 0; channel < XPORT_MAX_CHL_NUM; channel++) {
		if ((xport_readl(IN_CHL_CFG_ADDR(channel)) & BIT(31)) ||
		    (xport_readl(XPORT_TUNER_EN) & BIT(channel))) {
			ret = -EBUSY;
			goto unlock_input;
		}
	}
	ret = xport_dma_quiesce_begin();
	if (ret)
		goto unlock_input;
	ret = xport_mips_transaction_begin();
	if (ret)
		goto unlock_dma;
	/* A faulted/partially initialized firmware cannot have been enabled
	 * through the driver. A ready firmware must prove every output idle.
	 */
	if (xport_fw_ready) {
		for (channel = 0; channel < XPORT_AV_CHNL_NUM * 2 + MAX_FILTER_NUM; channel++) {
			u32 command = channel < XPORT_AV_CHNL_NUM * 2 ?
				MIPS_CHL_EN(channel) :
				(XPORT_AV_CHNL_NUM << 9) + ((channel - XPORT_AV_CHNL_NUM * 2) << 8);

			ret = xport_mips_read_locked(command, &enabled, NULL);
			if (ret)
				goto unlock_mips;
			if (enabled & BIT(31)) {
				ret = -EBUSY;
				goto unlock_mips;
			}
		}
	}
	if (operation & XPORT_FW_LOAD) {
		ret = __xport_load_firmware(&changed);
		if (ret)
			goto unlock_mips;
	}
	if (operation & XPORT_FW_CONFIGURE) {
		changed = true;
		WRITE_ONCE(xport_fw_ready, false);
		ret = __xport_config_buf();
		for (channel = 0; !ret && channel < XPORT_MAX_CHL_NUM; channel++)
			ret = xport_mips_write_locked(MIPS_INCHL_TYPE | (channel << 8), xport_input_type[channel]);
		if (!ret)
			ret = xport_mips_wait_idle_locked();
		configured = !ret;
	}
unlock_mips:
	if (changed) {
		int reset_error = xport_dma_quiesce_reset();

		xport_filter_firmware_reset();
		if (!ret)
			ret = reset_error;
		if (configured && !ret) {
			for (channel = 0; channel < XPORT_MAX_CHL_NUM; channel++)
				WRITE_ONCE(xport_input_faulted[channel], false);
			WRITE_ONCE(xport_fw_ready, true);
		}
	}
	xport_mips_transaction_end();
unlock_dma:
	xport_dma_quiesce_end();
unlock_input:
	if (changed)
		for (channel = 0; channel < XPORT_MAX_CHL_NUM; channel++)
			WRITE_ONCE(xport_input_generation[channel], xport_input_generation[channel] + 1);
	mutex_unlock(&xport_input_lock);
	if (changed) {
		wake_up_interruptible(&irq0_dma0_wait_queue);
		wake_up_interruptible(&irq0_dma1_wait_queue);
	}
	return ret;
}

static int xport_load_firmware(void)
{
	return xport_firmware_update(XPORT_FW_LOAD);
}

static int xport_config_buf(void)
{
	return xport_firmware_update(XPORT_FW_CONFIGURE);
}

static int xport_firmware_initialize(void)
{
	return xport_firmware_update(XPORT_FW_LOAD | XPORT_FW_CONFIGURE);
}


/**initialize xport input channel register status**/
static int xport_hw_init(void)
{
	xport_writel(IN_CHL0_BASE_ADDR, (XPORT_CHL0_BASE_ADDR_DEF >> 3));
	xport_writel(IN_CHL0_CFG_ADDR, IN_CHL0_CFG_DEF);
	xport_writel(IN_CHL0_CFG_ADDR, IN_CHL0_CFG_DEF);

	xport_writel(IN_CHL1_BASE_ADDR, (IN_CHL1_BASE_ADDR_DEF >> 3));
	xport_writel(IN_CHL1_CFG_ADDR, IN_CHL1_CFG_DEF);
	xport_writel(IN_CHL1_CFG_ADDR, IN_CHL1_CFG_DEF);

	xport_writel(XPORT_CFG_ADDR1,
			XPORT_CFG1_OUT_CHL0_LINE_SYNC |
			XPORT_CFG1_OUT_CHL1_LINE_SYNC |
			XPORT_CFG1_OUT_CHL2_LINE_SYNC |
			XPORT_CFG1_OUT_CHL3_LINE_SYNC);

	xport_writel(CLK0_PWM_CTRL_ADDR, 0x2);      // for high

	return 0;
}


/**initialize and activate irq0 signal of xport module**/
static irqreturn_t xport_irq0(int irq, void *dev_id)
{
	unsigned int irq_reg0;
	unsigned int idx;
	unsigned int i;

	irq_reg0 = xport_readl(XPORT_INT_REG_ADDR0);
	xport_writel(XPORT_INT_CLS_ADDR0, irq_reg0);

	idx = xport_readl(XPORT_INT_EXT_ADDR);
	xport_writel(XPORT_INT_EXT_ADDR, xport_readl(XPORT_INT_EXT_ADDR) ^ idx);

	if (irq_reg0 & XPORT_IRQ0_DMA0_EMPTY_MSK)
	{
		wake_up_interruptible(&irq0_dma0_wait_queue);
	}

	if (irq_reg0 & XPORT_IRQ0_DMA1_EMPTY_MSK)
	{
		wake_up_interruptible(&irq0_dma1_wait_queue);
	}

	if (irq_reg0 & XPORT_IRQ0_DMA2_EMPTY_MSK)
	{
		wake_up_interruptible(&irq0_dma2_wait_queue);
	}

	if (irq_reg0 & XPORT_IRQ0_DMA3_EMPTY_MSK)
	{
		wake_up_interruptible(&irq0_dma3_wait_queue);
	}

	if (irq_reg0 & XPORT_IRQ0_CRC_NOTIFY)
	{
		crc_err_idx = (irq_reg0 & XPORT_IRQ0_CRC_INDEX)>>XPORT_IRQ0_CRC_IDX_SHIFT;
		wake_up_interruptible(&crc_wait_queue);
	}

	if(irq_reg0 & XPORT_IRQ0_FILTER_NOTIFY)
	{
		for(i = 32; i < MAX_FILTER_NUM; i++)
		{
			if(idx & 0x1)
			{
				wake_up_interruptible(&filter_wait_queue[i]);
			}
			idx >>= 1;
		}
	}

	wake_up_interruptible(&irq0_wait_queue);
	return IRQ_HANDLED;
}


/**initialize and activate irq1 signal of xport module**/
static irqreturn_t xport_irq1(int irq, void *dev_id)
{
	unsigned int i;
	unsigned int irq_reg1;

	irq_reg1 = xport_readl(XPORT_INT_REG_ADDR1);
	xport_writel(XPORT_INT_CLS_ADDR1, irq_reg1);

	for (i = 0; i < 32; i++)
	{
		if (irq_reg1 & 1)
		{
			wake_up_interruptible(&filter_wait_queue[i]);
		}
		irq_reg1 >>= 1;
	}

	wake_up_interruptible(&irq1_wait_queue);

	return IRQ_HANDLED;
}

/***initialize xport device object***/
static int xport_open(struct inode *inode, struct file *file)
{
	unsigned int filter_index;
	XPORT_DEV *xport_dev = NULL;
	unsigned int chl_id = 0;
	int ret;

	xport_dev = kzalloc(sizeof(XPORT_DEV), GFP_KERNEL);

	if(xport_dev == NULL)
	{
		//printk("func:%s  line:%d chl_id:%d \n",__FUNCTION__,__LINE__,chl_id);
		return -EBUSY;
	}
	xport_dev->dev_minor = iminor(inode);

	chl_id = (int)(xport_dev->dev_minor-XPORT_MINOR_CHL(0));

	//printk("chl_id:%d,dma_id:%d \n",chl_id,dma_id);

	if(chl_id>=0 && chl_id <XPORT_MAX_CHL_NUM)
	{
		//printk("func:%s  line:%d chl_id:%d \n",__FUNCTION__,__LINE__,chl_id);
		//xport_dev->irq_wait_queue_ptr = (dma_id?(&irq0_dma1_wait_queue):(&irq0_dma0_wait_queue));
		xport_dev->irq_wait_queue_ptr = chl_id==0?&irq0_dma0_wait_queue:&irq0_dma1_wait_queue;

		ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;
		if (!ret) {
			ret = xport_dma_channel_get(chl_id);
			if (!ret) {
				xport_dev->stream_type = xport_input_type[chl_id];
				xport_dev->packet_size = xport_input_packet_size[chl_id];
				WRITE_ONCE(xport_input_generation[chl_id], xport_input_generation[chl_id] + 1);
			}
			mutex_unlock(&xport_input_lock);
		}
		if (ret) {
			kfree(xport_dev);
			return ret;
		}
	}
	else if ((xport_dev->dev_minor >= XPORT_MINOR_FT_BASE)
			&& (xport_dev->dev_minor < (XPORT_MINOR_FT_BASE + MAX_FILTER_NUM)))
	{
		filter_index = xport_dev->dev_minor - XPORT_MINOR_FT_BASE;
		xport_dev->filter_type = FILTER_TYPE_NUKOWN;
		xport_dev->irq_wait_queue_ptr = &filter_wait_queue[filter_index];
		ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;
		if (!ret) {
			if (test_bit(filter_index, xport_filter_opened))
				ret = -EBUSY;
			else
				ret = xport_fw_ready ? xport_filter_reset(filter_index) : -EIO;
			if (!ret)
				__set_bit(filter_index, xport_filter_opened);
			mutex_unlock(&xport_input_lock);
		}
		if (ret) {
			kfree(xport_dev);
			return ret;
		}
	}
	else
		xport_dev->irq_wait_queue_ptr = NULL;

	spin_lock_init(&(xport_dev->spin_lock));
	sema_init(&(xport_dev->xport_sem), 1);
	file->private_data = (void *) xport_dev;

	return 0;
}

static int xport_release(struct inode *inode, struct file *file)
{
	XPORT_DEV *xport_dev = file->private_data;
	unsigned int mnr =	xport_dev->dev_minor;
	unsigned int regs_val = 0;
	unsigned int tmp_val = 0;
	unsigned int mask_val = 0;
	unsigned int filter_index;

	if(xport_dev->dev_minor >= XPORT_MINOR_CHL(0) &&
			xport_dev->dev_minor < XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM))
	{
		mutex_lock(&xport_input_lock);
		// disable xport input channel
		tmp_val = xport_readl(IN_CHL_CFG_ADDR(xport_dev->dev_minor-XPORT_MINOR_CHL(0)));
		tmp_val &= ~0x80000000;
		xport_writel(IN_CHL_CFG_ADDR(xport_dev->dev_minor-XPORT_MINOR_CHL(0)),tmp_val);

		// disable tuner input channel
		mask_val = 0x1 << (mnr - XPORT_MINOR_CHL(0));
		tmp_val = xport_readl(XPORT_TUNER_EN);
		tmp_val &= ~mask_val;
		xport_writel(XPORT_TUNER_EN, tmp_val);

		// disable DMA
		mask_val = 0x3 << (8 * (mnr - XPORT_MINOR_CHL(0)));
		tmp_val = xport_readl(XPORT_CFG_ADDR0);
		tmp_val &= ~mask_val;
		xport_writel(XPORT_CFG_ADDR0, tmp_val);

		/* Do not recycle ring contents while an earlier list may still be
		 * in flight. Reopening that retired input waits for an idle head.
		 */
		regs_val = xport_dev->dev_minor - XPORT_MINOR_CHL(0);
		xport_dma_channel_put(regs_val);
		WRITE_ONCE(xport_input_generation[regs_val], xport_input_generation[regs_val] + 1);
		mutex_unlock(&xport_input_lock);
		wake_up_interruptible(xport_dev->irq_wait_queue_ptr);
		printk("xport channel %d has been released. \n", regs_val);
	}
	else if ((xport_dev->dev_minor >= XPORT_MINOR_FT_BASE)
			&& (xport_dev->dev_minor < (XPORT_MINOR_FT_BASE + MAX_FILTER_NUM)))
	{
		filter_index = xport_dev->dev_minor - XPORT_MINOR_FT_BASE;
		mutex_lock(&xport_input_lock);
		if (xport_fw_ready)
			xport_filter_reset(filter_index);
		__clear_bit(filter_index, xport_filter_opened);
		mutex_unlock(&xport_input_lock);
		printk("xport filter %d has been released. \n", filter_index);
	}

	// free structure
	kfree(file->private_data);
	file->private_data = NULL;
	return 0;
}


static ssize_t xport_read(struct file *file, char __user * buffer, size_t len, loff_t * offset)
{
	unsigned int addr;
	unsigned int filter_index;
	ssize_t ret = -EFAULT;

	XPORT_DEV *xport_dev = file->private_data;

	if (!len)
		return 0;
	if (likely((xport_dev->dev_minor >= XPORT_MINOR_FT_BASE)
				&& (xport_dev->dev_minor < (XPORT_MINOR_FT_BASE + MAX_FILTER_NUM)))) {

		filter_index = xport_dev->dev_minor - XPORT_MINOR_FT_BASE;

		if (mutex_lock_interruptible(&xport_input_lock))
			return -ERESTARTSYS;
		if (!xport_fw_ready) {
			mutex_unlock(&xport_input_lock);
			return -EIO;
		}
		if (unlikely(xport_dev->filter_type == FILTER_TYPE_NUKOWN)) {
			mutex_unlock(&xport_input_lock);
			return -EFAULT;
		}
		if (down_interruptible(&xport_dev->xport_sem)) {
			mutex_unlock(&xport_input_lock);
			return -ERESTARTSYS;
		}

		switch (xport_dev->filter_type) {
		case FILTER_TYPE_SECTION:
			ret = xport_filter_read_section_data(filter_index, buffer, len);
			break;
		case FILTER_TYPE_PES:
			ret = xport_filter_read_pes_data(filter_index, buffer, len);
			break;
		default:
			ret = xport_filter_read_data(filter_index, buffer, len);
			break;
		}
		up(&xport_dev->xport_sem);
		mutex_unlock(&xport_input_lock);

		wake_up_interruptible(xport_dev->irq_wait_queue_ptr);
		return ret;
	}
	else if (unlikely(xport_dev->dev_minor == XPORT_MINOR)) {
		void *copy;

		/* Retain the SDK's address-in/data-out diagnostic ABI, confined to
		 * the reserved transport mapping. Never copy an I/O pointer directly.
		 */
		if (get_user(addr, (u32 __user *)buffer))
			return -EFAULT;
		if (addr < XPORT_MEM_BASE || addr - XPORT_MEM_BASE >= XPORT_MEM_SIZE ||
		    len > XPORT_MEM_SIZE - (addr - XPORT_MEM_BASE))
			return -EINVAL;
		if (mutex_lock_interruptible(&xport_input_lock))
			return -ERESTARTSYS;
		if (down_interruptible(&xport_dev->xport_sem)) {
			mutex_unlock(&xport_input_lock);
			return -ERESTARTSYS;
		}
		copy = kvmalloc(len, GFP_KERNEL);
		if (!copy) {
			ret = -ENOMEM;
		} else {
			memcpy_fromio(copy, xport_mem_base + (addr - XPORT_MEM_BASE), len);
			ret = copy_to_user(buffer, copy, len) ? -EFAULT : len;
			kvfree(copy);
		}
		up(&xport_dev->xport_sem);
		mutex_unlock(&xport_input_lock);
		return ret;
	}
	return -EFAULT;
}
typedef int (*WRITE_FN)(const char __user *buffer, size_t len,
			unsigned int chl_id, ssize_t packet_size);

static ssize_t xport_write(struct file *file, const char __user *buffer,
			   size_t len, loff_t *offset)
{
	XPORT_DEV *device = file->private_data;
	WRITE_FN write_input;
	unsigned int channel, mode;
	u32 generation = 0;
	ssize_t packet_size, ret = 0;
	size_t written = 0;

	if (!device || device->dev_minor < XPORT_MINOR_CHL(0) ||
	    device->dev_minor >= XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM) ||
	    !device->irq_wait_queue_ptr)
		return -EINVAL;
	if (!len)
		return 0;
	channel = device->dev_minor - XPORT_MINOR_CHL(0);

	while (written < len) {
		ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;
		if (ret)
			break;
		if (written && generation != xport_input_generation[channel]) {
			ret = -EPIPE;
			goto unlock;
		}
		generation = xport_input_generation[channel];
		if (!xport_fw_ready || xport_input_faulted[channel]) {
			ret = -EIO;
			goto unlock;
		}
		packet_size = xport_input_packet_size[channel];
		if (packet_size <= 0 || (len - written) % packet_size) {
			ret = -EINVAL;
			goto unlock;
		}
		mode = (xport_readl(IN_CHL_CFG_ADDR(channel)) >> 29) & 3;
		if (mode == 3)
			write_input = xport_dma_direct_write;
		else {
			if (xport_input_type[channel] != XPORT_INPUT_TS_TYPE) {
				ret = -EINVAL;
				goto unlock;
			}
			write_input = xport_dma_write;
		}
		ret = xport_dma_half_empty_check(0, channel);
		if (!ret)
			ret = write_input(buffer + written, len - written, channel, packet_size);
unlock:
		mutex_unlock(&xport_input_lock);
		if (ret > 0) {
			if (ret > len - written) {
				ret = -EIO;
				break;
			}
			written += ret;
			continue;
		}
		if (ret && ret != -EAGAIN)
			break;
		if (file->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			break;
		}
		/* The condition is a non-sleeping advisory snapshot. The actual
		 * DMA writers serialize and recheck capacity before publication.
		 */
		ret = wait_event_interruptible(*device->irq_wait_queue_ptr,
			READ_ONCE(xport_input_generation[channel]) != generation ||
			xport_dma_half_empty_check(0, channel) != -EAGAIN);
		if (ret)
			break;
	}
	if (written)
		return written;
	return ret;
}


static inline int uncached_access(struct file *file, unsigned long addr)
{
	/*
	 * Accessing memory above the top the kernel knows about or through a file pointer
	 * that was marked O_SYNC will be done non-cached.
	 */
	if (file->f_flags & O_SYNC)
		return 1;
	return addr >= __pa(high_memory);
}

static int xport_mmap(struct file *filp, struct vm_area_struct *vma)
{
#if defined(__HAVE_PHYS_MEM_ACCESS_PROT)
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;

	vma->vm_page_prot = phys_mem_access_prot(file, offset,
			vma->vm_end - vma->vm_start,
			vma->vm_page_prot);
#elif defined(pgprot_noncached)
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;
	int uncached;

	uncached = uncached_access(filp, offset);
	if (uncached)
		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
#endif

	/* Remap-pfn-range will mark the range VM_IO and (VM_DONTEXPAND | VM_DONTDUMP) */
	if (remap_pfn_range(vma,
				vma->vm_start,
				vma->vm_pgoff,
				vma->vm_end-vma->vm_start,
				vma->vm_page_prot))
		return -EAGAIN;

	return 0;
}


static unsigned int xport_poll(struct file *file, poll_table *wait)
{
	unsigned int filter_index;
	XPORT_FILTER_TYPE type;
	XPORT_DEV *xport_dev = file->private_data;
	int ret;

	if (!READ_ONCE(xport_fw_ready))
		return POLLERR;

	if (!xport_dev)
		return POLLERR;
	if (xport_dev->irq_wait_queue_ptr)
		poll_wait(file, xport_dev->irq_wait_queue_ptr, wait);
	poll_wait(file, &crc_wait_queue, wait);

	if (xport_dev->dev_minor >= XPORT_MINOR_CHL(0) &&
	    xport_dev->dev_minor < XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM)) {
		/* Both input channels use DMA engine zero on CNC1800L. A zero
		 * readiness result means space is available, as for write().
		 */
		if (READ_ONCE(xport_input_faulted[xport_dev->dev_minor - XPORT_MINOR_CHL(0)]))
			return POLLERR;
		ret = xport_dma_half_empty_check(0, xport_dev->dev_minor - XPORT_MINOR_CHL(0));
		if (!ret)
			return POLLOUT | POLLWRNORM;
		return ret == -EAGAIN ? 0 : POLLERR;
	}

	else if ((xport_dev->dev_minor >= XPORT_MINOR_FT_BASE)
			&& (xport_dev->dev_minor < (XPORT_MINOR_FT_BASE + MAX_FILTER_NUM))) {
		filter_index = xport_dev->dev_minor - XPORT_MINOR_FT_BASE;
		type = READ_ONCE(xport_dev->filter_type);

		if (type == FILTER_TYPE_NUKOWN)
			return 0;

		else if (type == FILTER_TYPE_SECTION) {
			if (0x0000ffff != crc_err_idx)
			{
				last_crc_error_idx = crc_err_idx;
				crc_err_idx = 0x0000ffff;

				return POLLPRI;
			}

			ret = xport_filter_check_section_size(filter_index);
		}
		else if (type == FILTER_TYPE_PES) {
			ret = xport_filter_pes_poll(filter_index);
		}
		else {
			ret = xport_filter_check_data_size(filter_index);
		}
		if (ret > 0)
			return POLLIN | POLLRDNORM;
		if (ret < 0 && ret != -EAGAIN)
			return POLLERR;
	}

	return 0;
}


/* Keep the SDK's userspace-built DMA lists, but validate the shared engine
 * transition instead of letting raw register ioctls bypass its semaphore.
 */
static int xport_set_input_type_locked(unsigned int channel, u32 type)
{
	unsigned int packet_size;
	int ret;

	lockdep_assert_held(&xport_input_lock);
	if (channel >= XPORT_MAX_CHL_NUM)
		return -EINVAL;
	switch (type) {
	case XPORT_INPUT_TS_TYPE: packet_size = TS_SIZE; break;
	case XPORT_INPUT_M2TS_TYPE: packet_size = TS_SIZE + 4; break;
	case XPORT_INPUT_TS204_TYPE: packet_size = TS_SIZE + 16; break;
	default: return -EINVAL;
	}
	ret = xport_dma_control_idle(channel);
	if (ret)
		return ret;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_write_locked(MIPS_INCHL_TYPE | (channel << 8), type);
	if (!ret)
		ret = xport_mips_wait_idle_locked();
	xport_mips_transaction_end();
	if (ret) {
		WRITE_ONCE(xport_input_faulted[channel], true);
	} else {
		xport_input_type[channel] = type;
		xport_input_packet_size[channel] = packet_size;
		WRITE_ONCE(xport_input_faulted[channel], false);
	}
	return ret;
}

static int xport_control_mips_write(unsigned int command, u32 value)
{
	int ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;
	unsigned int channel = command >> 8;
	bool notify = false;

	if (ret)
		return ret;
	if (!xport_fw_ready)
		ret = -EIO;
	else if ((command & 0xff) == MIPS_INCHL_TYPE) {
		ret = xport_set_input_type_locked(channel, value);
		if (channel < XPORT_MAX_CHL_NUM && (!ret || xport_input_faulted[channel])) {
			WRITE_ONCE(xport_input_generation[channel], xport_input_generation[channel] + 1);
			notify = true;
		}
	} else {
		ret = xport_mips_write(command, value);
	}
	mutex_unlock(&xport_input_lock);
	if (notify) {
		wake_up_interruptible(&irq0_dma0_wait_queue);
		wake_up_interruptible(&irq0_dma1_wait_queue);
	}
	return ret;
}

static bool xport_dma_target_faulted(void)
{
	u32 configuration = xport_readl(XPORT_CFG_ADDR0);

	if (!xport_fw_ready)
		return true;
	for (unsigned int channel = 0; channel < XPORT_MAX_CHL_NUM; channel++)
		if ((configuration & BIT(channel * 8)) && xport_input_faulted[channel])
			return true;
	return false;
}

static int xport_hw_write(unsigned int address, u32 value)
{
	u32 offset = __OFFSET_ADDR__(address);
	unsigned int changed = 0, channel;
	int ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;

	if (ret)
		return ret;
	if (!xport_fw_ready && !(offset == __OFFSET_ADDR__(DMA_INPUT0_HEAD_ADDR) && !value) &&
	    offset != __OFFSET_ADDR__(XPORT_INT_CLS_ADDR0) && offset != __OFFSET_ADDR__(XPORT_INT_CLS_ADDR1)) {
		ret = -EIO;
		goto out;
	}
	if (offset == __OFFSET_ADDR__(DMA_INPUT0_HEAD_ADDR)) {
		ret = value && xport_dma_target_faulted() ? -EIO : xport_dma_arm(value);
	} else if (offset == __OFFSET_ADDR__(DMA_INPUT1_HEAD_ADDR)) {
		ret = -EINVAL; /* This driver initializes engine zero only. */
	} else {
		if (offset == __OFFSET_ADDR__(XPORT_CFG_ADDR0))
			changed = GENMASK(XPORT_MAX_CHL_NUM - 1, 0);
		for (channel = 0; channel < XPORT_MAX_CHL_NUM; channel++) {
			if (offset == __OFFSET_ADDR__(XPORT_CHL_DMA_WP_ADDR(channel)) &&
			    xport_input_faulted[channel]) {
				ret = -EIO;
				goto out;
			}
			if (offset == __OFFSET_ADDR__(IN_CHL_CFG_ADDR(channel)) ||
			    offset == __OFFSET_ADDR__(IN_CHL_BASE_ADDR(channel)))
				changed |= BIT(channel);
			if (changed & BIT(channel)) {
				ret = xport_dma_control_idle(channel);
				if (ret)
					goto out;
			}
		}
		xport_writel(address, value);
		for (channel = 0; channel < XPORT_MAX_CHL_NUM; channel++)
			if (changed & BIT(channel))
				WRITE_ONCE(xport_input_generation[channel], xport_input_generation[channel] + 1);
	}
out:
	mutex_unlock(&xport_input_lock);
	if (!ret && changed) {
		wake_up_interruptible(&irq0_dma0_wait_queue);
		wake_up_interruptible(&irq0_dma1_wait_queue);
	}
	return ret;
}

typedef struct __ioctl_params__
{
	unsigned int pid_idx;
	unsigned int pid_en;
	unsigned int pid_val;
	unsigned int pid_chl;
	unsigned int des_idx;
	unsigned int des_en;
	unsigned int des_len;
	unsigned int des_key[6];

	unsigned int avout_idx;
	unsigned int avout_en;
	unsigned int avout_pid;
	unsigned int avout_mode;
	unsigned int vid_low_latency;
	unsigned int avout_chl_switch;

	unsigned int filter_idx;
	unsigned int filter_en;
	unsigned int filter_crc_idx;
	unsigned int filter_crc_en;
	unsigned int filter_crc_save;
	unsigned int filter_crc_notify_en;

	unsigned int pcr_idx;
	unsigned int pcr_en;
	unsigned int pcr_pid;
	unsigned int pcr_hi_val;
	unsigned int pcr_lo_val;
} xport_ioctl_params;

/*here may integrate single set filter action into one seriel action?*/
/* Retain the SDK's high-word-first big-endian key byte sequence. The
 * security provider performs the original DVB mailbox command under the
 * same transaction lock used by sec_io and the crypto channels.
 */
static int xport_set_descrambler_key(const void __user *argument, bool even)
{
	xport_ioctl_params parameters;
	u8 key[8];
	int ret = -EFAULT;

	if (copy_from_user(&parameters, argument, sizeof(parameters)))
		goto out;
	ret = -EINVAL;
	if (parameters.des_len != 2 || parameters.des_idx >= 8)
		goto out;
	put_unaligned_be32(parameters.des_key[1], key);
	put_unaligned_be32(parameters.des_key[0], key + 4);
	ret = cnc1800l_sec_set_descrambler_key(parameters.des_idx * 2 + even, key);
out:
	memzero_explicit(key, sizeof(key));
	memzero_explicit(&parameters, sizeof(parameters));
	return ret;
}

static int xport_filter_ioctl(struct file *file, unsigned int command, unsigned long argument)
{
	static const unsigned int pid_commands[] = {
		XPORT_FILTER_IOC_PID0, XPORT_FILTER_IOC_PID1, XPORT_FILTER_IOC_PID2,
		XPORT_FILTER_IOC_PID3, XPORT_FILTER_IOC_PID4, XPORT_FILTER_IOC_PID5,
		XPORT_FILTER_IOC_PID6, XPORT_FILTER_IOC_PID7, XPORT_FILTER_IOC_PID8,
		XPORT_FILTER_IOC_PID9, XPORT_FILTER_IOC_PID10, XPORT_FILTER_IOC_PID11,
	};
	XPORT_DEV *device = file->private_data;
	unsigned int index = device->dev_minor - XPORT_MINOR_FT_BASE;
	xport_ioctl_params parameters;
	u8 filter_mask[24];
	u32 value;
	int ret;

	if (index >= MAX_FILTER_NUM)
		return -EINVAL;
	for (unsigned int slot = 0; slot < ARRAY_SIZE(pid_commands); slot++) {
		if (command != pid_commands[slot])
			continue;
		if (get_user(value, (u32 __user *)argument))
			return -EFAULT;
		return xport_filter_set_pidx(index, value, slot);
	}
	switch (command) {
	case XPORT_FILTER_IOC_FILTER:
		if (copy_from_user(filter_mask, (void __user *)argument, sizeof(filter_mask)))
			return -EFAULT;
		return xport_filter_set_filter(index, filter_mask, filter_mask + 12);
	case XPORT_FILTER_IOC_TYPE:
		if (get_user(value, (u32 __user *)argument))
			return -EFAULT;
		ret = xport_filter_set_type(index, value);
		if (!ret)
			WRITE_ONCE(device->filter_type, value);
		return ret;
	case XPORT_FILTER_IOC_ENABLE:
		if (get_user(value, (u32 __user *)argument))
			return -EFAULT;
		if (value > 1 || (unsigned int)device->filter_type > FILTER_TYPE_ES)
			return -EINVAL;
		/* Each backend orders its pointer reset before enabling, or after
		 * acknowledged disable. Never clear a running producer afterwards.
		 */
		ret = value ? xport_filter_enable(index, &device->spin_lock) :
			xport_filter_disable(index, &device->spin_lock);
		if (!ret)
			wake_up_interruptible(device->irq_wait_queue_ptr);
		return ret;
	case XPORT_FILTER_IOC_QUERY_NUM:
		switch (device->filter_type) {
		case FILTER_TYPE_SECTION: ret = xport_filter_check_section_number(index); break;
		case FILTER_TYPE_PES: ret = xport_filter_check_pes_size(index); break;
		case FILTER_TYPE_TS:
		case FILTER_TYPE_ES: ret = xport_filter_check_data_size(index); break;
		default: ret = 0; break;
		}
		if (ret < 0)
			return ret;
		return put_user((u32)ret, (u32 __user *)argument);
	case XPORT_FILTER_IOC_QUERY_SIZE:
		ret = device->filter_type == FILTER_TYPE_SECTION ? xport_filter_check_section_size(index) : 0;
		return ret < 0 ? ret : put_user((u32)ret, (u32 __user *)argument);
	case XPORT_FILTER_IOC_CRC_ENABLE:
	case XPORT_FILTER_IOC_CRC_NTF_ENB:
	case XPORT_FILTER_IOC_SAVE_ENABLE:
		if (copy_from_user(&parameters, (void __user *)argument, sizeof(parameters)))
			return -EFAULT;
		if (command == XPORT_FILTER_IOC_CRC_ENABLE)
			return xport_filter_config_crc(index, parameters.filter_crc_en,
				parameters.filter_crc_save, parameters.filter_crc_idx);
		if (command == XPORT_FILTER_IOC_CRC_NTF_ENB)
			return xport_filter_notify_crc(index, parameters.filter_crc_notify_en);
		return xport_filter_save_crc(index, parameters.filter_crc_save);
	case XPORT_FILTER_IOC_SWITCH:
		return xport_filter_switch(index, (u32)argument);
	case XPORT_FILTER_IOC_BUFFER_UPADDR: value = get_filter_buf_top_addr(index); break;
	case XPORT_FILTER_IOC_BUFFER_LOWADDR: value = get_filter_buf_base_addr(index); break;
	case XPORT_FILTER_IOC_BUFFER_RP_ADDR: value = get_xport_filter_rp(index); break;
	case XPORT_FILTER_IOC_BUFFER_WP_ADDR: value = get_xport_filter_wp(index); break;
	case XPORT_DMA_IOC_ENABLE: {
		int result;

		if (!argument)
			return -EFAULT;
		result = xport_dma_enable(0);
		if (result < 0)
			return result;
		value = xport_readl(DMA_INPUT0_HEAD_ADDR);
		return put_user(value, (u32 __user *)argument);
	}
	case XPORT_FLT_IOC_CLEAR:
		return xport_filter_clear_buffer(index);
	default:
		return -ENOTTY;
	}
	return put_user(value, (u32 __user *)argument);
}

static int __xport_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	int addr = 0;
	unsigned int regs_val = 0;
	unsigned int tmp_val = 0;
	unsigned int mask_val = 0;
	XPORT_DEV *xport_dev = file->private_data;
	unsigned int mnr =	xport_dev->dev_minor;
	xport_ioctl_params ioc_params = {0};

	if (mnr >= XPORT_MINOR_FT_BASE && mnr < XPORT_MINOR_FT_BASE + MAX_FILTER_NUM) {
		return xport_filter_ioctl(file, cmd, arg);
	}

	/*send or get cmd*/
	else if (__IS_HW_ADDR__(cmd))
	{
		if (__WR_FLAGS__(cmd))
		{
			return xport_hw_write(cmd, arg);
		}
		else {/*kernel to usr space*/
			regs_val = xport_readl(cmd);
			__put_user(regs_val, (int __user *) arg);
		}

		return 0;
	}
	else if (__IS_MIPS_ADDR__(cmd))
	{
		if (__WR_FLAGS__(cmd))
		{
			regs_val = arg;
			return xport_control_mips_write(__OFFSET_ADDR__(cmd), regs_val);
		}
		else {
			if (xport_mips_read(__OFFSET_ADDR__(cmd), &regs_val))
				return -EINVAL;
			__put_user(regs_val, (int __user *) arg);\
		}

		return 0;
	}

	else {
		int i = 0;

		switch (cmd)
		{
			case XPORT_PIDFT_IOC_ENABLE:
				/*get usr cmd from mips by*/
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				tmp_val = xport_readl(__PID_FILTER__(ioc_params.pid_idx));
				tmp_val = ioc_params.pid_en!=0 ? xport_set_bit(tmp_val,31): xport_cls_bit(tmp_val,31);
				addr =  ioc_params.pid_idx< 64 ?PID_GRP0_FLTR(ioc_params.pid_idx):
					PID_GRP1_FLTR(ioc_params.pid_idx);
				xport_writel(addr, tmp_val);
				break;


			case XPORT_PIDFT_IOC_CHANNEL:
				/*operation to channel by write regs*/
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				tmp_val = xport_readl(__PID_FILTER__(ioc_params.pid_idx));
				tmp_val = ioc_params.pid_chl%2 ? xport_set_bit(tmp_val,30): xport_cls_bit(tmp_val,30);
				addr =  ioc_params.pid_idx<64?PID_GRP0_FLTR(ioc_params.pid_idx):
					PID_GRP1_FLTR(ioc_params.pid_idx);
				xport_writel(addr, tmp_val);
				break;


			case XPORT_PIDFT_IOC_PIDVAL:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				//printk("get ioctl pid val:[%04x] function:%s line:%d \n",
				//ioc_params.pid_idx,__FUNCTION__,__LINE__);

				tmp_val = xport_readl(__PID_FILTER__(ioc_params.pid_idx));
				tmp_val &= ~0x1fff;
				tmp_val |= ioc_params.pid_val;
				addr =  ioc_params.pid_idx<64?PID_GRP0_FLTR(ioc_params.pid_idx):
					PID_GRP1_FLTR(ioc_params.pid_idx);
				xport_writel(addr, tmp_val);

				break;


			case XPORT_PIDFT_IOC_DESC_ODDKEY:
			case XPORT_PIDFT_IOC_DESC_EVENKEY:
				return xport_set_descrambler_key((void __user *)arg,
					cmd == XPORT_PIDFT_IOC_DESC_EVENKEY);

			case XPORT_PIDFT_IOC_DESC_ENABLE:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));

				/* write bit26~29 of PID_FILTERx. */
				/* bit29: enable / disable DES */
				/* bit26~28: DES id */
				// regs_val = i;
				// regs_val |= 0x80000000; /* bit31 indicates enabling flags, 1 - enable, 0 = disable. */
				// regs_val |= (pidft_ptr->pid_filter_id << 30);

				addr =  ioc_params.pid_idx<=63?PID_GRP0_FLTR(ioc_params.pid_idx):
					PID_GRP1_FLTR(ioc_params.pid_idx);
				tmp_val = xport_readl(addr);
				tmp_val &= ~0x3c000000;

				if (ioc_params.des_en) {
					tmp_val |= 0x20000000;
					tmp_val |= (ioc_params.des_idx << 26);
				}
				xport_writel(addr, tmp_val);
				break;


			case XPORT_CHL_IOC_CLEAR:

				regs_val = (xport_dev->dev_minor-XPORT_MINOR_CHL(0)) ;
				xport_writel(IN_CHL_RP_ADDR(regs_val), 0x40000000);
				xport_writel(IN_CHL_WP_ADDR(regs_val), 0);
				xport_writel(XPORT_CHL_DMA_WP_ADDR(regs_val),0);
				memset_io(xport_mem_base+(IN_CHL_BASE_DEF(regs_val)-XPORT_MEM_BASE),0,
						IN_CHL_UNIT_SIZE_DEF(regs_val)*IN_CHL_UNIT_NUM_DEF(regs_val));
				break;


				/*enable channel for tuner*/
			case XPORT_CHL_IOC_ENABLE:

				regs_val = (unsigned int) arg;
				//printk("func:%s line:%d \n",__FUNCTION__,__LINE__);

				if(xport_dev->dev_minor >= XPORT_MINOR_CHL(0) &&
						xport_dev->dev_minor < XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM))
				{
					tmp_val = xport_readl(IN_CHL_CFG_ADDR(xport_dev->dev_minor-XPORT_MINOR_CHL(0)));
				}
				else
				{
					//printk("func:%s line:%d wrong input device ! minor:[0x%08x] --\n",
					//__FUNCTION__,__LINE__,xport_dev->dev_minor);
					break;
				}

				tmp_val = (regs_val?(tmp_val|0x80000000):(tmp_val&~0x80000000));
				xport_writel(IN_CHL_CFG_ADDR(xport_dev->dev_minor-XPORT_MINOR_CHL(0)),tmp_val);

				mask_val = 0x1 << (mnr - XPORT_MINOR_CHL(0));
				tmp_val = xport_readl(XPORT_TUNER_EN);
				tmp_val = regs_val>0 ? tmp_val|mask_val : tmp_val&~mask_val;
				xport_writel(XPORT_TUNER_EN, tmp_val);

				break;

			case XPORT_CHL_IOC_DES_MODE:
				if (arg > 1)
					return -EINVAL;
				tmp_val = xport_readl(XPORT_CFG_ADDR0);
				mask_val = BIT(1 + (mnr - XPORT_MINOR_CHL(0)) * 8);
				tmp_val = arg ? tmp_val | mask_val : tmp_val & ~mask_val;
				xport_writel(XPORT_CFG_ADDR0, tmp_val);

				break;

			case XPORT_CHL_IOC_SERIAL_MODE:
				// 0 for MSB, 1 for LSB
				regs_val = (unsigned int) arg;
				tmp_val = xport_readl(XPORT_CFG_ADDR0);
				mnr = (mnr - XPORT_MINOR_CHL(0));
				tmp_val = (regs_val==0 ? tmp_val&~(8<<mnr*8) : tmp_val|(8<<mnr*8));
				mnr = 0;
				xport_writel(XPORT_CFG_ADDR0, tmp_val);

				break;


			case XPORT_CHL_IOC_TUNER_MODE:
			{
				int ret;

				if (arg > 1)
					return -EINVAL;
				regs_val = (unsigned int) arg;
				ret = pinmux_set_xportmode(regs_val ? _xport_serial_mode : _xport_paralell_mode);
				if (ret)
					return ret;

				tmp_val = xport_readl(XPORT_CFG_ADDR0);
				mnr = (mnr-XPORT_MINOR_CHL(0));
				//0 for Par.1 for Ser.
				tmp_val = (regs_val==0 ? tmp_val&~(4<<mnr*8) : tmp_val|(4<<mnr*8)) ;
				tmp_val = (regs_val==0 ? tmp_val : tmp_val|(0x10<<mnr*8)) ;
				mnr = 0;
				xport_writel(XPORT_CFG_ADDR0, tmp_val);

				break;
			}

			case XPORT_CHL_IOC_INPUT_MODE:

				if (mnr < XPORT_MINOR_CHL(0) ||
				    mnr >= XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM) || arg > 2)
					return -EINVAL;
				regs_val = (unsigned int) arg;
				/* The control wrapper proved both the engine and input
				 * ring idle. Start the new pointer protocol from one origin.
				 */
				tmp_val = xport_readl(IN_CHL_CFG_ADDR(mnr-XPORT_MINOR_CHL(0)));
				xport_writel(IN_CHL_CFG_ADDR(mnr-XPORT_MINOR_CHL(0)), tmp_val & ~BIT(31));
				xport_writel(IN_CHL_RP_ADDR(mnr-XPORT_MINOR_CHL(0)), 0x40000000);
				xport_writel(IN_CHL_WP_ADDR(mnr-XPORT_MINOR_CHL(0)), 0);
				xport_writel(XPORT_CHL_DMA_WP_ADDR(mnr-XPORT_MINOR_CHL(0)), 0);
				tmp_val = xport_readl(XPORT_CFG_ADDR0);
				mask_val = (mnr-XPORT_MINOR_CHL(0))==0 ? 0x1 : 0x100;

				tmp_val = regs_val? tmp_val|mask_val: tmp_val&~mask_val ;
				xport_writel(XPORT_CFG_ADDR0, tmp_val);
				tmp_val = xport_readl(IN_CHL_CFG_ADDR(xport_dev->dev_minor-XPORT_MINOR_CHL(0)));
				tmp_val|= 0x80000000;
				tmp_val &= ~GENMASK(30, 29);

				switch (regs_val) {
					case 0:	/* TUNER */
						break;

					case 1:	/* DMA */
						tmp_val &= ~0x20000000;
						tmp_val |= 0x40000000;
						break;

					case 2:	/* DIR DMA */
						tmp_val |= 0x60000000;
						break;

					default:
						break;
				}

				xport_writel(IN_CHL_CFG_ADDR(mnr-XPORT_MINOR_CHL(0)),tmp_val);
				/*
				 * enable interrupt, according the following flow:
				 * INT0_ENB_ADDR | 0x11, for DEMUX_INPUT_MOD_TUNER.
				 * INT0_ENB_ADDR | 0x11, for DMA_MOD / CHL0.
				 * INT0_ENB_ADDR | 0x22, for DMA_MOD / CHL1.
				 */
				tmp_val = xport_readl(XPORT_INT_ENB_ADDR0);

				switch (regs_val)
				{
					case 0:	/* tuner */
						if(mnr == XPORT_MINOR_CHL(0))
						{tmp_val &= ~(XPORT_IRQ0_DMA0_EMPTY_MSK);}
						/* WARNING: this parameters are undocumented, pls don't change it. */
						if(mnr == XPORT_MINOR_CHL(1))
							tmp_val &= ~(XPORT_IRQ0_DMA1_EMPTY_MSK);
						/* WARNING: this parameters are undocumented, pls don't change it. */
						break;

					case 1:	/* DMA */
					case 2:	/* direct */
						if(mnr == XPORT_MINOR_CHL(0)) 		//?
							tmp_val |= (XPORT_IRQ0_DMA0_EMPTY_MSK);
						if(mnr == XPORT_MINOR_CHL(1))
							tmp_val |= (XPORT_IRQ0_DMA1_EMPTY_MSK);
						break;
				}
				xport_writel(XPORT_INT_ENB_ADDR0, tmp_val);
				if (xport_dev->irq_wait_queue_ptr)
					wake_up_interruptible(xport_dev->irq_wait_queue_ptr);
				break;


			case XPORT_CHL_IOC_RESET:
				break;

			case XPORT_CHL_IOC_DMA_RESET: {
				int ret = xport_dma_reset(arg);

				if (ret)
					return ret;
				wake_up_interruptible(&irq0_dma0_wait_queue);
				wake_up_interruptible(&irq0_dma1_wait_queue);
				break;
			}

			case XPORT_CHL_IOC_INPUT_TYPE: {
				int ret;

				if (get_user(regs_val, (u32 __user *)arg))
					return -EFAULT;
				tmp_val = xport_dev->dev_minor - XPORT_MINOR_CHL(0);
				ret = xport_set_input_type_locked(tmp_val, regs_val);
				if (ret)
					return ret;
				xport_dev->stream_type = regs_val;
				xport_dev->packet_size = xport_input_packet_size[tmp_val];
				break;
			}
			case XPORT_VID_IOC_OUTPUT_MODE:
				break;

			case XPORT_VID_IOC_RESET:
				break;

			case XPORT_VID_IOC_ENABLE:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));

				if (ioc_params.avout_en)
				{
					tmp_val = 0x80000000; /* enable flags */
					tmp_val |= ioc_params.avout_mode << 7; /* output mode, bit7 */
					tmp_val |= ioc_params.vid_low_latency << 3; /* low latency, bit3 */
					tmp_val |= 0x00000002; /* output type, ES */

					xport_mips_write(MIPS_CHL_EN(ioc_params.avout_idx), tmp_val);
				}
				else
					xport_mips_write(MIPS_CHL_DISABLE(ioc_params.avout_idx), 0);

				break;

			case XPORT_VID_IOC_PIDVAL:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				//printk("[lixun_kernel] xport_vid_ioc_pidval, pid = 0x%08x, avout_id 0x%x\n", ioc_params.avout_pid,ioc_params.avout_idx);
				xport_mips_write(MIPS_CHL_PID(0,ioc_params.avout_idx), ioc_params.avout_pid);

				break;

			case XPORT_AUD_IOC_OUTPUT_MODE:
				break;

			case XPORT_AUD_IOC_RESET:
				break;

			case XPORT_AUD_IOC_ENABLE:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				if (ioc_params.avout_en)
				{
					tmp_val  = 0x80000000; /* enable flags */
					tmp_val |= ioc_params.avout_mode << 7; /* output mode, bit7 */
					tmp_val |= 0x00000002; /* output type, ES */

					xport_mips_write(MIPS_CHL_EN(ioc_params.avout_idx), tmp_val);
				}
				else
					xport_mips_write(MIPS_CHL_DISABLE(ioc_params.avout_idx), 0);

				break;

			case XPORT_AUD_IOC_PIDVAL:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				//printk("[lixun_kernel] xport_aud_ioc_pidval, pid = 0x%08x, avout_id 0x%x\n", ioc_params.avout_pid,ioc_params.avout_idx);
				xport_mips_write(MIPS_CHL_PID(0,ioc_params.avout_idx), ioc_params.avout_pid);

				break;

			case XPORT_PCR_IOC_ENABLE:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));

				xport_mips_read(MIPS_PCR_PID(ioc_params.pcr_idx), &tmp_val);
				tmp_val &= ~0x80000000;
				tmp_val |= (ioc_params.pcr_en << 31);
				xport_mips_write(MIPS_PCR_PID(ioc_params.pcr_idx), tmp_val);

				break;

			case XPORT_PCR_IOC_GETVAL:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));

				xport_mips_read_ex(MIPS_PCR_GET(ioc_params.pcr_idx), &ioc_params.pcr_hi_val, &ioc_params.pcr_lo_val);
				copy_to_user((void*)arg, &ioc_params, sizeof(xport_ioctl_params));

				break;

			case XPORT_PCR_IOC_PIDVAL:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));

				xport_mips_read(MIPS_PCR_PID(ioc_params.pcr_idx), &tmp_val);
				tmp_val &= ~0x1fff;
				tmp_val |= ioc_params.pcr_pid;
				xport_mips_write(MIPS_PCR_PID(ioc_params.pcr_idx), tmp_val);

				break;

			case XPORT_FW_INIT:
				return xport_firmware_initialize();

			case XPORT_VID_IOC_SWITCH:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				xport_mips_write(MIPS_CHL_SWITCH(ioc_params.avout_idx), ioc_params.avout_chl_switch);
				break;

			case XPORT_AUD_IOC_SWITCH:
				copy_from_user(&ioc_params, (void*)arg, sizeof(xport_ioctl_params));
				xport_mips_write(MIPS_CHL_SWITCH(ioc_params.avout_idx/*only one audio output*/), ioc_params.avout_chl_switch);
				break;

			case XPORT_IOC_MEM_BASE_PHYADDR:
				if (NULL != (void *)arg){
					tmp_val = XPORT_MEM_BASE;
					copy_to_user((void __user *)arg, &tmp_val, sizeof(unsigned int));
				}
				else
					return -EINVAL;
				break;

			case XPORT_IOC_MEM_SIZE:
				if (NULL != (void *)arg){
					tmp_val = XPORT_MEM_SIZE;
					copy_to_user((void __user *)arg, &tmp_val, sizeof(unsigned int));
				}
				else
					return -EINVAL;

				break;
			case XPORT_CHL_IOC_UNIT_NUM_DEF:

				if (NULL != (void *)arg)
				{
					if(xport_dev->dev_minor >= XPORT_MINOR_CHL(0) &&
							xport_dev->dev_minor < XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM) )
					{tmp_val = IN_CHL_UNIT_NUM_DEF(mnr-XPORT_MINOR_CHL(0));}

					else
						return -EINVAL;
					copy_to_user((void __user *)arg, &tmp_val, sizeof(unsigned int));
				}

				else
					return -EINVAL;

				break;

			case XPORT_CHL_IOC_UNIT_SIZE_DEF:

				if (NULL != (void *)arg)
				{

					if(xport_dev->dev_minor >= XPORT_MINOR_CHL(0) &&
							xport_dev->dev_minor < XPORT_MINOR_CHL(XPORT_MAX_CHL_NUM) )
					{tmp_val = IN_CHL_UNIT_SIZE_DEF(mnr-XPORT_MINOR_CHL(0));}

					else
						return -EINVAL;
					copy_to_user((void __user *)arg, &tmp_val, sizeof(unsigned int));
				}
				else
					return -EINVAL;
				break;


			case XPORT_CHL_IOC_MIN_SPACES:
				if (NULL != (void *)arg){
					if (xport_dev->dev_minor == XPORT_MINOR_CHL(0))
						tmp_val = XPORT_CHL0_MIN_SPACES;
					else if (xport_dev->dev_minor == XPORT_MINOR_CHL(1))
						tmp_val = XPORT_CHL1_MIN_SPACES;
					else
						return -EINVAL;
					copy_to_user((void __user *)arg, &tmp_val, sizeof(unsigned int));
				}
				else
					return -EINVAL;
				break;

			case XPORT_TUN_IOC_ENABLE:
				if(arg!= 1 && arg!= 0)
				{
					return -EINVAL;
				}

				tmp_val = xport_readl(XPORT_TUNER_EN);
				xport_writel(XPORT_TUNER_EN, xport_set_bit(tmp_val,arg));
				break;

			case XPORT_TUN_IOC_DISABLE:
				if(arg!= 1 && arg!= 0)
				{
					return -EINVAL;
				}

				tmp_val = xport_readl(XPORT_TUNER_EN);
				xport_writel(XPORT_TUNER_EN, xport_cls_bit(tmp_val,arg));
				break;

			case XPORT_IOC_DMA0_LIST0_HEAD_ADDR:
				__put_user(DMA0_LIST0_HEAD_ADDR, (int __user *)arg);
				break;
			case XPORT_IOC_DMA0_BUF0_BASE_ADDR:
				__put_user(DMA0_BUF0_BASE_ADDR, (int __user *)arg);
				break;
			case XPORT_IOC_DMA0_LIST1_HEAD_ADDR:
				__put_user(DMA0_LIST1_HEAD_ADDR, (int __user *)arg);
				break;
			case XPORT_IOC_DMA0_BUF1_BASE_ADDR:
				__put_user(DMA0_BUF1_BASE_ADDR, (int __user *)arg);
				break;
			case XPORT_IOC_DMA0_MAX_BLOCK_SIZE:
				__put_user(DMA0_MAX_BLOCK_SIZE, (int __user *)arg);
				break;
			case XPORT_IOC_DMA0_MAX_BLOCK_NUM:
				__put_user(DMA0_MAX_BLOCK_NUM, (int __user *)arg);
				break;
		}

		return 0;
	}

	return -EINVAL;
}


static bool xport_metadata_ioctl(unsigned int command)
{
	switch (command) {
	case XPORT_IOC_MEM_BASE_PHYADDR:
	case XPORT_IOC_MEM_SIZE:
	case XPORT_CHL_IOC_UNIT_NUM_DEF:
	case XPORT_CHL_IOC_UNIT_SIZE_DEF:
	case XPORT_CHL_IOC_MIN_SPACES:
	case XPORT_IOC_DMA0_LIST0_HEAD_ADDR:
	case XPORT_IOC_DMA0_BUF0_BASE_ADDR:
	case XPORT_IOC_DMA0_LIST1_HEAD_ADDR:
	case XPORT_IOC_DMA0_BUF1_BASE_ADDR:
	case XPORT_IOC_DMA0_MAX_BLOCK_SIZE:
	case XPORT_IOC_DMA0_MAX_BLOCK_NUM:
	case XPORT_FILTER_IOC_BUFFER_UPADDR:
	case XPORT_FILTER_IOC_BUFFER_LOWADDR:
	case XPORT_FILTER_IOC_BUFFER_RP_ADDR:
	case XPORT_FILTER_IOC_BUFFER_WP_ADDR:
		return true;
	default:
		return false;
	}
}

static int xport_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
	XPORT_DEV *device = file->private_data;
	unsigned int channel = device->dev_minor - XPORT_MINOR_CHL(0);
	bool configure = false, shared = false;
	bool notify = false;
	bool input_change = false;
	int ret;

	switch (cmd) {
	case XPORT_CHL_IOC_CLEAR:
	case XPORT_CHL_IOC_DES_MODE:
	case XPORT_CHL_IOC_SERIAL_MODE:
	case XPORT_CHL_IOC_TUNER_MODE:
	case XPORT_CHL_IOC_INPUT_MODE:
	case XPORT_CHL_IOC_INPUT_TYPE:
		if (cmd == XPORT_CHL_IOC_TUNER_MODE && arg > 1)
			return -EINVAL;
		configure = true;
		fallthrough;
	case XPORT_CHL_IOC_ENABLE:
		if (channel >= XPORT_MAX_CHL_NUM)
			return -EINVAL;
		input_change = true;
		break;
	case XPORT_CHL_IOC_DMA_RESET:
		shared = true;
		input_change = true;
		break;
	case XPORT_DMA_IOC_ENABLE:
		break;
	case XPORT_FW_INIT:
		return xport_firmware_initialize();
	default:
		if (__IS_HW_ADDR__(cmd) || __IS_MIPS_ADDR__(cmd))
			return __xport_ioctl(inode, file, cmd, arg);
		break;
	}
	ret = mutex_lock_interruptible(&xport_input_lock) ? -ERESTARTSYS : 0;
	if (ret)
		return ret;
	if (!xport_fw_ready && !xport_metadata_ioctl(cmd) && cmd != XPORT_CHL_IOC_DMA_RESET &&
	    cmd != XPORT_TUN_IOC_DISABLE && !(cmd == XPORT_CHL_IOC_ENABLE && !arg)) {
		ret = -EIO;
		goto out;
	}
	if (cmd == XPORT_DMA_IOC_ENABLE && xport_dma_target_faulted()) {
		ret = -EIO;
		goto out;
	}
	if (configure && cmd != XPORT_CHL_IOC_INPUT_TYPE) {
		ret = xport_dma_control_idle(channel);
		if (ret)
			goto out;
	}
	ret = __xport_ioctl(inode, file, cmd, arg);
	if (input_change && (!ret ||
	    (cmd == XPORT_CHL_IOC_INPUT_TYPE && xport_input_faulted[channel]))) {
		notify = true;
		if (shared) {
			for (unsigned int i = 0; i < XPORT_MAX_CHL_NUM; i++)
				WRITE_ONCE(xport_input_generation[i], xport_input_generation[i] + 1);
		} else {
			WRITE_ONCE(xport_input_generation[channel], xport_input_generation[channel] + 1);
		}
	}
out:
	mutex_unlock(&xport_input_lock);
	if (notify) {
		wake_up_interruptible(&irq0_dma0_wait_queue);
		wake_up_interruptible(&irq0_dma1_wait_queue);
	}
	return ret;
}

CNC_IOCTL_WRAPPER(xport_ioctl);

static struct file_operations xport_fops = {
	.owner = THIS_MODULE,
	.open = xport_open,
	.release = xport_release,
	.read = xport_read,
	.write = xport_write,
	.poll = xport_poll,
	.unlocked_ioctl = xport_ioctl_unlocked,
	.mmap = xport_mmap,
};

static struct proc_dir_entry *xport_proc_entry = NULL;


static void xport_dump_regs(void)
{
	unsigned int chl_id;
	unsigned int reg_val;

	printk("==============> Hardware Register <=====================\n");

	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0008 << 2));
	printk("xport_cfg0         = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0009 << 2));
	printk("xport_cfg1         = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0018 << 2));
	printk("tuner enable       = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0011 << 2));
	printk("IRQ0 En            = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0015 << 2));
	printk("IRQ1 En            = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0010 << 2));
	printk("IRQ0 ST            = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0014 << 2));
	printk("IRQ1 ST            = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0040 << 2));
	printk("channel0 base addr = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0041 << 2));
	printk("channel0 cfg       = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0042 << 2));
	printk("channel0 rp        = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0043 << 2));
	printk("channel0 wp        = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0045 << 2));
	printk("channel0 st        = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0060 << 2));
	printk("pid filter0        = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0061 << 2));
	printk("pid filter1        = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0003 << 2));
	printk("Mail Box3          = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0004 << 2));
	printk("Mail Box4          = 0x%08x\n", reg_val);
	reg_val = xport_readl(PA_XPORT_REG_BASE + (0x0005 << 2));
	printk("Mail Box5          = 0x%08x\n", reg_val);

	printk("\n==============>   Mips Register   <=====================\n");
	for (chl_id = 0; chl_id < 6; chl_id++) {
		printk("==============> Output Channel %d <=====================\n", chl_id);

		xport_mips_read(MIPS_CHL_EN(chl_id), &reg_val);
		printk("channel en           = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_PID(0,chl_id), &reg_val);
		printk("channel PID0         = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_PID(1,chl_id), &reg_val);
		printk("channel PID1         = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_PID(2,chl_id), &reg_val);
		printk("channel PID2         = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_PID(3,chl_id), &reg_val);
		printk("channel PID3         = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_DIR_LOW_ADDR(chl_id), &reg_val);
		printk("channel DIR_LOW_ADRR = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_DIR_UP_ADDR(chl_id), &reg_val);
		printk("channel DIR_UP_ADRR  = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_WP(chl_id), &reg_val);
		printk("channel WP           = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_BUF_LOW_ADDR(chl_id), &reg_val);
		printk("channel BUF_LOW_ADRR = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_BUF_UP_ADDR(chl_id), &reg_val);
		printk("channel BUF_UP_ADRR  = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_ERR_PKT_CNT(chl_id), &reg_val);
		printk("channel ERR Packet   = 0x%08x\n", reg_val);

		xport_mips_read(MIPS_CHL_OUT_PKT_CNT(chl_id), &reg_val);
		printk("channel Out Packet   = 0x%08x\n", reg_val);
	}

	return;
}

static void xport_show_buffer_define(void)
{
	unsigned int it;
	printk("Xport Mem Base: 0x%x\n", XPORT_MEM_BASE);
	printk("Xport Mem Size: 0x%x\n", XPORT_SIZE);

	for (it = 0; it < 4; it++){
		printk("Xport CHL%d BASE: 0x%x\n", it, IN_CHL_BASE_DEF(it));
		printk("Xport CHL%d SIZE: 0x%x\n", it, IN_CHL_BUF_SIZE(it));
	}
	printk("Xport DMA0 Buf0 Base: 0x%x\n", DMA0_BUF0_BASE_ADDR);
	printk("Xport DMA0 Buf0 Size: 0x%x\n", DMA0_BUF0_SIZE);
	printk("Xport DMA0 Buf1 Base: 0x%x\n", DMA0_BUF1_BASE_ADDR);
	printk("Xport DMA0 Buf1 Size: 0x%x\n", DMA0_BUF1_SIZE);
	printk("Xport DMA0 List0 Head Base: 0x%x\n", DMA0_LIST0_HEAD_ADDR);
	printk("Xport DMA0 List0 Head Size: 0x%x\n", DMA_LIST_HEAD_SIZE);
	printk("Xport DMA0 List1 Head Base: 0x%x\n", DMA0_LIST1_HEAD_ADDR);
	printk("Xport DMA0 List1 Head Size: 0x%x\n", DMA_LIST_HEAD_SIZE);
	printk("Xport MIPS_EXTERNAL_BASE_ADDR: 0x%x\n", MIPS_EXTERNAL_BASE_ADDR);
	printk("Xport  MIPS_EXTERNAL_SIZE: 0x%x\n",  MIPS_EXTERNAL_SIZE);

	for (it = 0; it < MAX_FILTER_NUM ; it++){
		printk("Xport Filter%d Buffer BASE: 0x%x\n", it, FLT_BUF_BASE_ADDR(it));
		printk("Xport Filter%d Buffer SIZE: 0x%x\n", it, FLT_BUF_SIZE(it));
	}

}


/*achieve serial write operation of xport module*/
static int xport_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	u32 addr;
	u32 val;

	const char *cmd_line = buffer;;

	if (strncmp("rl", cmd_line, 2) == 0) {
		addr = simple_strtol(&cmd_line[3], NULL, 16);
		val = xport_readl(addr);
		printk(" xport_readl [0x%08x] = 0x%08x \n", addr, val);
	}
	else if (strncmp("wl", cmd_line, 2) == 0) {
		int ret;

		addr = simple_strtol(&cmd_line[3], NULL, 16);
		val = simple_strtol(&cmd_line[12], NULL, 16);
		ret = xport_hw_write(addr, val);
		if (ret)
			return ret;
	}
	else if (strncmp("mips_rl", cmd_line, 7) == 0) {
		addr = simple_strtol(&cmd_line[8], NULL, 16);
		xport_mips_read(addr, &val);
		printk(" xport_readl [0x%08x] = 0x%08x \n", addr, val);
	}
	else if (strncmp("mips_wl", cmd_line, 7) == 0) {
		int ret;

		addr = simple_strtol(&cmd_line[8], NULL, 16);
		val = simple_strtol(&cmd_line[13], NULL, 16);
		ret = xport_control_mips_write(addr, val);
		if (ret)
			return ret;
	}
	else if (strncmp("dumpall", cmd_line, 7) == 0)
		xport_dump_regs();
	else if (strncmp("loadfw", cmd_line, 6) == 0) {
		int ret = xport_load_firmware();

		if (ret)
			return ret;
	}
	else if (strncmp("allocbufs", cmd_line, 9) == 0) {
		int ret = xport_config_buf();

		if (ret)
			return ret;
	}
	else if (strncmp("clearpids", cmd_line, 9) == 0)
	{
		int i;
		for (i = 0; i < 64; i ++)
			xport_writel(__PID_FILTER__(i), 0);
	}
	else if (strncmp("crcerr", cmd_line, 6) == 0)
		printk(" last_crc_error_idx = %d \n", last_crc_error_idx);
	else if (strncmp("getpcr", cmd_line, 6) == 0)
	{
		unsigned int pcr_hi, pcr_lo;
		xport_mips_write(MIPS_PCR_PID(0), 0x80000000);
		xport_mips_read_ex(MIPS_PCR_GET(0), &pcr_hi, &pcr_lo);
		printk(" pcr = %08x:%08x \n", pcr_hi, pcr_lo);
	}
	else if (strncmp("checkbufs", cmd_line, 9) == 0){
		xport_show_buffer_define();

	}
	else {
		printk("\nonly following commands are supported: \n");
		printk(" rl \n");
		printk(" wl \n");
		printk(" mips_rl \n");
		printk(" mips_wl \n");
		printk(" dumpall \n");
		printk(" allocbufs \n");
		printk(" loadfw \n");
		printk(" getpcr \n");
		printk(" clearpids \n");
		printk(" crcerr \n");
		printk(" checkbufs \n");
	}

	return count;
}

static int xport_setup_dev(dev_t number, const char *name)
{
	struct device *device;

	device = device_create(cnc180x_xport_class, &xport_pdev->dev,
			       number, NULL, "%s", name);
	return PTR_ERR_OR_ZERO(device);
}

static void xport_destroy_devices(unsigned int count)
{
	while (count) {
		unsigned int index = --count;
		dev_t number;

		if (!index)
			number = MKDEV(XPORT_MAJOR, XPORT_MINOR);
		else if (index <= XPORT_MAX_CHL_NUM)
			number = MKDEV(XPORT_MAJOR, XPORT_MINOR_CHL(index - 1));
		else
			number = MKDEV(XPORT_MAJOR,
				XPORT_MINOR_FT_BASE + index - XPORT_MAX_CHL_NUM - 1);
		device_destroy(cnc180x_xport_class, number);
	}
}

static void xport_mask_irqs(void)
{
	xport_writel(XPORT_INT_ENB_ADDR0, 0);
	xport_writel(XPORT_INT_ENB_ADDR1, 0);
}

static int __init xport_init(void)
{
	unsigned int i, devices = 0;
	char name[32];
	int ret;

	/* This register range belongs to the machine's static I/O mappings.
	 * It must never be passed to iounmap(), including on init failure.
	 */
	xport_regs_base = (__iomem char *)VA_XPORT_BASE;
	if (!request_mem_region(XPORT_MEM_BASE, XPORT_MEM_SIZE, "CS Xport Memory space")) {
		ret = -EBUSY;
		return ret;
	}
	xport_mem_base = ioremap(XPORT_MEM_BASE, XPORT_MEM_SIZE);
	if (!xport_mem_base) {
		ret = -ENOMEM;
		goto release_memory;
	}
	for (i = 0; i < MAX_FILTER_NUM; i++)
		init_waitqueue_head(&filter_wait_queue[i]);
	xport_mask_irqs();
	xport_dma_init();
	ret = xport_hw_init();
	if (ret)
		goto unmap_memory;

	xport_irq_numbers[0] = cnc_irq_map(XPORT_IRQ0);
	xport_irq_numbers[1] = cnc_irq_map(XPORT_IRQ1);
	if (!xport_irq_numbers[0] || !xport_irq_numbers[1]) {
		ret = -ENXIO;
		goto unmap_memory;
	}
	ret = request_irq(xport_irq_numbers[0], xport_irq0, 0, "cs_xport0", &irq0_dev_id);
	if (ret)
		goto unmap_memory;
	ret = request_irq(xport_irq_numbers[1], xport_irq1, 0, "cs_xport1", &irq1_dev_id);
	if (ret)
		goto free_irq0;

	xport_pdev = platform_device_register_simple("xport_device", 0, NULL, 0);
	if (IS_ERR(xport_pdev)) {
		ret = PTR_ERR(xport_pdev);
		goto free_irqs;
	}
	cnc180x_xport_class = class_create("cnc_xport");
	if (IS_ERR(cnc180x_xport_class)) {
		ret = PTR_ERR(cnc180x_xport_class);
		goto unregister_platform;
	}
	ret = xport_setup_dev(MKDEV(XPORT_MAJOR, XPORT_MINOR), "cnc_xport");
	if (ret)
		goto destroy_devices;
	devices++;
	for (i = 0; i < XPORT_MAX_CHL_NUM; i++) {
		snprintf(name, sizeof(name), "channel_%u", i);
		ret = xport_setup_dev(MKDEV(XPORT_MAJOR, XPORT_MINOR_CHL(i)), name);
		if (ret)
			goto destroy_devices;
		devices++;
	}
	for (i = 0; i < MAX_FILTER_NUM; i++) {
		snprintf(name, sizeof(name), "xport_filter%u", i);
		ret = xport_setup_dev(MKDEV(XPORT_MAJOR, XPORT_MINOR_FT_BASE + i), name);
		if (ret)
			goto destroy_devices;
		devices++;
	}
	xport_proc_entry = cnc_proc_create("xport_io", 0, NULL, NULL, xport_proc_write, NULL);
	if (!xport_proc_entry) {
		ret = -ENOMEM;
		goto destroy_devices;
	}
	/* Publish the file operations only after memory, firmware context,
	 * DMA state and both interrupt handlers are ready.
	 */
	ret = register_chrdev(XPORT_MAJOR, "cs_xport", &xport_fops);
	if (ret < 0)
		goto remove_proc;
	pr_info("Xport: Init OK [0x%08x].\n", XPORT_MEM_BASE);
	return 0;

remove_proc:
	cnc_proc_remove("xport_io", NULL);
	xport_proc_entry = NULL;
destroy_devices:
	xport_destroy_devices(devices);
	class_destroy(cnc180x_xport_class);
unregister_platform:
	platform_device_unregister(xport_pdev);
free_irqs:
	xport_mask_irqs();
	free_irq(xport_irq_numbers[1], &irq1_dev_id);
free_irq0:
	xport_mask_irqs();
	free_irq(xport_irq_numbers[0], &irq0_dev_id);
unmap_memory:
	iounmap(xport_mem_base);
	xport_mem_base = NULL;
release_memory:
	release_mem_region(XPORT_MEM_BASE, XPORT_MEM_SIZE);
	return ret;
}

static void __exit xport_exit(void)
{
	unregister_chrdev(XPORT_MAJOR, "cs_xport");
	cnc_proc_remove("xport_io", NULL);
	xport_proc_entry = NULL;
	xport_destroy_devices(1 + XPORT_MAX_CHL_NUM + MAX_FILTER_NUM);
	class_destroy(cnc180x_xport_class);
	platform_device_unregister(xport_pdev);
	xport_mask_irqs();
	free_irq(xport_irq_numbers[1], &irq1_dev_id);
	free_irq(xport_irq_numbers[0], &irq0_dev_id);
	iounmap(xport_mem_base);
	xport_mem_base = NULL;
	release_mem_region(XPORT_MEM_BASE, XPORT_MEM_SIZE);
}



module_init(xport_init);
module_exit(xport_exit);

MODULE_AUTHOR("zhang.ji(ji.zhang@celestialsemi.com)");
MODULE_DESCRIPTION("cs 1.0.0 Xport Driver");
MODULE_VERSION("1.0.0");
MODULE_LICENSE("GPL");

