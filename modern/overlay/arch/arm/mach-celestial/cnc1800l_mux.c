/****************************************************************************
  * Copyright (C) 2008-2010 Celestial Semiconductor
  * Copyright (C) 2008-2011 Cavium
  * All rights reserved
  *
  * [RELEASE HISTORY]                           
  * VERSION  DATE       AUTHOR                  DESCRIPTION
  * 0.1      10-04-20   Hao.Ran           			Origina
  ****************************************************************************
*/
#include <linux/version.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/cnc1800l-pinmux.h>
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
#include <linux/device.h>
#include <linux/cnc1800l-gpio.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <mach/mux.h>

#define PINMUX_READ 0
#define PINMUX_WRITE 1

struct pinmux_cmd {
	int pinmux;
	int value;
};

#define  CNC18XX_PINMUX_BASE 0xB2110000
#define  CNC18XX_PINMUX_SIZE 0x100

#define REG_PINMUX_VER          0x000
#define REG_PINMUX_I2C          0x004
#define REG_PINMUX_UART			0x008
#define REG_PINMUX_SPI			0x00c
#define REG_PINMUX_SMI			0x010
#define REG_PINMUX_DISP			0x014
#define REG_PINMUX_TS  			0x018
#define REG_PINMUX_DVIO			0x01c
#define REG_PINMUX_ETHER		0x020
#define REG_PINMUX_SDIO         0x024

#define PINMUX_MAJOR  	0
#define PINMUX_NR_DEVS	16

 
static int pinmux_major = PINMUX_MAJOR;
static int pinmux_nr_devs = PINMUX_NR_DEVS;


module_param(pinmux_major, int, PINMUX_MAJOR);
/* Device count cannot change after its character devices are allocated. */
module_param(pinmux_nr_devs, int, 0444);
MODULE_PARM_DESC(pinmux_major, "PINMUX major number");
MODULE_PARM_DESC(pinmux_nr_devs, "PINMUX number of lines");

static struct class *cnc1800x_pinmux_class;
static struct cdev *pinmux_cdev;
static struct regmap *pinmux_regs;
static DEFINE_MUTEX(pinmux_open_lock);
static DEFINE_MUTEX(pinmux_dvio_lock);
static struct cnc_gpio_claim *pinmux_dvio_claim;
static bool pinmux_ready, pinmux_region_registered;
static bool pinmux_cdev_registered, pinmux_device_registered;
static volatile unsigned short *rc_base;
static volatile unsigned short *fpc_base;

#define REG_GPIO_SWPORTA_DDR            0x24
static struct proc_dir_entry *pinmux_proc_entry = NULL;
/* ----------------------------------------------------------- */

/* Native I2C/SDIO and the retained SDK helper APIs must share the syscon
 * lock. The SDK used halfword accesses: preserve the other 16 bits of each
 * 32-bit register, including for its whole-halfword assignments.
 */
static int pinmux_read_reg(unsigned int reg, unsigned int *value)
{
	struct regmap *map = READ_ONCE(pinmux_regs);
	int ret;

	if (!map)
		return -ENODEV;
	ret = regmap_read(map, reg, value);
	if (!ret)
		*value &= 0xffff;
	return ret;
}

/* Both DVIO modes use GPIO40..63. Retain the descriptor reservation while
 * either mode is selected, including transitions made through /proc.
 */
static int pinmux_update_dvio(unsigned int mask, unsigned int value, bool input)
{
	struct regmap *map;
	unsigned int old, next;
	bool acquired = false;
	int ret;

	mutex_lock(&pinmux_dvio_lock);
	map = READ_ONCE(pinmux_regs);
	if (!map) {
		ret = -ENODEV;
		goto out;
	}
	mask &= 0xffff;
	value &= mask;
	ret = regmap_read(map, REG_PINMUX_DVIO, &old);
	if (ret)
		goto out;
	next = (old & ~mask) | value;
	if (!pinmux_dvio_claim) {
		/* An already-selected GPIO route needs no new reservation. */
		if (!(next & 3) && next == old && !input) {
			ret = 0;
			goto out;
		}
		pinmux_dvio_claim = cnc_gpio_claim_lines(GENMASK_ULL(63, 40));
		if (IS_ERR(pinmux_dvio_claim)) {
			ret = PTR_ERR(pinmux_dvio_claim);
			pinmux_dvio_claim = NULL;
			goto out;
		}
		acquired = true;
	}
	ret = regmap_update_bits(map, REG_PINMUX_DVIO, mask, value);
	if (ret) {
		if (acquired) {
			cnc_gpio_release_lines(pinmux_dvio_claim);
			pinmux_dvio_claim = NULL;
		}
		goto out;
	}
	if (input) {
		ret = cnc_gpio_claim_inputs(pinmux_dvio_claim);
		/* After mux/direction writes, retain ownership on readback failure
		 * until a successful retry or explicit GPIO-mode selection.
		 */
		if (ret)
			goto out;
	}
	if (!(next & 3)) {
		cnc_gpio_release_lines(pinmux_dvio_claim);
		pinmux_dvio_claim = NULL;
	}
out:
	mutex_unlock(&pinmux_dvio_lock);
	return ret;
}

static int pinmux_apply_regs(const struct cnc_pinmux_update *updates, unsigned int count)
{
	struct regmap *map = READ_ONCE(pinmux_regs);

	return map ? cnc1800l_pinmux_apply(map, updates, count) : -ENODEV;
}

static int pinmux_update_reg(unsigned int reg, unsigned int mask, unsigned int value)
{
	struct regmap *map = READ_ONCE(pinmux_regs);

	if (reg == REG_PINMUX_DVIO)
		return pinmux_update_dvio(mask, value, false);
	if (!map)
		return -ENODEV;
	return cnc1800l_pinmux_update(map, reg, mask & 0xffff, value & 0xffff);
}

#define PINMUX_REG_READ(reg, destination) do { \
	unsigned int pinmux_value; \
	int pinmux_error = pinmux_read_reg((reg), &pinmux_value); \
	if (pinmux_error) return pinmux_error; \
	(destination) = pinmux_value; \
} while (0)
#define PINMUX_REG_UPDATE(reg, mask, value) do { \
	int pinmux_error = pinmux_update_reg((reg), (mask), (value)); \
	if (pinmux_error) return pinmux_error; \
} while (0)

#define fpc_writew(v,a)    	do { *(fpc_base + (a)) = v; }while(0)
#define fpc_readw(a)       	*(fpc_base + (a))


static int __init cnc18xx_pinmux_init(void);
static void __exit cnc18xx_pinmux_exit(void);

static int cnc18xx_pinmux_open(struct inode *inode, struct file *file);
static int cnc18xx_pinmux_close (struct inode *inode, struct file *file);
static int pinmux_proc_read(char *page, char **start, off_t off, int count, int *eof, void *data);
static int pinmux_proc_write(struct file *file, const char *buffer,unsigned long count, void *data);
extern void gpio_configure_status_bit(unsigned int bit, const char * configure_cmd,char is_pinmux);


/* pinmux device struct */
struct file_operations pinmux_fops = {
	.owner = THIS_MODULE,
	.open = cnc18xx_pinmux_open,
	.release  = cnc18xx_pinmux_close,
};



int cnc_gpio_register_module_set(const char * module, unsigned int  cnc_module_status) /* status: 0 disable, 1 enable */
{
    int gpionum;
	if(strncmp("RC", module, 2)==0){ 
					if (cnc_module_status == 1){
						gpio_configure_status_bit(11 ,"SET",1);
					}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(11 ,"CLR",1);
					}
 	}else if(strncmp("FPC-COMMON", module, 10)==0){
					if (cnc_module_status == 1){
						gpio_configure_status_bit(10, "SET",1);
						gpio_configure_status_bit(8,  "SET",1);
						gpio_configure_status_bit(9,  "SET",1);
						gpio_configure_status_bit(7,  "SET",1);
						gpio_configure_status_bit(2,  "SET",1);
					}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(10, "CLR",1);
						gpio_configure_status_bit(9,  "CLR",1);
						gpio_configure_status_bit(8,  "CLR",1);
						gpio_configure_status_bit(7,  "CLR",1);
						gpio_configure_status_bit(2,  "CLR",1);
					}

 	}else if(strncmp("FPC-LED-SPECIAL", module, 15)==0){
					if (cnc_module_status == 1){
						gpio_configure_status_bit(4, "SET",1);
						gpio_configure_status_bit(5,  "SET",1);
					}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(4,  "CLR",1);
						gpio_configure_status_bit(5,  "CLR",1);
					}

 	}else if(strncmp("PCMCIA", module, 6)==0){
					if (cnc_module_status == 1){
						gpio_configure_status_bit(14, "SET", 1);
						gpio_configure_status_bit(13, "SET", 1);
						gpio_configure_status_bit(12, "SET", 1);	
					}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(14, "CLR", 1);
						gpio_configure_status_bit(13, "CLR", 1);
						gpio_configure_status_bit(12, "CLR", 1);
					}
 	}else if (strncmp("I2C1", module, 4)==0){
	 				if (cnc_module_status == 1){
						gpio_configure_status_bit(0,"SET",1);
						gpio_configure_status_bit(1,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(0,"CLR",1);
						gpio_configure_status_bit(1,"CLR",1);
	 				}
 	}else if (strncmp("VGA", module, 4)==0){
	 				if (cnc_module_status == 1){
						gpio_configure_status_bit(0,"SET",1);
						gpio_configure_status_bit(1,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(0,"CLR",1);
						gpio_configure_status_bit(1,"CLR",1);
	 				}
 	}else if (strncmp("I2C0", module, 4)==0){
 					if (cnc_module_status == 1){
						gpio_configure_status_bit(16,"SET",1);
						gpio_configure_status_bit(17,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(16,"CLR",1);
						gpio_configure_status_bit(17,"CLR",1);
	 				}
 	}else if (strncmp("UART2", module, 5)==0){
 					if (cnc_module_status == 1){
						gpio_configure_status_bit(3,"SET",1);
						gpio_configure_status_bit(6,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(3,"CLR",1);
						gpio_configure_status_bit(6,"CLR",1);
	 				}
 	}else if (strncmp("UART0", module, 5)==0){
 					if (cnc_module_status == 1){
						gpio_configure_status_bit(18,"SET",1);
						gpio_configure_status_bit(19,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(18,"CLR",1);
						gpio_configure_status_bit(19,"CLR",1);
	 				}
 	}else if (strncmp("SPI", module, 3)==0){
 					if (cnc_module_status == 1){
						gpio_configure_status_bit(22,"SET",1);
						gpio_configure_status_bit(23,"SET",1);
						gpio_configure_status_bit(24,"SET",1);
						gpio_configure_status_bit(25,"SET",1);
						gpio_configure_status_bit(26,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(22,"CLR",1);
						gpio_configure_status_bit(23,"CLR",1);
						gpio_configure_status_bit(24,"CLR",1);
						gpio_configure_status_bit(25,"CLR",1);
						gpio_configure_status_bit(26,"CLR",1);
	 				}
 	}else if (strncmp("SMI", module, 3)==0){
 					if (cnc_module_status == 1){
						gpio_configure_status_bit(27,"SET",1);
						gpio_configure_status_bit(28,"SET",1);
						gpio_configure_status_bit(29,"SET",1);
						gpio_configure_status_bit(30,"SET",1);
						gpio_configure_status_bit(31,"SET",1);
	 				}
					if (cnc_module_status == 0){
						gpio_configure_status_bit(27,"CLR",1);
						gpio_configure_status_bit(28,"CLR",1);
						gpio_configure_status_bit(29,"CLR",1);
						gpio_configure_status_bit(30,"CLR",1);
						gpio_configure_status_bit(31,"CLR",1);
	 				}
 	}else if (strncmp("SDIO", module, 4)==0){
 					if (cnc_module_status == 1){
                        for (gpionum=32; gpionum<=39; gpionum ++) {
                            gpio_configure_status_bit(gpionum,"SET",1);
                        }
                    }
					if (cnc_module_status == 0){
                        for (gpionum=32; gpionum<=39; gpionum ++) {
                            gpio_configure_status_bit(gpionum,"CLR",1);
                        }
	 				}
	}else if (strncmp("VIB", module, 3)==0 || strncmp("TTLOUT", module, 6)==0 || strncmp("DVIO", module, 4)==0){
 					if (cnc_module_status == 1){
                        for (gpionum=40; gpionum<=63; gpionum ++) {
                            gpio_configure_status_bit(gpionum,"SET",1);

                        }
	 				}
					if (cnc_module_status == 0){

                        for (gpionum=40; gpionum<=63; gpionum ++) {
                            gpio_configure_status_bit(gpionum,"CLR",1);

                        }

	 				}
 	}else {
		return 0;
	}

 return 1;
}


int pinmux_set_status_bit(int mode, int bit, int set)
{
    if (bit < 1 || bit > 16 || (set != 0 && set != 1))
        return -EINVAL;
    switch (mode) {
    case PINMUX_I2C: case PINMUX_VGA: case PINMUX_UART:
        break;
    case PINMUX_DISP:
        if (bit > OUTIF1_RGB || !set) return -EINVAL;
        break;
    case PINMUX_DVIO:
        if (bit > 2) return -EINVAL;
        break;
    case PINMUX_TS:
        if (bit != 14) return -EINVAL;
        break;
    case PINMUX_SPI: case PINMUX_SMI: case PINMUX_Ether: case PINMUX_SDIO:
        if (bit != 1) return -EINVAL;
        break;
    default:
        return -EINVAL;
    }
    printk("mode  = %0x ,bit = %0x,set = %0x\n",mode,bit,set);
	
    switch(mode){
        
    case PINMUX_I2C:
        if(set) PINMUX_REG_UPDATE(REG_PINMUX_I2C, 1<<(bit-1), 1<<(bit-1));
        else PINMUX_REG_UPDATE(REG_PINMUX_I2C, 1<<(bit-1), 0);
        break;
    case PINMUX_VGA:
        if(set){
            PINMUX_REG_UPDATE(REG_PINMUX_I2C, 3<<1, 3<<1);
        }
        else {
            PINMUX_REG_UPDATE(REG_PINMUX_I2C, (1<<2) | (1<<(bit-1)), 0);

        }
        break;
    case PINMUX_UART:
        if(set) PINMUX_REG_UPDATE(REG_PINMUX_UART, 1<<(bit-1), 1<<(bit-1));
        else PINMUX_REG_UPDATE(REG_PINMUX_UART, 1<<(bit-1), 0);
        break;
    case PINMUX_DISP:
				
        if(bit <= 5){
            if(set ){
                if(bit == TVE0_YPbPr){
                    PINMUX_REG_UPDATE(REG_PINMUX_DISP, 0xffff, 0);
                }
                else if(bit == OUTIF0_RGB){
                    PINMUX_REG_UPDATE(REG_PINMUX_DISP, (1<<8) | (1<<10), 1<<8);
                }
                else if(bit == TVE1_CVBS_S_video){
                    PINMUX_REG_UPDATE(REG_PINMUX_DISP, 7<<8, 1<<10);
                }
                else if(bit == TVE1_YPbPr){
                    PINMUX_REG_UPDATE(REG_PINMUX_DISP, 7<<8, 5<<8);
                }
                else if(bit == OUTIF1_RGB){
                    PINMUX_REG_UPDATE(REG_PINMUX_DISP, 6<<8, 6<<8);
                }
								
            }
            else{
                printk("invalidated bit \n");
            }
        }
        else
            printk("invalidated bit \n");
        break;
    case PINMUX_SPI:
        if(bit == 1){
            if(set ) PINMUX_REG_UPDATE(REG_PINMUX_SPI, 1<<(bit-1), 1<<(bit-1));
            else PINMUX_REG_UPDATE(REG_PINMUX_SPI, 1<<(bit-1), 0);
        }else
            printk("invalidated bit ");
        break;
    case PINMUX_SMI:
        if(bit == 1){
            if(set) PINMUX_REG_UPDATE(REG_PINMUX_SMI, 1<<(bit-1), 1<<(bit-1));
            else PINMUX_REG_UPDATE(REG_PINMUX_SMI, 1<<(bit-1), 0);
        }else
            printk("invalidated bit ");
        break;
    case PINMUX_TS:
        if(bit == 14){
            if(set) PINMUX_REG_UPDATE(REG_PINMUX_TS, 1<<(bit-1), 1<<(bit-1));
            else PINMUX_REG_UPDATE(REG_PINMUX_TS, 1<<(bit-1), 0);
        }else
            printk("invalidated bit ");
        break;
    case PINMUX_DVIO:
        if(bit == 2 || bit==1){
            if(set){
                PINMUX_REG_UPDATE(REG_PINMUX_DVIO, 1<<(bit-1), 1<<(bit-1));
            }
            else PINMUX_REG_UPDATE(REG_PINMUX_DVIO, 1<<(bit-1), 0);
        }else
            printk("invalidated bit ");
        break;
    case PINMUX_Ether:
        if(bit == 1){
            if(set) PINMUX_REG_UPDATE(REG_PINMUX_ETHER, 1<<(bit-1), 1<<(bit-1));
            else PINMUX_REG_UPDATE(REG_PINMUX_ETHER, 1<<(bit-1), 0);
        }else
            printk("invalidated bit ");
        break;
    case PINMUX_SDIO:
            if(bit == 1){
                if(set) PINMUX_REG_UPDATE(REG_PINMUX_SDIO, 1<<(bit-1), 1<<(bit-1));
                else PINMUX_REG_UPDATE(REG_PINMUX_SDIO, 1<<(bit-1), 0);
            }else
                printk("invalidated bit ");
        break;
    default :
        printk("invalidated mode \n");		
    }
    return 0;
}


int pinmux_scan_status_bit(int regType)
{
	int ret;	
	if (regType < PINMUX_I2C || regType > PINMUX_SDIO || regType == PINMUX_VGA)
		return -EINVAL;
	switch(regType){
		case PINMUX_I2C:
			PINMUX_REG_READ(REG_PINMUX_I2C, ret);
			if(ret & 0x1)
				printk("I2C0 ENA \n");
			else
				printk("GPIO17:16 ENA \n");
			if(ret & 0x2){
					if(ret & 0x6)
						printk(" VGA ENA \n");
					else
						printk("I2C1 ENA  \n");
				}
			else {
				printk("GPIO 1:0 ENA  \n");
			}
			if(ret & 0x8)
				printk("output disp1 hsync and vsync  \n");
			else
				printk("output disp2 hsync and vsync  \n");
			break;
		case PINMUX_UART:
			PINMUX_REG_READ(REG_PINMUX_UART, ret);
			if(ret & 0x1)
				printk("UART0 ENA  \n");
			else
				printk("GPIO 19:18 ENA  \n");
			if(ret & 0x20){
					if(ret & 0x2){
						if(ret & 0x8){
							if(ret & 0x4)
								printk("VIDEO UART ENA  \n");
							else
								printk("AUDIO UART ENA  \n");
						}
					else
						printk("UART1 ENA  \n");
						}
					else{
						if(ret & 0x10)
							printk("UART2 enable  \n");
						else
							printk("IRDA enable  \n");
						}
					
				}
			else
				printk("GPIO 3,6 ENA  \n");
			break;
			case PINMUX_DISP:
				PINMUX_REG_READ(REG_PINMUX_DISP, ret);
				if(ret & 0)
					printk("TVE0 YPbPr ENA  \n");
				if(ret & 0x100)
					printk("OUTIF0 RGB ENA   \n");
				if(ret & 0x400)
					printk("TVE1 CVBS+S-video ENA  \n");
				if(ret & 0x500)
					printk("TVE1 YPbPr ENA  \n");
				if(ret & 0x600)
					printk("OUTIF1 RGB ENA  \n");
				break;
 			case PINMUX_SPI:
				PINMUX_REG_READ(REG_PINMUX_SPI, ret);
				if(ret & 0x1)
					printk("SPI enable  \n");
				else
					printk("GPIO[26:22] enable  \n");
				break;
			case PINMUX_SMI:
				PINMUX_REG_READ(REG_PINMUX_SMI, ret);
				if(ret & 0x1)
					printk("SMI enable  \n");
				else
					printk("GPIO[31:27] enable  \n");
				break;
			case PINMUX_DVIO:
				PINMUX_REG_READ(REG_PINMUX_DVIO, ret);
				if(ret & 0x2)
					printk("digital video input enable  \n");
				else if (ret & 0x1) 
                    printk("digital video output(TTL) enable  \n");
                else
					printk("GPIO[63:40] enable  \n");
				break;
			case PINMUX_Ether:
				PINMUX_REG_READ(REG_PINMUX_ETHER, ret);
				if(ret & 0x1)
					printk("ehternet disabled and boot config parameter input enable  \n");
				else
					printk("Ethernet  enable  \n");
				break;
			case PINMUX_SDIO:
				PINMUX_REG_READ(REG_PINMUX_SDIO, ret);
				if(ret & 0x1)
					printk("SDIO enable  \n");
				else
					printk("GPIO[39:32] enable  \n");
				break;
			case PINMUX_TS:
				PINMUX_REG_READ(REG_PINMUX_TS, ret);
				if(ret & 0x4000)
					printk("xport 1 enable(xport 0 and xport 1 work under serial mode)  \n");
				else
					printk("xport 1 disalbe(xport 0 work under parallel mode)  \n");
				break;
				
			default:
				printk(" errorr  \n");
		
		}
			
		return 0;	
		
	
}
int pinmux_get_status_bit(int  regType,int bit)
{
	int ret = 0;
	if (bit < 1 || bit > 16 || regType < PINMUX_I2C || regType > PINMUX_Ether || regType == PINMUX_VGA)
		return -EINVAL;
	switch(regType){
		case PINMUX_I2C:
			PINMUX_REG_READ(REG_PINMUX_I2C, ret); ret = ret&(1<<(bit-1));
			printk("the REG_PINMUX_I2C's %d bit number is %d",bit,ret);
			break;
		case PINMUX_UART:
			PINMUX_REG_READ(REG_PINMUX_UART, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_UART's %d bit number is %d",bit,ret);
			break;
		case PINMUX_SPI:
			PINMUX_REG_READ(REG_PINMUX_SPI, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_SPI's %d bit number is %d",bit,ret);
			break;
		case PINMUX_SMI:
			PINMUX_REG_READ(REG_PINMUX_SMI, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_SMI's %d bit number is %d",bit,ret);
			break;
		case PINMUX_DISP:
			PINMUX_REG_READ(REG_PINMUX_DISP, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_DISP's %d bit number is %d",bit,ret);
			break;
		case PINMUX_TS:
			PINMUX_REG_READ(REG_PINMUX_TS, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_TS's %d bit number is %d",bit,ret);
			break;
		case PINMUX_DVIO:
			PINMUX_REG_READ(REG_PINMUX_DVIO, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_DVIO's %d bit number is %d",bit,ret);
			break;
		case PINMUX_Ether:
			PINMUX_REG_READ(REG_PINMUX_ETHER, ret); ret = ret&(1<<(bit-1));
			printk("the PINMUX_Ether's %d bit number is %d",bit,ret);
			break;
		default :
			printk("errorr\n");
		}
	return 0;
}
int pinmux_enable_gpio(GPIO_ID GPIO)
{
	int rt=0;
	if ((unsigned int)GPIO >= 64)
		return -EINVAL;


    switch(GPIO)
        {

        case _gpio_0     :
        case _gpio_1     :
			PINMUX_REG_UPDATE(REG_PINMUX_I2C, 1<<1, 0);
			cnc_gpio_register_module_set("I2C1",0);
            break;
        case _gpio_2     :
            break;
        case _gpio_3     :
		case _gpio_6     :
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 1<<5, 0);
			cnc_gpio_register_module_set("UART2",0);
            break;
        case _gpio_4     :
            break;
        case _gpio_5     :
            break; 
        case _gpio_7     :
            break;
        case _gpio_8     :
            break;
        case _gpio_9     :
            break;
        case _gpio_10    :
            break;
        case _gpio_11    :
            break;
        case _gpio_12    :
            break;
        case _gpio_13    :
            break;
        case _gpio_14    :
            break;
        case _gpio_15    :
            break;
        case _gpio_16    :
        case _gpio_17    :
			PINMUX_REG_UPDATE(REG_PINMUX_I2C, 1, 0);
			cnc_gpio_register_module_set("I2C0",0);
            break;	
        case _gpio_18    :
        case _gpio_19    :
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 1, 0);
			cnc_gpio_register_module_set("UART0",0);
            break;
        case _gpio_20    :
			printk("has not used \n");
            break;
        case _gpio_21    :
			printk("has not used \n");
            break;
        case _gpio_22    :
        case _gpio_23    :
        case _gpio_24    :
        case _gpio_25    :
        case _gpio_26    :
			PINMUX_REG_UPDATE(REG_PINMUX_SPI, 1, 0);
			cnc_gpio_register_module_set("SPI",0);
            break;
        case _gpio_27    :
        case _gpio_28    :
        case _gpio_29    :
        case _gpio_30    :
        case _gpio_31    :
			PINMUX_REG_UPDATE(REG_PINMUX_SMI, 1, 0);
			cnc_gpio_register_module_set("SMI",0);
            break;
        case _gpio_32    :
        case _gpio_33    :
        case _gpio_34    :
        case _gpio_35    :
        case _gpio_36    :
        case _gpio_37    :
        case _gpio_38    :
        case _gpio_39    :
			/* MSHCI init, scan and set_status all identify SDIO enable as bit 0. */
			PINMUX_REG_UPDATE(REG_PINMUX_SDIO, BIT(0), 0);
			cnc_gpio_register_module_set("SDIO",0);
            break;
        case _gpio_40    :
        case _gpio_41    :
        case _gpio_42    :
        case _gpio_43    :
        case _gpio_44    :
        case _gpio_45    :
        case _gpio_46    :
        case _gpio_47    :
        case _gpio_48    :
        case _gpio_49    :
        case _gpio_50    :
        case _gpio_51    :
        case _gpio_52    :
        case _gpio_53    :
        case _gpio_54    :
        case _gpio_55    :
        case _gpio_56    :
        case _gpio_57    :
        case _gpio_58    :
        case _gpio_59    :
        case _gpio_60    :
        case _gpio_61    :
        case _gpio_62    :
        case _gpio_63    :
			PINMUX_REG_UPDATE(REG_PINMUX_DVIO, 0xffff, 0);
			cnc_gpio_register_module_set("DVIO",0);
            break;
        default:
            ;

        }
	return rt;

}


int pinmux_enable_i2c(I2C_ID I2C)
{
	int rt=0;
	if ((unsigned int)I2C > _i2c_1)
		return -EINVAL;

	switch(I2C)
	{
		case _i2c_0:
			PINMUX_REG_UPDATE(REG_PINMUX_I2C, 1, 1);
			cnc_gpio_register_module_set("I2C0",1);
			break;
		case _i2c_1:
			PINMUX_REG_UPDATE(REG_PINMUX_I2C, 6, 2);
			cnc_gpio_register_module_set("I2C1",1);
			break;
		default:
			;
	}

	return rt;
}
int pinmux_enable_uart(UART_ID UART)
{
	int rt=0;
	if ((unsigned int)UART > _uart_video)
		return -EINVAL;

	switch(UART)
	{
		case _uart_0:
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 1, 1);
			cnc_gpio_register_module_set("UART0",1);
			break;
		case _uart_1:
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 0x2a, 0x22);
			break;
		case _uart_2:
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 0x30, 0x30);
			cnc_gpio_register_module_set("UART2",1);
			break;
		case _uart_audio:
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 0x2e, 0x2a);
			break;
		case _uart_video:
			PINMUX_REG_UPDATE(REG_PINMUX_UART, 0x2e, 0x2e);
			break;
		default:
			;
	}

	return rt;
}

int pinmux_enable_irda(void)
{

	PINMUX_REG_UPDATE(REG_PINMUX_UART, 0x30, 0x20);
	return 0;
}
 int pinmux_enable_spi(void)
{
	PINMUX_REG_UPDATE(REG_PINMUX_SPI, 1, 1);
	cnc_gpio_register_module_set("SPI",1);
	return 0;
}

int pinmux_enable_smi(void)
{

	PINMUX_REG_UPDATE(REG_PINMUX_SMI, 1, 1);
	cnc_gpio_register_module_set("SMI",1);
	return 0;

}

int pinmux_enable_vib(void)
{
	int ret = pinmux_update_dvio(0xffff, BIT(1), true);

	if (ret)
		return ret;
	cnc_gpio_register_module_set("VIB",1);
	return 0;
}


int pinmux_enable_ttlout(void)
{

	PINMUX_REG_UPDATE(REG_PINMUX_DVIO, 0xffff, 0x1);
	cnc_gpio_register_module_set("TTLOUT",1);
	return 0;
}

int pinmux_enable_ethernet(void)
{

	PINMUX_REG_UPDATE(REG_PINMUX_ETHER, 1, 0);
	return 0;
}

int pinmux_enable_booting(void)
{

	PINMUX_REG_UPDATE(REG_PINMUX_ETHER, 1, 1);
	return 0;
}

int pinmux_set_dac1mode(DAC1_MODE Mode)
{
	struct cnc_pinmux_update updates[2] = {
		{ REG_PINMUX_DISP, 0xffff, 0 },
		{ REG_PINMUX_I2C, 0xe, 0 },
	};
	unsigned int count = 1;

	if ((unsigned int)Mode > _dac1_disp1_rgb)
		return -EINVAL;
	switch (Mode) {
	case _dac1_tve0_ypbpr:
		break;
	case _dac1_tve1_ypbpr:
		updates[0].value = 5 << 8;
		break;
	case _dac1_tve1_cvbs:
		updates[0].value = 4 << 8;
		break;
	case _dac1_disp0_rgb:
		updates[0].value = 1 << 8;
		updates[1].value = 0xe;
		count = 2;
		break;
	case _dac1_disp1_rgb:
		updates[0].value = 6 << 8;
		updates[1].value = 6;
		count = 2;
		break;
	}
	return pinmux_apply_regs(updates, count);
}

int pinmux_set_xportmode(XPORT_MODE Mode)
{
	if ((unsigned int)Mode > _xport_paralell_mode)
		return -EINVAL;

	switch (Mode)
	{
		case _xport_serial_mode:
			PINMUX_REG_UPDATE(REG_PINMUX_TS, 1<<14, 1<<14);
			break;
		case _xport_paralell_mode:
			PINMUX_REG_UPDATE(REG_PINMUX_TS, 1<<14, 0);
			break;
		default:
			printk("set wrong mode \n");
		}

	return 0;
}

int pinmux_update_rc_status(void)
{
	unsigned short rc_ctl;
	volatile unsigned short *base = READ_ONCE(rc_base);
	if (!base)
		return -ENODEV;

	rc_ctl = base[RC_CTL_H>>1] & 0x8000;
    //    rc_ctl = rc_ctl >> 15;
    cnc_gpio_register_module_set("RC", rc_ctl?1:0);  
 	return 0;
}

#define FPC_LED_CNTL_H 		0x206 /* Led Display Control Register */
#define FPC_KEYSCAN_CNTL_L  0x304 
int pinmux_update_fpc_status(void)
{
    unsigned short keyscan_ctl, led_ctl;
    unsigned int arg;
    volatile unsigned short *base = READ_ONCE(fpc_base);
    if (!base)
        return -ENODEV;

    led_ctl = base[FPC_LED_CNTL_H >> 1] & 0x8000;
    keyscan_ctl = base[FPC_KEYSCAN_CNTL_L >>1] & 0x1;

    arg = (led_ctl | keyscan_ctl) ? 1: 0; 
    cnc_gpio_register_module_set("FPC-COMMON", arg);

    cnc_gpio_register_module_set("FPC-LED-SPECIAL", led_ctl? 1: 0);
            
	return 0;
}


EXPORT_SYMBOL(pinmux_update_fpc_status);
EXPORT_SYMBOL(pinmux_get_status_bit);
EXPORT_SYMBOL(pinmux_set_status_bit);
EXPORT_SYMBOL(pinmux_scan_status_bit);
EXPORT_SYMBOL(pinmux_set_xportmode);
EXPORT_SYMBOL(pinmux_enable_uart);
EXPORT_SYMBOL(pinmux_enable_i2c);
EXPORT_SYMBOL(pinmux_enable_irda);
EXPORT_SYMBOL(pinmux_enable_spi);
EXPORT_SYMBOL(pinmux_enable_smi);
EXPORT_SYMBOL(pinmux_enable_vib);
EXPORT_SYMBOL(pinmux_enable_ethernet);
EXPORT_SYMBOL(pinmux_enable_booting);
EXPORT_SYMBOL(pinmux_set_dac1mode);
EXPORT_SYMBOL(pinmux_enable_gpio);
EXPORT_SYMBOL(pinmux_update_rc_status);
//EXPORT_SYMBOL(cnc_gpio_register_module_set);

static int
cnc18xx_pinmux_open(struct inode *inode, struct file *file)
{
	unsigned m = iminor(file_inode(file));
	int ret;
	mutex_lock(&pinmux_open_lock);
	ret = !pinmux_ready || m ? -ENODEV : 0;
	mutex_unlock(&pinmux_open_lock);
	return ret;
}

static int 
cnc18xx_pinmux_close (struct inode *inode, struct file *file)
{
	unsigned m = iminor(file_inode(file));
	printk("cnc18xx_pinmux_close %0x \n",m);
	return 0;
}


static int  pinmux_proc_read(char *page, char **start, off_t off, int count, int *eof, void *data)
{
	
	int len=0;
	int i =1;
	int ret;

	PINMUX_REG_READ(REG_PINMUX_I2C, ret);
		if(ret & 0x1)
			len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by I2C0. \n",i++);
		else
			len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by GPIO[17:16]. \n",i++);
		
		if(ret & 0x2){
				//len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by I2C1/VGA sync output. \n",i++);
				if(ret & 0x4)
					len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by VGA sync output. \n",i++);
				else
					len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by I2C1 output. \n",i++);
			}
		else
			len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by GPIO[1:0]. \n",i++);

		if(ret & 0x8)
			len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by output disp1 hsync and vsync. \n",i++);
		else
			len += sprintf(page+len,"==> REG_PINMUX_I2C's PINMUX %d is held by output disp2 hsync and vsync. \n",i++);
	
	PINMUX_REG_READ(REG_PINMUX_UART, ret);
		if(ret & 0x1)
		len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by UART0. \n",i++);
		else
		len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by GPIO[19:18]. \n",i++);
		
		if(ret & 0x20){
			if(ret & 0x2)
				if(ret & 0x8)
					if(ret & 0x4)
						len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by Video UART. \n",i++);
					else
						len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by Audio UART. \n",i++);
				else
					len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by UART1. \n",i++);

			else
				if(ret & 0x10)
					len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by UART2. \n",i++);
				else
					len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by IRDA . \n",i++);
						
			}
		else
		len += sprintf(page+len,"==> REG_PINMUX_UART's PINMUX %d is held by GPIO[3,6]. \n",i++);

	
	PINMUX_REG_READ(REG_PINMUX_DISP, ret);
		if(!(ret&0x100) && !(ret&0x400))
			len += sprintf(page+len,"==> REG_PINMUX_DISP's PINMUX %d is held by TVE0 YPbPr. \n",i++);
		else if((ret & 0x100) && !(ret&0x400))
			len += sprintf(page+len,"==> REG_PINMUX_DISP's PINMUX %d is held by OUTIF0 RGB. \n",i++);
		else if ((ret & 0x400) && !(ret & 0x100) && !(ret & 0x200))
			len += sprintf(page+len,"==> REG_PINMUX_DISP's PINMUX %d is held by TVE1 CVBS+S-video. \n",i++);
		else if ((ret & 0x400) && !(ret & 0x200) && (ret & 0x100))
			len += sprintf(page+len,"==> REG_PINMUX_DISP's PINMUX %d is held by TVE1 YPbPr. \n",i++);
		else if ((ret & 0x400)&&(ret & 0x200))
			len += sprintf(page+len,"==> REG_PINMUX_DISP's PINMUX %d is held by OUTIF1 RGB. \n",i++);

	PINMUX_REG_READ(REG_PINMUX_SPI, ret);
		if(ret & 0x1)
			len += sprintf(page+len,"==> REG_PINMUX_SPI's PINMUX %d is held by SPI. \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_SPI's PINMUX %d is held by GPIO[26:22]. \n",i++);
	
	PINMUX_REG_READ(REG_PINMUX_SMI, ret);
		if(ret & 0x1)
			len += sprintf(page+len,"==> REG_PINMUX_SPI's PINMUX %d is held by SMI. \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_SPI's PINMUX %d is held by GPIO[31:27]. \n",i++);


	PINMUX_REG_READ(REG_PINMUX_TS, ret);
		if(ret & 0x4000)
			len += sprintf(page+len,"==> REG_PINMUX_TS's PINMUX %d xport 1 enable(xport 0 and xport 1 work under serial mode). \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_TS's PINMUX %d  xport 1 disalbe(xport 0 work under parallel mode). \n",i++);	

	PINMUX_REG_READ(REG_PINMUX_DVIO, ret);
		if(ret & 0x2)
			len += sprintf(page+len,"==> REG_PINMUX_DVIO's PINMUX %d is held by digital video input . \n",i);
        else if (ret & 0x1)
            len += sprintf(page+len,"==> REG_PINMUX_DVIO's PINMUX %d is held by digital video output(TTL) . \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_DVIO's PINMUX %d is held by GPIO[63:40]. \n",i++);

	PINMUX_REG_READ(REG_PINMUX_ETHER, ret);
		if(ret & 0x1)
			len += sprintf(page+len,"==> REG_PINMUX_ETH's PINMUX %d  ehternet disabled and boot config parameter input enable. \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_ETH's PINMUX %d is held by Ethernet . \n",i++);
	PINMUX_REG_READ(REG_PINMUX_SDIO, ret);
		if(ret & 0x1)
			len += sprintf(page+len,"==> REG_PINMUX_SDIO's PINMUX %d  SDIO enable. \n",i);
		else
			len += sprintf(page+len,"==> REG_PINMUX_SDIO's PINMUX %d is held by GPIO[39:32] . \n",i++);
	return len;
}

static int pinmux_proc_write(struct file *file, const char *buffer,
                             unsigned long count, void *data)
{
    static const struct { const char *name; int mode; } commands[] = {
        {"WW_I2C", PINMUX_I2C}, {"WW_UAR", PINMUX_UART},
        {"WW_DIS", PINMUX_DISP}, {"WW_SPI", PINMUX_SPI},
        {"WW_SMI", PINMUX_SMI}, {"WW_TS1", PINMUX_TS},
        {"WW_ETH", PINMUX_Ether}, {"WW_DVI", PINMUX_DVIO},
        {"WW_SDIO", PINMUX_SDIO},
    };
    char command[9], bit_text[17], value_text[17], extra;
    unsigned int bit, value;
    int ret;

    /* The common proc adapter supplies a copied, NUL-terminated buffer. */
    if (sscanf(buffer, "%8s %16s %16s %c", command, bit_text, value_text, &extra) != 3 ||
        kstrtouint(bit_text, 16, &bit) || kstrtouint(value_text, 16, &value))
        return -EINVAL;
    for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++) {
        if (strcmp(command, commands[i].name))
            continue;
        if (!READ_ONCE(pinmux_ready))
            return -ENODEV;
        ret = pinmux_set_status_bit(commands[i].mode, bit, value);
        return ret ? ret : count;
    }
    return -EINVAL;
}

int cnc18xx_pinmux_init_setting(void)
{

#ifdef CONFIG_PINMUX_UART2_DEFAULT_ENABLE
    return pinmux_enable_uart(_uart_1);
#endif

    return 0;
}

/* This frontend is built in. The syscon owns the shared map; only our
 * character/proc registrations belong to this cleanup path.
 */
static void cnc18xx_pinmux_release_resources(void)
{
    mutex_lock(&pinmux_open_lock);
    pinmux_ready = false;
    mutex_unlock(&pinmux_open_lock);
    if (pinmux_proc_entry) {
        cnc_proc_remove("pinmux", NULL);
        pinmux_proc_entry = NULL;
    }
    if (pinmux_device_registered) {
        device_destroy(cnc1800x_pinmux_class, MKDEV(pinmux_major, 0));
        pinmux_device_registered = false;
    }
    if (cnc1800x_pinmux_class) {
        class_destroy(cnc1800x_pinmux_class);
        cnc1800x_pinmux_class = NULL;
    }
    if (pinmux_cdev) {
        if (pinmux_cdev_registered)
            cdev_del(pinmux_cdev);
        else
            kobject_put(&pinmux_cdev->kobj);
        pinmux_cdev = NULL;
    }
    pinmux_cdev_registered = false;
    if (pinmux_region_registered) {
        unregister_chrdev_region(MKDEV(pinmux_major, 0), pinmux_nr_devs);
        pinmux_region_registered = false;
    }
    mutex_lock(&pinmux_dvio_lock);
    WRITE_ONCE(pinmux_regs, NULL);
    cnc_gpio_release_lines(pinmux_dvio_claim);
    pinmux_dvio_claim = NULL;
    mutex_unlock(&pinmux_dvio_lock);
    rc_base = fpc_base = NULL;
}

static int __init
cnc18xx_pinmux_init(void)
{
    struct regmap *map;
    struct device *device;
    dev_t number;
    int ret;

    if (pinmux_nr_devs != PINMUX_NR_DEVS || pinmux_major < 0 || pinmux_major >= CHRDEV_MAJOR_MAX)
        return -EINVAL;
    if (pinmux_region_registered || pinmux_cdev || cnc1800x_pinmux_class)
        return -EBUSY;
    map = syscon_regmap_lookup_by_compatible("celestial,cnc1800l-pinmux-syscon");
    if (IS_ERR(map))
        return PTR_ERR(map);
    WRITE_ONCE(pinmux_regs, map);
    rc_base = fpc_base = (u16 *)VA_FPC_BASE;
    if (pinmux_major) {
        number = MKDEV(pinmux_major, 0);
        ret = register_chrdev_region(number, pinmux_nr_devs, "pinmux");
    } else {
        ret = alloc_chrdev_region(&number, 0, pinmux_nr_devs, "pinmux");
        if (!ret)
            pinmux_major = MAJOR(number);
    }
    if (ret)
        goto fail;
    pinmux_region_registered = true;
    /* Only minor zero was published by the SDK. Keep its reserved range,
     * but add the actual cdev that the old implementation omitted.
     */
    pinmux_cdev = cdev_alloc();
    if (!pinmux_cdev) {
        ret = -ENOMEM;
        goto fail;
    }
    pinmux_cdev->owner = THIS_MODULE;
    pinmux_cdev->ops = &pinmux_fops;
    ret = cdev_add(pinmux_cdev, number, 1);
    if (ret)
        goto fail;
    pinmux_cdev_registered = true;
    cnc1800x_pinmux_class = class_create("pinmux");
    if (IS_ERR(cnc1800x_pinmux_class)) {
        ret = PTR_ERR(cnc1800x_pinmux_class);
        cnc1800x_pinmux_class = NULL;
        goto fail;
    }
    device = device_create(cnc1800x_pinmux_class, NULL, number, NULL, "pinmux");
    if (IS_ERR(device)) {
        ret = PTR_ERR(device);
        goto fail;
    }
    pinmux_device_registered = true;
    pinmux_proc_entry = cnc_proc_create("pinmux", 0, NULL, pinmux_proc_read, pinmux_proc_write, NULL);
    if (!pinmux_proc_entry) {
        ret = -ENOMEM;
        goto fail;
    }
    ret = cnc18xx_pinmux_init_setting();
    if (ret)
        goto fail;
    mutex_lock(&pinmux_open_lock);
    pinmux_ready = true;
    mutex_unlock(&pinmux_open_lock);
    pr_info("CNC18XX pinmux: shared syscon, SDK character/proc interfaces ready\n");
    return 0;
fail:
    cnc18xx_pinmux_release_resources();
    return ret;
}

static void __exit cnc18xx_pinmux_exit(void)
{
    cnc18xx_pinmux_release_resources();
}

module_init(cnc18xx_pinmux_init);
module_exit(cnc18xx_pinmux_exit);

MODULE_AUTHOR("Cavium");
MODULE_DESCRIPTION("Cavium Celestial CNC1800L PINMUX driver");
MODULE_LICENSE("GPL");

