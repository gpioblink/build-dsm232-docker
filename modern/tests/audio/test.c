// SPDX-License-Identifier: GPL-2.0-only
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/hardirq.h>
#include <linux/hrtimer.h>
#include <linux/initrd.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/poll.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "cnc-audio-control-board.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../drivers/celestial/audio/audio_reg_def.h"
#include "../../drivers/celestial/audio/cnc1800_audio.h"
#include "cnc-audio-control-layout.h"
#include "cnc-audio-control-compat.h"
#include "cnc-audio-control-schedule.h"

struct io_image {
	u32 regs[2048];
	unsigned int reads,writes,power_calls,power_mode,clock_calls,clock_mode;
};
struct audio_model {
	struct io_image native,sdk;
	struct file *file;
	struct poll_wqueues poll;
	void __user *user,*readonly;
	unsigned int atomic_copies,copy_irq,wait_irq,blocked_injection;
	bool registered,poll_live,invalid;
};
static struct audio_model *m;
static void fire_irq(unsigned int kind);
static unsigned int read_register(unsigned int address,bool sdk)
{
	unsigned int offset=address-CSM_AUDIO_REG_BASE;
	struct io_image *image=sdk?&m->sdk:&m->native;
	if(offset>=sizeof(image->regs)||offset%4){m->invalid=true;return 0;}
	image->reads++;return image->regs[offset/4];
}
static void write_register(unsigned int address,u32 value,bool sdk)
{
	unsigned int offset=address-CSM_AUDIO_REG_BASE;
	struct io_image *image=sdk?&m->sdk:&m->native;
	if(offset>=sizeof(image->regs)||offset%4){m->invalid=true;return;}
	image->writes++;image->regs[offset/4]=value;
}
static void power_audio_on(POWER_MODE mode){m->native.power_calls++;m->native.power_mode=mode;}
int cnc1800l_audio_setclock(unsigned int mode);
int cnc1800l_audio_setclock(unsigned int mode){m->native.clock_calls++;m->native.clock_mode=mode;return 0;}
static void sdk_power(POWER_MODE mode){m->sdk.power_calls++;m->sdk.power_mode=mode;}
static void sdk_clock(unsigned int mode){m->sdk.clock_calls++;m->sdk.clock_mode=mode;}
static void observe_copy(void)
{
	if(in_atomic()||irqs_disabled())m->atomic_copies++;
	if(m->copy_irq) {
		unsigned int kind=m->copy_irq;m->copy_irq=0;
		/* An old ioctl holds its IRQ spinlock here. Record the prohibited
		 * injection instead of recursively deadlocking that baseline.
		 */
		if(in_atomic()||irqs_disabled())m->blocked_injection++;
		else fire_irq(kind);
	}
}
static __maybe_unused int observed_put(u32 value,u32 __user *address){observe_copy();return put_user(value,address);}
static __maybe_unused int observed_unchecked_put(u32 value,u32 __user *address){observe_copy();return __put_user(value,address);}
static int observed_get(u32 *value,const u32 __user *address){observe_copy();return get_user(*value,address);}
static void observed_poll_wait(struct file *file,wait_queue_head_t *head,poll_table *table)
{
	if(m->wait_irq){unsigned int kind=m->wait_irq;m->wait_irq=0;fire_irq(kind);}
	poll_wait(file,head,table);
}
irqreturn_t cnc_audio_irq(int irq,void *data);
#pragma push_macro("put_user")
#pragma push_macro("__put_user")
#pragma push_macro("get_user")
#undef put_user
#undef __put_user
#undef get_user
#define put_user(v,p) observed_put(v,(u32 __user *)(p))
#define __put_user(v,p) observed_unchecked_put(v,(u32 __user *)(p))
#define get_user(v,p) observed_get(&(v),(const u32 __user *)(p))
#define audio_readl(a) read_register(a,false)
#define audio_writel(a,v) write_register(a,v,false)
#define poll_wait observed_poll_wait
#include "cnc-audio-control-body.h"
#undef poll_wait
#undef audio_readl
#undef audio_writel
#pragma pop_macro("get_user")
#pragma pop_macro("__put_user")
#pragma pop_macro("put_user")

#pragma push_macro("__put_user")
#pragma push_macro("get_user")
#undef __put_user
#undef get_user
#define __put_user(v,p) ({ *(u32 *)(p)=(v);0; })
#define get_user(v,p) ({ (v)=*(u32 *)(p);0; })
#define audio_readl(a) read_register(a,true)
#define audio_writel(a,v) write_register(a,v,true)
#define power_audio_on sdk_power
#define clock_audio_setclock sdk_clock
#include "cnc-audio-control-sdk.h"
#undef clock_audio_setclock
#undef power_audio_on
#undef audio_readl
#undef audio_writel
#pragma pop_macro("get_user")
#pragma pop_macro("__put_user")

CNC_IOCTL_WRAPPER(cnc_audio_ioctl);
static const struct file_operations controls={.owner=THIS_MODULE,.unlocked_ioctl=cnc_audio_ioctl_unlocked,.poll=cnc_audio_poll};
static struct miscdevice control_misc={.minor=MISC_DYNAMIC_MINOR,.name="cnc-audio-controls",.fops=&controls};
static int nodes;
static void cleanup(void *unused)
{
	if(m->poll_live)poll_freewait(&m->poll);
	if(!IS_ERR_OR_NULL(m->file)){filp_close(m->file,NULL);flush_delayed_fput();}
	if(m->registered)misc_deregister(&control_misc);
}
static struct file *create_file(void)
{
	struct path parent;struct dentry *child;struct file *file;int ret;char name[64];
	snprintf(name,sizeof(name),"/dev/audio-control-%u",nodes++);
	scoped_with_init_fs() {
		child=start_creating_path(AT_FDCWD,name,&parent,0);if(IS_ERR(child))return ERR_CAST(child);
		ret=vfs_mknod(mnt_idmap(parent.mnt),d_inode(parent.dentry),child,S_IFCHR|0600,MKDEV(10,control_misc.minor),NULL);
		end_creating_path(&parent,child);
	}
	if(ret)return ERR_PTR(ret);
	scoped_with_init_fs()file=filp_open(name,O_RDWR,0);
	return file;
}
static int init_case(struct kunit *test)
{
	int ret;wait_for_initramfs();
	m=kunit_kzalloc(test,sizeof(*m),GFP_KERNEL);if(!m)return -ENOMEM;
#if CNC_AUDIO_CONTROL_GATED
	audio_ready=true;
#endif
	ret=kunit_add_action_or_reset(test,cleanup,NULL);if(ret)return ret;
	ret=misc_register(&control_misc);if(ret)return ret;m->registered=true;
	m->file=create_file();if(IS_ERR(m->file))return PTR_ERR(m->file);
	poll_initwait(&m->poll);m->poll_live=true;
	m->user=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,0);
	if(IS_ERR_OR_NULL(m->user))return -ENOMEM;
	m->readonly=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,0);
	return IS_ERR_OR_NULL(m->readonly)?-ENOMEM:0;
}
static void seed(unsigned int pattern)
{
	memset(&m->native,0,sizeof(m->native));
	u32 value=pattern==0?0:pattern==1?~0U:pattern==2?0x5a5a1234:0xa596bcde;
	for(unsigned int i=0;i<ARRAY_SIZE(m->native.regs);i++)m->native.regs[i]=value^(i*0x01010101);
	m->sdk=m->native;
	audio_irq_type=sdk_audio_irq_type=pattern;
	irq_audio_samplerate_change=sdk_irq_audio_samplerate_change=!!(pattern&1);
	irq_audio_silence_detection=sdk_irq_audio_silence_detection=!!(pattern&2);
	audio_clock_mode=sdk_audio_clock_mode=pattern==0?_AUDIO_48KHz:pattern==1?_AUDIO_8KHz:pattern==2?_AUDIO_192KHz:_AUDIO_44_1KHz;
}
static long control(unsigned int cmd,unsigned long arg){return m->file->f_op->unlocked_ioctl(m->file,cmd,arg);}
static u32 user_word(struct kunit *test)
{
	u32 value=0;KUNIT_EXPECT_EQ(test,copy_from_user(&value,m->user,sizeof(value)),0UL);return value;
}
static const unsigned int getters[]={CSAUD_IOC_GET_AUDIO_REG_ADDR,CSAUD_IOC_GET_AUDIO_REG_SIZE,CSAUD_IOC_GET_AUDIO_CAB_ADDR,CSAUD_IOC_GET_AUDIO_CAB_SIZE,CSAUD_IOC_GET_AUDIO_HOST_IF_ADDR,CSAUD_IOC_GET_AUDIO_HOST_IF_SIZE,CSAUD_IOC_GET_AUDIO_MIXER_ADDR,CSAUD_IOC_GET_AUDIO_MIXER_IF_SIZE,CSAUD_IOC_GET_AUDIO_INS_ADDR,CSAUD_IOC_GET_AUDIO_PTS_ADDR,CSAUD_IOC_GET_AUDIO_PTS_SIZE,CSAUD_IOC_GET_XPORT_AUDIO,CSAUD_IOC_GET_IRQ_TYPE,CSAUD_IOC_GET_SAMPLE_RATE,CSAUD_IOC_GET_AUDIO_NUM};
static void successful_ioctl_words_and_dac_sequences_match_original_sdk(struct kunit *test)
{
	unsigned int cases=0;
	for(unsigned int pattern=0;pattern<4;pattern++) {
		for(unsigned int i=0;i<ARRAY_SIZE(getters);i++) {
			u32 value=0x12345678,guard[2]={value,0x6b9aa5c3},after[2];seed(pattern);
			KUNIT_ASSERT_EQ(test,copy_to_user(m->user,guard,sizeof(guard)),0UL);
			KUNIT_ASSERT_EQ(test,sdk_cnc_audio_ioctl(file_inode(m->file),m->file,getters[i],(unsigned long)&value),0);
			KUNIT_ASSERT_EQ(test,control(getters[i],(unsigned long)m->user),0L);
			KUNIT_ASSERT_EQ(test,copy_from_user(after,m->user,sizeof(after)),0UL);
			KUNIT_EXPECT_EQ(test,after[0],value);KUNIT_EXPECT_EQ(test,after[1],guard[1]);
			KUNIT_ASSERT_MEMEQ(test,&m->native,&m->sdk,sizeof(m->native));cases++;
		}
		for(unsigned int command=0;command<2;command++)for(unsigned int i=0;i<4;i++) {
			u32 value=i==3?~0U:i;unsigned int cmd=command?CSAUD_IOC_DIS_AUDIO_DAC:CSAUD_IOC_ENA_AUDIO_DAC;seed(pattern);
			KUNIT_ASSERT_EQ(test,copy_to_user(m->user,&value,sizeof(value)),0UL);
			KUNIT_ASSERT_EQ(test,sdk_cnc_audio_ioctl(file_inode(m->file),m->file,cmd,(unsigned long)&value),0);
			KUNIT_ASSERT_EQ(test,control(cmd,(unsigned long)m->user),0L);
			KUNIT_ASSERT_MEMEQ(test,&m->native,&m->sdk,sizeof(m->native));cases++;
		}
		for(unsigned int mode=0;mode<13;mode++) {
			seed(pattern);KUNIT_ASSERT_EQ(test,sdk_cnc_audio_ioctl(file_inode(m->file),m->file,CSAUD_IOC_SET_SAMPLE_RATE,mode),0);
			KUNIT_ASSERT_EQ(test,control(CSAUD_IOC_SET_SAMPLE_RATE,mode),0L);
			KUNIT_ASSERT_MEMEQ(test,&m->native,&m->sdk,sizeof(m->native));cases++;
		}
	}
	KUNIT_EXPECT_FALSE(test,m->invalid);KUNIT_EXPECT_EQ(test,cases,144U);
	kunit_info(test,"Audio original C ioctl vectors: %u\n",cases);
}
static void user_faults_return_efault_without_register_or_notification_loss(struct kunit *test)
{
	unsigned int vectors=0;
	struct io_image *before=kunit_kmalloc(test,sizeof(*before),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,before);
	for(unsigned int pointer=0;pointer<2;pointer++)for(unsigned int i=0;i<ARRAY_SIZE(getters);i++) {
		seed(3);*before=m->native;void __user *bad=pointer?m->readonly:NULL;
		KUNIT_EXPECT_EQ_MSG(test,control(getters[i],(unsigned long)bad),-EFAULT,"getter %u pointer %u",i,pointer);
		KUNIT_EXPECT_MEMEQ(test,&m->native,before,sizeof(*before));
		KUNIT_EXPECT_EQ(test,audio_irq_type,3U);
		vectors++;
	}
	for(unsigned int i=0;i<2;i++) {
		seed(3);*before=m->native;
		KUNIT_EXPECT_EQ(test,control(i?CSAUD_IOC_DIS_AUDIO_DAC:CSAUD_IOC_ENA_AUDIO_DAC,0),-EFAULT);
		KUNIT_EXPECT_MEMEQ(test,&m->native,before,sizeof(*before));
		vectors++;
	}
	KUNIT_EXPECT_EQ(test,control(0xffffffff,0),-EINVAL);
	KUNIT_EXPECT_EQ(test,vectors,32U);kunit_info(test,"Audio user fault vectors: %u\n",vectors);
}
static void cold_user_pages_are_accessed_outside_irq_spinlocks(struct kunit *test)
{
	for(unsigned int i=0;i<ARRAY_SIZE(getters);i++) {
		void __user *page=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,0);
		u32 expected=0,actual=0;KUNIT_ASSERT_FALSE(test,IS_ERR_OR_NULL(page));seed(3);
		KUNIT_ASSERT_EQ(test,sdk_cnc_audio_ioctl(file_inode(m->file),m->file,getters[i],(unsigned long)&expected),0);
		KUNIT_EXPECT_EQ(test,control(getters[i],(unsigned long)page),0L);
		KUNIT_EXPECT_EQ(test,copy_from_user(&actual,page,sizeof(actual)),0UL);KUNIT_EXPECT_EQ(test,actual,expected);
	}
	void __user *page=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,0);
	KUNIT_ASSERT_FALSE(test,IS_ERR_OR_NULL(page));seed(0);
	KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_ENA_AUDIO_DAC,(unsigned long)page),0L);
	KUNIT_EXPECT_EQ(test,m->atomic_copies,0U);
	kunit_info(test,"Audio cold user mappings: %zu\n",ARRAY_SIZE(getters)+1);
}
static void fire_irq(unsigned int kind)
{
	unsigned long flags;
	m->native.regs[(CSM1800_AUD_MAILBOX4-CSM_AUDIO_REG_BASE)/4]=kind==1?AUD_SAMPLE_RATE_INT:AUD_SILENCE_DETECTION_INT;
	m->native.regs[(CSM1800_AUD_MAILBOX5-CSM_AUDIO_REG_BASE)/4]=96000;
	m->native.regs[(CSM1800_AUD_INT-CSM_AUDIO_REG_BASE)/4]|=1;
	local_irq_save(flags);irq_enter_rcu();cnc_audio_irq(21,NULL);irq_exit_rcu();local_irq_restore(flags);
}
static void irq_before_wait_registration_is_seen_by_the_same_poll_call(struct kunit *test)
{
	seed(0);m->wait_irq=2;
	KUNIT_EXPECT_EQ(test,vfs_poll(m->file,&m->poll.pt),(__poll_t)(POLLIN|POLLWRNORM));
	KUNIT_EXPECT_EQ(test,m->poll.triggered,0);KUNIT_EXPECT_TRUE(test,waitqueue_active(&audio_notify_queue));
}
static void repeated_poll_preserves_readiness_until_irq_type_acknowledgement(struct kunit *test)
{
	seed(0);fire_irq(1);fire_irq(2);
	KUNIT_EXPECT_EQ(test,vfs_poll(m->file,&m->poll.pt),(__poll_t)(POLLIN|POLLWRNORM));
	KUNIT_EXPECT_EQ(test,vfs_poll(m->file,NULL),(__poll_t)(POLLIN|POLLWRNORM));
	KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_GET_IRQ_TYPE,(unsigned long)m->user),0L);KUNIT_EXPECT_EQ(test,user_word(test),3U);
	KUNIT_EXPECT_EQ(test,vfs_poll(m->file,NULL),(__poll_t)0);
	KUNIT_EXPECT_EQ(test,irq_audio_samplerate_change|irq_audio_silence_detection,0U);
}
static void copying_irq_types_preserves_new_events_and_requeues_faulted_events(struct kunit *test)
{
	seed(0);KUNIT_EXPECT_EQ(test,vfs_poll(m->file,&m->poll.pt),(__poll_t)0);
	for(unsigned int kind=1;kind<=2;kind++) {
		seed(0);fire_irq(1);m->copy_irq=kind;
		KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_GET_IRQ_TYPE,(unsigned long)m->user),0L);KUNIT_EXPECT_EQ(test,user_word(test),1U);
		KUNIT_EXPECT_EQ(test,audio_irq_type,kind==1?1U:2U);
		KUNIT_EXPECT_EQ(test,m->blocked_injection,0U);
		KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_GET_IRQ_TYPE,(unsigned long)m->user),0L);KUNIT_EXPECT_EQ(test,user_word(test),kind==1?1U:2U);
	}
	seed(0);fire_irq(1);m->poll.triggered=0;m->copy_irq=2;
	KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_GET_IRQ_TYPE,0),-EFAULT);KUNIT_EXPECT_EQ(test,audio_irq_type,3U);
	KUNIT_EXPECT_EQ(test,vfs_poll(m->file,NULL),(__poll_t)(POLLIN|POLLWRNORM));
	seed(0);fire_irq(1);m->poll.triggered=0;
	KUNIT_EXPECT_EQ(test,control(CSAUD_IOC_GET_IRQ_TYPE,0),-EFAULT);
	KUNIT_EXPECT_EQ(test,audio_irq_type,1U);KUNIT_EXPECT_EQ(test,m->poll.triggered,1);
}
struct waiter {struct completion ready,done;__poll_t mask;int result;struct task_struct *task;};
static int poll_worker(void *data)
{
	struct waiter *waiter=data;struct poll_wqueues queue;
	ktime_t until=ktime_add_ms(ktime_get(),2000);poll_initwait(&queue);
	waiter->mask=vfs_poll(m->file,&queue.pt);complete(&waiter->ready);
	if(!waiter->mask&&!kthread_should_stop()) {
		waiter->result=poll_schedule_timeout(&queue,TASK_INTERRUPTIBLE,&until,0);
		waiter->mask=vfs_poll(m->file,NULL);
	}
	poll_freewait(&queue);complete_all(&waiter->done);return 0;
}
static void stop_worker(void *data){struct task_struct *task=data;kthread_stop(task);put_task_struct(task);}
static void a_blocked_linux_poll_waiter_wakes_for_an_audio_irq(struct kunit *test)
{
	struct waiter *waiter=kunit_kzalloc(test,sizeof(*waiter),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,waiter);
	seed(0);init_completion(&waiter->ready);init_completion(&waiter->done);
	waiter->task=kthread_create(poll_worker,waiter,"cnc-audio-poll");KUNIT_ASSERT_FALSE(test,IS_ERR(waiter->task));get_task_struct(waiter->task);
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_worker,waiter->task),0);wake_up_process(waiter->task);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&waiter->ready,HZ),0UL);
	unsigned long deadline=jiffies+HZ,inactive;
	do {inactive=wait_task_inactive(waiter->task,TASK_INTERRUPTIBLE);if(inactive)break;cond_resched();} while(time_before(jiffies,deadline));
	KUNIT_ASSERT_NE(test,inactive,0UL);fire_irq(2);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&waiter->done,3*HZ),0UL);
	KUNIT_EXPECT_EQ(test,waiter->result,-EINTR);KUNIT_EXPECT_EQ(test,waiter->mask,(__poll_t)(POLLIN|POLLWRNORM));
	KUNIT_EXPECT_EQ(test,audio_irq_type,2U);
}
static struct kunit_case cases[]={
	KUNIT_CASE(successful_ioctl_words_and_dac_sequences_match_original_sdk),
	KUNIT_CASE(user_faults_return_efault_without_register_or_notification_loss),
	KUNIT_CASE(cold_user_pages_are_accessed_outside_irq_spinlocks),
	KUNIT_CASE(irq_before_wait_registration_is_seen_by_the_same_poll_call),
	KUNIT_CASE(repeated_poll_preserves_readiness_until_irq_type_acknowledgement),
	KUNIT_CASE(copying_irq_types_preserves_new_events_and_requeues_faulted_events),
	KUNIT_CASE(a_blocked_linux_poll_waiter_wakes_for_an_audio_irq),{}
};
static struct kunit_suite suite={.name="cnc1800l-audio-control",.init=init_case,.test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
