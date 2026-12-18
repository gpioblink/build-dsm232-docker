/****************************************************************************
  * Copyright (C) 2008-2010 Celestial Semiconductor Inc.
  * All rights reserved
  *
  * [RELEASE HISTORY]
  * VERSION  DATE       AUTHOR                  DESCRIPTION
  * 0.1      10-04-?   Hao.Ran           			Original
  ****************************************************************************
*/
#include <linux/version.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>

#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/errno.h>
#include <linux/types.h>
#include <linux/fcntl.h>
#include <linux/cdev.h>
#include <linux/spinlock.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include <linux/proc_fs.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/device.h>
#include <linux/interrupt.h>
#include <mach/hardware.h>
#include <linux/poll.h>

#include <asm/mach/irq.h>
#include "cnc-gpio-events.h"


/* The saved ARM SDK encodes a 32-bit word, including for commands whose
 * pointer payload is the two-int gpio_cmd below. Keep those exact numbers.
 */
#define CMD_READ_GPIO         _IOR('G', 1, __u32)
#define CMD_WRITE_GPIO        _IOW('G', 2, __u32)
#define CMD_SET_DIRECTION     _IOW('G', 3, __u32)
#define CMD_ENA_GPIO_INTR     _IOW('G', 4, __u32)

#define GPIO_READ 0
#define GPIO_WRITE 1


struct gpio_cmd {
	int gpio;
	int value;
};


#define REG_GPIO_SWPORTA_DR             0x20
#define REG_GPIO_SWPORTA_DDR            0x24
#define REG_GPIO_EXT_PORTA              0x60


#define REG_GPIO_SWPORTB_DR             0x34
#define REG_GPIO_SWPORTB_DDR            0x38
#define REG_GPIO_EXT_PORTB              0x64

#define GPIO_MAJOR  	0
#ifdef CONFIG_MACH_CELESTIAL_CNC1800L
#define GPIO_NR_DEVS	64
#else
#define GPIO_NR_DEVS	41
#endif

#define GPIO_PINMUXA    0x30
#define GPIO_PINMUXB    0x44


static int gpio_major = GPIO_MAJOR;
static int gpio_nr_devs = GPIO_NR_DEVS;


module_param(gpio_major, int, GPIO_MAJOR);
module_param(gpio_nr_devs, int, 0444);
MODULE_PARM_DESC(gpio_major, "GPIO major number");
MODULE_PARM_DESC(gpio_nr_devs, "GPIO number of lines");


typedef struct gpio_devs {
	u32 gpio_id;
	struct cdev *cdev;
	struct cnc_gpio_events events;
	bool opened;
} gpio_devs_t;

typedef enum {
    GPIO_IRQ_TYPE_LEVEL_HIGH,
    GPIO_IRQ_TYPE_LEVEL_LOW
}CSGPIO_IRQ_TYPE;

typedef struct __gpio_intr_param
{
    u32 enable     : 1;       // 1 for enable, 0 for disable
    u32 irq_type   : 16;
    u32 gpio_index : 15;
}gpio_intr_param;

static struct class *cnc18xx_gpio_class;

/*
 * The devices
 */
struct gpio_devs *gpio_devices = NULL;	/* allocated in gpio_init_module */

/* function declaration ------------------------------------- */
static int __init cnc_gpio_init(void);
static void __exit cnc_gpio_exit(void);

static int gpio_setup_cdev(struct gpio_devs *dev, int index);

static ssize_t cnc_gpio_write(struct file *filp, const char __user * buf,
			  size_t count, loff_t * f_pos);
static ssize_t cnc_gpio_read(struct file *filp, char __user * buf, size_t count,
			 loff_t * f_pos);
static int cnc_gpio_ioctl(struct inode *inode, struct file *file, unsigned int cmd,
		      unsigned long arg);
static unsigned int cnc_gpio_poll(struct file *filp, poll_table *wait);
static int cnc_gpio_open(struct inode *inode, struct file *file);
static int cnc_gpio_close (struct inode *inode, struct file *file);

void gpio_configure_status_bit(unsigned int bit, const char * configure_cmd,char is_pinmux);

//int cnc_gpio_register_module_set(const char * module, unsigned int  cnc_module_status);

static spinlock_t gpio_lock;
static DEFINE_MUTEX(gpio_open_lock);
static bool gpio_ready, gpio_region_registered;
static unsigned int gpio_registered_lines;
static volatile unsigned int *gpio_base;




static struct proc_dir_entry *gpio_proc_entry = NULL;
static struct proc_dir_entry *system_config_proc_entry=NULL;
/* ----------------------------------------------------------- */

/* gpio device struct */
CNC_IOCTL_WRAPPER(cnc_gpio_ioctl);

struct file_operations gpio_fops = {
	.owner = THIS_MODULE,
	.read = cnc_gpio_read,
	.write = cnc_gpio_write,
	.unlocked_ioctl = cnc_gpio_ioctl_unlocked,
	.open = cnc_gpio_open,
	.release  = cnc_gpio_close,
	.poll = cnc_gpio_poll,
};

/* Hardware access is shared with the native gpiolib provider. */


static int
gpio_setup_cdev(struct gpio_devs *dev, int index)
{
	struct device *device;
	dev_t devno = MKDEV(gpio_major, index);
	int ret;

	/* A racing chrdev_open can hold a cdev reference even when our open
	 * gate rejects it. Let the cdev's own kobject retire it after rollback,
	 * independently of the line/event array's lifetime.
	 */
	dev->cdev = cdev_alloc();
	if (!dev->cdev)
		return -ENOMEM;
	dev->cdev->owner = THIS_MODULE;
	dev->cdev->ops = &gpio_fops;

	ret = cdev_add(dev->cdev, devno, 1);
	if (ret) {
		kobject_put(&dev->cdev->kobj);
		dev->cdev = NULL;
		return ret;
	}
	device = device_create(cnc18xx_gpio_class, NULL, devno, NULL, "gpio%d", index);
	if (IS_ERR(device)) {
		cdev_del(dev->cdev);
		dev->cdev = NULL;
		return PTR_ERR(device);
	}
	return 0;
}

#ifdef CONFIG_GPIO_INTERRUPT_SUPPORT
static irqreturn_t gpio_interrupt_handler(int irq, void *dev_id)
{
    struct gpio_devs *line = dev_id;
    int active = gpio_hw_read(line->gpio_id);

    if (active < 0)
        return IRQ_NONE;
    irq_set_irq_type(irq, active ? IRQ_TYPE_LEVEL_LOW : IRQ_TYPE_LEVEL_HIGH);
    cnc_gpio_events_signal(&line->events, active);
    return IRQ_HANDLED;
}

#endif




static int
cnc_gpio_open(struct inode *inode, struct file *file)
{
	unsigned m = iminor(file_inode(file));
	int ret = 0;
	if (m >= gpio_nr_devs)
		return -ENODEV;
	mutex_lock(&gpio_open_lock);
	if (!gpio_ready || !gpio_devices)
		ret = -ENODEV;
	else if (gpio_devices[m].opened || gpio_get_status_bit(m, 1))
		ret = -EBUSY;
	else {
		ret = gpio_hw_request(m);
		if (!ret) {
			gpio_devices[m].opened = true;
			gpio_configure_status_bit(m, "SET", 1);
		}
	}
	mutex_unlock(&gpio_open_lock);
	return ret;
}

static int
cnc_gpio_close (struct inode *inode, struct file *file)
{
	unsigned m = iminor(file_inode(file));
	if (m >= gpio_nr_devs)
		return -ENODEV;
	mutex_lock(&gpio_open_lock);
	cnc_gpio_events_close(&gpio_devices[m].events, &gpio_devices[m]);
	gpio_hw_free(m);
	gpio_devices[m].opened = false;
	gpio_configure_status_bit(m, "CLR", 1);
	mutex_unlock(&gpio_open_lock);
	return 0;
}

static ssize_t
cnc_gpio_write(struct file *file, const char __user * data,
	   size_t len, loff_t * ppos)
{
	unsigned m = iminor(file_inode(file));
	size_t i;
	int ret = 0;
	if (m >= gpio_nr_devs)
		return -ENODEV;
	for (i = 0; i < len; ++i) {
		char c;
		if (get_user(c, data + i))
			return i ? i : -EFAULT;
		switch (c) {
		case '0':
			ret = gpio_hw_write(m, 0);
			break;
		case '1':
			ret = gpio_hw_write(m, 1);
			break;
		case 'O':
			ret = gpio_hw_set_direct(m, GPIO_WRITE);
			break;
		case 'o':
			ret = gpio_hw_set_direct(m, GPIO_READ);
			break;
		}
		if (ret)
			return i ? i : ret;
	}

	return len;
}

static int system_config_proc_read(char *page, char **start, off_t off, int count, int *eof, void *data)
{
	int len=0;

#if defined(CONFIG_MACH_CELESTIAL_CNC1800H)
	len += sprintf(page+len,"Linux kernel is configured for CNC1800H. \n");
	len += sprintf(page+len,"System is configured for %d Total Memory.\n", CONFIG_CELESTIAL_MEM_SIZE);
#elif defined(CONFIG_MACH_CELESTIAL_CNC1800L)
	len += sprintf(page+len,"Linux kernel is configured for CNC1800L. \n");
	len += sprintf(page+len,"System is configured for %d Total Memory.\n", CONFIG_CELESTIAL_MEM_SIZE);
#else
    len += sprintf(page+len,"Linux kernel is configured for UNKNOWN system. \n");
#endif

#if defined(BASE_DDR_ADDR)
	len += sprintf(page+len,"Memsize is %dMB. \n",BASE_DDR_ADDR/(1024*1024));

	len += sprintf(page+len,"FB0 buffer size is %dMB.\n",FB0_SIZE/(1024*1024));
	len += sprintf(page+len,"FB0 buffer start is 0x%x.\n",FB0_REGION);
	len += sprintf(page+len,"FB1 buffer size is %dMB. \n",FB1_SIZE/(1024*1024));
	len += sprintf(page+len,"FB1 buffer start is 0x%x.\n",FB1_REGION);

	len += sprintf(page+len,"FB2 buffer size is %dMB. \n",FB2_SIZE/(1024*1024));
	len += sprintf(page+len,"FB2 buffer start is 0x%x.\n",FB2_REGION);
	len += sprintf(page+len,"FB3 buffer size is %dMB. \n",FB3_SIZE/(1024*1024));
	len += sprintf(page+len,"FB3 buffer start is 0x%x.\n",FB3_REGION);

        len += sprintf(page+len,"Blob start address is 0x%x. \n",BLOB_REGION);
        len += sprintf(page+len,"Blob size is %dKB. \n",BLOB_SIZE/1024);

	len += sprintf(page+len,"ETHERNET buffer size is %dKB. \n",ETHERNET_SIZE/1024);
	len += sprintf(page+len,"ETHERNET is 0x%x. \n",ETHERNET_REGION);

	len += sprintf(page+len,"HD2SD data buffer size is %dKB. \n",HD2SD_DATA_SIZE/1024);
	len += sprintf(page+len,"HD2SD start is 0x%x. \n",HD2SD_DATA_REGION);

	len += sprintf(page+len,"VIDEO STUFF buffer size is %dKB. \n",VIDEO_STUFF_SIZE/1024);
	len += sprintf(page+len,"VIDEO STUFF start is 0x%x. \n",VIDEO_STUFF_REGION);

	len += sprintf(page+len,"VIDEO Number: %d. \n",VIDEO_NUM);
	len += sprintf(page+len,"DBP start address is 0x%x. \n",VIDEO_DPB_REGION);
	len += sprintf(page+len,"DBP size is %dMB. \n",VIDEO_DPB_SIZE/(1024*1024));
	len += sprintf(page+len,"CBP start address is 0x%x. \n",VIDEO_CPB_REGION);
	len += sprintf(page+len,"CPB size is %dMB. \n",VIDEO_CPB_SIZE/(1024*1024));
	len += sprintf(page+len,"CBP Dir start address is 0x%x. \n",VIDEO_CPB_DIR_REGION);
	len += sprintf(page+len,"CPB Dir size is %dKB. \n",VIDEO_CPB_DIR_SIZE/1024);
	len += sprintf(page+len,"VIDEO User Data start address is 0x%x. \n",VIDEO_USER_DATA_REGION);
	len += sprintf(page+len,"VIDEO User Data size is %dKB. \n",VIDEO_USER_DATA_SIZE/1024);

	len += sprintf(page+len,"AUDIO Number: %d. \n",AUDIO_NUM );
	len += sprintf(page+len,"CAB start address is 0x%x. \n",AUDIO_CAB_REGION);
	len += sprintf(page+len,"CAB size is %dKB. \n",AUDIO_CAB_SIZE/1024);
	len += sprintf(page+len,"PTS start address is 0x%x. \n",AUDIO_PTS_REGION);
	len += sprintf(page+len,"PTS size is %dKB. \n",AUDIO_PTS_SIZE/1024);
	len += sprintf(page+len,"MIX start address is 0x%x. \n",AUDIO_MIX_REGION);
	len += sprintf(page+len,"MIX size is %dKB. \n",AUDIO_MIX_SIZE/1024);

	len += sprintf(page+len,"Audio buffer start address is 0x%x. \n",AUDIO_STUFF_REGION);
	len += sprintf(page+len,"Audio buffer size is %dMB. \n",AUDIO_STUFF_SIZE/(1024*1024));

	len += sprintf(page+len,"Demux buffer start address is 0x%x. \n",XPORT_REGION);
	len += sprintf(page+len,"Demux buffer size is %dKB. \n",XPORT_SIZE/1024);

	len += sprintf(page+len,"System/Firmwares used memory size is %dMB. \n",(BASE_DDR_ADDR-XPORT_REGION)/(1024*1024));
#if (CONFIG_CELESTIAL_MEM_SIZE == 512)
	len += sprintf(page+len,"There is %dMB memory for kernel/user. \n",XPORT_REGION/(1024*1024)+256);
#elif (CONFIG_CELESTIAL_MEM_SIZE == 1024)
    len += sprintf(page+len,"There is %dMB memory for kernel/user. \n",XPORT_REGION/(1024*1024)+256+512);
#else
	len += sprintf(page+len,"There is %dMB memory for kernel/user. \n",XPORT_REGION/(1024*1024));
#endif
#else
	len += sprintf(page+len,"Cannot find Maxmium DDR Size. \n");
#endif

	return len;
}


static int gpio_proc_read(char *page, char **start, off_t off, int count, int *eof, void *data)
{
	int gpioa,gpiob;
	int len=0;
	for (gpioa=0;gpioa<GPIO_NR_DEVS;gpioa++){
		if(gpioa < 32)
		{
			if ((gpio_status1>>gpioa) & 0x1)
			{
				if ((gpio_pinmux_status1>>gpioa) & 0x1)
					len += sprintf(page+len,"==> GPIOa %d is held by other component. \n",gpioa);
				else
					len += sprintf(page+len,"==> GPIOa %d is using. \n",gpioa);
			}
			else
			{
				len += sprintf(page+len,"==> GPIOa %d is free.\n",gpioa);
			}
		}
		else
		{
			gpiob = gpioa - 32;
			if ((gpio_status2>>gpiob) & 0x1)
			{
				if ((gpio_pinmux_status2>>gpiob) & 0x1)
					len += sprintf(page+len,"==> GPIOb %d(%d) is held by other component. \n",gpiob,gpioa);
				else
					len += sprintf(page+len,"==> GPIOb %d(%d) is using. \n",gpiob,gpioa);
			}
			else
			{
				len += sprintf(page+len,"==> GPIOb %d(%d) free.\n",gpiob,gpioa);
			}
		}
	}
	return len;
}

static int gpio_proc_write(struct file *file, const char *buffer,
                           unsigned long count, void *data)
{
    unsigned int pin, value;
    char extra;
    int ret;
    bool output;

    /* cnc_proc_write has already copied and NUL-terminated this buffer. */
    if (sscanf(buffer, "wwgpio %x %x %c", &pin, &value, &extra) == 2) {
        if (pin >= GPIO_NR_DEVS || value > 1)
            return -EINVAL;
        output = true;
    } else if (sscanf(buffer, "rrgpio %x %c", &pin, &extra) == 1) {
        if (pin >= GPIO_NR_DEVS)
            return -EINVAL;
        output = false;
    } else {
        return -EINVAL;
    }
    mutex_lock(&gpio_open_lock);
    if (!gpio_ready)
        ret = -ENODEV;
    else if (gpio_get_status_bit(pin, 1))
        ret = -EBUSY;
    else
        ret = gpio_hw_request(pin);
    if (!ret) {
        ret = gpio_hw_set_direct(pin, output ? GPIO_WRITE : GPIO_READ);
        if (!ret) {
            ret = output ? gpio_hw_write(pin, value) : gpio_hw_read(pin);
            if (!output && ret >= 0) {
                printk("gpio %u = %d\n", pin, ret);
                ret = 0;
            }
        }
        gpio_hw_free(pin);
    }
    mutex_unlock(&gpio_open_lock);
    return ret ? ret : count;
}

static ssize_t
cnc_gpio_read(struct file *file, char __user * buf, size_t len, loff_t * ppos)
{
	unsigned m = iminor(file_inode(file));
	int value;
	if (m >= gpio_nr_devs)
		return -ENODEV;
	if (!len)
		return 0;
	value = gpio_hw_read(m);
	if (value < 0)
		return value;
	if (put_user(value ? '1' : '0', buf))
		return -EFAULT;

	return 1;
}

/* The saved read/write ioctl can address a pin other than the file's minor.
 * Preserve that ABI with a temporary exclusive claim, never bypass another
 * kernel consumer or open SDK file. IRQ lifetime belongs to its own minor.
 */
static int cnc_gpio_command(unsigned int minor, struct gpio_cmd *command, bool output)
{
    bool temporary = command->gpio != minor;
    int ret;

    if (temporary) {
        mutex_lock(&gpio_open_lock);
        ret = gpio_get_status_bit(command->gpio, 1) ? -EBUSY :
            gpio_hw_request(command->gpio);
        if (ret)
            goto unlock;
    }
    if (output) {
        ret = gpio_hw_set_direct(command->gpio, GPIO_WRITE);
        if (!ret)
            ret = gpio_hw_write(command->gpio, command->value);
    } else {
        ret = gpio_hw_read(command->gpio);
        if (ret >= 0) {
            command->value = ret;
            ret = 0;
        }
    }
    if (temporary)
        gpio_hw_free(command->gpio);
unlock:
    if (temporary)
        mutex_unlock(&gpio_open_lock);
    return ret;
}

static int
cnc_gpio_ioctl(struct inode *inode, struct file *file, unsigned int cmd,
	   unsigned long arg)
{
    int ret;
    gpio_intr_param intr_param;
	struct gpio_cmd gpio_cmd;
	unsigned long direction;
	unsigned m = iminor(file_inode(file));
	if (m >= gpio_nr_devs)
		return -ENODEV;

	switch (cmd) {
	case CMD_READ_GPIO:
	case CMD_WRITE_GPIO:
		if (copy_from_user
		    (&gpio_cmd, (void *) arg, sizeof (struct gpio_cmd)))
			return -EFAULT;
        if (gpio_cmd.gpio < 0 || gpio_cmd.gpio >= GPIO_NR_DEVS)
            return -EINVAL;

        ret = cnc_gpio_command(m, &gpio_cmd, cmd == CMD_WRITE_GPIO);
        if (ret)
            return ret;
        if (cmd == CMD_READ_GPIO && copy_to_user((void __user *)arg,
                &gpio_cmd, sizeof(gpio_cmd)))
            return -EFAULT;
        return 0;
	case CMD_SET_DIRECTION:
		direction = arg;
		if (direction == GPIO_READ){
			return gpio_hw_set_direct(m,GPIO_READ);
		}else if ( direction == GPIO_WRITE){
			return gpio_hw_set_direct(m,GPIO_WRITE);
		}else {
			return -EINVAL;
		}
		break;

    case CMD_ENA_GPIO_INTR:
#ifdef CONFIG_GPIO_INTERRUPT_SUPPORT
        if (copy_from_user(&intr_param, (const void __user *)arg, sizeof(gpio_intr_param)))
            return -EFAULT;
        /* The saved SDK leaves irq_type uninitialized when disabling. */
        if (!intr_param.enable)
            intr_param.irq_type = 0;
        if (intr_param.gpio_index >= GPIO_NR_DEVS || intr_param.irq_type > GPIO_IRQ_TYPE_LEVEL_LOW)
            return -EINVAL;
        if (intr_param.gpio_index != m)
            return -EINVAL;
        if (intr_param.enable) {
            ret = gpio_hw_set_direct(m, GPIO_READ);
            if (ret)
                return ret;
        }
        return cnc_gpio_events_configure(&gpio_devices[intr_param.gpio_index].events,
            intr_param.enable ? cnc_gpio_irq_map(intr_param.gpio_index) : 0,
            intr_param.enable, intr_param.irq_type, gpio_interrupt_handler,
            &gpio_devices[intr_param.gpio_index]);
#else
        return -EOPNOTSUPP;
#endif

	default:
		return -EINVAL;
	}
	return 0;
}

static unsigned int cnc_gpio_poll(struct file *filp, poll_table *wait)
{
    unsigned int m = iminor(file_inode(filp));

    if (m >= gpio_nr_devs)
        return EPOLLERR;
    poll_wait(filp, &gpio_devices[m].events.wait, wait);
    return cnc_gpio_events_consume(&gpio_devices[m].events);
}

#if defined(CONFIG_ARCH_CNC_DELAY)

#define GPIO_PINMUX() do {udelay(20);} while(0)

#else

#define GPIO_PINMUX() do {} while(0)

#endif

#define GPIO_REGINTR() do {} while(0)

/* This frontend is built in. Stop publishing opens while rolling back a
 * failed late init; successful registrations are retired in reverse order.
 */
static void cnc_gpio_release_resources(void)
{
	unsigned int i;

	mutex_lock(&gpio_open_lock);
	gpio_ready = false;
	mutex_unlock(&gpio_open_lock);
	/* proc_remove waits for active callbacks. They can take gpio_open_lock
	 * and must be able to observe !gpio_ready before removal finishes.
	 */
	if (system_config_proc_entry) {
		cnc_proc_remove("systemconfig", NULL);
		system_config_proc_entry = NULL;
	}
	if (gpio_proc_entry) {
		cnc_proc_remove("gpio", NULL);
		gpio_proc_entry = NULL;
	}
	mutex_lock(&gpio_open_lock);
	if (gpio_devices) {
		for (i = 0; i < gpio_nr_devs; i++)
			cnc_gpio_events_close(&gpio_devices[i].events, &gpio_devices[i]);
		while (gpio_registered_lines) {
			i = --gpio_registered_lines;
			device_destroy(cnc18xx_gpio_class, MKDEV(gpio_major, i));
			cdev_del(gpio_devices[i].cdev);
			gpio_devices[i].cdev = NULL;
		}
		kfree(gpio_devices);
		gpio_devices = NULL;
	}
	if (cnc18xx_gpio_class) {
		class_destroy(cnc18xx_gpio_class);
		cnc18xx_gpio_class = NULL;
	}
	if (gpio_region_registered) {
		unregister_chrdev_region(MKDEV(gpio_major, 0), gpio_nr_devs);
		gpio_region_registered = false;
	}
	gpio_base = NULL;
	mutex_unlock(&gpio_open_lock);
}

static int __init
cnc_gpio_init(void)
{
	int ret, i;
	dev_t dev;

	if (gpio_nr_devs != GPIO_NR_DEVS)
		return -EINVAL;
	if (gpio_region_registered || gpio_devices || cnc18xx_gpio_class)
		return -EBUSY;
	if (gpio_major) {
		dev = MKDEV(gpio_major, 0);
		ret = register_chrdev_region(dev, gpio_nr_devs, "gpio");
	} else {
		ret = alloc_chrdev_region(&dev, 0, gpio_nr_devs, "gpio");
		if (!ret)
			gpio_major = MAJOR(dev);
	}
	if (ret)
		goto fail;
	gpio_region_registered = true;
	gpio_base = (volatile unsigned int *)VA_GPIO_BASE;
	if (!gpio_base) {
		ret = -EIO;
		goto fail;
	}
	cnc18xx_gpio_class = class_create("cnc-gpio");
	if (IS_ERR(cnc18xx_gpio_class)) {
		ret = PTR_ERR(cnc18xx_gpio_class);
		cnc18xx_gpio_class = NULL;
		goto fail;
	}
	gpio_devices = kzalloc(gpio_nr_devs * sizeof(*gpio_devices), GFP_KERNEL);
	if (!gpio_devices) {
		ret = -ENOMEM;
		goto fail;
	}
	/* Initialize every queue before any ioctl can target another line. */
	for (i = 0; i < gpio_nr_devs; i++) {
		gpio_devices[i].gpio_id = i;
		cnc_gpio_events_init(&gpio_devices[i].events);
	}
	for (i = 0; i < gpio_nr_devs; i++) {
		ret = gpio_setup_cdev(&gpio_devices[i], i);
		if (ret)
			goto fail;
		gpio_registered_lines++;
	}
	spin_lock_init(&gpio_lock);
	gpio_proc_entry = cnc_proc_create("gpio", 0, NULL, gpio_proc_read, gpio_proc_write, NULL);
	if (!gpio_proc_entry) {
		ret = -ENOMEM;
		goto fail;
	}
	system_config_proc_entry = cnc_proc_create("systemconfig", 0, NULL, system_config_proc_read, NULL, NULL);
	if (!system_config_proc_entry) {
		ret = -ENOMEM;
		goto fail;
	}
	mutex_lock(&gpio_open_lock);
	gpio_ready = true;
	mutex_unlock(&gpio_open_lock);
	printk(KERN_INFO "CNC GPIO at 0x%x, %d lines\n", VA_GPIO_BASE, gpio_nr_devs);
	return 0;
fail:
	cnc_gpio_release_resources();
	pr_err("CNC GPIO registration failed: %d\n", ret);
	return ret;
}

static void __exit
cnc_gpio_exit(void)
{
	cnc_gpio_release_resources();
}

// module_init(cnc_gpio_init);
// module_exit(cnc_gpio_exit);
late_initcall(cnc_gpio_init);
MODULE_AUTHOR("Cavium");
MODULE_DESCRIPTION("Cavium Celestial GPIO driver");
MODULE_LICENSE("GPL");
