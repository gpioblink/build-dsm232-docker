// SPDX-License-Identifier: GPL-2.0-only
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/cnc1800l-clock.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/hardirq.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/mfd/syscon.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/proc_fs.h>
#include <linux/regmap.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "cnc-clock-types.h"
#include "cnc-clock-compat.h"
#include "cnc-clock-proc.h"
#include "../../drivers/celestial/audio/audio_reg_def.h"
#include "cnc-clock-audio-ioctl.h"

struct clock_event {u32 kind, address, value;};
struct clock_image {u32 regs[1024]; unsigned int count; struct clock_event events[64];};
struct clock_model {
	struct clock_image native, sdk;
	struct regmap *map;
	struct vfsmount *proc_mount;
	void __user *user;
	bool invalid, misc_live, proc_live, race, signaled;
	int failure, early_result, reads, writes, fail_read, fail_write;
	unsigned int atomic_mutex_calls;
	bool audio_stress;
	unsigned int audio_phase,audio_sequences;
	pid_t audio_owner;
	bool display_stress, tve_hold;
	struct mutex *watched_lock;
	pid_t watched_pid;
	struct completion tve_lock_attempt;
	unsigned int display_phase, display_length, display_sequences;
	u32 display_addresses[32];
	pid_t display_owner;
	struct completion display_start;
	bool display_hold;
	struct completion display_half, display_release;
	struct completion audio_start;
	u32 audio_regs[256], sdk_audio_regs[256];
	struct completion read_ready, native_done;
};
static struct clock_model *m;
static void event(struct clock_image *image, u32 kind, u32 address, u32 value)
{
	if((m->audio_stress||m->display_stress)&&image==&m->native)return;
	if (image->count >= ARRAY_SIZE(image->events)) {m->invalid = true; return;}
	image->events[image->count++] = (struct clock_event){kind,address,value};
}
static void read_race(bool shared)
{
	if (!m->race || m->signaled) return;
	m->signaled = true; complete(&m->read_ready);
	/* The old export has no register lock. Force the native update between
	 * its read and write. With shared regmap, wake the native contender but
	 * do not sleep while the map's spinlock is held.
	 */
	if (!shared && !wait_for_completion_timeout(&m->native_done, HZ)) m->invalid = true;
}
static int bus_read(void *context, unsigned int offset, unsigned int *value)
{
	m->reads++;
	if (m->fail_read && m->reads == m->fail_read) return -EIO;
	if (offset >= 4096 || offset % 4) {m->invalid = true; return -EINVAL;}
	*value = m->native.regs[offset / 4];
	if (offset == 0x140) read_race(true);
	return 0;
}
static int bus_write(void *context, unsigned int offset, unsigned int value)
{
	m->writes++;
	if (m->fail_write && m->writes == m->fail_write) return -EIO;
	if (offset >= 4096 || offset % 4) {m->invalid = true; return -EINVAL;}
	if(m->audio_stress) {
		unsigned int sequence[]={CLOCK_AUD_FREQ,CLOCK_AUD_HPD,CLOCK_AUD_JITTER,CLOCK_PLL_CLK_EN};
		if(offset+CLOCK_REG_BASE!=sequence[m->audio_phase])m->invalid=true;
		if(!m->audio_phase)m->audio_owner=current->pid;
		else if(m->audio_owner!=current->pid)m->invalid=true;
		if(++m->audio_phase==ARRAY_SIZE(sequence)){m->audio_phase=0;m->audio_sequences++;}
	}
	if (m->display_stress) {
		if (offset + CLOCK_REG_BASE != m->display_addresses[m->display_phase]) m->invalid = true;
		if (!m->display_phase) m->display_owner = current->pid;
		else if (m->display_owner != current->pid) m->invalid = true;
		if (++m->display_phase == m->display_length) {
			m->display_phase = 0; m->display_sequences++;
		}
	}
	m->native.regs[offset / 4] = value; event(&m->native,1,CLOCK_REG_BASE+offset,value);
	return 0;
}
static const struct regmap_bus bus = {.reg_read=bus_read,.reg_write=bus_write,.fast_io=true};
static const struct regmap_config config = {.reg_bits=32,.val_bits=32,.reg_stride=4,.max_register=4092};
static __maybe_unused u32 raw_read(const volatile void __iomem *address)
{
	unsigned long offset=(unsigned long)address-(unsigned long)m->native.regs;
	if(offset>=4096 || offset%4){m->invalid=true;return 0;}
	u32 value=m->native.regs[offset/4]; if(offset==0x140)read_race(false);return value;
}
static __maybe_unused void raw_write(u32 value,volatile void __iomem *address)
{
	unsigned long offset=(unsigned long)address-(unsigned long)m->native.regs;
	if(offset>=4096 || offset%4){m->invalid=true;return;}
	m->native.regs[offset/4]=value;event(&m->native,1,CLOCK_REG_BASE+offset,value);
}
static void delay_native(unsigned int value)
{
	if (m->display_stress) {
		/* Stop the first real worker between display and TMDS programming,
		 * outside the regmap spinlock. Its competitor must block on the
		 * complete-sequence mutex, not enter the shared clock bus.
		 */
		if (m->display_hold && value == 50) {
			m->display_hold = false;
			complete(&m->display_half);
			if (!wait_for_completion_timeout(&m->display_release, 3 * HZ)) m->invalid = true;
		}
		cond_resched(); return;
	}
	event(&m->native,2,0,value);
	if(m->audio_stress&&!in_atomic()&&!irqs_disabled())cond_resched();
}
static void delay_native_ms(unsigned int value)
{
 if(m->tve_hold&&value==10){m->tve_hold=false;complete(&m->display_half);
  if(!wait_for_completion_timeout(&m->display_release,3*HZ))m->invalid=true;}
 delay_native(value*1000);
}
static __maybe_unused struct regmap *lookup(const char *compatible)
{
	if(strcmp(compatible,"celestial,cnc1800l-clock-syscon"))m->invalid=true;
	return m->failure==1 ? ERR_PTR(-EPROBE_DEFER) : m->map;
}
static __maybe_unused int register_misc(struct miscdevice *device)
{
	int ret=m->failure==2 ? -EBUSY : misc_register(device);
	if(!ret){m->misc_live=true;m->early_result=device->fops->open(NULL,NULL);}
	return ret;
}
static __maybe_unused void deregister_misc(struct miscdevice *device)
{
	if(!m->misc_live){m->invalid=true;return;}
	misc_deregister(device);m->misc_live=false;
}
static __maybe_unused struct proc_dir_entry *create_proc(const char *name,umode_t mode,
	struct proc_dir_entry *parent,cnc_proc_read_fn read,cnc_proc_write_fn write,void *data)
{
	struct proc_dir_entry *entry=m->failure==3 ? NULL : cnc_proc_create(name,mode,parent,read,write,data);
	if(entry)m->proc_live=true;
	return entry;
}
static __maybe_unused void remove_proc(const char *name,struct proc_dir_entry *parent)
{
	if(!m->proc_live){m->invalid=true;return;}
	cnc_proc_remove(name,parent);m->proc_live=false;
}
static void observed_mutex_lock(struct mutex *lock)
{
	if(lock==m->watched_lock&&current->pid==m->watched_pid)complete(&m->tve_lock_attempt);
	if(in_atomic()||irqs_disabled())m->atomic_mutex_calls++;
	mutex_lock(lock);
}
#undef readl
#undef writel
#define readl raw_read
#define writel raw_write
#undef udelay
#define udelay delay_native
#pragma push_macro("mdelay")
#undef mdelay
#define mdelay delay_native_ms
#define syscon_regmap_lookup_by_compatible lookup
#define misc_register register_misc
#define misc_deregister deregister_misc
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#pragma push_macro("mutex_lock")
#undef mutex_lock
#define mutex_lock observed_mutex_lock
#include "cnc-clock-body.h"
#pragma pop_macro("mutex_lock")
#pragma pop_macro("mdelay")
#undef readl
#undef writel
#undef udelay
#undef syscon_regmap_lookup_by_compatible
#undef misc_register
#undef misc_deregister
#undef cnc_proc_create
#undef cnc_proc_remove

static u32 reference_read(unsigned int address) {return m->sdk.regs[(address&0xfff)/4];}
static void reference_write(unsigned int address,unsigned int value)
{
	m->sdk.regs[(address&0xfff)/4]=value;event(&m->sdk,1,address,value);
}
static void reference_delay(unsigned int value){event(&m->sdk,2,0,value);}
static void reference_delay_ms(unsigned int value){reference_delay(value*1000);}
#undef df_clk_read
#undef df_clk_write
#define df_clk_read reference_read
#define df_clk_write reference_write
#define udelay reference_delay
#include "cnc-clock-sdk.h"
#undef df_clk_read
#undef df_clk_write
#undef udelay
#include "cnc-clock-calls.h"

#if CNC_CLOCK_SHARED
static DEFINE_SPINLOCK(cnc_audio_lock);
static DEFINE_SPINLOCK(sdk_cnc_audio_lock);
static DECLARE_WAIT_QUEUE_HEAD(audio_notify_queue);
static DECLARE_WAIT_QUEUE_HEAD(sdk_audio_notify_queue);
irqreturn_t cnc_audio_irq(int irq,void *data);
irqreturn_t sdk_cnc_audio_irq(int irq,void *data);
static u32 audio_register_read(unsigned int address,bool sdk)
{
	unsigned int offset=address-CSM_AUDIO_REG_BASE;
	if(offset>=sizeof(m->audio_regs)||offset%4){m->invalid=true;return 0;}
	return (sdk?m->sdk_audio_regs:m->audio_regs)[offset/4];
}
static void audio_register_write(unsigned int address,u32 value,bool sdk)
{
	unsigned int offset=address-CSM_AUDIO_REG_BASE;
	if(offset>=sizeof(m->audio_regs)||offset%4){m->invalid=true;return;}
	(sdk?m->sdk_audio_regs:m->audio_regs)[offset/4]=value;
}
#define audio_readl(a) audio_register_read(a,false)
#define audio_writel(a,v) audio_register_write(a,v,false)
#include "cnc-clock-audio.h"
#undef audio_readl
#undef audio_writel
#define audio_readl(a) audio_register_read(a,true)
#define audio_writel(a,v) audio_register_write(a,v,true)
#define clock_audio_setclock sdk_clock_audio_setclock
#include "cnc-clock-audio-sdk.h"
#undef clock_audio_setclock
#undef audio_readl
#undef audio_writel
static const struct file_operations audio_clock_fops={.owner=THIS_MODULE,.unlocked_ioctl=audio_rate_ioctl};
static struct miscdevice audio_clock_misc={.minor=MISC_DYNAMIC_MINOR,.name="cnc_audio_clock_test",.fops=&audio_clock_fops};
static bool audio_misc_live;
#endif

#if CNC_CLOCK_SHARED
static void tve_power_cleanup(void);
#endif
static void cleanup(void *unused)
{
#if CNC_CLOCK_SHARED
	tve_power_cleanup();
	if(audio_misc_live){misc_deregister(&audio_clock_misc);audio_misc_live=false;}
	cnc1800l_clock_exit();clock_regs=NULL;
#endif
	if(m->proc_mount)kern_unmount(m->proc_mount);
	if(!IS_ERR_OR_NULL(m->map))regmap_exit(m->map);
}
static int init_case(struct kunit *test)
{
	wait_for_initramfs();
	m=kunit_kzalloc(test,sizeof(*m),GFP_KERNEL);if(!m)return -ENOMEM;
	int ret=kunit_add_action_or_reset(test,cleanup,NULL);if(ret)return ret;
	m->map=regmap_init(NULL,&bus,m,&config);if(IS_ERR(m->map))return PTR_ERR(m->map);
#if CNC_CLOCK_SHARED
	clock_regs=m->map;
#else
	df_clk_base=(u8 *)m->native.regs;
#endif
	init_completion(&m->read_ready);init_completion(&m->native_done);
	init_completion(&m->audio_start);
	init_completion(&m->display_start);
	init_completion(&m->tve_lock_attempt);
	init_completion(&m->display_half); init_completion(&m->display_release);
	return 0;
}
static void seed(unsigned int value)
{
	memset(&m->native,0,sizeof(m->native));
	for(unsigned int i=0;i<1024;i++)m->native.regs[i]=value^(i*0x01010101);
	m->sdk=m->native;
}
static void regression_display_reset_selects_the_requested_output(struct kunit *test)
{
	seed(~0U);clock_disp_reset(_disp0,_do_reset);
	KUNIT_EXPECT_EQ(test,m->native.regs[0x200/4],m->sdk.regs[0x200/4]&~BIT(12));
	clock_disp_reset(_disp0,_do_set);
	KUNIT_EXPECT_EQ(test,m->native.regs[0x200/4],m->sdk.regs[0x200/4]|BIT(12));
}
static void regression_ddr_and_audio_release_leave_usb_controls_unchanged(struct kunit *test)
{
	seed(0x5a5a1234);clock_ddr_reset(_do_set);clock_audio_reset(_do_set);
	KUNIT_EXPECT_EQ(test,m->native.regs[0x200/4],m->sdk.regs[0x200/4]|BIT(0)|BIT(3));
	KUNIT_EXPECT_EQ(test,m->native.regs[0x218/4],m->sdk.regs[0x218/4]);
}
static int native_contender(void *unused)
{
	if(!wait_for_completion_timeout(&m->read_ready,HZ)){m->invalid=true;complete_all(&m->native_done);return 0;}
	regmap_update_bits(m->map,0x140,BIT(31),BIT(31));complete_all(&m->native_done);return 0;
}
static void stop_contender(void *data)
{
	struct task_struct *task=data;
	kthread_stop(task);put_task_struct(task);
}
static void regression_native_gate_update_survives_a_legacy_export(struct kunit *test)
{
	seed(0);m->native.regs[0x140/4]=0;m->race=true;
	struct task_struct *task=kthread_create(native_contender,NULL,"cnc-native-clock");
	KUNIT_ASSERT_FALSE(test,IS_ERR(task));get_task_struct(task);
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_contender,task),0);
	wake_up_process(task);
	clock_cec_clockena(_clock_enable);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&m->native_done,HZ),0UL);
	m->race=false;
	KUNIT_EXPECT_EQ(test,m->native.regs[0x140/4],(u32)(BIT(31)|BIT(26)));
	KUNIT_EXPECT_FALSE(test,m->invalid);
}
#if CNC_CLOCK_SHARED
static bool images_match(struct kunit *test)
{
	for(unsigned int i=0;i<ARRAY_SIZE(m->native.regs);i++)if(m->native.regs[i]!=m->sdk.regs[i]) {
		kunit_err(test,"register %#x: native %#x SDK %#x\n",CLOCK_REG_BASE+4*i,m->native.regs[i],m->sdk.regs[i]);return false;
	}
	if(m->native.count!=m->sdk.count){kunit_err(test,"events: native %u SDK %u\n",m->native.count,m->sdk.count);return false;}
	for(unsigned int i=0;i<m->native.count;i++)if(memcmp(&m->native.events[i],&m->sdk.events[i],sizeof(struct clock_event))) {
		struct clock_event a=m->native.events[i],b=m->sdk.events[i];
		kunit_err(test,"event %u: native %u/%#x/%#x SDK %u/%#x/%#x\n",i,a.kind,a.address,a.value,b.kind,b.address,b.value);return false;
	}
	return !m->invalid;
}
static void sdk_write_delay_and_register_snapshots_match_explicit_reset_corrections(struct kunit *test)
{
	unsigned int total=0,compatible=0,corrected=0,unsupported=0;
	for(unsigned int pattern=0;pattern<4;pattern++) {
	 for(unsigned int fn=0;fn<ARRAY_SIZE(calls);fn++) {
		unsigned int kind=calls[fn].kind,na=2,nb=1,nc=1;
		if(kind==1)nb=2;
		if(kind==2||kind==3){nb=ARRAY_SIZE(sdk_disp_pll_cfg);if(kind==3)nc=2;}
		if(kind==5){na=ARRAY_SIZE(sdk_disp_pll_cfg);nb=3;}
		if(kind==6)na=3;
		if(kind==7)na=13;
		if(kind==8)na=4;
		if(kind==10)na=1;
		for(unsigned int a=0;a<na;a++)for(unsigned int b=0;b<nb;b++)for(unsigned int c=0;c<nc;c++) {
			unsigned int aa=kind==9 ? CLOCK_REG_BASE+0x100+a*0x100 : a;
			unsigned int bb=kind==5&&b==2?3:b;
			seed(pattern==0?0:pattern==1?~0U:pattern==2?0x5a5a1234:0xa596bcde);
			u32 old_reset=m->native.regs[0x200/4],old_usb=m->native.regs[0x218/4];
			int ref=invoke_clock(true,fn,aa,bb,c),ret=invoke_clock(false,fn,aa,bb,c);
			bool unchanged=!memcmp(&m->native,&m->sdk,sizeof(m->native));
			bool fix=(fn==SEL_clock_disp_reset&&!a)||((kind==2||kind==3)&&!a&&!ref);
			bool release=(fn==SEL_clock_ddr_reset||fn==SEL_clock_audio_reset)&&a==1;
			if(fix) {
				for(unsigned int i=0;i<m->sdk.count;i++)if(m->sdk.events[i].kind==1&&m->sdk.events[i].address==CLOCK_SOFT_RESET)
					m->sdk.events[i].value=(m->sdk.events[i].value&~(BIT(12)|BIT(13)))|(old_reset&BIT(13))|((m->sdk.events[i].value&BIT(13))?BIT(12):0);
				m->sdk.regs[0x200/4]=(m->sdk.regs[0x200/4]&~(BIT(12)|BIT(13)))|(old_reset&BIT(13))|((m->sdk.regs[0x200/4]&BIT(13))?BIT(12):0);
			}
			if(release) {
				u32 bit=fn==SEL_clock_ddr_reset?BIT(0):BIT(3);
				KUNIT_ASSERT_EQ(test,m->sdk.count,1U);
				m->sdk.events[0]=(struct clock_event){1,CLOCK_SOFT_RESET,old_reset|bit};
				m->sdk.regs[0x218/4]=old_usb;m->sdk.regs[0x200/4]=old_reset|bit;
			}
			if((kind==2||kind==3)&&ref==-1){KUNIT_ASSERT_EQ(test,ret,-EINVAL);unsupported++;}
			else KUNIT_ASSERT_EQ_MSG(test,ret,ref,"%s %u %u %u",calls[fn].name,aa,bb,c);
			KUNIT_ASSERT_EQ_MSG(test,m->native.count,m->sdk.count,"%s %u %u %u",calls[fn].name,aa,bb,c);
			KUNIT_ASSERT_TRUE_MSG(test,images_match(test),"%s %u %u %u pattern%u",calls[fn].name,aa,bb,c,pattern);
			total++;if(unchanged)compatible++;else corrected++;
		}
	 }
	}
	kunit_info(test,"Clock SDK snapshots: %u compatible: %u corrected: %u unsupported: %u\n",total,compatible,corrected,unsupported);
}
static int nodes;
static struct file *misc_file(struct kunit *test,struct miscdevice *device)
{
	struct path parent;struct dentry *child;int ret;char name[64];
	snprintf(name,sizeof(name),"/dev/clock-kunit-%d",nodes++);
	scoped_with_init_fs() {
	 child=start_creating_path(AT_FDCWD,name,&parent,0);if(IS_ERR(child))return ERR_CAST(child);
	 ret=vfs_mknod(mnt_idmap(parent.mnt),d_inode(parent.dentry),child,S_IFCHR|0600,MKDEV(10,device->minor),NULL);
	 end_creating_path(&parent,child);
	}
	if(ret)return ERR_PTR(ret);
	struct file *file;scoped_with_init_fs()file=filp_open(name,O_RDWR,0);return file;
}
static struct file *power_file(struct kunit *test){return misc_file(test,&pwr_miscdev);}
static void close_file(void *file){filp_close(file,NULL);flush_delayed_fput();}
static void open_controls(struct kunit *test,struct file **power,struct file **proc)
{
	KUNIT_ASSERT_EQ(test,cnc1800l_clock_init(),0);
	KUNIT_EXPECT_EQ(test,m->early_result,-ENODEV);
	*power=power_file(test);KUNIT_ASSERT_FALSE(test,IS_ERR(*power));
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,close_file,*power),0);
	struct file_system_type *type=get_fs_type("proc");KUNIT_ASSERT_NOT_NULL(test,type);
	m->proc_mount=kern_mount(type);put_filesystem(type);KUNIT_ASSERT_FALSE(test,IS_ERR(m->proc_mount));
	struct path root={.mnt=m->proc_mount,.dentry=m->proc_mount->mnt_root};
	*proc=file_open_root(&root,"powerctl",O_WRONLY,0);KUNIT_ASSERT_FALSE(test,IS_ERR(*proc));
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,close_file,*proc),0);
	m->user=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,0);
	KUNIT_ASSERT_FALSE(test,IS_ERR_OR_NULL(m->user));
}
static ssize_t command(struct file *file,const char *text)
{
	size_t length=strlen(text);loff_t offset=0;
	if(copy_to_user(m->user,text,length))return -EFAULT;
	return file->f_op->write(file,m->user,length,&offset);
}
static void all_power_ioctl_commands_execute_through_real_misc_vfs(struct kunit *test)
{
	struct file *power,*proc;open_controls(test,&power,&proc);
	const unsigned int commands[]={USB_POWER_DOWN,XPORT_CLK_DOWN,VIB_CLK_DOWN,AUD_CLK_DOWN,CRYPTO_CLK_DOWN,GRAPHICS_CLK_DOWN,DF_CLK_DOWN,VIDECOD_CLK_DOWN,AUDDACIF_CLK_DOWN,SD_CLK_DOWN,TVE1_CLK_DOWN,TVE0_CLK_DOWN,AUD_POWER_DOWN,VID_POWER_DOWN,AUD_PLLCLK_DOWN,VDAC0_POWER_DOWN,VDAC1_POWER_DOWN};
	const unsigned int selectors[]={SEL_power_usb0phy_down,SEL_clock_xport_down,SEL_clock_vib_down,SEL_clock_aud_down,SEL_clock_crypto_down,SEL_clock_graphics_down,SEL_clock_df_down,SEL_clock_videcode_down,SEL_clock_auddacif_down,SEL_clock_sd_down,SEL_clock_tve1_down,SEL_clock_tve0_down,SEL_power_audio_on,SEL_clock_dispset_dac0mode,SEL_clock_audpll_down,SEL_clock_dispset_dac0mode,SEL_clock_dispset_dac1mode};
	for(unsigned int i=0;i<ARRAY_SIZE(commands);i++)for(unsigned int on=0;on<2;on++) {
		seed(0x596a1234);
		KUNIT_ASSERT_EQ(test,invoke_clock(true,selectors[i],on,0,0),0);
		if(commands[i]==VID_POWER_DOWN)sdk_clock_dispset_dac1mode(on);
		KUNIT_ASSERT_EQ(test,power->f_op->unlocked_ioctl(power,commands[i],on),0L);
		KUNIT_ASSERT_TRUE_MSG(test,images_match(test),"power command %#x argument %u",commands[i],on);
	}
	KUNIT_EXPECT_EQ(test,command(proc,"usb0 up\n"),8L);KUNIT_EXPECT_EQ(test,command(proc,"dac1 down\n"),10L);
	KUNIT_EXPECT_EQ(test,command(proc,"clockctl run 1 0 0\n"),19L);
	/* Every retained numeric command reaches the named original helper.
	 * Display ID 1 avoids the corrected display0 reset in this routing comparison.
	 */
	for(unsigned int id=1;id<ARRAY_SIZE(clock_commands);id++) {
		char text[96];unsigned int selector;
		if(!clock_commands[id].name)continue;
		for(selector=0;selector<ARRAY_SIZE(calls);selector++)
			if(!strcmp(calls[selector].name,clock_commands[id].name))break;
		KUNIT_ASSERT_LT(test,selector,ARRAY_SIZE(calls));
		unsigned int a=(id>=1&&id<=4)?1:0;
		seed(0x596a1234);KUNIT_ASSERT_EQ(test,invoke_clock(true,selector,a,0,0),0);
		if(clock_commands[id].args==2)snprintf(text,sizeof(text),"clockctl run %u %u 0",id,a);
		else if(clock_commands[id].args==1)snprintf(text,sizeof(text),"clockctl run %u %u",id,a);
		else snprintf(text,sizeof(text),"clockctl run %u",id);
		KUNIT_ASSERT_EQ_MSG(test,command(proc,text),(ssize_t)strlen(text),"%s",text);
		KUNIT_ASSERT_TRUE_MSG(test,images_match(test),"%s",text);
	}
}
static void malformed_controls_never_access_registers_or_index_tables(struct kunit *test)
{
	struct file *power,*proc;open_controls(test,&power,&proc);
	static const char *bad[]={""," ","usb0","usb0 upright","usb1 down extra","clockctl run","clockctl run 999 0","clockctl run -1 0","clockctl run 2 0 999999","clockctl run 2 2 0","clockctl run 10 0 2","clockctl run 16 13","clockctl run 1 0 0 extra","clockctl run 6 -1"};
	for(unsigned int i=0;i<ARRAY_SIZE(bad);i++){int reads=m->reads,writes=m->writes;KUNIT_EXPECT_LT_MSG(test,command(proc,bad[i]),0L,"%s",bad[i]);KUNIT_EXPECT_EQ(test,m->reads,reads);KUNIT_EXPECT_EQ(test,m->writes,writes);}
	KUNIT_EXPECT_EQ(test,power->f_op->unlocked_ioctl(power,USB_POWER_DOWN,2),-EINVAL);
	KUNIT_EXPECT_EQ(test,power->f_op->unlocked_ioctl(power,USB_POWER_DOWN,ULONG_MAX),-EINVAL);
	KUNIT_EXPECT_EQ(test,power->f_op->unlocked_ioctl(power,0xffffffff,0),-EINVAL);
}
static void registration_failures_clean_up_and_leave_the_shared_backend_usable(struct kunit *test)
{
	for(unsigned int failure=1;failure<=3;failure++) {
		clock_regs=NULL;m->failure=failure;
		KUNIT_EXPECT_LT(test,cnc1800l_clock_init(),0);
		KUNIT_EXPECT_FALSE(test,m->misc_live||m->proc_live||clock_ready);
		m->failure=0;KUNIT_ASSERT_EQ(test,cnc1800l_clock_init(),0);cnc1800l_clock_exit();
		KUNIT_EXPECT_PTR_EQ(test,clock_regs,m->map);
		clock_audio_clockena(1);KUNIT_EXPECT_TRUE(test,m->native.regs[0x140/4]&BIT(22));
	}
}
static void stopped_frontend_rejects_held_files_without_unmapping_native_users(struct kunit *test)
{
	struct file *power,*proc;open_controls(test,&power,&proc);cnc1800l_clock_exit();
	KUNIT_EXPECT_EQ(test,power->f_op->unlocked_ioctl(power,USB_POWER_DOWN,1),-ENODEV);
	KUNIT_EXPECT_LT(test,command(proc,"usb0 up"),0L);
	KUNIT_EXPECT_PTR_EQ(test,clock_regs,m->map);
	KUNIT_EXPECT_EQ(test,regmap_update_bits(m->map,0x140,BIT(30),BIT(30)),0);
}
static void checked_errors_propagate_and_stop_programming_at_the_failed_step(struct kunit *test)
{
	struct file *power,*proc;open_controls(test,&power,&proc);
	m->fail_read=m->reads+1;
	KUNIT_EXPECT_EQ(test,power->f_op->unlocked_ioctl(power,USB_POWER_DOWN,1),-EIO);
	m->fail_read=0;m->fail_write=m->writes+1;
	KUNIT_EXPECT_EQ(test,command(proc,"usb0 up"),-EIO);
	m->fail_write=0;
	KUNIT_EXPECT_EQ(test,command(proc,"usb0 up"),7L);
	for(unsigned int point=1;point<=3;point++) {
		seed(0);m->reads=m->writes=0;m->fail_write=point;
		KUNIT_EXPECT_EQ(test,cnc_clock_audio_setclock(_AUDIO_48KHz),-EIO);
		KUNIT_EXPECT_EQ(test,m->writes,(int)point);
	}
	m->fail_write=0;KUNIT_EXPECT_EQ(test,cnc_clock_audio_setclock(_AUDIO_48KHz),0);
}
static void direct_helper_bounds_and_absent_backend_are_safe(struct kunit *test)
{
	int reads=m->reads;
	KUNIT_EXPECT_EQ(test,clock_dispset_clockmoderaw(2,0,0),-EINVAL);
	KUNIT_EXPECT_EQ(test,clock_dispset_clockmoderaw(0,ARRAY_SIZE(disp_pll_cfg),0),-EINVAL);
	KUNIT_EXPECT_EQ(test,clock_dispset_clockmoderaw(0,0,2),-EINVAL);
	clock_audio_setclock((AUDIO_CLOCK_MODE)-1);clock_video_setClock((VIDEO_CLOCK_MODE)4);
	clock_ddcset_clockmode((DDC_CLOCK_MODE)3);clock_disp_reset((DISP_ID)3,0);
	KUNIT_EXPECT_EQ(test,m->reads,reads);
	clock_regs=NULL;clock_usb_reset(1);
	KUNIT_EXPECT_EQ(test,clock_dispset_clockmode0(0,0),-ENODEV);
	KUNIT_EXPECT_EQ(test,clock_read_fixme(0),0U);
	clock_regs=m->map;
}
static struct file *audio_file(struct kunit *test)
{
	struct file *file;
	KUNIT_ASSERT_EQ(test,misc_register(&audio_clock_misc),0);audio_misc_live=true;
	file=misc_file(test,&audio_clock_misc);KUNIT_ASSERT_FALSE(test,IS_ERR(file));
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,close_file,file),0);
	return file;
}
static void prepare_audio(unsigned int rate)
{
	memset(m->audio_regs,0,sizeof(m->audio_regs));
	m->audio_regs[(CSM1800_AUD_MAILBOX4-CSM_AUDIO_REG_BASE)/4]=AUD_SAMPLE_RATE_INT;
	m->audio_regs[(CSM1800_AUD_MAILBOX5-CSM_AUDIO_REG_BASE)/4]=rate;
	m->audio_regs[(CSM1800_AUD_INT-CSM_AUDIO_REG_BASE)/4]=0xa5a5a5a5;
	memcpy(m->sdk_audio_regs,m->audio_regs,sizeof(m->audio_regs));
	audio_clock_mode=sdk_audio_clock_mode=_AUDIO_48KHz;
	audio_irq_type=sdk_audio_irq_type=0;
	irq_audio_samplerate_change=sdk_irq_audio_samplerate_change=0;
	irq_audio_silence_detection=sdk_irq_audio_silence_detection=0;
}
static irqreturn_t audio_interrupt(bool sdk)
{
	unsigned long flags;irqreturn_t ret;
	local_irq_save(flags);irq_enter_rcu();
	ret=sdk?sdk_cnc_audio_irq(21,NULL):cnc_audio_irq(21,NULL);
	irq_exit_rcu();local_irq_restore(flags);return ret;
}
static void audio_ioctl_and_hardirq_do_not_take_sleeping_clock_locks(struct kunit *test)
{
	struct file *file=audio_file(test);
	seed(0);prepare_audio(96000);
	KUNIT_EXPECT_EQ(test,file->f_op->unlocked_ioctl(file,CSAUD_IOC_SET_SAMPLE_RATE,_AUDIO_44_1KHz),0L);
	KUNIT_EXPECT_EQ(test,audio_interrupt(false),(irqreturn_t)IRQ_HANDLED);
	KUNIT_EXPECT_EQ(test,m->atomic_mutex_calls,0U);
	KUNIT_EXPECT_FALSE(test,m->invalid);
}
static void audio_hardirq_registers_and_notifications_match_original_sdk(struct kunit *test)
{
	const unsigned int rates[]={192000,96000,88200,64000,44100,48000,32000,24000,22050,16000,12000,11025,8000,12345};
	for(unsigned int i=0;i<ARRAY_SIZE(rates);i++)for(unsigned int repeat=0;repeat<2;repeat++) {
		seed(0x596a1234);prepare_audio(rates[i]);
		if(repeat){sdk_clock_audio_setclock(i<13?i:_AUDIO_48KHz);clock_audio_setclock(i<13?i:_AUDIO_48KHz);m->native.count=m->sdk.count=0;memset(m->native.events,0,sizeof(m->native.events));memset(m->sdk.events,0,sizeof(m->sdk.events));}
		KUNIT_ASSERT_EQ(test,audio_interrupt(true),(irqreturn_t)IRQ_HANDLED);
		KUNIT_ASSERT_EQ(test,audio_interrupt(false),(irqreturn_t)IRQ_HANDLED);
		KUNIT_ASSERT_TRUE_MSG(test,images_match(test),"rate %u repeat %u",rates[i],repeat);
		KUNIT_ASSERT_MEMEQ(test,m->audio_regs,m->sdk_audio_regs,sizeof(m->audio_regs));
		KUNIT_EXPECT_EQ(test,audio_clock_mode,sdk_audio_clock_mode);
		KUNIT_EXPECT_EQ(test,audio_irq_type,sdk_audio_irq_type);
		KUNIT_EXPECT_EQ(test,irq_audio_samplerate_change,sdk_irq_audio_samplerate_change);
	}
	KUNIT_EXPECT_EQ(test,m->atomic_mutex_calls,0U);
}
static void audio_clock_errors_reach_ioctl_and_do_not_publish_irq_success(struct kunit *test)
{
	struct file *file=audio_file(test);
	for(unsigned int write=0;write<2;write++)for(unsigned int point=1;point<=4;point++) {
		seed(0);prepare_audio(96000);m->reads=m->writes=0;
		m->native.regs[0x140/4]&=~BIT(22);
		m->fail_read=write?0:point;m->fail_write=write?point:0;
		KUNIT_ASSERT_EQ_MSG(test,file->f_op->unlocked_ioctl(file,CSAUD_IOC_SET_SAMPLE_RATE,_AUDIO_96KHz),-EIO,"write %u point %u",write,point);
		m->fail_read=m->fail_write=0;
		KUNIT_ASSERT_EQ(test,file->f_op->unlocked_ioctl(file,CSAUD_IOC_SET_SAMPLE_RATE,_AUDIO_96KHz),0L);
		KUNIT_EXPECT_TRUE_MSG(test,m->native.regs[0x140/4]&BIT(22),"ioctl retry write %u point %u",write,point);
		seed(0);prepare_audio(96000);m->reads=m->writes=0;
		m->native.regs[0x140/4]&=~BIT(22);
		m->fail_read=write?0:point;m->fail_write=write?point:0;
		KUNIT_EXPECT_EQ(test,audio_interrupt(false),(irqreturn_t)IRQ_HANDLED);
		KUNIT_EXPECT_EQ(test,audio_clock_mode,(AUDIO_CLOCK_MODE)_AUDIO_48KHz);
		KUNIT_EXPECT_EQ(test,audio_irq_type,0U);KUNIT_EXPECT_EQ(test,irq_audio_samplerate_change,0U);
		KUNIT_EXPECT_EQ(test,audio_register_read(CSM1800_AUD_INT,false),0xa5a5a5a4U);
		m->fail_read=m->fail_write=0;prepare_audio(96000);
		KUNIT_EXPECT_EQ(test,audio_interrupt(false),(irqreturn_t)IRQ_HANDLED);
		KUNIT_EXPECT_EQ(test,audio_clock_mode,(AUDIO_CLOCK_MODE)_AUDIO_96KHz);
		KUNIT_EXPECT_EQ(test,irq_audio_samplerate_change,1U);
		KUNIT_EXPECT_TRUE_MSG(test,m->native.regs[0x140/4]&BIT(22),"IRQ retry write %u point %u",write,point);
	}
	m->fail_read=m->fail_write=0;
	KUNIT_EXPECT_EQ(test,file->f_op->unlocked_ioctl(file,CSAUD_IOC_SET_SAMPLE_RATE,ULONG_MAX),-EINVAL);
	prepare_audio(96000);KUNIT_EXPECT_EQ(test,audio_interrupt(false),(irqreturn_t)IRQ_HANDLED);
	KUNIT_EXPECT_EQ(test,audio_clock_mode,(AUDIO_CLOCK_MODE)_AUDIO_96KHz);
	KUNIT_EXPECT_EQ(test,irq_audio_samplerate_change,1U);
}
struct audio_worker {unsigned int id;int result;struct completion done;};
static int audio_programmer(void *data)
{
	struct audio_worker *worker=data;
	if(!wait_for_completion_timeout(&m->audio_start,HZ)){worker->result=-ETIMEDOUT;goto done;}
	for(unsigned int i=0;i<128&&!kthread_should_stop();i++) {
		unsigned int values[3]={worker->id?(i%2?_AUDIO_44_1KHz:_AUDIO_32KHz):(i%2?_AUDIO_48KHz:_AUDIO_96KHz),0,0};
		if(worker->id) {
			if(i%2)worker->result=cnc_clock_command(16,values);
			else clock_audio_setclock(values[0]);
		} else {
#if CNC_CLOCK_AUDIO_CHECKED
			worker->result=cnc1800l_audio_setclock(values[0]);
#else
			clock_audio_setclock(values[0]);
#endif
		}
		if(worker->result)break;
		cond_resched();
	}
done:
	complete_all(&worker->done);return 0;
}
static void audio_diagnostic_and_exported_programming_never_interleave_pll_sequences(struct kunit *test)
{
	struct audio_worker *workers=kunit_kcalloc(test,2,sizeof(*workers),GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test,workers);
	seed(0);m->audio_stress=true;
	for(unsigned int i=0;i<2;i++) {
		workers[i].id=i;init_completion(&workers[i].done);
		struct task_struct *task=kthread_create(audio_programmer,&workers[i],"cnc-audio-clock-%u",i);
		KUNIT_ASSERT_FALSE(test,IS_ERR(task));get_task_struct(task);
		KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_contender,task),0);
		wake_up_process(task);
	}
	complete_all(&m->audio_start);
	for(unsigned int i=0;i<2;i++) {
		KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&workers[i].done,10*HZ),0UL);
		KUNIT_EXPECT_EQ(test,workers[i].result,0);
	}
	m->audio_stress=false;
	KUNIT_EXPECT_EQ(test,m->audio_phase,0U);KUNIT_EXPECT_EQ(test,m->audio_sequences,256U);
	KUNIT_EXPECT_FALSE(test,m->invalid);
}
#endif
static void display_checked_sequences_match_sdk_and_preflight_has_no_register_access(struct kunit *test)
{
	unsigned int vectors = 0;

	for (unsigned int pattern = 0; pattern < 4; pattern++) {
	 for (unsigned int output = 0; output < 2; output++) {
	  for (unsigned int mode = 0; mode < ARRAY_SIZE(sdk_disp_pll_cfg); mode++) {
	   for (unsigned int hdmi = 0; hdmi < 2; hdmi++) {
		u32 reset;
		int expected, reads, writes;

		seed(pattern == 0 ? 0 : pattern == 1 ? ~0U : pattern == 2 ? 0x5a5a1234 : 0xa596bcde);
		reset = m->sdk.regs[0x200 / 4];
		expected = sdk_clock_dispset_clockmode0(output, mode);
		if (!expected && hdmi) sdk_clock_hdmiset_clockmode(mode, _1x_disp_clk);
		if (!output && !expected) {
			/* Independently checked display0 reset correction from the
			 * existing 11,004 original SDK snapshots.
			 */
			for (unsigned int i = 0; i < m->sdk.count; i++) {
				struct clock_event *e = &m->sdk.events[i];
				if (e->kind == 1 && e->address == CLOCK_SOFT_RESET)
					e->value = (e->value & ~(BIT(12) | BIT(13))) | (reset & BIT(13)) |
						((e->value & BIT(13)) ? BIT(12) : 0);
			}
			m->sdk.regs[0x200 / 4] = (m->sdk.regs[0x200 / 4] & ~(BIT(12) | BIT(13))) |
				(reset & BIT(13)) | ((m->sdk.regs[0x200 / 4] & BIT(13)) ? BIT(12) : 0);
		}
		reads = m->reads; writes = m->writes;
		KUNIT_ASSERT_EQ(test, cnc1800l_display_clock_check(output, mode), expected ? -EINVAL : 0);
		KUNIT_EXPECT_EQ(test, m->reads, reads); KUNIT_EXPECT_EQ(test, m->writes, writes);
		KUNIT_EXPECT_EQ(test, m->native.count, 0U);
		KUNIT_ASSERT_EQ(test, cnc1800l_display_setclock(output, mode, hdmi), expected ? -EINVAL : 0);
		KUNIT_ASSERT_TRUE_MSG(test, images_match(test), "output %u mode %u HDMI %u pattern %u", output, mode, hdmi, pattern);
		vectors++;
	   }
	  }
	 }
	}
	kunit_info(test, "Display checked SDK vectors: %u\n", vectors);
}

static void display_register_errors_stop_at_every_step_and_full_retry_restores_programming(struct kunit *test)
{
	static const unsigned int modes[] = { _YUV_NTSC, _YUV_720P_60Hz, _YUV_1080P_60Hz };
	u32 *expected = kunit_kmalloc(test, sizeof(m->native.regs), GFP_KERNEL);
	unsigned int vectors = 0;

	KUNIT_ASSERT_NOT_NULL(test, expected);
	for (unsigned int output = 0; output < 2; output++) {
	 for (unsigned int mode_id = 0; mode_id < ARRAY_SIZE(modes); mode_id++) {
	  for (unsigned int hdmi = 0; hdmi < 2; hdmi++) {
		unsigned int mode = modes[mode_id];
		unsigned int reads, writes;

		if (cnc1800l_display_clock_check(output, mode)) continue;
		seed(0xa596bcde); m->reads = m->writes = 0;
		KUNIT_ASSERT_EQ(test, cnc1800l_display_setclock(output, mode, hdmi), 0);
		reads = m->reads; writes = m->writes;
		memcpy(expected, m->native.regs, sizeof(m->native.regs));
		for (unsigned int write = 0; write < 2; write++) {
		 for (unsigned int point = 1; point <= (write ? writes : reads); point++) {
			seed(0xa596bcde); m->reads = m->writes = 0;
			m->fail_read = write ? 0 : point; m->fail_write = write ? point : 0;
			KUNIT_ASSERT_EQ_MSG(test, cnc1800l_display_setclock(output, mode, hdmi), -EIO,
				"output %u mode %u HDMI %u write %u point %u", output, mode, hdmi, write, point);
			KUNIT_EXPECT_EQ(test, write ? m->writes : m->reads, (int)point);
			m->fail_read = m->fail_write = 0;
			m->native.count = 0;
			KUNIT_ASSERT_EQ(test, cnc1800l_display_setclock(output, mode, hdmi), 0);
			KUNIT_EXPECT_MEMEQ(test, m->native.regs, expected, sizeof(m->native.regs));
			vectors++;
		 }
		}
	 }
	 }
	}
	seed(0); m->reads = m->writes = 0;
	KUNIT_EXPECT_EQ(test, cnc1800l_display_setclock(2, _YUV_NTSC, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, cnc1800l_display_setclock(0, UINT_MAX, true), -EINVAL);
	KUNIT_EXPECT_EQ(test, m->reads + m->writes, 0);
	clock_regs = NULL;
	KUNIT_EXPECT_EQ(test, cnc1800l_display_setclock(0, _YUV_NTSC, true), -ENODEV);
	KUNIT_EXPECT_EQ(test, m->reads + m->writes, 0);
	clock_regs = m->map;
	kunit_info(test, "Display clock register failure/retry points: %u\n", vectors);
}

struct display_worker { unsigned int id; int result; struct completion started, done; };
static int display_programmer(void *data)
{
	struct display_worker *worker = data;

	if (!wait_for_completion_timeout(&m->display_start, HZ)) { worker->result = -ETIMEDOUT; goto done; }
	complete(&worker->started);
	for (unsigned int i = 0; i < 128 && !kthread_should_stop(); i++) {
		worker->result = cnc1800l_display_setclock(0, (worker->id ^ (i & 1)) ? _YUV_PAL : _YUV_NTSC, true);
		if (worker->result) break;
		cond_resched();
	}
done:
	complete_all(&worker->done);
	return 0;
}
static void display_and_hdmi_sequences_from_competing_threads_never_interleave(struct kunit *test)
{
	struct display_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);
	struct task_struct *tasks[2];

	KUNIT_ASSERT_NOT_NULL(test, workers);
	seed(0);
	KUNIT_ASSERT_EQ(test, cnc1800l_display_setclock(0, _YUV_NTSC, true), 0);
	for (unsigned int i = 0; i < m->native.count; i++) {
		if (m->native.events[i].kind != 1) continue;
		KUNIT_ASSERT_LT(test, m->display_length, ARRAY_SIZE(m->display_addresses));
		m->display_addresses[m->display_length++] = m->native.events[i].address;
	}
	KUNIT_ASSERT_GT(test, m->display_length, 0U);
	m->display_stress = m->display_hold = true;
	for (unsigned int i = 0; i < 2; i++) {
		struct task_struct *task;

		workers[i].id = i; init_completion(&workers[i].done); init_completion(&workers[i].started);
		task = kthread_create(display_programmer, &workers[i], "cnc-display-clock-%u", i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(task)); get_task_struct(task);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_contender, task), 0);
		tasks[i] = task;
	}
	wake_up_process(tasks[0]);
	complete_all(&m->display_start);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->display_half, HZ), 0UL);
	wake_up_process(tasks[1]);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].started, HZ), 0UL);
	KUNIT_EXPECT_NE(test, wait_task_inactive(tasks[1], TASK_UNINTERRUPTIBLE), 0UL);
	complete_all(&m->display_release);
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, 10 * HZ), 0UL);
		KUNIT_EXPECT_EQ(test, workers[i].result, 0);
	}
	m->display_stress = false;
	KUNIT_EXPECT_EQ(test, m->display_phase, 0U);
	KUNIT_EXPECT_EQ(test, m->display_sequences, 256U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}

#include "cnc-clock-tve-power-test.inc"

static struct kunit_case cases[]={
#if CNC_CLOCK_SHARED
 KUNIT_CASE(tve_callers_propagate_each_output_sequence_error),
#if CNC_CLOCK_TVE_CHECKED
 KUNIT_CASE(tve_output_success_matches_exact_sdk_sequences),
 KUNIT_CASE(tve_output_every_register_failure_stops_and_retry_completes),
 KUNIT_CASE(tve_output_reset_and_display_programming_share_the_transaction_lock),
#endif
#endif
	KUNIT_CASE(display_checked_sequences_match_sdk_and_preflight_has_no_register_access),
	KUNIT_CASE(display_register_errors_stop_at_every_step_and_full_retry_restores_programming),
	KUNIT_CASE(display_and_hdmi_sequences_from_competing_threads_never_interleave),
	KUNIT_CASE(regression_display_reset_selects_the_requested_output),
	KUNIT_CASE(regression_ddr_and_audio_release_leave_usb_controls_unchanged),
	KUNIT_CASE(regression_native_gate_update_survives_a_legacy_export),
#if CNC_CLOCK_SHARED
	KUNIT_CASE(sdk_write_delay_and_register_snapshots_match_explicit_reset_corrections),
	KUNIT_CASE(all_power_ioctl_commands_execute_through_real_misc_vfs),
	KUNIT_CASE(malformed_controls_never_access_registers_or_index_tables),
	KUNIT_CASE(registration_failures_clean_up_and_leave_the_shared_backend_usable),
	KUNIT_CASE(stopped_frontend_rejects_held_files_without_unmapping_native_users),
	KUNIT_CASE(checked_errors_propagate_and_stop_programming_at_the_failed_step),
	KUNIT_CASE(direct_helper_bounds_and_absent_backend_are_safe),
	KUNIT_CASE(audio_ioctl_and_hardirq_do_not_take_sleeping_clock_locks),
	KUNIT_CASE(audio_hardirq_registers_and_notifications_match_original_sdk),
	KUNIT_CASE(audio_clock_errors_reach_ioctl_and_do_not_publish_irq_success),
	KUNIT_CASE(audio_diagnostic_and_exported_programming_never_interleave_pll_sequences),
#endif
	{}
};
static struct kunit_suite suite={.name="cnc1800l-clock",.init=init_case,.test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
