//#include <linux/config.h>
/* Kbuild supplies generated autoconf definitions. */
#include <linux/module.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/i2c-cnc1800l.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/delay.h>
#include <linux/rwsem.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include <mach/hardware.h>
#include "cnc18xx_i2c.h"


typedef enum _I2C_ID_
{
	_i2c_0      =0,
	_i2c_1      =1,
}I2C_ID;
extern int pinmux_enable_i2c(I2C_ID I2C);


#define CFG_I2C_CLK  PCLK_FREQ/1000000

#ifdef CONFIG_CNC18XX_I2C_EEPROM
#define DEV_NUM 0
#else
#define DEV_NUM 1
#endif

#define I2C_SET	       _IOW('I', 0, unsigned long)
#define I2C_GET        _IOR('I', 1, unsigned long)
#define I2C_SETSPEED   _IOW('I', 2, unsigned long)
#define I2C_GETSPEED   _IOR('I', 3, unsigned long)
#define I2C_SETLOOPADDR   _IOW('I', 4, unsigned long)
#define I2C_CLRLOOPADDR   _IOW('I', 5, unsigned long)
#define I2C_GETLOOPINFO     _IOR('I', 6, unsigned long)
#define I2C_SETCHIPADDRESS  _IOW('I', 7, unsigned long)
#define I2C_GETCHIPADDRESS  _IOR('I', 8, unsigned long)
#define I2C_SETADDRALEN     _IOW('I', 9, unsigned long)

#define I2C_SPEED_100K 1
#define I2C_SPEED_400K 2
#define i2c_set_speed_100k(x)  x = (void *)(((unsigned long)1<<20) + (unsigned long)((unsigned long)(x) & 0xff0fffff))
#define i2c_set_speed_400k(x)  x = (void *)(((unsigned long)1<<21) + (unsigned long)((unsigned long)(x) & 0xff0fffff))
#define i2c_get_speed(x)  ((unsigned long)x >> 20) & 0xf

#define i2c_set_loop_address(x) x = (void *)((1<< 24) + ((unsigned long)x & 0xf0ffffff))
#define i2c_clr_loop_address(x) x = (void *)((unsigned long)x & 0xf0ffffff)
#define i2c_get_loop_info(x) ((unsigned long)x>>24) & 0xf

#define i2c_set_chip_address(x,chipaddress) x = (void *)(((unsigned long)x & 0xffffff00) | (chipaddress & 0xff))
#define i2c_get_chip_address(x) (unsigned char) ((unsigned long)x & 0xff)

#define i2c_get_sleeptime(x) ((unsigned long)x >> 8) & 0xff
#define i2c_get_chipaddress(x) ((unsigned long)x) & 0xff;
#define i2c_get_address_alen(x) (((unsigned long)x) >> 16) & 0xff;
#define i2c_set_address_alen(x,alen) x = (void *)(((unsigned long)x & 0xfff0ffff) | (alen & 0xf)<<16)
#define i2c_set_default_privatedata(x) x=(void *) (1 << 16)

#define I2C_DEBUG_LEVEL0	(0)	/* Quiet   */
#define I2C_DEBUG_LEVEL1	(1)	/* Audible */
#define I2C_DEBUG_LEVEL2	(2)	/* Loud    */
#define I2C_DEBUG_LEVEL3	(3)	/* Noisy   */

#ifdef CONFIG_CELESTIAL_I2C_DEBUG
#define DEBUG(n, args...)				\
 	do {						\
		if (n <= CONFIG_I2C_DEBUG_VERBOSE)	\
			printk(KERN_INFO args);		\
	} while(0)
#else /* CONFIG_I2C_DEBUG */
#define DEBUG(n, args...) do { } while(0)
#endif

/* Hardware ownership and locking live in the native I2C adapter. */
typedef unsigned char uchar;
static unsigned int ss_ic_scl_cnt, fs_ic_scl_cnt, default_speed_cnt;

static int i2c_read(uchar chip, uint addr, unsigned int speed_cnt, int alen,
                    uchar *buffer, int len, unsigned num)
{
    return cnc1800l_i2c_legacy_xfer(num, chip, speed_cnt == fs_ic_scl_cnt,
                                   addr, alen, buffer, len, true);
}

static int i2c_write(uchar chip, uint addr, unsigned int speed_cnt, int alen,
                     uchar *buffer, int len, unsigned num)
{
    return cnc1800l_i2c_legacy_xfer(num, chip, speed_cnt == fs_ic_scl_cnt,
                                   addr, alen, buffer, len, false);
}

#ifdef CONFIG_CNC18XX_I2C_EEPROM
static int
cs_i2c_eeprom_open(struct inode *inode, struct file *file)
{
	file->private_data =
	    (void *) (((CONFIG_CNC18XX_I2C_EEPROM_PAGE_SIZE & 0xfff) << 20) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_SUBADDR_LEN & 0xf) << 16) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_SLEEP_TIME & 0xff) << 8) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_CHIP_1_ADDR & 0xff) << 0)
	    );
	return 0;
}
#endif

#ifdef CONFIG_CNC18XX_I2C_MULTI_EEPROM
static int
cs_i2c_multi_eeprom_open(struct inode *inode, struct file *file)
{
	file->private_data =
	    (void *) (((CONFIG_CNC18XX_I2C_EEPROM_2_PAGE_SIZE & 0xfff) << 20) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_2_SUBADDR_LEN & 0xf) << 16) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_2_SLEEP_TIME & 0xff) << 8) |
		      ((CONFIG_CNC18XX_I2C_EEPROM_CHIP_2_ADDR & 0xff) << 0)
	    );
	return 0;
}
#endif

static int cs_i2c_open(struct inode *inode, struct file *file)
{
    i2c_set_default_privatedata(file->private_data);
    if (default_speed_cnt == fs_ic_scl_cnt)
        i2c_set_speed_400k(file->private_data);
    else
        i2c_set_speed_100k(file->private_data);
    return 0;
}
#ifdef CONFIG_CNC18XX_I2C_DEV2
static int cs_i2c2_open(struct inode *inode, struct file *file)
{
    return cs_i2c_open(inode, file);
}
#endif

static ssize_t
cs_i2c_read(struct file *file, char __user * buffer, size_t len,
	       loff_t * offset)
{
	unsigned int ret;
	uchar chip;
	int alen;
	int rest;
	unsigned int burst_len;
	char *i2c_buffer;
	char __user *user_ptr;
	unsigned int speedcnt;
	unsigned char loop_info;
	unsigned m;
	chip = ((unsigned long) file->private_data) & 0xff;
	alen = (((unsigned long) file->private_data) >> 16) & 0xf;
	loop_info = (unsigned char) i2c_get_loop_info(file->private_data);

	if (strncmp("cs_i2c1", file->f_path.dentry->d_iname, 7) == 0)
		m = 0;
	else if(strncmp("cs_i2c2", file->f_path.dentry->d_iname, 7) == 0)
		m = 1;
	else{
			printk("Baffling Error !\n");
			return -1;	
		}
		
	
	
	switch (i2c_get_speed(file->private_data)) {
	case I2C_SPEED_100K:
		speedcnt = ss_ic_scl_cnt;
		break;
	case I2C_SPEED_400K:
		speedcnt = fs_ic_scl_cnt;
		break;
	default:
		speedcnt = default_speed_cnt;
		break;
	}

	if (loop_info)
		burst_len = 1;
	//else if (len > 256)
	//	burst_len = 256;
	else
		burst_len = min_t(size_t, len, 4096);

	if (!len) return 0;
	if (len > INT_MAX || *offset < 0 || *offset > U32_MAX || alen > 4 || chip > 0x7f) return -EINVAL;
	i2c_buffer = kmalloc(burst_len, GFP_KERNEL);
	if (!i2c_buffer) return -ENOMEM;
	user_ptr = buffer;
	rest = len;
	DEBUG(I2C_DEBUG_LEVEL0, "burst_len =%d, len=%d,chip=%d,speedcnt=%d, alen=%d,offset=%d\n", burst_len, len,chip,speedcnt,alen,(int)*offset);

	while (rest > 0) {
		ret =i2c_read(chip,*offset, speedcnt, alen, i2c_buffer, burst_len,m);

		if (unlikely(ret)) {
			kfree(i2c_buffer);
			msleep(2);
			return -EIO;
		}
		DEBUG(I2C_DEBUG_LEVEL0, "burst_len =%d, len=%d,speedcnt=%d, alen=%d, chip=%d, offset=%d\n", burst_len, len,speedcnt,alen,chip,(int)*offset);

		if (unlikely(copy_to_user(user_ptr, i2c_buffer, burst_len))) {
			kfree(i2c_buffer);
			return -EFAULT;
		}
		*offset += burst_len;
		user_ptr += burst_len;
		rest -= burst_len;
		if (rest < burst_len){
			burst_len = rest;
		}
		
	}

	kfree(i2c_buffer);
	return len;
}


static ssize_t
cs_i2c_write(struct file *file, const char __user * buffer, size_t len,
		loff_t * offset)
{
	unsigned int ret;
	uchar chip;
	int alen;
	int sleep_time;
	int rest;
	unsigned int burst_len;
	char *i2c_buffer;
	char *user_ptr;
	unsigned int speedcnt;
	unsigned char loop_info;
	unsigned m;

	chip = ((unsigned long) file->private_data) & 0xff;
	sleep_time = (((unsigned long) file->private_data) >> 8) & 0xff;
	alen = (((unsigned long) file->private_data) >> 16) & 0xf;
	loop_info = (unsigned char) i2c_get_loop_info(file->private_data);

	if (strncmp("cs_i2c1", file->f_path.dentry->d_iname, 7) == 0)
		m = 0;
	else if(strncmp("cs_i2c2", file->f_path.dentry->d_iname, 7) == 0)
		m = 1;
	else{
		printk("Baffling Error !\n");
		return -1;	
		}
	switch (i2c_get_speed(file->private_data)) {
	case I2C_SPEED_100K:
		speedcnt = ss_ic_scl_cnt;
		break;
	case I2C_SPEED_400K:
		speedcnt = fs_ic_scl_cnt;
		break;
	default:
		speedcnt = default_speed_cnt;
		break;
	}

	if (loop_info)
		burst_len = 1;
	//else if (len > 256)
		//burst_len = 256;
	else
		burst_len = min_t(size_t, len, 4096);
	if (!len) return 0;
	if (len > INT_MAX || *offset < 0 || *offset > U32_MAX || alen > 4 || chip > 0x7f) return -EINVAL;
	i2c_buffer = kmalloc(burst_len, GFP_KERNEL);
	if (!i2c_buffer) return -ENOMEM;
	user_ptr = (char *) buffer;
	rest = len;

	DEBUG(I2C_DEBUG_LEVEL3, "burst_len =%d, len=%d,speedcnt=%d, alen=%d, chip=%d, offset=%d, loop_info=%d\n", burst_len, len,speedcnt,alen,chip,(int)*offset,loop_info);
	while (rest > 0) {

		if (unlikely(copy_from_user(i2c_buffer, user_ptr, burst_len))) {
			kfree(i2c_buffer);
			return -EFAULT;
		}
		DEBUG(I2C_DEBUG_LEVEL3, "i2c_buffer=%d\n",(*i2c_buffer) & 0xff);
	       DEBUG(I2C_DEBUG_LEVEL3, "burst_len =%d, len=%d,speedcnt=%d, alen=%d, chip=%d, offset=%d, loop_info=%d\n", burst_len, len,speedcnt,alen,chip,(int)*offset,loop_info);
		ret = i2c_write(chip, *offset, speedcnt, alen, i2c_buffer,burst_len,m);

		if (unlikely(ret)) {
			kfree(i2c_buffer);
			msleep(2);
			return -EIO;
		}
		*offset += burst_len;
		user_ptr += burst_len;
		rest -= burst_len;

		if (rest < burst_len)
			burst_len = rest;

		if (sleep_time > 0)
			msleep(sleep_time);

	}

	kfree(i2c_buffer);
	return len;
}


#ifdef CONFIG_CNC18XX_I2C_EEPROM
static ssize_t
cs_i2c_eeprom_write(struct file *file, const char __user * buffer,
		       size_t len, loff_t * offset)
{
	unsigned int ret;
	uchar chip;
	int alen;
	int sleep_time;
	int page_size;
	int rest;
	int burst_len;
	char *i2c_buffer;
	char *user_ptr;
	
	chip = ((unsigned long) file->private_data) & 0xff;
	sleep_time = (((unsigned long) file->private_data) >> 8) & 0xff;
	alen = (((unsigned long) file->private_data) >> 16) & 0xf;
	page_size = (((unsigned long) file->private_data) >> 20) & 0xfff;
	page_size = page_size ? page_size : 256;

	if (!len) return 0;
	if (len > INT_MAX || *offset < 0 || *offset > U32_MAX || alen > 4 || chip > 0x7f) return -EINVAL;
	i2c_buffer = kmalloc(page_size, GFP_KERNEL);
	if (!i2c_buffer) return -ENOMEM;
	user_ptr = (char *) buffer;
	rest = len;

	while (rest > 0) {
		if (!sleep_time || !(*offset & (page_size - 1))) {
			burst_len = rest > page_size ? page_size : rest;
		} else {
			/* EEPROM page write */
			burst_len = page_size - (*offset & (page_size - 1));
			burst_len = burst_len > rest ? rest : burst_len;
		}

		if (copy_from_user(i2c_buffer, user_ptr, burst_len)) {
				kfree(i2c_buffer);
			return -EFAULT;
		}
		ret =
			i2c_write(chip, *offset, default_speed_cnt, alen, i2c_buffer, burst_len,DEV_NUM);

		if (ret) {
			kfree(i2c_buffer);
			return -EIO;
		}

		user_ptr += burst_len;
		*offset += burst_len;
		rest -= burst_len;
		if (sleep_time > 0)
			msleep(sleep_time);

	}

	kfree(i2c_buffer);
	return len;
}

static ssize_t
cs_i2c_eeprom_read(struct file *file, char __user * buffer, size_t len,
		      loff_t * offset)
{
	unsigned int ret;
	uchar chip;
	int alen;
	int page_size;
	int rest;
	int burst_len;
	char *i2c_buffer;
	char *user_ptr;
	
	chip = ((unsigned long) file->private_data) & 0xff;
	alen = (((unsigned long) file->private_data) >> 16) & 0xf;
	page_size = (((unsigned long) file->private_data) >> 20) & 0xfff;
	page_size = page_size ? page_size : 256;

	if (!len) return 0;
	if (len > INT_MAX || *offset < 0 || *offset > U32_MAX || alen > 4 || chip > 0x7f) return -EINVAL;
	i2c_buffer = kmalloc(page_size, GFP_KERNEL);
	if (!i2c_buffer) return -ENOMEM;
	user_ptr = buffer;
	rest = len;

	while (rest > 0) {
		burst_len = rest > page_size ? page_size : rest;
		ret = i2c_read(chip, *offset, default_speed_cnt, alen, i2c_buffer,burst_len,DEV_NUM);

		if (ret) {
			kfree(i2c_buffer);
			return -EIO;
		}

		if (copy_to_user(user_ptr, i2c_buffer, burst_len)) {
			kfree(i2c_buffer);
			return -EFAULT;
		}

		user_ptr += burst_len;
		*offset += burst_len;
		rest -= burst_len;
	}

	kfree(i2c_buffer);
	return len;
}
#endif

static loff_t
cs_i2c_lseek(struct file *file, loff_t offset, int whence)
{
	if (whence != SEEK_SET && whence != SEEK_CUR)
		return -EINVAL;
	return generic_file_llseek_size(file, offset, whence, MAX_LFS_FILESIZE, 0);
}

static int
cs_i2c_ioctl(struct inode *inode, struct file *file,
		unsigned int cmd, unsigned long arg)
{
	char speed;
	switch (cmd) {
	case I2C_SET:
		if ((arg & 0xff) > 0x7f || ((arg >> 16) & 0xf) > 4 || ((arg >> 20) & 0xf) > 2) return -EINVAL;
		file->private_data = (void *) arg;
		return 0;
	case I2C_GET:
		return (int) file->private_data;

	case I2C_SETCHIPADDRESS:
		if (arg > 0x7f) return -EINVAL;
		i2c_set_chip_address(file->private_data, arg);
		return 0;
	case I2C_GETCHIPADDRESS:
		return (int) i2c_get_chip_address(file->private_data);
	case I2C_SETSPEED:
		if (arg == I2C_SPEED_100K)
			i2c_set_speed_100k(file->private_data);
		else if (arg == I2C_SPEED_400K)
			i2c_set_speed_400k(file->private_data);
		else
			return -EINVAL;
	/* SDK ioctl returns the selected speed after SETSPEED too. */
		fallthrough;
	case I2C_GETSPEED:
		speed = i2c_get_speed(file->private_data);
		if (speed == I2C_SPEED_100K || speed == I2C_SPEED_400K)
			return (int) speed;
		else
			return 0;
	case I2C_SETLOOPADDR:
		i2c_set_loop_address(file->private_data);
		return 0;
	case I2C_CLRLOOPADDR:
		i2c_clr_loop_address(file->private_data);
		return 0;
	case I2C_GETLOOPINFO:
		return i2c_get_loop_info(file->private_data);

	case I2C_SETADDRALEN:
		if (arg <= 4) {
			i2c_set_address_alen(file->private_data, arg);
			return 0;
		} else
			return -EINVAL;
	default:
		return -EINVAL;
	}
}

CNC_IOCTL_WRAPPER(cs_i2c_ioctl);

static struct file_operations cs_i2c_fops = {
	.owner = THIS_MODULE,
	.read = cs_i2c_read,
	.write = cs_i2c_write,
	.llseek = cs_i2c_lseek,
	.unlocked_ioctl = cs_i2c_ioctl_unlocked,
	.open = cs_i2c_open,
};

static struct miscdevice cs_i2c_miscdev = {
	MISC_DYNAMIC_MINOR,
	"cs_i2c1",
	&cs_i2c_fops
};

#ifdef CONFIG_CNC18XX_I2C_EEPROM
static struct file_operations cs_i2c_eeprom_fops = {
	.owner = THIS_MODULE,
	.open = cs_i2c_eeprom_open,
	.read = cs_i2c_eeprom_read,
	.write = cs_i2c_eeprom_write,
	.llseek = cs_i2c_lseek,
};

static struct miscdevice cs_i2c_eeprom_miscdev = {
	MISC_DYNAMIC_MINOR,
	"eeprom",
	&cs_i2c_eeprom_fops
};
#endif

#ifdef CONFIG_CNC18XX_I2C_MULTI_EEPROM
static struct file_operations cs_i2c_multi_eeprom_fops = {
	.owner = THIS_MODULE,
	.open = cs_i2c_multi_eeprom_open,
	.read = cs_i2c_eeprom_read,
	.write = cs_i2c_eeprom_write,
	.llseek = cs_i2c_lseek,
};

static struct miscdevice cs_i2c_multi_eeprom_miscdev = {
	MISC_DYNAMIC_MINOR,
	"eeprom2",
	&cs_i2c_multi_eeprom_fops
};
#endif

#ifdef CONFIG_CNC18XX_I2C_DEV2
static struct file_operations cs_i2c_dev2_fops = {
	.owner = THIS_MODULE,
	.read = cs_i2c_read,
	.write = cs_i2c_write,
	.llseek = cs_i2c_lseek,
	.unlocked_ioctl = cs_i2c_ioctl_unlocked,
	.open = cs_i2c2_open,
};

static struct miscdevice cs_i2c_dev2_miscdev = {
	MISC_DYNAMIC_MINOR,
	"cs_i2c2",
	&cs_i2c_dev2_fops
};
#endif

int __init cs_i2c_init(void)
{
    int ret;
    ss_ic_scl_cnt = CFG_I2C_CLK * 5;
    fs_ic_scl_cnt = (CFG_I2C_CLK * 10) / 8;
#ifdef CONFIG_CNC18XX_I2C_FASTSPEED
    default_speed_cnt = fs_ic_scl_cnt;
#else
    default_speed_cnt = ss_ic_scl_cnt;
#endif
    ret = misc_register(&cs_i2c_miscdev);
    if (ret) return ret;
#ifdef CONFIG_CNC18XX_I2C_EEPROM
    ret = misc_register(&cs_i2c_eeprom_miscdev);
    if (ret) goto err_primary;
#endif
#ifdef CONFIG_CNC18XX_I2C_DEV2
    ret = misc_register(&cs_i2c_dev2_miscdev);
    if (ret) goto err_eeprom;
#endif
#ifdef CONFIG_CNC18XX_I2C_MULTI_EEPROM
    ret = misc_register(&cs_i2c_multi_eeprom_miscdev);
    if (ret) goto err_dev2;
#endif
    return 0;
#ifdef CONFIG_CNC18XX_I2C_MULTI_EEPROM
err_dev2:
#ifdef CONFIG_CNC18XX_I2C_DEV2
    misc_deregister(&cs_i2c_dev2_miscdev);
#endif
#endif
#if defined(CONFIG_CNC18XX_I2C_DEV2) || defined(CONFIG_CNC18XX_I2C_MULTI_EEPROM)
err_eeprom:
#ifdef CONFIG_CNC18XX_I2C_EEPROM
    misc_deregister(&cs_i2c_eeprom_miscdev);
#endif
#endif
#ifdef CONFIG_CNC18XX_I2C_EEPROM
err_primary:
#endif
    misc_deregister(&cs_i2c_miscdev);
    return ret;
}

static void __exit
cs_i2c_exit(void)
{

	misc_deregister(&cs_i2c_miscdev);
#ifdef CONFIG_CNC18XX_I2C_EEPROM
    misc_deregister(&cs_i2c_eeprom_miscdev);
#endif
#ifdef CONFIG_CNC18XX_I2C_DEV2
    misc_deregister(&cs_i2c_dev2_miscdev);
#endif
#ifdef CONFIG_CNC18XX_I2C_MULTI_EEPROM
    misc_deregister(&cs_i2c_multi_eeprom_miscdev);
#endif
}

late_initcall(cs_i2c_init);
module_exit(cs_i2c_exit);

MODULE_LICENSE("GPL");
