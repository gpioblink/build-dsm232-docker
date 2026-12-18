// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux control/lifetime primitives; only the transmitter, security
 * MMIO and deliberate failure/scheduling points are fixtures.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/mman.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include "cnc-hdmi-headers.h"
#include "../../drivers/celestial/hdmi/hdmi_i2c.h"
#include "../../drivers/celestial/hdmi/SiIVRTables.c"
#include "cnc-hdmi-sdk.h"
#include "cnc-hdmi-df-timings.h"
#include "../../drivers/celestial/hdmi/cnc-hdmi-cec-edid.h"
#include "cec-vectors.h"
void siiTXSetVendorSpecificInfoFramePacket(int);

enum failure { OK, ALLOC, CHRDEV, CLASS, NODE, CLAIM, MAP, THREAD };
struct hdmi_model {
	enum failure failure;
	bool allocated, chrdev, class, node, claimed, mapped, invalid, worker;
	bool hold, one_touch_fail, infoframe_fail, poll_linked;
	unsigned int ticks, callbacks, off, sends, post_on_copy, polls, wakes;
	wait_queue_entry_t poll_entry;
	u32 registers[0x2000 / 4], secure[4];
	u8 avi[13];
	struct completion entered, resume, tick;
	struct mm_struct *mm;
	void __user *user;
};
static struct hdmi_model *model;
static Type_EDID_Descriptors EDID_Data;
static unsigned short cec_physical;
static unsigned int cec_writes;
unsigned short SI_CecGetDevicePA(void) { return cec_physical; }
void SI_CecSetDevicePA(unsigned short value) { cec_physical = value; cec_writes++; }
#include "cnc-hdmi-cec-body.h"
siiTXParameter siiTX;
BYTE *EDID_Raw_Data;
int EDID_Raw_Data_Length;
int outputmode = -1;
CSTVOUT_HDMI_CEC_RECEIVE_MESSAGE cec_recv_msg;
static bool hdmi_ready;
static struct mutex hdmi_lock;
extern HDMI_DEV *hdmi_dev;
extern unsigned int PictureAspectRatio, rgb_limited_range;
static void check(bool condition) { if (!condition) model->invalid = true; }

static void *test_alloc(size_t size, gfp_t flags)
{
	void *p;
	check(!model->allocated);
	if (model->failure == ALLOC) return NULL;
	p = kzalloc(size, flags); if (p) model->allocated = true;
	return p;
}
static void test_free(const void *pointer)
{
	if (pointer && pointer == hdmi_dev) {
		check(model->allocated); model->allocated = false;
	}
	kfree(pointer);
}
static int test_chrdev(unsigned int major, const char *name, const struct file_operations *fops)
{
	int ret;
	check(model->allocated && !model->chrdev);
	if (model->failure == CHRDEV) return -EBUSY;
	ret = register_chrdev(major, name, fops); if (!ret) model->chrdev = true;
	return ret;
}
static void test_unreg(unsigned int major, const char *name)
{
	check(model->chrdev && !model->class);
	unregister_chrdev(major, name); model->chrdev = false;
}
static struct class *test_class(const char *name)
{
	struct class *class;
	check(model->chrdev && !model->class);
	if (model->failure == CLASS) return ERR_PTR(-ENOMEM);
	class = class_create(name); if (!IS_ERR(class)) model->class = true;
	return class;
}
static void test_destroy_class(const struct class *class)
{
	check(model->class && !model->node);
	class_destroy(class); model->class = false;
}
static struct device *test_device(const struct class *class, struct device *parent,
		dev_t dev, void *data, const char *name)
{
	struct device *device;
	check(model->class && !model->node && !strcmp(name, "cnc_hdmi"));
	if (model->failure == NODE) return ERR_PTR(-ENOMEM);
	device = device_create(class, parent, dev, data, "%s", name);
	if (!IS_ERR(device)) model->node = true;
	return device;
}
static void test_destroy_device(const struct class *class, dev_t dev)
{
	check(model->node);
	device_destroy(class, dev); model->node = false;
}
static struct resource *test_claim(resource_size_t start, resource_size_t size, const char *name)
{
	struct resource *resource;
	check(start == 0xfffff010 && size == 0x10 && !model->claimed);
	if (model->failure == CLAIM) return NULL;
	resource = request_mem_region(start, size, name);
	if (resource) model->claimed = true;
	return resource;
}
static void test_release(resource_size_t start, resource_size_t size)
{
	check(model->claimed && !model->mapped);
	release_mem_region(start, size); model->claimed = false;
}
static void __iomem *test_map(resource_size_t start, size_t size)
{
	check(start == 0xfffff010 && size == 0x10 && model->claimed && !model->mapped);
	if (model->failure == MAP) return NULL;
	model->mapped = true;
	return (void __iomem *)model->secure;
}
static void test_unmap(volatile void __iomem *address)
{
	check(address == (void __iomem *)model->secure && model->mapped);
	model->mapped = false;
}
static u32 test_readl(const volatile void __iomem *address)
{
	unsigned long a = (unsigned long)address, base = (unsigned long)model->registers;
	if (a == (unsigned long)&model->secure[1]) {
		check(model->mapped && model->claimed);
		return model->secure[1];
	}
	check(a >= base && a + 4 <= base + sizeof(model->registers) && !(a & 3));
	return *(u32 *)address;
}
static void test_writel(u32 value, volatile void __iomem *address)
{
	unsigned long a = (unsigned long)address, base = (unsigned long)model->registers;
	check(a >= base && a + 4 <= base + sizeof(model->registers) && !(a & 3));
	*(u32 *)address = value;
}
static int quiet_worker(void *unused)
{
	while (!kthread_should_stop()) msleep(1);
	return 0;
}
static struct task_struct *test_thread(int (*function)(void *), void *arg, const char *name)
{
	check(model->node && !model->mapped && !model->claimed && !hdmi_ready);
	if (model->failure == THREAD) return ERR_PTR(-EAGAIN);
	return kthread_create(model->worker ? function : quiet_worker, arg, "%s", name);
}
static unsigned long test_copy_to_user(void __user *to, const void *from, unsigned long size)
{
	unsigned int event = model->post_on_copy;
	model->post_on_copy = 0;
	if (event) hdmi_wake_up(event);
	return copy_to_user(to, from, size);
}

/* Pure initialization/mode mapping bodies are actual SDK-derived production
 * code. Transmitter/CEC/EDID execution below is explicitly substituted.
 */
#include "cnc-hdmi-initial.h"
void siiTXTaskHandler(void)
{
	lockdep_assert_held(&hdmi_lock);
	model->ticks++;
	hdmi_wake_up(HDMI_EVENT_HPD_HIGH);
	complete(&model->tick);
	if (READ_ONCE(model->hold)) {
		complete(&model->entered);
		if (!wait_for_completion_timeout(&model->resume, 2 * HZ)) model->invalid = true;
	}
}
void siiTXWakeUp(BOOL on) { model->callbacks++; if (!on) model->off++; }
void siiTX_HDMI_Init(void) { model->callbacks++; }
void siiTXInitAudioPart(void) { model->callbacks++; }
void siiTXSetAudioPath(void) { model->callbacks++; }
void siiTXSetAudioInfoFramePacket(void) { model->callbacks++; }
BYTE siiTXSendInfoFrame(BYTE type, BYTE *data)
{
	check(type == AVI_TYPE); memcpy(model->avi, data, sizeof(model->avi));
	return 0;
}
void siiTXSetVendorSpecificInfoFramePacket(int format) { model->callbacks++; }
BOOL siiTXEnableInfoFrame(BYTE type) { model->callbacks++; return !model->infoframe_fail; }
BOOL siiTXDisableInfoFrame(BYTE type) { model->callbacks++; return !model->infoframe_fail; }
unsigned char SI_CecInit(void) { model->callbacks++; return 1; }
void EnableCECSupport(void) { model->callbacks++; }
void DisableCECSupport(void) { model->callbacks++; }
void clear_capture_id(void) { model->callbacks++; }
int CECIsSupported(void) { return 1; }
int si_CecCheckTaskStatus(void) { return 2; }
unsigned char SI_CecOneTouchPlay(void) { model->callbacks++; return !model->one_touch_fail; }
void SI_CecSetSrcLA(uint8_t address) { model->callbacks++; }
void SI_CecSetCaptureID(uint8_t capture[2]) { model->callbacks++; }
CSTVOUT_HDMI_CEC_TX_ACK si_CecGetACKStatus(void) { return HDMI_CEC_TX_ACKED; }
void si_CecClearTxStatus(void) { model->callbacks++; }
void si_CecSendMessage_api(uint8_t opcode, uint8_t dest, uint8_t count, uint8_t *args)
{
	check(count <= 15 && dest <= 15); model->sends++;
	hdmi_wake_up(HDMI_EVENT_CEC_MSG);
}

#define CNC_IOCTL_WRAPPER(function) \
static long function##_unlocked(struct file *file, unsigned int cmd, unsigned long arg) \
{ return function(file_inode(file), file, cmd, arg); }
#define VA_HDMI_BASE ((void __iomem *)model->registers)
#undef kzalloc
#define kzalloc test_alloc
#define kfree test_free
#define register_chrdev test_chrdev
#define unregister_chrdev test_unreg
#undef class_create
#define class_create test_class
#define class_destroy test_destroy_class
#define device_create test_device
#define device_destroy test_destroy_device
#undef request_mem_region
#define request_mem_region test_claim
#undef release_mem_region
#define release_mem_region test_release
#undef ioremap
#undef iounmap
#define ioremap test_map
#define iounmap test_unmap
#undef readl
#define readl test_readl
#undef writel
#define writel test_writel
#undef kthread_create
#define kthread_create test_thread
#define copy_to_user test_copy_to_user
#include "cnc-hdmi-body.h"
#undef kzalloc
#undef kfree
#undef copy_to_user
#include "cnc-hdmi-mmio.h"

/* Only the register/FIFO/status/time peer is substituted. These include the
 * complete production void transport and checked EDID caller bodies.
 */
#include "../../drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "cnc-hdmi-ddc-sdk.h"
#define CNC_DDC_PAUSE_US 2000
#include "ddc-model.h"
TmpDType TmpD;
#undef udelay
#define udelay(usecs) ((void)ddc_pause(usecs))
#include "cnc-hdmi-ddc-body.h"
#undef udelay

static void ddc_check_vector(struct kunit *test, unsigned int id)
{
	MDDCType command;
	u8 storage[257], *data=storage+1;
	u32 record[17], expected[17];
	unsigned int length=ddc_length(id), api=id>=17 && id<=20;
	u8 *header=api?(u8 *)&TmpD:(u8 *)&command;

	ddc_begin(id);
	memset(&command,0xa5,sizeof(command));memset(&TmpD,0xa5,sizeof(TmpD));
	command.SlaveAddr=0xa0;command.Offset=0;command.RegAddr=0x80;
	command.NBytesLSB=length;command.NBytesMSB=(id==15 || id==21)?1:0;
	command.Dummy=0;command.Cmd=2;
	memset(storage,0xa5,sizeof(storage));data[-1]=0x5a;EDID_ERROR=0xa5;
	u32 result=0xffffffffU;
	if(api)result=BlockReadEDID(length,0x80,data);
	else BlockRead_MDDC(&command,id==16?NULL:data);
	record[0]=id;record[1]=api;record[2]=result;record[3]=EDID_ERROR;
	record[4]=header[3];record[5]=ddc.reads;record[6]=ddc.fifo;
	record[7]=ddc.statuses;record[8]=ddc.delays;record[9]=ddc.usecs;
	record[10]=ddc.writes;record[11]=ddc.cp;record[12]=ddc.encryption;
	record[13]=ddc.invalid+(data[-1]!=0x5a)+(data[length]!=0xa5);record[14]=ddc.trace;
	record[15]=record[16]=2166136261U;
	for(unsigned int i=0;i<length;i++)record[15]=(record[15]^data[i])*16777619U;
	for(unsigned int i=0;i<7;i++)record[16]=(record[16]^header[i])*16777619U;
	ddc_expected(id,expected);
	for(unsigned int i=0;i<14;i++)KUNIT_EXPECT_EQ_MSG(test,record[i],expected[i],"vector %u field %u",id,i);
	/* The SDK binary's existing pause is 1200 us; kernel source uses 2000.
	 * Data/header bytes always match, as do full traces without waits.
	 */
	for(unsigned int i=14;i<17;i++)
		if(i!=14 || !ddc.delays)KUNIT_EXPECT_EQ_MSG(test,record[i],sdk_ddc_records[id][i],"ARM vector %u field %u",id,i);
}

static void ddc_reads_preserve_sdk_success_traces_and_bound_each_transfer(struct kunit *test)
{
	static const unsigned int ids[]={0,1,2,3,4,5,6,13,17,20};
	for(unsigned int i=0;i<ARRAY_SIZE(ids);i++)ddc_check_vector(test,ids[i]);
}

static void ddc_faults_reach_edid_callers_and_preserve_sdk_recovery_order(struct kunit *test)
{
	static const unsigned int ids[]={7,8,9,10,11,12,14,15,16,18,19,21};
	for(unsigned int i=0;i<ARRAY_SIZE(ids);i++)ddc_check_vector(test,ids[i]);
}

static void close_file(void *file) { filp_close(file, NULL); flush_delayed_fput(); }
static void cleanup(void *argument)
{
	struct kunit *test = argument;

	WRITE_ONCE(model->hold, false); complete_all(&model->resume);
	cnc_hdmi_exit();
	if (model->poll_linked) {
		remove_wait_queue(&hdmi_wait_queue, &model->poll_entry);
		model->poll_linked = false;
	}
	KUNIT_EXPECT_NULL(test, hdmi_dev);
	KUNIT_EXPECT_NULL(test, hdmi_class);
	KUNIT_EXPECT_FALSE(test, hdmi_ready || model->allocated || model->chrdev || model->class ||
		model->node || model->claimed || model->mapped || model->invalid);
}
static int count_poll_wake(wait_queue_entry_t *entry, unsigned int mode, int flags, void *key)
{
	struct hdmi_model *context = entry->private;
	context->wakes++;
	return 0;
}
static int hdmi_case_init(struct kunit *test)
{
	unsigned long user;
	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model) return -ENOMEM;
	init_completion(&model->entered); init_completion(&model->resume); init_completion(&model->tick);
	init_waitqueue_func_entry(&model->poll_entry, count_poll_wake);
	model->poll_entry.private = model;
	user = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!user || IS_ERR_VALUE(user)) return -ENOMEM;
	model->user = (void __user *)user; model->mm = current->mm;
	hdmi_kernel_control = true; outputmode = -1;
	return kunit_add_action_or_reset(test, cleanup, test);
}
static struct file *open_file(struct kunit *test)
{
	struct file *file;
	scoped_with_init_fs() file = filp_open("/dev/cnc_hdmi", O_RDWR, 0);
	if (!IS_ERR(file) && kunit_add_action_or_reset(test, close_file, file)) return ERR_PTR(-ENOMEM);
	return file;
}
static long control(struct file *file, unsigned int cmd) { return file->f_op->unlocked_ioctl(file, cmd, (unsigned long)model->user); }
static void expect_released(struct kunit *test)
{
	KUNIT_EXPECT_NULL(test, hdmi_dev); KUNIT_EXPECT_NULL(test, hdmi_class);
	KUNIT_EXPECT_NULL(test, (void *)hdmi_reg_addr);
	KUNIT_EXPECT_FALSE(test, hdmi_ready || model->allocated || model->chrdev || model->class || model->node || model->claimed || model->mapped || model->invalid);
}
static void default_userspace_mode_does_not_claim_transmitter(struct kunit *test)
{
	hdmi_kernel_control = false;
	KUNIT_EXPECT_EQ(test, cnc_hdmi_init(), 0);
	expect_released(test);
	hdmi_wake_up(HDMI_EVENT_HPD_HIGH);
	KUNIT_EXPECT_EQ(test, hdmi_events, 0U);
	cnc_hdmi_exit();
}
static void init_failure_cleanup_and_retry(struct kunit *test)
{
	static const int errors[] = {0, -ENOMEM, -EBUSY, -ENOMEM, -ENOMEM, -EBUSY, -ENOMEM, -EAGAIN};
	for (int fail = ALLOC; fail <= THREAD; fail++) {
		model->failure = fail;
		KUNIT_EXPECT_EQ(test, cnc_hdmi_init(), errors[fail]);
		expect_released(test);
		model->failure = OK;
		KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
		KUNIT_EXPECT_TRUE(test, hdmi_ready);
		cnc_hdmi_exit(); expect_released(test);
	}
}
static void secure_chip_errors_do_not_enable_hdcp(struct kunit *test)
{
	model->secure[1] = 0;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	KUNIT_EXPECT_EQ(test, siiTXHDCPEnable, 0U);
	KUNIT_EXPECT_EQ(test, cnc_hdmi_init(), -EBUSY);
	cnc_hdmi_exit();
	model->secure[1] = 0x12345678;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	KUNIT_EXPECT_EQ(test, siiTXHDCPEnable, 1U);
}
static void ioctl_usercopy_bounds_and_sdk_layout(struct kunit *test)
{
	struct file *file;
	static const unsigned int reads[] = {HDMI_ENA, HDMI_SET_AUDIO, HDMI_SETMODE, HDMI_CHECKEVENT,
		HDMI_GETEDIDDATALEN, HDMI_CEC_ENABLE, HDMI_ENA_VENDORSPECIFICIF, HDMI_CHECKCECSUPPORT,
		HDMI_CHECKCECSTATUS, HDMI_CEC_SETLA, HDMI_CEC_SETCAPTUREID, HDMI_CEC_GETACKSTATUS,
		HDMI_CEC_SENDMESSAGE, HDMI_CEC_READMESSAGE};
	KUNIT_EXPECT_EQ(test, sizeof(CSTVOUT_HDMI_CEC_SEND_MESSAGE), 28UL);
	KUNIT_EXPECT_EQ(test, sizeof(CSTVOUT_HDMI_CEC_RECEIVE_MESSAGE), 36UL);
	KUNIT_EXPECT_EQ(test, HDMI_SETMODE, 0x40046801U);
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	for (unsigned int i = 0; i < ARRAY_SIZE(reads); i++)
		KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, reads[i], 0), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, control(file, 0x1234), (long)-ENOTTY);
	struct HDMI_VIC_AR mode = {.timing = 30, .ar = 1};
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &mode, sizeof(mode)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_SETMODE), (long)-EINVAL);
	mode.timing = 28;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &mode, sizeof(mode)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_SETMODE), 0L);
	KUNIT_EXPECT_EQ(test, timingvideomode, 28U);
	struct HDMI_Audio_Param audio = {2, 1, 0xb, 99};
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &audio, sizeof(audio)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_SET_AUDIO), (long)-EINVAL);
	audio.AudioChannelId = U32_MAX;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &audio, sizeof(audio)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_SET_AUDIO), 0L);
}
static void cec_payloads_are_bounded_and_callback_is_reentrant(struct kunit *test)
{
	CSTVOUT_HDMI_CEC_SEND_MESSAGE msg = {.dst_la = 15, .opcode = 0x44, .arg_count = 16};
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &msg, sizeof(msg)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CEC_SENDMESSAGE), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, model->sends, 0U);
	msg.arg_count = 15;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &msg, sizeof(msg)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CEC_SENDMESSAGE), 0L);
	KUNIT_EXPECT_EQ(test, model->sends, 1U);
	KUNIT_EXPECT_EQ(test, hdmi_events, (unsigned int)HDMI_EVENT_CEC_MSG);
	model->one_touch_fail = true;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CEC_ONETOUCHPLAY), (long)-EIO);
	model->infoframe_fail = true;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_DIS_VENDORSPECIFICIF), (long)-EIO);
	u32 format = SIDE_BY_SIDE_HALF;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &format, sizeof(format)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_ENA_VENDORSPECIFICIF), (long)-EIO);
}
static void events_survive_failed_copy_and_late_equal_bit(struct kunit *test)
{
	u32 events;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	hdmi_wake_up(HDMI_EVENT_HPD_HIGH);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, HDMI_CHECKEVENT, 0), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, hdmi_events, 1U);
	model->post_on_copy = HDMI_EVENT_HPD_HIGH;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CHECKEVENT), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&events, model->user, sizeof(events)), 0UL);
	KUNIT_EXPECT_EQ(test, events, 1U); KUNIT_EXPECT_EQ(test, hdmi_events, 1U);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CHECKEVENT), 0L);
	KUNIT_EXPECT_EQ(test, hdmi_events, 0U);
}
static void register_event_during_poll(struct file *file, wait_queue_head_t *head, poll_table *table)
{
	check(head == &hdmi_wait_queue); model->polls++;
	check(!model->poll_linked);
	add_wait_queue(head, &model->poll_entry); model->poll_linked = true;
	hdmi_wake_up(HDMI_EVENT_HPD_LOW);
}
static void poll_samples_after_registration_and_reports_teardown(struct kunit *test)
{
	poll_table table;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	init_poll_funcptr(&table, register_event_during_poll);
	KUNIT_EXPECT_TRUE(test, file->f_op->poll(file, &table) & EPOLLIN);
	KUNIT_EXPECT_EQ(test, model->polls, 1U);
	KUNIT_EXPECT_EQ(test, model->wakes, 1U);
	cnc_hdmi_exit();
	KUNIT_EXPECT_EQ(test, model->wakes, 2U);
	KUNIT_EXPECT_TRUE(test, file->f_op->poll(file, NULL) & EPOLLHUP);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_CHECKEVENT), (long)-ENODEV);
}
static void edid_copy_checks_state_and_returns_real_usercopy_errors(struct kunit *test)
{
	u8 actual[128];
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	EDID_Raw_Data = kmalloc(128, GFP_KERNEL); KUNIT_ASSERT_NOT_NULL(test, EDID_Raw_Data);
	memset(EDID_Raw_Data, 0x57, 128); EDID_Raw_Data_Length = 128;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_GETEDIDDATA), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, sizeof(actual)), 0UL);
	KUNIT_EXPECT_MEMEQ(test, actual, EDID_Raw_Data, 128);
	KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, HDMI_GETEDIDDATA, 0), (long)-EFAULT);
	EDID_Raw_Data_Length = -1;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_GETEDIDDATALEN), (long)-EIO);
	EDID_Raw_Data_Length = 128; kfree(EDID_Raw_Data); EDID_Raw_Data = NULL;
	KUNIT_EXPECT_EQ(test, control(file, HDMI_GETEDIDDATA), (long)-EIO);
	EDID_Raw_Data_Length = 0;
}
static void disabled_worker_does_not_touch_transmitter(struct kunit *test)
{
	int enabled = 0;
	model->worker = true;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&model->tick, HZ), 0UL);
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &enabled, sizeof(enabled)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_ENA), 0L);
	unsigned int ticks = model->ticks;
	msleep(30); KUNIT_EXPECT_EQ(test, model->ticks, ticks);
	enabled = 1; reinit_completion(&model->tick);
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &enabled, sizeof(enabled)), 0UL);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_ENA), 0L);
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&model->tick, HZ), 0UL);
}
struct ioctl_task { struct file *file; long ret; bool exiting; struct completion started, done; };
static int control_worker(void *argument)
{
	struct ioctl_task *task = argument;
	kthread_use_mm(model->mm);
	allow_signal(SIGUSR1);
	complete(&task->started);
	if (task->exiting) cnc_hdmi_exit();
	else task->ret = control(task->file, HDMI_GETEDIDDATALEN);
	complete(&task->done);
	kthread_unuse_mm(model->mm);
	return 0;
}
static struct task_struct *start_control_worker(struct ioctl_task *request)
{
	struct task_struct *task = kthread_create_on_node(control_worker, request, NUMA_NO_NODE, "cnc-hdmi-control");
	if (!IS_ERR(task)) {
		get_task_struct(task);
		wake_up_process(task);
	}
	return task;
}
static void worker_serializes_and_ioctl_wait_can_be_interrupted(struct kunit *test)
{
	struct ioctl_task request = {};
	struct task_struct *task;
	model->worker = true; model->hold = true;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	/* Wait for the actual production worker to enter the transmitter stub. */
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&model->entered, HZ), 0UL);
	request.file = &(struct file){.f_op = &hdmi_fops};
	init_completion(&request.started); init_completion(&request.done);
	task = start_control_worker(&request);
	KUNIT_ASSERT_FALSE(test, IS_ERR(task));
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&request.started, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&request.done, msecs_to_jiffies(20)), 0UL);
	send_sig(SIGUSR1, task, 1);
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&request.done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, request.ret, (long)-ERESTARTSYS);
	kthread_stop(task); put_task_struct(task);
	model->hold = false; complete_all(&model->resume);
}
static void teardown_waits_for_worker_and_keeps_open_file_safe(struct kunit *test)
{
	struct ioctl_task request = {.exiting = true};
	model->worker = true;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	struct file *file = open_file(test); KUNIT_ASSERT_FALSE(test, IS_ERR(file));
	model->hold = true;
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&model->entered, HZ), 0UL);
	init_completion(&request.started); init_completion(&request.done);
	struct task_struct *task = start_control_worker(&request);
	KUNIT_ASSERT_FALSE(test, IS_ERR(task));
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&request.started, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&request.done, msecs_to_jiffies(20)), 0UL);
	model->hold = false; complete_all(&model->resume);
	KUNIT_EXPECT_NE(test, wait_for_completion_timeout(&request.done, HZ), 0UL);
	kthread_stop(task); put_task_struct(task);
	expect_released(test);
	KUNIT_EXPECT_EQ(test, control(file, HDMI_GETEDIDDATA), (long)-ENODEV);
	KUNIT_EXPECT_TRUE(test, file->f_op->poll(file, NULL) & EPOLLHUP);
}
static void transmitter_register_banks_use_real_word_accessors(struct kunit *test)
{
	u8 values[255], readback[255];
	static const u8 addresses[] = {0x39, 0x3d, 0xff};
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	for (int i = 0; i < 255; i++) values[i] = i ^ 0x5a;
	for (unsigned int i = 0; i < ARRAY_SIZE(addresses); i++) {
		unsigned int base = addresses[i] == 0x39 ? 0 : addresses[i] == 0xff ? 0x400 : 0x100;
		KUNIT_EXPECT_EQ(test, HDMI_I2C_SeqWrite(addresses[i], 0xfe, values, 255), (u8)255);
		KUNIT_EXPECT_EQ(test, HDMI_I2C_SeqRead(addresses[i], 0xfe, readback, 255), (u8)255);
		KUNIT_EXPECT_MEMEQ(test, values, readback, sizeof(values));
		for (unsigned int j = 0; j < 255; j++) KUNIT_EXPECT_EQ(test, model->registers[base + 0xfe + j], (u32)values[j]);
	}
	/* Preserve the SDK helper's discarded low two address bits. */
	HW_REG_WRITE(0x80400003, 0x12345678);
	KUNIT_EXPECT_EQ(test, HW_REG_READ(0x80400001), 0x12345678U);
}
static void boot_ids_are_translated_before_initialization(struct kunit *test)
{
	for (int boot = 0; boot < 29; boot++) {
		unsigned int timing, aspect;
		outputmode = boot;
		KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
		KUNIT_ASSERT_EQ(test, hdmi_boot_mode(boot, &timing, &aspect), 0);
		if (boot == TVOUT_MODE_1080P25) KUNIT_EXPECT_EQ(test, timing, 29U);
		else if (boot == TVOUT_RGB_800X480_60FPS) KUNIT_EXPECT_EQ(test, timing, 20U);
		else if (boot == TVOUT_RGB_1440X900_60FPS) KUNIT_EXPECT_EQ(test, timing, 21U);
		else KUNIT_EXPECT_EQ(test, timing, (unsigned int)sdk_tvout_hdmi[boot][0]);
		if (boot == TVOUT_RGB_800X480_60FPS || boot == TVOUT_RGB_1440X900_60FPS ||
		    boot == TVOUT_RGB_1280X1024_60FPS) KUNIT_EXPECT_EQ(test, aspect, (unsigned int)HDMI_ASPECT_NONE);
		else KUNIT_EXPECT_EQ(test, aspect, (unsigned int)sdk_tvout_hdmi[boot][1]);
		KUNIT_EXPECT_EQ(test, timingvideomode, timing);
		KUNIT_EXPECT_EQ(test, PictureAspectRatio, aspect);
		KUNIT_EXPECT_EQ(test, cnc_hdmi_initial_aspect(timing), aspect);
		KUNIT_EXPECT_LT(test, siiTX.siiTXInputVideoMode, NMODES);
		if (boot == TVOUT_MODE_720P60) KUNIT_EXPECT_EQ(test, siiTX.siiTXInputVideoMode, (u8)2);
		if (boot == TVOUT_MODE_1080P25) KUNIT_EXPECT_EQ(test, siiTX.siiTXInputVideoMode, (u8)26);
		cnc_hdmi_exit(); expect_released(test);
	}
	outputmode = -1;
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	KUNIT_EXPECT_EQ(test, timingvideomode, 11U);
	KUNIT_EXPECT_EQ(test, siiTX.siiTXInputVideoMode, (u8)2);
	cnc_hdmi_exit();
	outputmode = 29;
	KUNIT_EXPECT_EQ(test, cnc_hdmi_init(), -EINVAL);
	expect_released(test);
}
static void public_modes_match_sdk_or_independent_df_timings(struct kunit *test)
{
	for (unsigned int mode = 0; mode < 29; mode++) {
		siiTXInitParameter(); ChangeInitVideoMode(mode);
		if (mode != 20 && mode != 21 && mode != 22)
			KUNIT_EXPECT_MEMEQ(test, &siiTX, sdk_change_modes[mode], 4);
	}
	static const unsigned int ids[] = {20, 21, 22};
	for (unsigned int i = 0; i < ARRAY_SIZE(ids); i++) {
		const df_out_if_timing *df = &sdk_df_timings[i];
		ChangeInitVideoMode(ids[i]);
		const VModeInfoType *row = &VModeTables[siiTX.siiTXInputVideoMode];
		KUNIT_EXPECT_EQ(test, row->Res.H, (u16)df->mWidth);
		KUNIT_EXPECT_EQ(test, row->Res.V, (u16)df->mHeight);
		KUNIT_EXPECT_EQ(test, row->Tag.Total.Pixels, (u16)df->mHRes);
		KUNIT_EXPECT_EQ(test, row->Tag.Total.Lines, (u16)df->mVRes);
		KUNIT_EXPECT_EQ(test, row->Pos.H, (u16)(df->mHSyncWidth + df->mHSyncBP));
		KUNIT_EXPECT_EQ(test, row->Pos.V, (u16)(df->mVSyncWidth + df->mVSyncBP));
		KUNIT_EXPECT_EQ(test, row->PixClk, (u8)(df->mFreq / 1000));
		/* DF bits invert sync; the SII tag's bits denote positive sync. */
		KUNIT_EXPECT_EQ(test, row->Tag.RefrTypeVHPol, (u8)((df->mVSyncPol ? 0 : 2) | (df->mHSyncPol ? 0 : 1)));
	}
	ChangeInitVideoMode(29);
	KUNIT_EXPECT_EQ(test, VModeTables[siiTX.siiTXInputVideoMode].Tag.VFreq, (u16)2500);
	KUNIT_EXPECT_EQ(test, VModeTables[siiTX.siiTXInputVideoMode].ModeId.Mode_C1, (u8)33);
}
static void avi_vic_and_aspect_are_bounded_for_every_index(struct kunit *test)
{
	for (unsigned int mode = 0; mode < 256; mode++) {
		siiTX.siiTXInputVideoMode = mode;
		for (unsigned int ar = 0; ar <= HDMI_ASPECT_NONE; ar++) {
			unsigned char expected = mode < NMODES ? sdk_vic_reference[mode] : 0;
			PictureAspectRatio = ar;
			if (mode < PC_BASE && ar == HDMI_ASPECT_16x9 && VModeTables[mode].ModeId.Mode_C2)
				expected = VModeTables[mode].ModeId.Mode_C2;
			siiTXSetAVIInfoFramePacket();
			KUNIT_EXPECT_EQ(test, model->avi[3], expected);
			KUNIT_EXPECT_EQ(test, model->avi[1] & 0x30,
				ar == HDMI_ASPECT_4x3 ? 0x10 : ar == HDMI_ASPECT_16x9 ? 0x20 : 0);
		}
	}
}
static int hdmi_suite_init(struct kunit_suite *suite) { wait_for_initramfs(); return 0; }
static void cec_edid_blocks_preserve_the_hdmi_vendor_address(struct kunit *test)
{
	for (unsigned int id = 0; id < CNC_CEC_VECTOR_COUNT; id++) {
		struct cec_vector v;
		u8 input[128];

		cec_vector(id, &v);
		memcpy(input, v.data, sizeof(input));
		memset(&EDID_Data, 0xa5, sizeof(EDID_Data));
		cec_physical = v.initial; cec_writes = 0;
		KUNIT_EXPECT_EQ_MSG(test, Parse861CEC(input), v.result, "vector %u", id);
		KUNIT_EXPECT_EQ_MSG(test, EDID_Data.HDMI_Sink, v.sink, "vector %u", id);
		KUNIT_EXPECT_EQ_MSG(test, EDID_Data.CEC_A_B, v.high, "vector %u", id);
		KUNIT_EXPECT_EQ_MSG(test, EDID_Data.CEC_C_D, v.low, "vector %u", id);
		KUNIT_EXPECT_EQ_MSG(test, cec_physical, v.physical, "vector %u", id);
		KUNIT_EXPECT_EQ_MSG(test, cec_writes, v.writes, "vector %u", id);
		KUNIT_EXPECT_MEMEQ(test, input, v.data, sizeof(input));
	}
}

static void cec_edid_rejects_outside_offsets_and_all_truncated_lengths(struct kunit *test)
{
	u8 input[128] = {2, 3};
	unsigned int cases = 0;

	for (unsigned int end = 1; end < 256; end++) {
		input[2] = end;
		for (unsigned int length = 0; length < 32; length++) {
			struct cnc_hdmi_cec_address result = {0xa55a, 0xa5};
			bool invalid = end < 4 || end > 127 || (end > 4 && length + 5 > end);

			input[4] = 0x60 | length;
			KUNIT_EXPECT_EQ(test, cnc_hdmi_parse_cec(input, &result), invalid ? -1 : 0);
			if (invalid) {
				KUNIT_EXPECT_EQ(test, result.physical, (unsigned short)0xa55a);
				KUNIT_EXPECT_EQ(test, result.hdmi, (u8)0xa5);
			}
			cases++;
		}
	}
	KUNIT_EXPECT_EQ(test, cases, 8160U);
	KUNIT_EXPECT_EQ(test, Parse861CEC(NULL), (u8)255);
}


#include "../../drivers/celestial/hdmi/cnc-hdmi-edid.h"
#include "cnc-hdmi-edid-sdk.h"
#include "edid-vectors.h"
static struct {
	unsigned int id, segment, commands, bases, premature, live;
	u8 *previous;
	int previous_length;
} edid_native;
static void edid_native_observe(void)
{
	if (EDID_Raw_Data!=edid_native.previous || EDID_Raw_Data_Length!=edid_native.previous_length)
		edid_native.premature++;
}
static BYTE edid_native_write(BYTE slave,BYTE reg,BYTE value)
{
	edid_native_observe();
	if (slave!=0x39 || reg!=0xee)return 1;
	if (edid_native.id==19 && !value && edid_native.commands==3)return 1;
	edid_native.segment=value;return 0;
}
static BYTE edid_native_read(BYTE count,BYTE address,BYTE *data)
{
	unsigned int block=edid_native.segment*2+address/128;
	u8 bytes[128];
	edid_native_observe();edid_native.commands++;
	if (!block)edid_native.bases++;
	if (count!=128)return 1;
	edid_block(edid_native.id>=18?1:edid_native.id,block,bytes);
	if (edid_native.id==11 && !block && edid_native.bases>=2){bytes[10]^=1;bytes[127]--;}
	if (edid_native.id==10 && block==1){memcpy(data,bytes,16);return 1;}
	memcpy(data,bytes,128);return 0;
}
static void *edid_native_alloc(size_t size,gfp_t flags)
{
	void *p;
	edid_native_observe();
	if (edid_native.id==18)return NULL;
	p=kmalloc(size,flags);if(p)edid_native.live++;
	return p;
}
static void edid_native_free(const void *p)
{
	if(p)edid_native.live--;
	kfree(p);
}
#define BlockReadEDID edid_native_read
#define hlWriteByte_8BA edid_native_write
#undef kmalloc
#define kmalloc edid_native_alloc
#define kfree edid_native_free
#include "cnc-hdmi-edid-body.h"
#undef BlockReadEDID
#undef hlWriteByte_8BA
#undef kmalloc
#undef kfree

static void edid_native_run(struct kunit *test,unsigned int id)
{
	u32 record[17];unsigned int length=0;
	const u8 *raw;
	edid_native.id=id;edid_native.segment=edid_native.commands=edid_native.bases=edid_native.premature=0;
	edid_native.previous=EDID_Raw_Data;edid_native.previous_length=EDID_Raw_Data_Length;
	memset(&siiTX,0xa5,sizeof(siiTX));memset(&EDID_Data,0xa5,sizeof(EDID_Data));
	siiTX.siiTXInputVideoType=id==17?0:2;siiTX.siiTXOutputState=1;
	siiTX.siiTXHDCPEnable=0;siiTX.is_first_time=1;
	EDID_ERROR=0xa5;cec_physical=0xabcd;cec_writes=0;
	EDIDProcessing();raw=CSTVOUT_GetHDMIEdidRawData(&length);
	KUNIT_EXPECT_PTR_EQ(test,raw,EDID_Raw_Data);
	KUNIT_EXPECT_EQ(test,length,(unsigned int)EDID_Raw_Data_Length);
	KUNIT_EXPECT_EQ(test,edid_native.live,raw?1U:0U);
	KUNIT_EXPECT_EQ(test,edid_native.premature,0U);
	record[0]=id;record[1]=siiTX.siiTXOutputState;record[2]=siiTX.siiTXOutputVideoType;
	record[3]=siiTX.siiTXOutputColorDepth;record[4]=EDID_ERROR;record[5]=length;
	record[6]=EDID_Data.HDMI_Sink;record[7]=EDID_Data.CEC_A_B;record[8]=EDID_Data.CEC_C_D;
	record[9]=cec_physical;record[10]=cec_writes;record[11]=edid_native.premature;
	record[12]=0;record[13]=edid_native.segment;record[14]=edid_native.commands;record[15]=edid_native.bases;
	record[16]=2166136261U;
	for(unsigned int i=0;i<length;i++)record[16]=(record[16]^raw[i])*16777619U;
	if(id<CNC_EDID_VECTOR_COUNT){
		for(unsigned int i=0;i<17;i++)KUNIT_EXPECT_EQ_MSG(test,record[i],sdk_edid_records[id][i],"vector %u field %u",id,i);
		KUNIT_EXPECT_MEMEQ(test,&siiTX,sdk_edid_states[id],16);
	}else{
		KUNIT_EXPECT_NULL(test,raw);KUNIT_EXPECT_EQ(test,length,0U);
		KUNIT_EXPECT_EQ(test,EDID_ERROR,(u8)1);KUNIT_EXPECT_EQ(test,cec_physical,(u16)0xffff);
		KUNIT_EXPECT_EQ(test,siiTX.siiTXOutputState,(u8)(id==18?1:0));
	}
}
static void edid_native_finish(struct kunit *test)
{
	edid_native_free(EDID_Raw_Data);EDID_Raw_Data=NULL;EDID_Raw_Data_Length=0;
	KUNIT_EXPECT_EQ(test,edid_native.live,0U);
}
static void edid_full_snapshots_match_sdk_classification_and_cache(struct kunit *test)
{
	memset(&edid_native,0,sizeof(edid_native));
	for(unsigned int id=0;id<CNC_EDID_VECTOR_COUNT;id++)if(id!=13)edid_native_run(test,id);
	edid_native_finish(test);
}
static void edid_failed_refresh_and_allocation_release_previous_cache_before_retry(struct kunit *test)
{
	static const unsigned int ids[]={1,10,1,7,1,11,1,18,1,19,1};
	memset(&edid_native,0,sizeof(edid_native));
	for(unsigned int i=0;i<ARRAY_SIZE(ids);i++)edid_native_run(test,ids[i]);
	edid_native_finish(test);
}
static void edid_maximum_snapshot_reads_every_segment_and_confirms_base(struct kunit *test)
{
	memset(&edid_native,0,sizeof(edid_native));edid_native_run(test,13);
	KUNIT_EXPECT_EQ(test,EDID_Raw_Data_Length,255*128);
	KUNIT_EXPECT_EQ(test,edid_native.commands,256U);KUNIT_EXPECT_EQ(test,edid_native.segment,0U);
	edid_native_finish(test);
}

/* DVI programming uses the real native helpers. These peers capture only
 * register I/O, physical reset and elapsed delays, as in the ARM SDK probe.
 */
#include "../../drivers/celestial/hdmi/cnc-hdmi-dvi.h"
#include "cnc-hdmi-dvi-sdk.h"
#include "dvi-model.h"
static BYTE dvi_auth;
static unsigned int dvi_input(void) { return siiTX.siiTXInputVideoType; }
static int dvi_i2c_read_byte(BYTE slave, int reg, char *value)
{
	*value = dvi_read(slave, reg); return 0;
}
static int dvi_i2c_write_byte(BYTE slave, unsigned int reg, BYTE value)
{
	return dvi_write(slave, reg, value);
}
static int dvi_i2c_write(BYTE slave, unsigned int reg, BYTE *data, unsigned int count)
{
	for (unsigned int i = 0; i < count; i++) dvi_write(slave, reg + i, data[i]);
	return 0;
}
#define hlReadByte_8BA dvi_read
#define hlWriteByte_8BA dvi_write
#define hdmi_i2c_read_byte dvi_i2c_read_byte
#define hdmi_i2c_write_byte dvi_i2c_write_byte
#define hdmi_i2c_write dvi_i2c_write
#define siiTXHardwareReset dvi_reset
#define DownStreamAuthState dvi_auth
#undef udelay
#undef mdelay
#define udelay(us) dvi_pause(us)
#define mdelay(ms) dvi_pause((ms) * 1000)
#include "cnc-hdmi-dvi-body.h"
#undef mdelay
#undef udelay
#undef DownStreamAuthState
#undef siiTXHardwareReset
#undef hdmi_i2c_write
#undef hdmi_i2c_write_byte
#undef hdmi_i2c_read_byte
#undef hlWriteByte_8BA
#undef hlReadByte_8BA

static void dvi_native_run(struct kunit *test, unsigned int id)
{
	unsigned int record[13];
	BYTE pre[16];
	dvi_begin(id);
	memset(&siiTX, 0xa5, sizeof(siiTX));
	siiTX.siiTXInputClockEdge = 1;
	siiTX.siiTXInputColorDepth = 0; siiTX.siiTXOutputColorDepth = 0;
	siiTX.siiTXOutputMode = 2; siiTX.siiTXOutputState = 5; siiTX.siiTXDEMode = 1;
	siiTX.siiTXHDCPEnable = 0; siiTX.is_first_time = 0; dvi_auth = 9;
	ChangeInitVideoMode(id < 29 ? id + 1 : 11);
	if (id == 30) siiTX.siiTXInputVideoMode = 90;
	if (id == 31) siiTX.siiTXInputVideoMode = 100;
	if (id == 32) siiTX.siiTXInputVideoMode = 255;
	if (id == 33) siiTX.siiTXInputVideoType = 7;
	if (id == 34) siiTX.siiTXInputVideoType = 255;
	if (id >= 35) siiTX.siiTXInputVideoType = id - 35;
	memcpy(pre, &siiTX, 16);
	record[0] = id; record[1] = 0; record[2] = 1;
	record[3] = siiTX.siiTXInputVideoMode; record[4] = siiTX.siiTXInputVideoType;
	dvi_native_siiTX_DVI_Init();
	record[5] = dvi.observed_input; record[6] = dvi_auth; record[7] = dvi.resets;
	record[8] = dvi.sleeps; record[9] = dvi.usecs; record[10] = dvi.invalid;
	record[11] = dvi.trace; record[12] = dvi.events;
	KUNIT_EXPECT_MEMEQ_MSG(test, pre, sdk_dvi_pre[id], 16, "DVI vector %u pre", id);
	KUNIT_EXPECT_MEMEQ_MSG(test, &siiTX, sdk_dvi_states[id], 16, "DVI vector %u state", id);
	KUNIT_EXPECT_MEMEQ_MSG(test, dvi.registers, sdk_dvi_registers[id], 512, "DVI vector %u registers", id);
	for (unsigned int i = 0; i < ARRAY_SIZE(record); i++)
		KUNIT_EXPECT_EQ_MSG(test, record[i], sdk_dvi_records[id][i], "DVI vector %u field %u", id, i);
}
static void dvi_public_modes_and_input_encodings_match_actual_sdk_helpers(struct kunit *test)
{
	for (unsigned int id = 0; id < CNC_DVI_VECTOR_COUNT; id++)
		if (id < 29 || id >= 35) dvi_native_run(test, id);
}
static void dvi_failed_setup_cannot_publish_ready_or_authenticate_before_retry(struct kunit *test)
{
	static const unsigned int ids[] = { 10, 29, 10, 30, 10, 31, 32, 33, 34, 35, 10 };
	for (unsigned int i = 0; i < ARRAY_SIZE(ids); i++) {
		dvi_native_run(test, ids[i]);
		if (ids[i] < 29 || ids[i] >= 35) continue;
		/* Retry from the failure's live state/auth, without reinitializing
		 * either global; only supply a valid timing and input encoding.
		 */
		siiTX.siiTXInputVideoMode = 2; siiTX.siiTXInputVideoType = 2;
		dvi_begin(10); dvi_native_siiTX_DVI_Init();
		KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputState, (BYTE)CABLE_PLUGIN_DVI_OK);
		KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputMode, (BYTE)DVI_Mode);
		KUNIT_EXPECT_EQ(test, dvi_auth, (BYTE)REQ_AUTHENTICATION);
		KUNIT_EXPECT_EQ(test, dvi.invalid, 0U);
		KUNIT_EXPECT_TRUE(test, dvi.registers[0][8] & BIT_TX_PD);
	}
}

/* Real task/interrupt/HPD/wake bodies, with pin/clock/delay peers. CEC/HDCP
 * are disabled. Unrelated EDID/init callbacks must not run in these cases;
 * the actual SDK integration separately executes those full paths.
 */
#include "hotplug-model.h"
static BYTE hpd_auth, hpd_asserted;
static WORD hpd_timeout;
static void hpd_unexpected(void) { plug.invalid++; }
static BYTE hpd_unexpected_byte(void) { plug.invalid++; return 0; }
static int hpd_unexpected_int(void) { plug.invalid++; return 0; }
static void hpd_unexpected_arg(BYTE value) { plug.invalid++; }
static int hpd_cec_disabled(void) { return 0; }
static BYTE hpd_unexpected_cec(BYTE port, BYTE task) { plug.invalid++; return 0; }
static int hpd_i2c_read(BYTE slave, unsigned int reg, char *value)
{ *value = plug_read(slave, reg); return 0; }
static int hpd_i2c_write(BYTE slave, unsigned int reg, BYTE value)
{ return plug_write(slave, reg, value); }
#define hlReadByte_8BA plug_read
#define hlWriteByte_8BA plug_write
#define siiReadBlockHDMI plug_read_block
#define siiWriteBlockHDMI plug_write_block
#define hdmi_i2c_read_byte hpd_i2c_read
#define hdmi_i2c_write_byte hpd_i2c_write
#define clock_tms_clockena plug_clock
#define DownStreamAuthState hpd_auth
#define AssertedDSAuthPart2 hpd_asserted
#define TimeOutForDSAuthPart2 hpd_timeout
#define EDIDProcessing hpd_unexpected
#define siiTX_HDMI_Init hpd_unexpected
#define siiTXInitAudioPart hpd_unexpected
#define HDCPHandler hpd_unexpected
#define CECIsSupported hpd_cec_disabled
#define SI_CecHandler hpd_unexpected_cec
#define siiTXHDCP_AuthenticationPart1 hpd_unexpected
#define siiTXHDCP_GetAuthenticationPart2WDTime hpd_unexpected_int
#define CheckFIFOReady hpd_unexpected_byte
#define CheckEXCEEDED hpd_unexpected_byte
#define SHAHandler hpd_unexpected_byte
#define printAuthState hpd_unexpected
#define siiTXSendCP_Packet hpd_unexpected_arg
#define siiTXSetEncryption hpd_unexpected_arg
#define mdelay(ms) plug_pause((ms) * 1000)
#include "cnc-hdmi-hpd-body.h"
#undef mdelay
#undef siiTXSetEncryption
#undef siiTXSendCP_Packet
#undef printAuthState
#undef SHAHandler
#undef CheckEXCEEDED
#undef CheckFIFOReady
#undef siiTXHDCP_GetAuthenticationPart2WDTime
#undef siiTXHDCP_AuthenticationPart1
#undef SI_CecHandler
#undef CECIsSupported
#undef HDCPHandler
#undef siiTXInitAudioPart
#undef siiTX_HDMI_Init
#undef EDIDProcessing
#undef TimeOutForDSAuthPart2
#undef AssertedDSAuthPart2
#undef DownStreamAuthState
#undef clock_tms_clockena
#undef hdmi_i2c_write_byte
#undef hdmi_i2c_read_byte
#undef siiWriteBlockHDMI
#undef siiReadBlockHDMI
#undef hlWriteByte_8BA
#undef hlReadByte_8BA

static void hpd_prepare(bool connected)
{
	plug_begin(0); plug.hpd = connected;
	memset(&siiTX, 0, sizeof(siiTX));
	siiTX.siiTXOutputState = connected ? CABLE_PLUGIN_DVI_OK : CABLE_UNPLUG_;
	siiTX.siiTXOutputMode = connected ? DVI_Mode : None_Mode;
	siiTX.is_first_time = 1; hpd_auth = REQ_AUTHENTICATION;
	plug.regs[0][8] = connected; plug.regs[0][0x75] = connected ? BIT_INT_HOT_PLUG : 0;
	hdmi_set_ready(true);
}
static void task_detects_unplug_without_an_interrupt_and_posts_one_real_event(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	add_wait_queue(&hdmi_wait_queue, &model->poll_entry); model->poll_linked = true;
	hpd_prepare(true); plug.hpd = 0; plug.pending = 0;
	mutex_lock(&hdmi_lock); hpd_native_siiTXTaskHandler(); mutex_unlock(&hdmi_lock);
	KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputState, (BYTE)CABLE_UNPLUG_);
	KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputMode, (BYTE)None_Mode);
	KUNIT_EXPECT_EQ(test, plug.off, 1U);
	KUNIT_EXPECT_FALSE(test, plug.regs[0][8] & BIT_TX_PD);
	KUNIT_EXPECT_FALSE(test, plug.regs[0][0x75] & BIT_INT_HOT_PLUG);
	KUNIT_EXPECT_EQ(test, hdmi_events, (unsigned int)HDMI_EVENT_HPD_LOW);
	KUNIT_EXPECT_EQ(test, model->wakes, 1U);
	mutex_lock(&hdmi_lock); hpd_native_siiTXTaskHandler(); mutex_unlock(&hdmi_lock);
	KUNIT_EXPECT_EQ(test, plug.off, 1U); KUNIT_EXPECT_EQ(test, model->wakes, 1U);
	plug.hpd = 1;
	mutex_lock(&hdmi_lock); hpd_native_HotPlugInOrOut(); mutex_unlock(&hdmi_lock);
	KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputState, (BYTE)CABLE_PLUGIN_CHECK_EDID);
	KUNIT_EXPECT_EQ(test, plug.on, 1U);
	KUNIT_EXPECT_TRUE(test, plug.regs[0][8] & BIT_TX_PD);
	KUNIT_EXPECT_EQ(test, hdmi_events, (unsigned int)(HDMI_EVENT_HPD_LOW | HDMI_EVENT_HPD_HIGH));
	KUNIT_EXPECT_EQ(test, model->wakes, 2U); KUNIT_EXPECT_EQ(test, plug.invalid, 0U);
}
static void hpd_poll_preserves_every_existing_four_of_five_debounce_decision(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cnc_hdmi_init(), 0);
	for (unsigned int attached = 0; attached < 2; attached++) {
		for (unsigned int samples = 0; samples < 32; samples++) {
			unsigned int highs = hweight32(samples), accept = attached ? highs <= 1 : highs >= 4;
			hpd_prepare(attached);
			plug.pattern = (samples << 1) | !attached; plug.pattern_length = 6;
			mutex_lock(&hdmi_lock);
			if (attached) hpd_native_siiTXHotPlugInOrOutHandler();
			else hpd_native_HotPlugInOrOut();
			mutex_unlock(&hdmi_lock);
			KUNIT_EXPECT_EQ(test, plug.samples, 6U);
			KUNIT_EXPECT_EQ(test, plug.waits, 5U + (!attached && accept));
			KUNIT_EXPECT_EQ(test, plug.usecs, 50000U + (!attached && accept ? 10000U : 0));
			KUNIT_EXPECT_EQ(test, plug.on, (unsigned int)(!attached && accept));
			KUNIT_EXPECT_EQ(test, plug.off, (unsigned int)(attached && accept));
			KUNIT_EXPECT_EQ(test, hdmi_events, accept ? attached ? (unsigned int)HDMI_EVENT_HPD_LOW : (unsigned int)HDMI_EVENT_HPD_HIGH : 0U);
			KUNIT_EXPECT_EQ(test, siiTX.siiTXOutputState, (BYTE)(attached ? accept ? 0 : 7 : accept ? 1 : 0));
			KUNIT_EXPECT_EQ(test, plug.invalid, 0U);
		}
	}
}

#include "../../drivers/celestial/hdmi/cnc-hdmi-auth.h"
#include "cnc-hdmi-ri-sdk.h"
#include "ri-model.h"
static BYTE ri_auth, ri_asserted, ri_mx[8], ri_bksv[5];
static WORD ri_timeout;
static unsigned long ri_part2_start;
#define hlReadByte_8BA ri_read
#define hlWriteByte_8BA ri_write
#define siiReadBlockHDMI ri_read_block
#define siiWriteBlockHDMI ri_write_block
#define DownStreamAuthState ri_auth
#define AssertedDSAuthPart2 ri_asserted
#define TimeOutForDSAuthPart2 ri_timeout
#define tm_start_part2 ri_part2_start
#define MX_TX ri_mx
#define BKSV_DATA ri_bksv
#define udelay(us) ri_pause(us)
#define mdelay(ms) ri_pause((ms) * 1000)
#include "cnc-hdmi-ri-body.h"
#undef mdelay
#undef udelay
#undef MX_TX
#undef BKSV_DATA
#undef tm_start_part2
#undef AssertedDSAuthPart2
#undef TimeOutForDSAuthPart2
#undef DownStreamAuthState
#undef siiWriteBlockHDMI
#undef siiReadBlockHDMI
#undef hlWriteByte_8BA
#undef hlReadByte_8BA

static void ri_native_run(struct kunit *test, unsigned int id, unsigned int hdmi)
{
	unsigned int record[17];
	ri_begin(id, hdmi); ri_auth = REQ_AUTHENTICATION; ri_asserted = 0;
	memset(&TmpD, 0, sizeof(TmpD)); memset(ri_mx, 0, sizeof(ri_mx)); EDID_ERROR = 0;
	ri_native_siiTXHDCP_AuthenticationPart1();
	record[0]=id;record[1]=hdmi;record[2]=0;record[3]=ri_auth;
	record[4]=ri.polls;record[5]=ri.waits;record[6]=ri.escape;record[7]=ri.regs[0][0xf]&1;
	record[8]=ri.regs[0][0x75]&4;record[9]=ri.commands;record[10]=ri.writes;record[11]=ri.invalid;
	record[12]=ri.trace;record[13]=ri.sleeps;record[14]=ri.usecs;record[15]=ri.generation_delays;record[16]=ri_asserted;
	for (unsigned int i = 0; i < 12; i++)
		KUNIT_EXPECT_EQ_MSG(test, record[i], sdk_ri_records[hdmi][id][i], "Ri mode %u vector %u field %u", hdmi, id, i);
	KUNIT_EXPECT_MEMEQ_MSG(test, ri.regs, sdk_ri_registers[hdmi][id], 512, "Ri mode %u vector %u registers", hdmi, id);
	/* Preserve the source/binary's existing AN generator delay difference.
	 * Native helper traces are not normalized into an exact ARM trace match.
	 */
	KUNIT_EXPECT_EQ(test, ri.usecs, sdk_ri_records[hdmi][id][14] + (id != 8 && id != 9 ? 990000U : 0));
	KUNIT_EXPECT_EQ(test, ri.escape, 0U);
	KUNIT_EXPECT_EQ(test, record[16], sdk_ri_records[hdmi][id][16]);
}
static void hdcp_ri_success_boundaries_and_existing_errors_match_sdk(struct kunit *test)
{
	for (unsigned int hdmi = 0; hdmi < 2; hdmi++)
		for (unsigned int id = 0; id < CNC_RI_VECTORS; id++) if (id != 5 && id != 6) ri_native_run(test, id, hdmi);
}
static void hdcp_ri_timeout_returns_without_encrypting_and_allows_retry(struct kunit *test)
{
	for (unsigned int hdmi = 0; hdmi < 2; hdmi++) {
		ri_native_run(test, 5, hdmi); ri_native_run(test, 6, hdmi);
		/* Keep the failed register/state image and provide a responding
		 * receiver on the next request, without resetting the transmitter.
		 */
		ri.id=0;ri.phase=0;ri.phase_reads=ri.polls=ri.waits=ri.escape=0;
		ri_auth=REQ_AUTHENTICATION;ri_native_siiTXHDCP_AuthenticationPart1();
		KUNIT_EXPECT_EQ(test, ri_auth, (BYTE)AUTHENTICATED);
		KUNIT_EXPECT_EQ(test, ri.polls, 1U); KUNIT_EXPECT_EQ(test, ri.invalid, 0U);
		KUNIT_EXPECT_TRUE(test, ri.regs[0][0xf]&BIT_ENC_EN);
	}
}

#include "cnc-hdmi-ddc-auth-sdk.h"
static void ddc_write_native_run(struct kunit *test, unsigned int id)
{
	static const unsigned int lengths[21]={0,1,5,8,16,255,8,8,8,8,8,8,8,8,8,8,1,8,8,0,0};
	MDDCType command;
	BYTE storage[257], *data=storage+1, *bytes=(BYTE *)&command;
	unsigned int record[14], length=lengths[id];

	ri_begin(0,0);ri.write_profile=1;ri.profile=id;
	memset(&command,0xa5,sizeof(command));memset(storage,0xa5,sizeof(storage));
	command.SlaveAddr=0x74;command.Offset=0;command.RegAddr=0x18;command.NBytesLSB=length;
	command.NBytesMSB=id==13 || id==19;command.Dummy=0;command.Cmd=9;
	for(unsigned int i=0;i<length;i++)data[i]=0x50+i*7;
	data[-1]=0x5a;command.PData=id==14 || id==20?NULL:data;EDID_ERROR=0xa5;
	ri_native_BlockWrite_MDDC(id==15?NULL:&command);
	record[0]=id;record[1]=EDID_ERROR;record[2]=command.NBytesLSB;record[3]=command.NBytesMSB;
	record[4]=ri.position;record[5]=ri.transfers;record[6]=ri.status_reads;record[7]=ri.sleeps;
	record[8]=ri.usecs;record[9]=ri.trace;record[10]=ri.invalid+(data[-1]!=0x5a);
	record[11]=record[12]=2166136261U;
	for(unsigned int i=0;i<length;i++)record[11]=(record[11]^data[i])*16777619U;
	for(unsigned int i=0;i<7;i++)record[12]=(record[12]^bytes[i])*16777619U;
	record[13]=ri.regs[0][0xf]&1;
	for(unsigned int i=0;i<14;i++)KUNIT_EXPECT_EQ_MSG(test,record[i],sdk_ddc_write_records[id][i],"write vector %u field %u",id,i);
	KUNIT_EXPECT_EQ(test,data[length],(BYTE)0xa5);
}
static void ddc_writes_preserve_original_success_and_completion_traces(struct kunit *test)
{
	static const unsigned int ids[]={0,1,2,3,4,5,6,17,18,20};
	for(unsigned int i=0;i<ARRAY_SIZE(ids);i++)ddc_write_native_run(test,ids[i]);
}
static void ddc_writes_latch_terminal_errors_and_reject_invalid_buffers(struct kunit *test)
{
	for(unsigned int id=7;id<=16;id++)ddc_write_native_run(test,id);
	ddc_write_native_run(test,19);
}
static void ddc_auth_native_run(struct kunit *test, unsigned int index)
{
	const unsigned int *expected=sdk_ddc_auth_records[index];
	unsigned int record[21],stage=expected[0],status=expected[1],hdmi=expected[2],entry=expected[3];

	ri_begin(0,hdmi);ri.fault_stage=stage;ri.fault_status=status;ri_auth=6;ri_asserted=0;
	memset(&TmpD,0,sizeof(TmpD));memset(ri_mx,0,sizeof(ri_mx));EDID_ERROR=0;
	if(entry==2) {
		ri.phase=2;ri.regs[0][0xf]=1;ri.regs[0][0x75]=4;ri_auth=9;
		ri_native_HDCPHandler();
	} else ri_native_siiTXHDCP_AuthenticationPart1();
	record[0]=stage;record[1]=status;record[2]=hdmi;record[3]=entry;record[4]=ri_auth;
	record[5]=ri.regs[0][0xf]&1;record[6]=ri.regs[0][0x75]&4;record[7]=ri.transfers;
	record[8]=ri.commands;record[9]=ri.writes;record[10]=EDID_ERROR;record[11]=ri.encrypted_after_error;
	record[12]=ri.phase;record[13]=ri.invalid;record[14]=ri.trace;record[15]=ri.sleeps;record[16]=ri.usecs;
	record[17]=ri.polls;record[18]=ri.waits;record[19]=ri.escape;record[20]=ri_asserted;
	for(unsigned int i=0;i<21;i++)if(i!=14 && i!=16)
		KUNIT_EXPECT_EQ_MSG(test,record[i],expected[i],"auth record %u field %u",index,i);
	KUNIT_EXPECT_MEMEQ_MSG(test,ri.regs,sdk_ddc_auth_registers[index],512,"auth record %u registers",index);
	/* Existing read waits differ (2 ms native / 1.2 ms SDK). Both write
	 * waits are 2 ms, and AN generation differs by 990 ms as before.
	 */
	unsigned int read_waits=0;
	if(status==0x10 && (entry==2 || (stage!=3 && stage!=4)))
		read_waits=entry==2?5:(stage==1 || stage==5)?8:stage==6?5:4;
	KUNIT_EXPECT_EQ(test,ri.usecs,expected[16]+(entry==0 && stage>=3?990000U:0)+read_waits*800);
}
static void authentication_aborts_each_failed_ddc_stage_before_using_receive_data(struct kunit *test)
{
	for(unsigned int i=0;i<ARRAY_SIZE(sdk_ddc_auth_records);i++)
		if(sdk_ddc_auth_records[i][3]==0) {
			ddc_auth_native_run(test,i);
			/* Remove the receiver fault and retry from the failed live
			 * registers/EDID flag; no transmitter or model reset.
			 */
			ri.fault_stage=0;ri_auth=REQ_AUTHENTICATION;
			ri_native_siiTXHDCP_AuthenticationPart1();
			KUNIT_EXPECT_EQ(test,ri_auth,(BYTE)AUTHENTICATED);
			KUNIT_EXPECT_TRUE(test,ri.regs[0][0xf]&BIT_ENC_EN);
			KUNIT_EXPECT_EQ(test,EDID_ERROR,(BYTE)0);
			KUNIT_EXPECT_EQ(test,ri.invalid,0U);
		}
}
static void periodic_ri_failures_invalidate_authentication_and_disable_output(struct kunit *test)
{
	for(unsigned int i=0;i<ARRAY_SIZE(sdk_ddc_auth_records);i++)
		if(sdk_ddc_auth_records[i][3]==2)ddc_auth_native_run(test,i);
}

#include "sha-model.h"
#include "cnc-hdmi-sha-sdk.h"
static BYTE sha_auth, sha_error, sha_mx[8], sha_cache[CNC_HDCP_KSV_CACHE_BYTES];
static TmpDType sha_temporary;
#define hlReadByte_8BA sha_read
#define hlWriteByte_8BA sha_write
#define siiReadBlockHDMI sha_read_block
#define siiWriteBlockHDMI sha_write_block
#define DownStreamAuthState sha_auth
#define EDID_ERROR sha_error
#define TmpD sha_temporary
#define MX_TX sha_mx
#define KSV_BUF sha_cache
#define udelay(us) sha_pause(us)
#define mdelay(ms) sha_pause((ms) * 1000)
#include "cnc-hdmi-sha-body.h"
#undef mdelay
#undef udelay
#undef KSV_BUF
#undef MX_TX
#undef TmpD
#undef EDID_ERROR
#undef DownStreamAuthState
#undef siiWriteBlockHDMI
#undef siiReadBlockHDMI
#undef hlWriteByte_8BA
#undef hlReadByte_8BA

static void sha_native_run(struct kunit *test, unsigned int id)
{
	unsigned int record[19];
	sha_begin(id);sha_auth=REQ_SHA_CALC;sha_error=0;
	memset(&sha_temporary,0,sizeof(sha_temporary));memset(sha_cache,0xa5,sizeof(sha_cache));
	memcpy(sha_mx,sha_peer.mx,8);
	record[0]=id;record[1]=0;record[2]=sha_native_SHAHandler();record[3]=sha_error;
	record[4]=sha_peer.regs[0][0xf]&1;record[5]=sha_peer.regs[0][0x75]&4;
	record[6]=sha_peer.transfers;record[7]=sha_peer.reads;record[8]=sha_peer.empty_reads;
	record[9]=sha_peer.invalid;record[10]=sha_peer.waits;record[11]=sha_peer.usecs;
	record[12]=sha_peer.trace;record[13]=sha_peer.position;record[14]=sha_peer.remaining;
	record[15]=sha_peer.status_reads;record[16]=sha_peer.aborts;
	record[17]=record[18]=2166136261U;
	for(unsigned int i=0;i<sizeof(sha_cache);i++)record[17]=(record[17]^sha_cache[i])*16777619U;
	for(unsigned int i=0;i<8;i++)record[18]=(record[18]^sha_mx[i])*16777619U;
	for(unsigned int i=0;i<19;i++)if(i!=11)
		KUNIT_EXPECT_EQ_MSG(test,record[i],sdk_sha_records[id][i],"SHA vector %u field %u",id,i);
	KUNIT_EXPECT_EQ(test,record[11],sdk_sha_records[id][11]+sha_peer.block_waits*800);
	KUNIT_EXPECT_MEMEQ_MSG(test,sha_peer.regs,sdk_sha_registers[id],512,"SHA vector %u registers",id);
}
static void repeater_sha_every_device_count_matches_independent_digest(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_SHA_VECTORS;id++) {
		bool normal=true;
		for(unsigned int i=1;i<9;i++)if(sha_vectors[id][i])normal=false;
		if(normal)sha_native_run(test,id);
	}
}
static void repeater_sha_wait_boundaries_and_hpd_exits_match_sdk(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_SHA_VECTORS;id++)
        if(sha_vectors[id][4] || sha_vectors[id][8] || (sha_vectors[id][5] && !(sha_vectors[id][5]&0x70)))sha_native_run(test,id);
}
static void repeater_sha_errors_abort_before_publication_and_allow_retry(struct kunit *test)
{
    for(unsigned int id=0;id<CNC_SHA_VECTORS;id++)if(sha_vectors[id][6] || (sha_vectors[id][5]&0x70) || sha_vectors[id][7]) {
		sha_native_run(test,id);
		/* Retry only the SHA transaction from its failed live registers.
		 * Full authentication must still repeat part one to enable encryption.
		 */
        sha_peer.id=sha_vectors[id][0]+sha_vectors[id][9]*(CNC_SHA_VECTORS/2);
        memcpy(sha_peer.v,sha_expected[sha_vectors[id][0]],20);sha_auth=REQ_SHA_CALC;
		KUNIT_EXPECT_EQ(test,sha_native_SHAHandler(),(BYTE)AUTHENTICATED);
		KUNIT_EXPECT_EQ(test,sha_error,(BYTE)0);
		KUNIT_EXPECT_EQ(test,sha_peer.empty_reads,0U);
		KUNIT_EXPECT_EQ(test,sha_peer.invalid,0U);
	}
}
static void repeater_fifo_bounds_and_wide_timeout_counters(struct kunit *test)
{
	static const BYTE lengths[]={0,1,4,32,33,127,128,255};
	BYTE data[257];
	for(unsigned int k=0;k<ARRAY_SIZE(lengths);k++) {
		unsigned int n=lengths[k];
		sha_begin(127);sha_error=0;memset(data,0xa5,sizeof(data));
		sha_native_MDDCInitReadBlockFromFIFO(0x43,635);
		KUNIT_EXPECT_EQ(test,sha_temporary.MDDC.NBytesLSB,(BYTE)123);
		KUNIT_EXPECT_EQ(test,sha_temporary.MDDC.NBytesMSB,(BYTE)2);
		sha_native_MDDCTakeBlockFromFIFO(n,data+1);
		KUNIT_EXPECT_EQ(test,sha_error,(BYTE)(n>32));
		KUNIT_EXPECT_EQ(test,sha_peer.reads,n>32?0U:n);
		KUNIT_EXPECT_EQ(test,sha_peer.waits,n>32?2*n:0U);
		KUNIT_EXPECT_EQ(test,data[0],(BYTE)0xa5);KUNIT_EXPECT_EQ(test,data[n+1],(BYTE)0xa5);
		KUNIT_EXPECT_EQ(test,sha_peer.empty_reads,0U);KUNIT_EXPECT_EQ(test,sha_peer.invalid,0U);
	}
	sha_begin(127);sha_error=0;
	sha_native_MDDCTakeBlockFromFIFO(0,NULL);KUNIT_EXPECT_EQ(test,sha_error,(BYTE)0);
	sha_native_MDDCTakeBlockFromFIFO(4,NULL);KUNIT_EXPECT_EQ(test,sha_error,(BYTE)1);
	KUNIT_EXPECT_EQ(test,sha_peer.status_reads,0U);KUNIT_EXPECT_EQ(test,sha_peer.reads,0U);
}

#include "repeater-vectors.h"
#include "cnc-hdmi-repeater-sdk.h"
static BYTE rptr_asserted,rptr_bksv[5];
static WORD rptr_timeout;
static unsigned long rptr_start,rptr_now,rptr_saved_now;
static void rptr_unexpected(void) { sha_peer.invalid++; }
static void rptr_print(void) { }
static void rptr_clock(int on) { sha_peer.invalid++; }
static BYTE rptr_cec(BYTE port,BYTE task) { sha_peer.invalid++;return 0; }
static int rptr_i2c_read(BYTE slave,unsigned int reg,char *value)
{*value=sha_read(slave,reg);return 0;}
static int rptr_i2c_write(BYTE slave,unsigned int reg,BYTE value)
{return sha_write(slave,reg,value);}
#define hlReadByte_8BA sha_read
#define hlWriteByte_8BA sha_write
#define siiReadBlockHDMI sha_read_block
#define siiWriteBlockHDMI sha_write_block
#define hdmi_i2c_read_byte rptr_i2c_read
#define hdmi_i2c_write_byte rptr_i2c_write
#define clock_tms_clockena rptr_clock
#define DownStreamAuthState sha_auth
#define EDID_ERROR sha_error
#define AssertedDSAuthPart2 rptr_asserted
#define TimeOutForDSAuthPart2 rptr_timeout
#define BKSV_DATA rptr_bksv
#define KSV_BUF sha_cache
#define tm_start_part2 rptr_start
#define tm_now_part2 rptr_saved_now
#define jiffies rptr_now
#define EDIDProcessing rptr_unexpected
#define siiTX_HDMI_Init rptr_unexpected
#define siiTXInitAudioPart rptr_unexpected
#define HDCPHandler rptr_unexpected
#define CECIsSupported hpd_cec_disabled
#define SI_CecHandler rptr_cec
#define siiTXHDCP_AuthenticationPart1 rptr_unexpected
#define SHAHandler sha_native_SHAHandler
#define printAuthState rptr_print
#define MDDCBlockReadHDCPRX sha_native_MDDCBlockReadHDCPRX
#define siiTXSendCP_Packet sha_native_siiTXSendCP_Packet
#define siiTXSetEncryption sha_native_siiTXSetEncryption
#define RiCheckInterruptMask sha_native_RiCheckInterruptMask
#define mdelay(ms) sha_pause((ms)*1000)
#include "cnc-hdmi-repeater-body.h"
#undef mdelay
#undef RiCheckInterruptMask
#undef siiTXSetEncryption
#undef siiTXSendCP_Packet
#undef MDDCBlockReadHDCPRX
#undef printAuthState
#undef SHAHandler
#undef siiTXHDCP_AuthenticationPart1
#undef SI_CecHandler
#undef CECIsSupported
#undef HDCPHandler
#undef siiTXInitAudioPart
#undef siiTX_HDMI_Init
#undef EDIDProcessing
#undef jiffies
#undef tm_now_part2
#undef tm_start_part2
#undef KSV_BUF
#undef BKSV_DATA
#undef TimeOutForDSAuthPart2
#undef AssertedDSAuthPart2
#undef EDID_ERROR
#undef DownStreamAuthState
#undef clock_tms_clockena
#undef hdmi_i2c_write_byte
#undef hdmi_i2c_read_byte
#undef siiWriteBlockHDMI
#undef siiReadBlockHDMI
#undef hlWriteByte_8BA
#undef hlReadByte_8BA

static void rptr_seed(struct kunit *test,unsigned int mode,unsigned int count,bool repeater)
{
	ri_begin(repeater?12:0,mode);ri_auth=REQ_AUTHENTICATION;ri_asserted=0;
	memset(&TmpD,0,sizeof(TmpD));memset(ri_mx,0,sizeof(ri_mx));EDID_ERROR=0;
	ri_native_siiTXHDCP_AuthenticationPart1();
	KUNIT_ASSERT_EQ(test,ri_auth,(BYTE)(repeater?REPEATER_AUTH_REQ:AUTHENTICATED));
	sha_begin(count+mode*(CNC_SHA_VECTORS/2));memcpy(sha_peer.regs,ri.regs,512);
	sha_peer.regs[0][9]=2;sha_peer.caps=repeater?0x60:0;
	memcpy(sha_peer.mx,ri_mx,8);memcpy(sha_mx,ri_mx,8);memcpy(rptr_bksv,ri_bksv,5);
	memcpy(sha_peer.v,repeater_expected[count],20);
	sha_auth=ri_auth;sha_error=0;rptr_asserted=ri_asserted;rptr_timeout=0;
	rptr_start=ri_part2_start;rptr_now=rptr_start;
	memset(&siiTX,0,sizeof(siiTX));siiTX.siiTXOutputState=mode?6:7;
	siiTX.siiTXOutputMode=mode?2:1;siiTX.siiTXHDCPEnable=1;
}
static void rptr_record(unsigned int kind,unsigned int id,int result,unsigned int record[20])
{
	record[0]=kind;record[1]=id;record[2]=0;record[3]=result;record[4]=sha_auth;record[5]=sha_error;
	record[6]=sha_peer.regs[0][0xf]&1;record[7]=sha_peer.regs[0][0x75]&4;
	record[8]=rptr_asserted;record[9]=rptr_timeout;record[10]=sha_peer.transfers;record[11]=sha_peer.reads;
	record[12]=sha_peer.empty_reads;record[13]=sha_peer.invalid;record[14]=sha_peer.waits;record[15]=sha_peer.usecs;
	record[16]=sha_peer.trace;record[17]=sha_peer.position;record[18]=sha_peer.remaining;record[19]=0;
}
static void rptr_compare(struct kunit *test,unsigned int kind,unsigned int id,const unsigned int *record,
	const unsigned int *expected,const unsigned char *regs)
{
	for(unsigned int i=0;i<20;i++)if(i!=15)
		KUNIT_EXPECT_EQ_MSG(test,record[i],expected[i],"repeater kind %u vector %u field %u",kind,id,i);
	KUNIT_EXPECT_EQ(test,record[15],expected[15]+sha_peer.block_waits*800);
	KUNIT_EXPECT_MEMEQ_MSG(test,sha_peer.regs,regs,512,"repeater kind %u vector %u registers",kind,id);
}
static void rptr_task_native(struct kunit *test,unsigned int id)
{
	const int *v=repeater_tasks[id];unsigned int record[20];
	rptr_seed(test,v[0],v[1],true);
	if(v[11]) {
		ri_begin(12,v[0]);memcpy(ri.regs,sha_peer.regs,512);ri_auth=REQ_AUTHENTICATION;ri_asserted=1;
		ri_part2_start-=msecs_to_jiffies(v[11]);
		ri_native_siiTXHDCP_AuthenticationPart1();KUNIT_ASSERT_EQ(test,ri_auth,(BYTE)REPEATER_AUTH_REQ);
		memcpy(sha_peer.regs,ri.regs,512);sha_peer.regs[0][9]=2;
		rptr_start=ri_part2_start;rptr_now=rptr_start;rptr_asserted=ri_asserted;
	}
	sha_peer.caps=v[2]?0x60:0x40;sha_peer.bstatus[0]|=v[3];sha_peer.bstatus[1]|=v[4];
	sha_peer.override_reg=v[6];sha_peer.override_occurrence=1;sha_peer.override_status=v[7];sha_peer.override_starve=v[8];
	rptr_now=v[5]<0?rptr_start-msecs_to_jiffies(-v[5]):rptr_start+msecs_to_jiffies(v[5]);rptr_asserted=v[10];
	rptr_native_siiTXTaskHandler();rptr_record(0,id,sha_auth,record);
	rptr_compare(test,0,id,record,sdk_repeater_task_records[id],sdk_repeater_task_registers[id]);
}
static void repeater_task_waits_and_reaches_checked_sha_after_part_one(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_REPEATER_TASKS;id++) {
		const int *v=repeater_tasks[id];
		if(!v[3] && !v[4] && v[5]>=0 && v[5]<=5000 && !v[6] && !v[9])rptr_task_native(test,id);
	}
}
static void repeater_errors_and_wide_watchdog_invalidate_live_authentication(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_REPEATER_TASKS;id++) {
		const int *v=repeater_tasks[id];
		if(!v[9] && (v[3] || v[4] || v[5]<0 || v[5]>5000 || v[6]))rptr_task_native(test,id);
	}
	rptr_seed(test,0,13,true);
	rptr_start=ULONG_MAX-msecs_to_jiffies(1000);rptr_now=rptr_start+msecs_to_jiffies(5010);
	KUNIT_EXPECT_EQ(test,rptr_native_siiTXHDCP_GetAuthenticationPart2WDTime(),5001);
	KUNIT_EXPECT_EQ(test,sha_auth,(BYTE)REQ_AUTHENTICATION);
	KUNIT_EXPECT_EQ(test,rptr_asserted,(BYTE)0);KUNIT_EXPECT_EQ(test,rptr_timeout,(WORD)0);
	KUNIT_EXPECT_EQ(test,cnc_hdmi_part2_timeval(1000,0,999,0),5001U);
	KUNIT_EXPECT_EQ(test,cnc_hdmi_part2_timeval(1000,0,1065,540000),5001U);
}
static void rptr_info_native(struct kunit *test,unsigned int id)
{
	const int *v=repeater_info[id];unsigned int record[20];BYTE data[166];
	rptr_seed(test,v[0],v[1],v[2]);
	if(v[2]){rptr_native_siiTXTaskHandler();KUNIT_ASSERT_EQ(test,sha_auth,(BYTE)AUTHENTICATED);}
	sha_auth=v[3];sha_peer.bstatus[0]|=v[4]&0x80;sha_peer.bstatus[1]|=(v[4]>>8)&8;
	sha_peer.override_reg=v[5];sha_peer.override_occurrence=sha_peer.occurrence[v[5]]+1;
	sha_peer.override_status=v[6];sha_peer.override_starve=v[7];memset(data,0xa5,sizeof(data));
	int result=rptr_native_si_hdmi_tx_hdcp_get_downstream_info(v[8]?NULL:data+1);
	rptr_record(1,id,result,record);rptr_compare(test,1,id,record,sdk_repeater_info_records[id],sdk_repeater_info_registers[id]);
	KUNIT_EXPECT_MEMEQ_MSG(test,data+1,sdk_repeater_info_data[id],164,"info vector %u output",id);
	KUNIT_EXPECT_EQ(test,data[0],(BYTE)0xa5);KUNIT_EXPECT_EQ(test,data[165],(BYTE)0xa5);
}
static void downstream_info_copies_all_bounded_ksv_entries(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_REPEATER_INFO;id++) {
		const int *v=repeater_info[id];
		if(v[1]<=31 && v[3]==9 && !v[4] && !v[5] && !v[8])rptr_info_native(test,id);
	}
}
static void downstream_info_rejects_capacity_errors_and_failed_queries(struct kunit *test)
{
	for(unsigned int id=0;id<CNC_REPEATER_INFO;id++) {
		const int *v=repeater_info[id];
		if(v[1]>31 || v[3]!=9 || v[4] || v[5] || v[8])rptr_info_native(test,id);
	}
}

static void hdmi_case_exit(struct kunit *test) { KUNIT_EXPECT_FALSE(test, model->invalid); }
static struct kunit_case hdmi_cases[] = {
	KUNIT_CASE(default_userspace_mode_does_not_claim_transmitter),
	KUNIT_CASE(init_failure_cleanup_and_retry),
	KUNIT_CASE(secure_chip_errors_do_not_enable_hdcp),
	KUNIT_CASE(ioctl_usercopy_bounds_and_sdk_layout),
	KUNIT_CASE(cec_payloads_are_bounded_and_callback_is_reentrant),
	KUNIT_CASE(events_survive_failed_copy_and_late_equal_bit),
	KUNIT_CASE(poll_samples_after_registration_and_reports_teardown),
	KUNIT_CASE(edid_copy_checks_state_and_returns_real_usercopy_errors),
	KUNIT_CASE(disabled_worker_does_not_touch_transmitter),
	KUNIT_CASE(worker_serializes_and_ioctl_wait_can_be_interrupted),
	KUNIT_CASE(teardown_waits_for_worker_and_keeps_open_file_safe),
	KUNIT_CASE(transmitter_register_banks_use_real_word_accessors),
	KUNIT_CASE(boot_ids_are_translated_before_initialization),
	KUNIT_CASE(public_modes_match_sdk_or_independent_df_timings),
	KUNIT_CASE(avi_vic_and_aspect_are_bounded_for_every_index),
	KUNIT_CASE(cec_edid_blocks_preserve_the_hdmi_vendor_address),
	KUNIT_CASE(cec_edid_rejects_outside_offsets_and_all_truncated_lengths),
	KUNIT_CASE(ddc_reads_preserve_sdk_success_traces_and_bound_each_transfer),
	KUNIT_CASE(ddc_faults_reach_edid_callers_and_preserve_sdk_recovery_order),
	KUNIT_CASE(edid_full_snapshots_match_sdk_classification_and_cache),
	KUNIT_CASE(edid_failed_refresh_and_allocation_release_previous_cache_before_retry),
	KUNIT_CASE(edid_maximum_snapshot_reads_every_segment_and_confirms_base),
	KUNIT_CASE(dvi_public_modes_and_input_encodings_match_actual_sdk_helpers),
	KUNIT_CASE(dvi_failed_setup_cannot_publish_ready_or_authenticate_before_retry),
	KUNIT_CASE(task_detects_unplug_without_an_interrupt_and_posts_one_real_event),
	KUNIT_CASE(hpd_poll_preserves_every_existing_four_of_five_debounce_decision),
	KUNIT_CASE(hdcp_ri_success_boundaries_and_existing_errors_match_sdk),
	KUNIT_CASE(hdcp_ri_timeout_returns_without_encrypting_and_allows_retry),
	KUNIT_CASE(ddc_writes_preserve_original_success_and_completion_traces),
	KUNIT_CASE(ddc_writes_latch_terminal_errors_and_reject_invalid_buffers),
	KUNIT_CASE(authentication_aborts_each_failed_ddc_stage_before_using_receive_data),
	KUNIT_CASE(periodic_ri_failures_invalidate_authentication_and_disable_output),
	KUNIT_CASE(repeater_sha_every_device_count_matches_independent_digest),
	KUNIT_CASE(repeater_sha_wait_boundaries_and_hpd_exits_match_sdk),
	KUNIT_CASE(repeater_sha_errors_abort_before_publication_and_allow_retry),
	KUNIT_CASE(repeater_fifo_bounds_and_wide_timeout_counters),
	KUNIT_CASE(repeater_task_waits_and_reaches_checked_sha_after_part_one),
	KUNIT_CASE(repeater_errors_and_wide_watchdog_invalidate_live_authentication),
	KUNIT_CASE(downstream_info_copies_all_bounded_ksv_entries),
	KUNIT_CASE(downstream_info_rejects_capacity_errors_and_failed_queries),
	{}
};
static struct kunit_suite hdmi_suite = {
	.name = "cnc1800l-hdmi-control", .suite_init = hdmi_suite_init,
	.init = hdmi_case_init, .exit = hdmi_case_exit, .test_cases = hdmi_cases,
};
kunit_test_suite(hdmi_suite);
MODULE_LICENSE("GPL");
