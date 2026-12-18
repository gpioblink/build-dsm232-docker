// SPDX-License-Identifier: GPL-2.0-only
/* Retained Celestial command engine with file-owned, mapped coherent DMA. */
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <mach/hardware.h>
#include <mach/mem_define.h>
#include "blit_ioctl.h"

#define BLIT_MAGIC          'B'
#define BLIT_FILL 	         _IOW(BLIT_MAGIC, 1,  int)
#define BLIT_COPY 	         _IOW(BLIT_MAGIC, 2,  int)
#define BLIT_SCALOR 	     _IOW(BLIT_MAGIC, 3,  int)
#define BLIT_COMP 	         _IOW(BLIT_MAGIC, 4,  int)
#define BLIT_GET_FB0_ADDR 	 _IOW(BLIT_MAGIC, 5,  int)
#define BLIT_GET_FB1_ADDR 	 _IOW(BLIT_MAGIC, 6,  int)
#define BLIT_MALLOC_DMA 	 _IOW(BLIT_MAGIC, 7,  int)
#define BLIT_FREE_DMA 	     _IOW(BLIT_MAGIC, 8,  int)
#define BLIT_GET_FB0_SIZE 	 _IOW(BLIT_MAGIC, 9,  int)
#define BLIT_GET_FB1_SIZE 	 _IOW(BLIT_MAGIC, 10, int)
#define CSBLIT_GET_FB2_ADDR  _IOW(BLIT_MAGIC, 11, int)
#define CSBLIT_GET_FB2_SIZE  _IOW(BLIT_MAGIC, 12, int)
#define CSBLIT_GET_FB3_ADDR  _IOW(BLIT_MAGIC, 13, int)
#define CSBLIT_GET_FB3_SIZE  _IOW(BLIT_MAGIC, 14, int)
#define BLIT_MAXNR 15

#include "cnc-blit-dma.h"

static DEFINE_MUTEX(blit_registration_lock);
static struct proc_dir_entry *blit_proc_entry;

static int blit_ioctl(struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)
{
    struct blit_file *context = file->private_data;
    blit_dev *dev = context->dev;
    int err;
    size_t bytes;
    u32 value;
    union _cmd_param_ {
        CSBLIT_FillRectParams_t fillparam;
        CSBLIT_CopyRectParams_t copyparam;
        CSBLIT_ScalorParams_t scalorparam;
        CSBLIT_CompParams_t compparam;
    } cmd_param;
    CSBLIT_Rectangle_t tmprect;

    if (cmd == BLIT_MALLOC_DMA || cmd == BLIT_FREE_DMA)
        return blit_dma_ioctl(context, cmd, arg);
    switch (cmd) {
    case BLIT_FILL: bytes = sizeof(cmd_param.fillparam); break;
    case BLIT_COPY: bytes = sizeof(cmd_param.copyparam); break;
    case BLIT_SCALOR: bytes = sizeof(cmd_param.scalorparam); break;
    case BLIT_COMP: bytes = sizeof(cmd_param.compparam); break;
    case BLIT_GET_FB0_ADDR: value = FB0_REGION; goto scalar;
    case BLIT_GET_FB1_ADDR: value = FB1_REGION; goto scalar;
    case BLIT_GET_FB0_SIZE: value = FB0_SIZE; goto scalar;
    case BLIT_GET_FB1_SIZE: value = FB1_SIZE; goto scalar;
    case CSBLIT_GET_FB2_ADDR: value = FB2_REGION; goto scalar;
    case CSBLIT_GET_FB2_SIZE: value = FB2_SIZE; goto scalar;
    case CSBLIT_GET_FB3_ADDR: value = FB3_REGION; goto scalar;
    case CSBLIT_GET_FB3_SIZE: value = FB3_SIZE; goto scalar;
    default: return -EINVAL;
    }
    /* Faultable usercopy must not hold the controller mutex: mmap takes
     * it while holding mmap_lock. The command transaction starts afterward.
     */
    if (copy_from_user(&cmd_param, (void __user *)arg, bytes))
        return -EFAULT;
    if (mutex_lock_interruptible(&blit_lock))
        return -ERESTARTSYS;
    if (!dev->ready) { err = -ENODEV; goto out; }
    if (dev->faulted) {
        err = blit_initialize(&dev->hwdev);
        if (err) goto out;
        dev->faulted = false;
    }
    switch (cmd) {
        case BLIT_FILL:
            DEBUG_PRINTF("CS_BLIT_IOCTL_CMD_FILL\n");
            err = Fill(&dev->hwdev, 1,        \
                       &cmd_param.fillparam.Bitmap,     \
                       &cmd_param.fillparam.Rectangle,	\
                       &cmd_param.fillparam.Color,      \
                       cmd_param.fillparam.AluMode);
            DEBUG_PRINTF("CS_BLIT : %s, %d\n",__FUNCTION__,__LINE__);
            break;
            
        case BLIT_COPY:
            DEBUG_PRINTF("CS_BLIT_IOCTL_CMD_COPY\n");
            
            tmprect.PositionX = cmd_param.copyparam.DstPositionX;
            tmprect.PositionY = cmd_param.copyparam.DstPositionY;
            tmprect.Width = cmd_param.copyparam.SrcRectangle.Width;
            tmprect.Height = cmd_param.copyparam.SrcRectangle.Height;
            err = Copy(&dev->hwdev, 1,        \
                       &cmd_param.copyparam.SrcBitmap,	\
                       &cmd_param.copyparam.SrcRectangle,	\
                       0,                                   \
                       &cmd_param.copyparam.DstBitmap,      \
                       &tmprect,                            \
                       cmd_param.copyparam.AluMode,  0);
            break;
            
        case BLIT_SCALOR:
            DEBUG_PRINTF("CS_BLIT_IOCTL_CMD_SCALOR\n");
        
            if(cmd_param.scalorparam.VInitialPhase > 7)
                cmd_param.scalorparam.VInitialPhase = 4;
            if(cmd_param.scalorparam.HInitialPhase > 7)
                cmd_param.scalorparam.HInitialPhase = 0;
        
            err = Scalor(&dev->hwdev,     \
                         &cmd_param.scalorparam.Src,    \
                         &cmd_param.scalorparam.Dst,    \
                         cmd_param.scalorparam.VInitialPhase,   \
                         cmd_param.scalorparam.HInitialPhase,   \
                         cmd_param.scalorparam.AluMode);
            break;

        case BLIT_COMP:
            DEBUG_PRINTF("CS_BLIT_IOCTL_CMD_COMP\n");
            
            if(cmd_param.compparam.Src0.Type == CSBLIT_SOURCE_TYPE_BITMAP && 
               cmd_param.compparam.Src1.Type == CSBLIT_SOURCE_TYPE_BITMAP)
                {
                    err = Composite(&dev->hwdev,              \
                                    &cmd_param.compparam.Src0, 		\
                                    &cmd_param.compparam.Src1, 		\
                                    &cmd_param.compparam.Dst,           \
                                    cmd_param.compparam.AluMode, 		\
                                    cmd_param.compparam.BlendEnable, 	\
                                    cmd_param.compparam.IsS0OnTopS1, 	\
                                    cmd_param.compparam.ROPAlphaCtrl);
                }
            else if(cmd_param.compparam.Src0.Type == CSBLIT_SOURCE_TYPE_COLOR &&
                    cmd_param.compparam.Src1.Type == CSBLIT_SOURCE_TYPE_BITMAP)
                {
                    err = CompositeSrc1(&dev->hwdev,		\
                                        &cmd_param.compparam.Src0, 		\
                                        &cmd_param.compparam.Src1, 		\
                                        &cmd_param.compparam.Dst, 		\
                                        cmd_param.compparam.AluMode, 		\
                                        cmd_param.compparam.BlendEnable, 	\
                                        cmd_param.compparam.IsS0OnTopS1, 	\
                                        cmd_param.compparam.ROPAlphaCtrl);
                }
            else if(cmd_param.compparam.Src1.Type == CSBLIT_SOURCE_TYPE_COLOR &&
                    cmd_param.compparam.Src0.Type == CSBLIT_SOURCE_TYPE_BITMAP)
                {
                    err = CompositeSrc1(&dev->hwdev,		\
                                        &cmd_param.compparam.Src0, 		\
                                        &cmd_param.compparam.Src1, 		\
                                        &cmd_param.compparam.Dst, 		\
                                        cmd_param.compparam.AluMode, 		\
                                        cmd_param.compparam.BlendEnable, 	\
                                        !cmd_param.compparam.IsS0OnTopS1,	/*src0/1 reversed*/ 	\
                                        cmd_param.compparam.ROPAlphaCtrl);
                }
            else 
                {
                    printk(KERN_WARNING "Slave Now can't support 2 A0 Source Composite!\n");
                    goto ERR_INVAL;
                }
            break;

    default:
        goto ERR_INVAL;
    }
    if (dev->hwdev.error) { err = dev->hwdev.error; dev->faulted = true; }
out:
    mutex_unlock(&blit_lock);
    return err;
ERR_INVAL:
    err = -EINVAL;
    goto out;
scalar:
    mutex_lock(&blit_lock);
    err = dev->ready ? 0 : -ENODEV;
    mutex_unlock(&blit_lock);
    return err ? err : put_user(value, (u32 __user *)arg);
}

CNC_IOCTL_WRAPPER(blit_ioctl);
static const struct file_operations cs_blit_fops = {
    .owner = THIS_MODULE, .open = csblit_open, .release = csblit_release,
    .unlocked_ioctl = blit_ioctl_unlocked, .mmap = csblit_mmap,
};
static struct miscdevice cs_blit_miscdev = {
    .minor = MISC_DYNAMIC_MINOR, .name = "cs_blit", .fops = &cs_blit_fops,
};

static int blit_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
    char operation[16] = {}, word[24] = {}, extra;
    u32 offset;
    int fields, ret = -EINVAL;

    if (!count || count > 127 || memchr(buffer, '\0', count))
        return -EINVAL;
    fields = sscanf(buffer, "%15s %23s %c", operation, word, &extra);
    mutex_lock(&blit_lock);
    if (!pblit_dev || !pblit_dev->ready) { ret = -ENODEV; goto out; }
    if (fields == 2 && !strcmp(operation, "rl") && !kstrtou32(word, 16, &offset) &&
        offset < IO_GRAPHICS_SIZE && !(offset & 3)) {
        pr_info("blit[0x%x] = 0x%x\n", offset,
            ioread32((void __iomem *)(unsigned long)(pblit_dev->hwdev.RegBaseAddr + offset)));
        ret = count;
    } else if (!strcmp(operation, "wl") || !strcmp(operation, "page_malloc") ||
               !strcmp(operation, "page_free")) ret = -EOPNOTSUPP;
out:
    mutex_unlock(&blit_lock);
    return ret;
}

static int __init blit_init(void)
{
    const struct platform_device_info information = {
        .name = "cnc1800l-blit-dma", .id = PLATFORM_DEVID_NONE, .dma_mask = DMA_BIT_MASK(32),
    };
    blit_dev *dev;
    int ret;

    BUILD_BUG_ON(sizeof(BLIT_DMA_BUFFER_STUFF_t) != 20);
    mutex_lock(&blit_registration_lock);
    mutex_lock(&blit_lock);
    ret = pblit_dev ? -EBUSY : 0;
    mutex_unlock(&blit_lock);
    if (ret) goto unlock;
    dev = kzalloc(sizeof(*dev), GFP_KERNEL);
    if (!dev) { ret = -ENOMEM; goto unlock; }
    kref_init(&dev->refs);
    dev->pdev = platform_device_register_full(&information);
    if (IS_ERR(dev->pdev)) { ret = PTR_ERR(dev->pdev); kfree(dev); goto unlock; }
    ret = dma_set_mask_and_coherent(&dev->pdev->dev, DMA_BIT_MASK(32));
    if (ret) goto release;
    if (!dma_can_mmap(&dev->pdev->dev)) { ret = -EOPNOTSUPP; goto release; }
    dev->hwdev.RegBaseAddr = VA_IO_GRAPHICS_BASE;
    dev->hwdev.BlitType = BLIT_TYPE_1200;
    mutex_lock(&blit_lock);
    ret = blit_initialize(&dev->hwdev);
    if (!ret) pblit_dev = dev;
    mutex_unlock(&blit_lock);
    if (ret) goto release;
    cs_blit_miscdev.minor = MISC_DYNAMIC_MINOR;
    ret = misc_register(&cs_blit_miscdev);
    if (ret) goto unpublish;
    blit_proc_entry = cnc_proc_create("blit_io", 0, NULL, NULL, blit_proc_write, NULL);
    if (!blit_proc_entry) { ret = -ENOMEM; goto deregister; }
    mutex_lock(&blit_lock);
    dev->ready = true;
    mutex_unlock(&blit_lock);
    pr_info("CNC1800L blitter initialized\n");
    goto unlock;
deregister:
    misc_deregister(&cs_blit_miscdev);
unpublish:
    mutex_lock(&blit_lock);
    pblit_dev = NULL;
    mutex_unlock(&blit_lock);
release:
    kref_put(&dev->refs, blit_device_release);
unlock:
    mutex_unlock(&blit_registration_lock);
    return ret;
}

static void __exit blit_exit(void)
{
    blit_dev *dev;

    mutex_lock(&blit_registration_lock);
    mutex_lock(&blit_lock);
    dev = pblit_dev;
    if (dev) dev->ready = false;
    pblit_dev = NULL;
    mutex_unlock(&blit_lock);
    if (dev) {
        cnc_proc_remove("blit_io", NULL);
        blit_proc_entry = NULL;
        misc_deregister(&cs_blit_miscdev);
        /* File, VMA and retired-buffer references keep the DMA device alive.
         * This built-in driver's SoC static MMIO mapping is not removed.
         */
        kref_put(&dev->refs, blit_device_release);
    }
    mutex_unlock(&blit_registration_lock);
}
module_init(blit_init);
module_exit(blit_exit);
MODULE_DESCRIPTION("Celestial CNC1800L blitter and managed SDK DMA ABI");
MODULE_LICENSE("GPL");
