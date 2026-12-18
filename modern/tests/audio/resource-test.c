// SPDX-License-Identifier: GPL-2.0-only
/* Full driver body; real Linux publication/resources/IRQ/VFS/proc/locks.
 * MMIO, firmware payload/replies and clock operations are explicit fixtures.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs_struct.h>
#include <linux/hardirq.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/irqdomain.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include "cnc-audio-control-board.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../drivers/celestial/audio/audio_reg_def.h"
#include "../../drivers/celestial/audio/cnc1800_audio.h"
#include "cnc-audio-control-layout.h"
#include "cnc-audio-control-compat.h"
#include "cnc-audio-resource-compat.h"
#include "cnc-audio-resource-proc.h"

enum failure {NONE,CLAIM0,MAP0,CLAIM1,MAP1,PLATFORM,CLASS,IRQ_MAP,IRQ_REQUEST,MISC,PROC};
struct resource_model {
	enum failure failure;
	void *buffers[2];bool claimed[2],mapped[2],irq,misc,proc,invalid;
	struct resource *regions[2];struct class *class;struct platform_device *platform;
	struct resource memory_root;
	struct miscdevice *miscdev;struct vfsmount *proc_mount;
	struct fwnode_handle *node;struct irq_domain *domain;unsigned int virq;
	struct firmware fw[3];bool fw_live[3];
	unsigned int requests,releases,reads,writes,power_calls,clock_calls,early_requests;
	unsigned int bad_unregister,unmaps,irq_frees,resource_calls;
	bool early_misc,early_proc,early_irq,hold_copy,hold_read,copy_active;
	int early_misc_result,early_proc_result;
	struct completion entered,release;
	struct mm_struct *mm;void __user *user;
};
static struct resource_model *model;
static unsigned int node_count;
static irqreturn_t resource_audio_irq(int irq,void *data);
static struct file *open_misc_node(struct miscdevice *device);
#define require(c) do {if(!(c))model->invalid=true;} while(0)
static int memory_index(resource_size_t start,resource_size_t size)
{
	if(start==CSM_AUDIO_REG_BASE&&size==CSM_AUDIO_REG_SIZE)return 0;
	if(start==AUDIO_STUFF_REGION&&size==AUDIO_STUFF_SIZE)return 1;
	model->invalid=true;return 0;
}
static struct resource *claim_memory(resource_size_t start,resource_size_t size,const char *name)
{
	unsigned int i=memory_index(start,size);model->resource_calls++;
	require(!model->claimed[i]);if(model->failure==(i?CLAIM1:CLAIM0))return NULL;
	model->regions[i]=__request_region(&model->memory_root,start,size,name,0);
	if(model->regions[i])model->claimed[i]=true;
	return model->regions[i];
}
static void release_memory(resource_size_t start,resource_size_t size)
{
	unsigned int i=memory_index(start,size);
	if(!model->claimed[i]){model->invalid=true;return;}
	require(!model->mapped[i]);__release_region(&model->memory_root,start,size);model->claimed[i]=false;
}
static void __iomem *map_memory(resource_size_t start,size_t size)
{
	unsigned int i=memory_index(start,size);require(model->claimed[i]&&!model->mapped[i]);
	if(model->failure==(i?MAP1:MAP0))return NULL;
	model->mapped[i]=true;return (void __iomem *)model->buffers[i];
}
static void unmap_memory(volatile void __iomem *pointer)
{
	for(unsigned int i=0;i<2;i++)if(pointer==model->buffers[i]) {
		require(model->mapped[i]&&!model->irq&&!model->misc&&!model->proc&&!model->class&&!model->platform&&!model->copy_active);
		model->mapped[i]=false;model->unmaps++;return;
	}
	model->invalid=true;
}
static int buffer_index(const volatile void *pointer)
{
	for(unsigned int i=0;i<2;i++)if((unsigned long)pointer>=(unsigned long)model->buffers[i]&&
	    (unsigned long)pointer+4<=(unsigned long)model->buffers[i]+(i?AUDIO_STUFF_SIZE:CSM_AUDIO_REG_SIZE)) {
		if(!model->mapped[i])model->invalid=true;
		return i;
	}
	model->invalid=true;return -1;
}
static void hold_control(bool copy)
{
	if(!(copy?model->hold_copy:model->hold_read))return;
	if(in_atomic()||irqs_disabled()){model->invalid=true;complete(&model->entered);return;}
	model->copy_active=true;complete(&model->entered);
	if(!wait_for_completion_timeout(&model->release,3*HZ))model->invalid=true;
	model->copy_active=false;
}
static u32 memory_read(const volatile void __iomem *pointer)
{
	int i=buffer_index(pointer);model->reads++;
	if(i<0)return 0;
	if(i==0&&(unsigned long)pointer-(unsigned long)model->buffers[0]==0x1004)hold_control(false);
	return READ_ONCE(*(u32 *)pointer);
}
static void memory_write(u32 value,volatile void __iomem *pointer)
{
	int i=buffer_index(pointer);model->writes++;if(i<0)return;
	WRITE_ONCE(*(u32 *)pointer,value);
	if(i==0&&(unsigned long)pointer-(unsigned long)model->buffers[0]==0x108&&model->mapped[1]) {
		/* Explicit MCU reply fixture for the original stop handshake. */
		u32 *host=model->buffers[1]+AUDIO_HOST_FW_IF_OFFSET;
		for(unsigned int channel=0;channel<2;channel++)if(value&BIT(2+4*channel))host[channel*4]&=~BIT(3);
	}
}
static __maybe_unused int resource_put(u32 value,u32 __user *user)
{
	hold_control(true);return put_user(value,user);
}
static __maybe_unused int resource_unchecked_put(u32 value,u32 __user *user)
{
	hold_control(true);return __put_user(value,user);
}
static int firmware_request(const struct firmware **fw,const char *name,struct device *device)
{
	model->requests++;
	if(!model->platform||device!=&model->platform->dev||!model->mapped[0]||!model->mapped[1]) {
		model->early_requests++;return -ENODEV;
	}
	static const char *const names[]={"audio_fw_text.bin","audio_fw_data.bin","audio_fw_ext_data.bin"};
	for(unsigned int i=0;i<3;i++)if(!strcmp(name,names[i])) {
		require(!model->fw_live[i]);model->fw_live[i]=true;*fw=&model->fw[i];return 0;
	}
	model->invalid=true;return -ENOENT;
}
static void firmware_release(const struct firmware *fw)
{
	if(!fw)return;
	for(unsigned int i=0;i<3;i++)if(fw==&model->fw[i]){require(model->fw_live[i]);model->fw_live[i]=false;model->releases++;return;}
	model->invalid=true;
}
static struct platform_device *register_platform(const char *name,int id,const struct resource *res,unsigned int count)
{
	if(model->failure==PLATFORM)return ERR_PTR(-ENOMEM);
	struct platform_device *device=platform_device_register_simple(name,id,res,count);
	if(!IS_ERR(device))model->platform=device;
	return device;
}
static __maybe_unused void unregister_platform(struct platform_device *device)
{
	if(IS_ERR_OR_NULL(device)||device!=model->platform){model->invalid=true;return;}
	platform_device_unregister(device);model->platform=NULL;
}
static struct class *create_class(const char *name)
{
	if(model->failure==CLASS)return ERR_PTR(-ENOMEM);
	struct class *class=class_create(name);if(!IS_ERR(class))model->class=class;return class;
}
static void destroy_class(const struct class *class)
{
	if(IS_ERR_OR_NULL(class)||class!=model->class){model->invalid=true;return;}
	class_destroy(class);model->class=NULL;
}
static void chip_noop(struct irq_data *data){}
static int chip_request(struct irq_data *data){return model->failure==IRQ_REQUEST?-EBUSY:0;}
static struct irq_chip chip={.name="audio-resource-fixture",.irq_ack=chip_noop,.irq_mask=chip_noop,.irq_unmask=chip_noop,.irq_request_resources=chip_request};
static int domain_map(struct irq_domain *domain,unsigned int virq,irq_hw_number_t hwirq)
{
	irq_set_chip_and_handler(virq,&chip,handle_level_irq);return 0;
}
static const struct irq_domain_ops domain_ops={.map=domain_map,.xlate=irq_domain_xlate_onecell};
static unsigned int map_irq(unsigned int hardware)
{
	require(hardware==21&&model->mapped[0]&&model->mapped[1]);return model->failure==IRQ_MAP?0:model->virq;
}
static void send_irq(void)
{
	u32 *regs=model->buffers[0];unsigned long flags;
	regs[0x110/4]=0xf0000003;regs[0x200/4]|=1;
	local_irq_save(flags);irq_enter_rcu();generic_handle_irq(model->virq);irq_exit_rcu();local_irq_restore(flags);
}
static int register_irq(unsigned int irq,irq_handler_t handler,unsigned long flags,const char *name,void *data)
{
	if(irq!=model->virq||!model->mapped[0]||!model->mapped[1]){model->invalid=true;return -EINVAL;}
	require(handler==resource_audio_irq&&!flags&&!data&&!model->irq);
	int ret=request_irq(irq,handler,flags,name,data);
	if(!ret){model->irq=true;if(model->early_irq)send_irq();}return ret;
}
static __maybe_unused void unregister_irq(unsigned int irq,void *data)
{
	if(!model->irq){model->invalid=true;return;}
	require(irq==model->virq&&model->mapped[0]&&model->mapped[1]);
	free_irq(irq,data);model->irq=false;model->irq_frees++;
}
static int register_misc(struct miscdevice *device)
{
	if(model->failure==MISC)return -EBUSY;
	int ret=misc_register(device);
	if(!ret) {
		model->misc=true;model->miscdev=device;
		if(model->early_misc) {
			struct file *file=open_misc_node(device);model->early_misc_result=PTR_ERR_OR_ZERO(file);
			if(!IS_ERR(file)){filp_close(file,NULL);flush_delayed_fput();}
		}
	}
	return ret;
}
static __maybe_unused void unregister_misc(struct miscdevice *device)
{
	if(!model->misc){model->invalid=true;return;}
	misc_deregister(device);model->misc=false;
}
static struct proc_dir_entry *create_proc(const char *name,umode_t mode,struct proc_dir_entry *parent,cnc_proc_read_fn read,cnc_proc_write_fn write,void *data)
{
	if(model->failure==PROC)return NULL;
	struct proc_dir_entry *entry=cnc_proc_create(name,mode,parent,read,write,data);
	if(entry) {
		model->proc=true;
		if(model->early_proc){const char command[]="rl b1200100\n";model->early_proc_result=write(NULL,command,sizeof(command)-1,NULL);}
	}
	return entry;
}
static void remove_proc(const char *name,struct proc_dir_entry *parent)
{
	if(!model->proc){model->invalid=true;return;}
	cnc_proc_remove(name,parent);model->proc=false;
}
static __maybe_unused void bad_unregister(unsigned int major,const char *name){model->bad_unregister++;}
static void resource_power(POWER_MODE mode){model->power_calls++;}
static int resource_clock(unsigned int mode){model->clock_calls++;return 0;}

/* This suite and the control suite compile separate complete driver slices. */
#define cnc_audio_irq resource_audio_irq
#define cnc_audio_lock resource_audio_lock
#define audio_notify_queue resource_audio_notify_queue
#define audio_irq_type resource_audio_irq_type
#define audio_clock_mode resource_audio_clock_mode
#define irq_audio_samplerate_change resource_sample_pending
#define irq_audio_silence_detection resource_silence_pending
#define cnc_audio_reg_base resource_reg_base
#define audmcu_base resource_mcu_base
#define audio_handshake_addr resource_handshake
#define __audio_mem_initialize resource_mem_init
#define __audio_mem_destroy resource_mem_destroy
#define power_audio_on resource_power
#define cnc1800l_audio_setclock resource_clock
#undef request_mem_region
#undef release_mem_region
#define request_mem_region claim_memory
#define release_mem_region release_memory
#undef ioremap
#undef iounmap
#define ioremap map_memory
#define iounmap unmap_memory
#undef readl
#undef writel
#define readl memory_read
#define writel memory_write
#define request_firmware firmware_request
#define release_firmware firmware_release
#define platform_device_register_simple register_platform
#define platform_device_unregister unregister_platform
#define class_create create_class
#define class_destroy destroy_class
#define cnc_irq_map map_irq
#define request_irq register_irq
#define free_irq unregister_irq
#define misc_register register_misc
#define misc_deregister unregister_misc
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#define unregister_chrdev bad_unregister
#pragma push_macro("put_user")
#pragma push_macro("__put_user")
#undef put_user
#undef __put_user
#define put_user(v,p) resource_put(v,(u32 __user *)(p))
#define __put_user(v,p) resource_unchecked_put(v,(u32 __user *)(p))
#include "cnc-audio-resource-body.h"
#pragma pop_macro("__put_user")
#pragma pop_macro("put_user")
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef readl
#undef writel
#undef request_firmware
#undef release_firmware
#undef platform_device_register_simple
#undef platform_device_unregister
#undef class_create
#undef class_destroy
#undef cnc_irq_map
#undef request_irq
#undef free_irq
#undef misc_register
#undef misc_deregister
#undef cnc_proc_create
#undef cnc_proc_remove
#undef unregister_chrdev

static struct file *open_misc_node(struct miscdevice *device)
{
	struct path parent;struct dentry *child;int ret;char path[64];struct file *file;
	snprintf(path,sizeof(path),"/dev/audio-resource-%u",node_count++);
	scoped_with_init_fs() {
		child=start_creating_path(AT_FDCWD,path,&parent,0);if(IS_ERR(child))return ERR_CAST(child);
		ret=vfs_mknod(mnt_idmap(parent.mnt),d_inode(parent.dentry),child,S_IFCHR|0600,MKDEV(10,device->minor),NULL);
		end_creating_path(&parent,child);
	}
	if(ret)return ERR_PTR(ret);
	scoped_with_init_fs()file=filp_open(path,O_RDWR,0);
	return file;
}
struct handle {struct file *file;};
static void close_handle(void *data){struct handle *h=data;if(h->file){filp_close(h->file,NULL);h->file=NULL;flush_delayed_fput();}}
static struct handle *manage_file(struct kunit *test,struct file *file)
{
	KUNIT_ASSERT_FALSE(test,IS_ERR(file));struct handle *h=kunit_kzalloc(test,sizeof(*h),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,h);
	h->file=file;KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,close_handle,h),0);return h;
}
static bool resources_empty(void)
{
	return !model->memory_root.child&&!model->claimed[0]&&!model->claimed[1]&&!model->mapped[0]&&!model->mapped[1]&&!model->irq&&!model->misc&&!model->proc&&!model->class&&!model->platform;
}
static void repair_baseline(void)
{
	/* Called only after assertions record leaks. Prevent unsafe old cleanup
	 * and actual framework objects from contaminating subsequent vectors.
	 */
	if(model->proc){cnc_proc_remove("audio_io",NULL);model->proc=false;}
	if(model->misc){misc_deregister(model->miscdev);model->misc=false;}
	if(model->irq){free_irq(model->virq,NULL);model->irq=false;}
	if(!IS_ERR_OR_NULL(model->class)){class_destroy(model->class);model->class=NULL;}
	if(!IS_ERR_OR_NULL(model->platform)){platform_device_unregister(model->platform);model->platform=NULL;}
	for(unsigned int i=0;i<2;i++) {
		model->mapped[i]=false;
		if(model->claimed[i]){__release_region(&model->memory_root,i?AUDIO_STUFF_REGION:CSM_AUDIO_REG_BASE,i?AUDIO_STUFF_SIZE:CSM_AUDIO_REG_SIZE);model->claimed[i]=false;}
	}
	cnc_audio_reg_base=audmcu_base=NULL;audio_pdev=NULL;cnc_audio_class=NULL;cnc_audio_proc_entry=NULL;
}
static void cleanup(void *unused)
{
	model->hold_copy=model->hold_read=false;complete_all(&model->release);
	cnc_audio_exit();repair_baseline();
	if(model->proc_mount)kern_unmount(model->proc_mount);
	if(model->virq)irq_dispose_mapping(model->virq);
	if(model->domain)irq_domain_remove(model->domain);
	if(model->node)irq_domain_free_fwnode(model->node);
	if(model->mm)mmput(model->mm);
	for(unsigned int i=0;i<2;i++)vfree(model->buffers[i]);
}
static int init_case(struct kunit *test)
{
	int ret;wait_for_initramfs();model=kunit_kzalloc(test,sizeof(*model),GFP_KERNEL);if(!model)return -ENOMEM;
	model->memory_root=(struct resource){.name="audio-fixture-memory",.start=0,.end=UINT_MAX,.flags=IORESOURCE_MEM};
	init_completion(&model->entered);init_completion(&model->release);
	ret=kunit_add_action_or_reset(test,cleanup,NULL);if(ret)return ret;
	model->buffers[0]=vzalloc(CSM_AUDIO_REG_SIZE);model->buffers[1]=vzalloc(AUDIO_STUFF_SIZE);
	if(!model->buffers[0]||!model->buffers[1])return -ENOMEM;
	for(unsigned int i=0;i<3;i++) {
		model->fw[i].size=i?4:0x8000;model->fw[i].data=kunit_kzalloc(test,model->fw[i].size,GFP_KERNEL);
		if(!model->fw[i].data)return -ENOMEM;
	}
	model->node=irq_domain_alloc_named_fwnode("audio-resource-domain");if(!model->node)return -ENOMEM;
	model->domain=irq_domain_create_linear(model->node,32,&domain_ops,model);if(!model->domain)return -ENOMEM;
	model->virq=irq_create_mapping(model->domain,21);if(!model->virq)return -ENOMEM;
	model->user=(void __user *)kunit_vm_mmap(test,NULL,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,0);
	if(IS_ERR_OR_NULL(model->user))return -ENOMEM;
	/* get_task_mm deliberately excludes PF_KTHREAD, including KUnit. */
	model->mm=current->mm;if(!model->mm)return -ENOMEM;mmget(model->mm);
	model->early_misc=model->early_proc=true;
	return 0;
}
static struct file *proc_file(struct kunit *test)
{
	if(!model->proc_mount) {
		struct file_system_type *type=get_fs_type("proc");KUNIT_ASSERT_NOT_NULL(test,type);
		model->proc_mount=kern_mount(type);put_filesystem(type);KUNIT_ASSERT_FALSE(test,IS_ERR(model->proc_mount));
	}
	struct path root={.mnt=model->proc_mount,.dentry=model->proc_mount->mnt_root};
	return file_open_root(&root,"audio_io",O_WRONLY,0);
}
static ssize_t command(struct file *file,const void *text,size_t size)
{
	loff_t position=0;if(copy_to_user(model->user,text,size))return -EFAULT;
	return file->f_op->write(file,model->user,size,&position);
}
static void all_registration_failures_unwind_and_allow_retry(struct kunit *test)
{
	const int errors[]={0,-EBUSY,-ENOMEM,-EBUSY,-ENOMEM,-ENOMEM,-ENOMEM,-ENXIO,-EBUSY,-EBUSY,-ENOMEM};
	for(unsigned int failure=CLAIM0;failure<=PROC;failure++) {
		model->failure=failure;int ret=cnc_audio_init();
		KUNIT_EXPECT_EQ_MSG(test,ret,errors[failure],"stage %u",failure);
		KUNIT_EXPECT_TRUE_MSG(test,resources_empty(),"stage %u",failure);
		KUNIT_EXPECT_FALSE_MSG(test,model->invalid,"stage %u",failure);
		if(!resources_empty())repair_baseline();
		model->failure=NONE;KUNIT_ASSERT_EQ_MSG(test,cnc_audio_init(),0,"retry %u",failure);
		cnc_audio_exit();KUNIT_EXPECT_TRUE(test,resources_empty());
		if(!resources_empty())repair_baseline();
	}
	kunit_info(test,"Audio resource failure stages: 10\n");
}
static void partial_publication_rejects_misc_and_proc_before_backend_admission(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);
	KUNIT_EXPECT_EQ(test,model->early_misc_result,-ENODEV);KUNIT_EXPECT_EQ(test,model->early_proc_result,-ENODEV);
	KUNIT_EXPECT_EQ(test,model->early_requests,0U);KUNIT_EXPECT_EQ(test,model->requests,0U);KUNIT_EXPECT_FALSE(test,model->invalid);
	unsigned int calls=model->resource_calls;KUNIT_EXPECT_EQ(test,cnc_audio_init(),-EBUSY);KUNIT_EXPECT_EQ(test,model->resource_calls,calls);
	struct handle *h=manage_file(test,open_misc_node(&csdrv_audio_miscdev));
	KUNIT_EXPECT_PTR_EQ(test,h->file->private_data,&csdrv_audio_miscdev);KUNIT_EXPECT_EQ(test,model->requests,3U);
	close_handle(h);KUNIT_EXPECT_EQ(test,model->releases,3U);
}
static void immediate_irq_uses_live_maps_and_teardown_frees_it_before_unmapping(struct kunit *test)
{
	model->early_irq=true;KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);
	KUNIT_EXPECT_EQ(test,irq_audio_silence_detection,1U);
	cnc_audio_exit();KUNIT_EXPECT_TRUE(test,resources_empty());KUNIT_EXPECT_EQ(test,model->irq_frees,1U);
	KUNIT_EXPECT_PTR_EQ(test,irq_to_desc(model->virq)->action,NULL);KUNIT_EXPECT_FALSE(test,model->invalid);
	KUNIT_EXPECT_EQ(test,model->bad_unregister,0U);
}
static void stopped_files_reject_io_and_block_backend_reuse_until_last_close(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);
	struct handle *first=manage_file(test,open_misc_node(&csdrv_audio_miscdev));
	struct handle *duplicate=manage_file(test,get_file(first->file));
	struct handle *second=manage_file(test,open_misc_node(&csdrv_audio_miscdev));
	KUNIT_EXPECT_EQ(test,process_num,2U);cnc_audio_exit();
	KUNIT_EXPECT_TRUE(test,resources_empty());KUNIT_EXPECT_EQ(test,model->releases,3U);
	KUNIT_EXPECT_EQ(test,first->file->f_op->unlocked_ioctl(first->file,CSAUD_IOC_GET_AUDIO_REG_ADDR,(unsigned long)model->user),-ENODEV);
	KUNIT_EXPECT_EQ(test,vfs_poll(first->file,NULL),(__poll_t)(POLLERR|POLLHUP));
	KUNIT_EXPECT_EQ(test,cnc_audio_init(),-EBUSY);
	unsigned int writes=model->writes;close_handle(first);close_handle(duplicate);
	KUNIT_EXPECT_EQ(test,process_num,1U);KUNIT_EXPECT_EQ(test,cnc_audio_init(),-EBUSY);
	close_handle(second);KUNIT_EXPECT_EQ(test,model->writes,writes);KUNIT_EXPECT_EQ(test,process_num,0U);
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);cnc_audio_exit();KUNIT_EXPECT_TRUE(test,resources_empty());KUNIT_EXPECT_FALSE(test,model->invalid);
}
static void proc_parsing_is_bounded_and_stopped_files_cannot_read_mmio(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);struct handle *h=manage_file(test,proc_file(test));
	const char *bad[]={"","rl","rl -1","rl 100000","rl b1300000","rl 1001","rl b1201000 extra","print","unknown"};
	for(unsigned int i=0;i<ARRAY_SIZE(bad);i++) {
		unsigned int reads=model->reads;KUNIT_EXPECT_LT_MSG(test,command(h->file,bad[i],strlen(bad[i])),0L,"%s",bad[i]);KUNIT_EXPECT_EQ(test,model->reads,reads);
	}
	const char nul[]="rl 1000\0extra";KUNIT_EXPECT_EQ(test,command(h->file,nul,sizeof(nul)-1),-EINVAL);
	char oversized[128];memset(oversized,'x',sizeof(oversized));KUNIT_EXPECT_EQ(test,command(h->file,oversized,sizeof(oversized)),-E2BIG);
	const char relative[]="rl 1004\n",absolute[]="rl b1201004\n";
	KUNIT_EXPECT_EQ(test,command(h->file,relative,sizeof(relative)-1),(ssize_t)sizeof(relative)-1);
	KUNIT_EXPECT_EQ(test,command(h->file,absolute,sizeof(absolute)-1),(ssize_t)sizeof(absolute)-1);
	cnc_audio_exit();unsigned int reads=model->reads;
	KUNIT_EXPECT_LT(test,command(h->file,relative,sizeof(relative)-1),0L);KUNIT_EXPECT_EQ(test,model->reads,reads);KUNIT_EXPECT_FALSE(test,model->invalid);
}
struct worker {struct completion started,done;bool shutdown,proc;struct file *file;long result;struct task_struct *task;};
static int run_worker(void *data)
{
	struct worker *w=data;complete(&w->started);
	if(w->shutdown)cnc_audio_exit();
	else {
		kthread_use_mm(model->mm);
		if(w->proc){const char text[]="rl 1004\n";w->result=command(w->file,text,sizeof(text)-1);}
		else w->result=w->file->f_op->unlocked_ioctl(w->file,CSAUD_IOC_GET_AUDIO_REG_ADDR,(unsigned long)model->user);
		kthread_unuse_mm(model->mm);
	}
	complete_all(&w->done);return 0;
}
static void stop_worker(void *data){struct task_struct *t=data;kthread_stop(t);put_task_struct(t);}
static struct worker *worker(struct kunit *test,struct file *file,bool shutdown,bool proc)
{
	struct worker *w=kunit_kzalloc(test,sizeof(*w),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,w);
	w->file=file;w->shutdown=shutdown;w->proc=proc;init_completion(&w->started);init_completion(&w->done);
	struct task_struct *task=kthread_create(run_worker,w,"audio-resource-worker");KUNIT_ASSERT_FALSE(test,IS_ERR(task));get_task_struct(task);
	w->task=task;KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_worker,task),0);wake_up_process(task);return w;
}
static void expect_blocked(struct kunit *test,struct worker *w)
{
	unsigned long deadline=jiffies+HZ,inactive=0;
	do {
		if(completion_done(&w->done))break;
		inactive=wait_task_inactive(w->task,TASK_UNINTERRUPTIBLE);
		if(inactive)break;
		cond_resched();
	} while(time_before(jiffies,deadline));
	KUNIT_EXPECT_NE(test,inactive,0UL);
}
static void shutdown_waits_for_an_active_ioctl_usercopy(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);struct handle *h=manage_file(test,open_misc_node(&csdrv_audio_miscdev));
	model->hold_copy=true;struct worker *io=worker(test,h->file,false,false);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&model->entered,HZ),0UL);
	struct worker *exit=worker(test,NULL,true,false);KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&exit->started,HZ),0UL);
	expect_blocked(test,exit);
	KUNIT_EXPECT_FALSE(test,completion_done(&exit->done));KUNIT_EXPECT_TRUE(test,model->mapped[0]&&model->mapped[1]);
	complete_all(&model->release);KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&io->done,4*HZ),0UL);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&exit->done,4*HZ),0UL);model->hold_copy=false;
	KUNIT_EXPECT_EQ(test,io->result,0L);KUNIT_EXPECT_TRUE(test,resources_empty());KUNIT_EXPECT_FALSE(test,model->invalid);
}
static void proc_rundown_and_shutdown_do_not_deadlock_the_lifecycle_mutex(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test,cnc_audio_init(),0);struct handle *h=manage_file(test,proc_file(test));
	model->hold_read=true;struct worker *io=worker(test,h->file,false,true);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&model->entered,HZ),0UL);
	struct worker *exit=worker(test,NULL,true,false);KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&exit->started,HZ),0UL);
	expect_blocked(test,exit);
	KUNIT_EXPECT_FALSE(test,completion_done(&exit->done));KUNIT_EXPECT_TRUE(test,model->mapped[0]&&model->mapped[1]);
	complete_all(&model->release);KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&io->done,4*HZ),0UL);
	KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&exit->done,4*HZ),0UL);model->hold_read=false;
	KUNIT_EXPECT_EQ(test,io->result,8L);KUNIT_EXPECT_TRUE(test,resources_empty());KUNIT_EXPECT_FALSE(test,model->invalid);
}
static void unavailable_backends_reject_control_and_poll_without_mmio(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test,cnc_audio_open(NULL,NULL),-ENODEV);
	KUNIT_EXPECT_EQ(test,cnc_audio_ioctl(NULL,NULL,CSAUD_IOC_GET_AUDIO_REG_ADDR,(unsigned long)model->user),-ENODEV);
	KUNIT_EXPECT_EQ(test,cnc_audio_poll(NULL,NULL),(unsigned int)(POLLERR|POLLHUP));
	const char command[]="rl b1201000\n";
	KUNIT_EXPECT_EQ(test,cnc_audio_proc_write(NULL,command,sizeof(command)-1,NULL),-ENODEV);
	KUNIT_EXPECT_EQ(test,model->requests,0U);KUNIT_EXPECT_EQ(test,model->reads|model->writes,0U);
}
static struct kunit_case cases[]={
	KUNIT_CASE(all_registration_failures_unwind_and_allow_retry),
	KUNIT_CASE(partial_publication_rejects_misc_and_proc_before_backend_admission),
	KUNIT_CASE(immediate_irq_uses_live_maps_and_teardown_frees_it_before_unmapping),
	KUNIT_CASE(stopped_files_reject_io_and_block_backend_reuse_until_last_close),
	KUNIT_CASE(proc_parsing_is_bounded_and_stopped_files_cannot_read_mmio),
	KUNIT_CASE(shutdown_waits_for_an_active_ioctl_usercopy),
	KUNIT_CASE(proc_rundown_and_shutdown_do_not_deadlock_the_lifecycle_mutex),
	KUNIT_CASE(unavailable_backends_reject_control_and_poll_without_mmio),{}
};
static struct kunit_suite suite={.name="cnc1800l-audio-resources",.init=init_case,.test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
