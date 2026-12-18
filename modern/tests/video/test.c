// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux character/VFS, usercopy, waits and hard-IRQ accounting. Register
 * and host-interface storage, reset/pinmux and firmware reload are fixtures.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/hardirq.h>
#include <linux/hrtimer.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/mman.h>
#include <linux/namei.h>
#include <linux/poll.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include "cnc-video-control-board.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h"
#include "../../drivers/celestial/video/video_reg_def_cnc1800l.h"
#include "../../drivers/celestial/video/cnc1800l_video.h"
#include "cnc-video-control-layout.h"
#include "cnc-video-control-types.h"
#include "cnc-video-control-compat.h"
#include "cnc-video-control-schedule.h"

struct io_image {
	u32 regs[CSM_VIDEO_REG_SIZE / 4], irq_regs[RISC_INT_ADDR_SIZE / 4];
	struct {
		_HOST_FW_IF_t host;
		/* Keep old unchecked channel-8..15 loads inside allocated backing.
		 * The corrected handler must never inspect this padding.
		 */
		u8 padding[MAX_CHANNEL_NUM * sizeof(_VIDEO_CHANNEL_CFG_PARA_t)];
	} interface;
	unsigned int writes, delays, coda_resets, vib_resets, pinmux_calls;
};
struct video_model {
	struct io_image *native, *sdk;
	struct file *file;
	struct poll_wqueues poll;
	void __user *user, *readonly;
	struct mm_struct *mm;
	bool registered, poll_live, invalid, hold_copy;
	unsigned int atomic_copies, blocked_injection, copy_irq, wait_irq, host_reads;
	struct completion copy_entered, copy_allowed;
};
static struct video_model *m;
static unsigned int nodes;
static volatile u32 *vidint_base, *sdk_vidint_base;
static _HOST_FW_IF_t *host2videofw_if, *sdk_host2videofw_if;
static void fire_irq(u32 event, unsigned int channel);
irqreturn_t csm_vid_irq(int irq, void *data);
irqreturn_t sdk_csm_vid_irq(int irq, void *data);

static void video_store(bool sdk, u32 value, unsigned int offset)
{
	struct io_image *image = sdk ? m->sdk : m->native;

	if (offset >= ARRAY_SIZE(image->regs)) { m->invalid = true; return; }
	image->regs[offset] = value; image->writes++; image->delays += 10;
}
static u32 video_load(bool sdk, unsigned int offset)
{
	struct io_image *image = sdk ? m->sdk : m->native;

	if (offset >= ARRAY_SIZE(image->regs)) { m->invalid = true; return 0; }
	return image->regs[offset];
}
static u32 observed_readl(const volatile void __iomem *pointer)
{
	unsigned long p = (unsigned long)pointer, host = (unsigned long)host2videofw_if;

	if (p >= host && p + 4 <= host + sizeof(*host2videofw_if)) m->host_reads++;
	else { m->invalid = true; return 0; }
	return readl(pointer);
}
static void observed_writel(u32 value, volatile void __iomem *pointer)
{
	if (pointer != (void __iomem *)(vidint_base + VID_HOST_INT)) m->invalid = true;
	writel(value, pointer);
}
static void observe_copy(void)
{
	if (in_atomic() || irqs_disabled()) { m->atomic_copies++; return; }
	if (m->copy_irq) { unsigned int event = m->copy_irq; m->copy_irq = 0; fire_irq(event, 0); }
	if (READ_ONCE(m->hold_copy)) {
		WRITE_ONCE(m->hold_copy, false); complete(&m->copy_entered);
		if (!wait_for_completion_timeout(&m->copy_allowed, 3 * HZ)) m->invalid = true;
	}
}
static __maybe_unused int observed_put(u32 value, u32 __user *address)
{
	observe_copy();
	if (in_atomic() || irqs_disabled()) { if (m->copy_irq) m->blocked_injection++; return -EFAULT; }
	return put_user(value, address);
}
static __maybe_unused int observed_unchecked_put(u32 value, u32 __user *address)
{
	observe_copy();
	/* Record the old illegal operation without faulting while IRQ-disabled. */
	if (in_atomic() || irqs_disabled()) { if (m->copy_irq) m->blocked_injection++; return -EFAULT; }
	return __put_user(value, address);
}
static void observed_poll_wait(struct file *file, wait_queue_head_t *head, poll_table *table)
{
	if (m->wait_irq) { unsigned int event = m->wait_irq; m->wait_irq = 0; fire_irq(event, 0); }
	poll_wait(file, head, table);
}
static void native_coda(CLOCK_RESET state) { m->native->coda_resets++; }
static void native_vib(CLOCK_RESET state) { m->native->vib_resets++; }
static int native_i2c(I2C_ID id) { m->native->pinmux_calls++; return 0; }
static int native_vib_pinmux(void) { m->native->pinmux_calls++; return 0; }
static int cnc_video_reload_firmware(void) { return -EOPNOTSUPP; }
static int __kernel_load_firmware(int coda) { return -EOPNOTSUPP; }
static int __video_init(int coda) { return -EOPNOTSUPP; }

#pragma push_macro("put_user")
#pragma push_macro("__put_user")
#undef put_user
#undef __put_user
#define put_user(v,p) observed_put(v,(u32 __user *)(p))
#define __put_user(v,p) observed_unchecked_put(v,(u32 __user *)(p))
#define video_write(v,a) video_store(false,v,a)
#define video_read(a) video_load(false,a)
#define readl observed_readl
#define writel observed_writel
#undef udelay
#undef mdelay
#define udelay(v) (m->native->delays += (v))
#define mdelay(v) (m->native->delays += (v) * 1000)
#define clock_coda_reset native_coda
#define clock_vib_reset native_vib
#define pinmux_enable_i2c native_i2c
#define pinmux_enable_vib native_vib_pinmux
#define poll_wait observed_poll_wait
#include "cnc-video-control-body.h"
#undef poll_wait
#undef readl
#undef writel
#undef video_write
#undef video_read
#undef udelay
#undef mdelay
#undef clock_coda_reset
#undef clock_vib_reset
#undef pinmux_enable_i2c
#undef pinmux_enable_vib
#pragma pop_macro("__put_user")
#pragma pop_macro("put_user")

static void sdk_coda(CLOCK_RESET state) { m->sdk->coda_resets++; }
static void sdk_vib(CLOCK_RESET state) { m->sdk->vib_resets++; }
static int sdk_i2c(I2C_ID id) { m->sdk->pinmux_calls++; return 0; }
static int sdk_vib_pinmux(void) { m->sdk->pinmux_calls++; return 0; }
#pragma push_macro("__put_user")
#undef __put_user
#define __put_user(v,p) ({ *(u32 *)(p) = (v); 0; })
#define video_write(v,a) video_store(true,v,a)
#define video_read(a) video_load(true,a)
#define udelay(v) (m->sdk->delays += (v))
#define mdelay(v) (m->sdk->delays += (v) * 1000)
#define clock_coda_reset sdk_coda
#define clock_vib_reset sdk_vib
#define pinmux_enable_i2c sdk_i2c
#define pinmux_enable_vib sdk_vib_pinmux
#include "cnc-video-control-sdk.h"
#undef video_write
#undef video_read
#undef udelay
#undef mdelay
#undef clock_coda_reset
#undef clock_vib_reset
#undef pinmux_enable_i2c
#undef pinmux_enable_vib
#pragma pop_macro("__put_user")

CNC_IOCTL_WRAPPER(csm_video_ioctl);
static const struct file_operations controls = {
	.owner = THIS_MODULE, .unlocked_ioctl = csm_video_ioctl_unlocked, .poll = csm_video_poll,
};
static void cleanup(void *unused)
{
	if (m->poll_live) poll_freewait(&m->poll);
	if (!IS_ERR_OR_NULL(m->file)) { filp_close(m->file, NULL); flush_delayed_fput(); }
	if (m->registered) unregister_chrdev(VIDEO_MAJOR, "cnc-video-control-test");
	if (m->mm) mmput(m->mm);
	vfree(m->native); vfree(m->sdk);
}
static struct file *create_file(void)
{
	struct path parent; struct dentry *child; struct file *file; int ret; char name[64];

	snprintf(name, sizeof(name), "/dev/video-control-%u", nodes++);
	scoped_with_init_fs() {
		child = start_creating_path(AT_FDCWD, name, &parent, 0);
		if (IS_ERR(child)) return ERR_CAST(child);
		ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
			S_IFCHR | 0600, MKDEV(VIDEO_MAJOR, 0), NULL);
		end_creating_path(&parent, child);
	}
	if (ret) return ERR_PTR(ret);
	scoped_with_init_fs() file = filp_open(name, O_RDWR, 0);
	return file;
}
static int init_case(struct kunit *test)
{
	int ret;

	wait_for_initramfs();
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->native = vzalloc(sizeof(*m->native)); m->sdk = vzalloc(sizeof(*m->sdk));
	if (!m->native || !m->sdk) return -ENOMEM;
	host2videofw_if = &m->native->interface.host; sdk_host2videofw_if = &m->sdk->interface.host;
	vidint_base = m->native->irq_regs; sdk_vidint_base = m->sdk->irq_regs;
	ret = register_chrdev(VIDEO_MAJOR, "cnc-video-control-test", &controls);
	if (ret < 0) return ret; m->registered = true;
	m->file = create_file(); if (IS_ERR(m->file)) return PTR_ERR(m->file);
	video_ready = true;
	poll_initwait(&m->poll); m->poll_live = true;
	m->user = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	m->readonly = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (IS_ERR_OR_NULL(m->user) || IS_ERR_OR_NULL(m->readonly)) return -ENOMEM;
	m->mm = current->mm; mmget(m->mm);
	init_completion(&m->copy_entered); init_completion(&m->copy_allowed);
	return 0;
}
static void seed(unsigned int pattern)
{
	u32 value = pattern == 0 ? 0 : pattern == 1 ? ~0U : pattern == 2 ? 0x5a5a1234 : 0xa596bcde;

	memset(m->native, 0, sizeof(*m->native));
	for (unsigned int i = 0; i < ARRAY_SIZE(m->native->regs); i++) m->native->regs[i] = value ^ (i * 0x01010101);
	for (unsigned int i = 0; i < ARRAY_SIZE(m->native->irq_regs); i++) m->native->irq_regs[i] = value ^ i;
	for (unsigned int i = 0; i < MAX_CHANNEL_NUM; i++)
		host2videofw_if->video_channel_para[i].vid_display_info = (i & 1) ? 0x10000 : i;
	*m->sdk = *m->native;
	vid_flags.val = sdk_vid_flags.val = value;
	fix_bug_av_sync = sdk_fix_bug_av_sync = pattern & 1;
}
static void set_pending(unsigned int bits)
{
	vid_flags.bits.timecode_irq = !!(bits & 1); vid_flags.bits.decodeerror_irq = !!(bits & 2);
	vid_flags.bits.aspectratio_irq = !!(bits & 4); vid_flags.bits.pscancrop_irq = !!(bits & 8);
	vid_flags.bits.sync_irq2 = !!(bits & 16); vid_flags.bits.sync_irq = !!(bits & 32);
	vid_flags.bits.underflow_report_irq = !!(bits & 64); vid_flags.bits.formatchange_report_irq = !!(bits & 128);
	vid_flags.bits.srcformatchange_report_irq = !!(bits & 256); vid_flags.bits.decode_finished_irq = !!(bits & 512);
	sdk_vid_flags.val = vid_flags.val;
}
static long control(unsigned int cmd, unsigned long arg) { return m->file->f_op->unlocked_ioctl(m->file, cmd, arg); }
static u32 user_word(struct kunit *test)
{
	u32 value = 0; KUNIT_EXPECT_EQ(test, copy_from_user(&value, m->user, sizeof(value)), 0UL); return value;
}
static const unsigned int getters[] = {
	CSVID_IOC_GET_VIDEO_NUM, CSVID_IOC_GET_VIDEO_CPB_ADDR, CSVID_IOC_GET_VIDEO_CPB_SIZE,
	CSVID_IOC_GET_VIDEO_CPB_DIR_ADDR, CSVID_IOC_GET_VIDEO_CPB_DIR_SIZE,
	CSVID_IOC_GET_VIDEO_HOST_IF_ADDR, CSVID_IOC_GET_VIDEO_HOST_IF_SIZE,
	CSVID_IOC_GET_VIDEO_REG_ADDR, CSVID_IOC_GET_VIDEO_REG_SIZE, CSVID_IOC_GET_XPORT_VIDEO,
	CSVID_IOC_GET_VIDEO_UD_ADDR, CSVID_IOC_GET_VIDEO_UD_SIZE, CSVID_IOC_GET_NOTIFY_TYPE,
};
static void scalar_and_notification_controls_match_original_sdk(struct kunit *test)
{
	unsigned int vectors = 0;

	for (unsigned int pattern = 0; pattern < 4; pattern++) {
		for (unsigned int i = 0; i < ARRAY_SIZE(getters) - 1; i++) {
			u32 value = 0x12345678, guarded[2] = { value, 0x6b9aa5c3 }, after[2];
			seed(pattern);
			KUNIT_ASSERT_EQ(test, copy_to_user(m->user, guarded, sizeof(guarded)), 0UL);
			KUNIT_ASSERT_EQ(test, sdk_csm_video_ioctl(NULL, m->file, getters[i], (unsigned long)&value), 0);
			KUNIT_ASSERT_EQ(test, control(getters[i], (unsigned long)m->user), 0L);
			KUNIT_ASSERT_EQ(test, copy_from_user(after, m->user, sizeof(after)), 0UL);
			KUNIT_EXPECT_EQ(test, after[0], value); KUNIT_EXPECT_EQ(test, after[1], guarded[1]);
			KUNIT_ASSERT_MEMEQ(test, m->native, m->sdk, sizeof(*m->native)); vectors++;
		}
		seed(pattern);
		for (unsigned int pending = 0; pending < 1024; pending++) {
		 for (unsigned int sync = 0; sync < 2; sync++) {
			u32 value = 0;
			vid_flags.val = sdk_vid_flags.val = pattern == 0 ? 0 : pattern == 1 ? ~0U : pattern == 2 ? 0x5a5a1234 : 0xa596bcde;
			set_pending(pending); fix_bug_av_sync = sdk_fix_bug_av_sync = sync;
			KUNIT_ASSERT_EQ(test, sdk_csm_video_ioctl(NULL, m->file, CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)&value), 0);
			KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
			KUNIT_ASSERT_EQ(test, user_word(test), value);
			KUNIT_ASSERT_EQ(test, vid_flags.val, sdk_vid_flags.val);
			KUNIT_ASSERT_EQ(test, fix_bug_av_sync, sdk_fix_bug_av_sync); vectors++;
		 }
		}
		for (unsigned int type = 0; type < 10; type++) {
		 for (unsigned int enable = 0; enable < 2; enable++) {
			unsigned int argument = (1U << type) | (enable ? VIDEO_NOTIFY_TYPE_ENABLE : 0);
			vid_flags.val = sdk_vid_flags.val = 0xa596bcdeU ^ (pattern * 0x10203040);
			KUNIT_ASSERT_EQ(test, sdk_csm_video_ioctl(NULL, m->file, CSVID_IOC_SET_NOTIFY_TYPE, argument), 0);
			KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, argument), 0L);
			KUNIT_ASSERT_EQ(test, vid_flags.val, sdk_vid_flags.val); vectors++;
		 }
		}
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "Video original C ioctl vectors: %u\n", vectors);
}
static void user_faults_preserve_notification_and_enable_state(struct kunit *test)
{
	unsigned int vectors = 0;

	for (unsigned int pointer = 0; pointer < 2; pointer++) {
	 for (unsigned int i = 0; i < ARRAY_SIZE(getters); i++) {
		u32 before; int before_sync;
		seed(3); before = vid_flags.val; before_sync = fix_bug_av_sync;
		KUNIT_EXPECT_EQ(test, control(getters[i], (unsigned long)(pointer ? m->readonly : NULL)), -EFAULT);
		KUNIT_EXPECT_EQ(test, vid_flags.val, before); KUNIT_EXPECT_EQ(test, fix_bug_av_sync, before_sync);
		KUNIT_EXPECT_EQ(test, m->native->writes, 0U); vectors++;
	 }
	}
	KUNIT_EXPECT_EQ(test, m->atomic_copies, 0U);
	kunit_info(test, "Video user fault vectors: %u\n", vectors);
}
static void cold_user_pages_are_copied_outside_irq_spinlocks(struct kunit *test)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(getters); i++) {
		void __user *page = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
		u32 expected = 0, actual = 0;
		KUNIT_ASSERT_FALSE(test, IS_ERR_OR_NULL(page)); seed(3);
		KUNIT_ASSERT_EQ(test, sdk_csm_video_ioctl(NULL, m->file, getters[i], (unsigned long)&expected), 0);
		KUNIT_EXPECT_EQ(test, control(getters[i], (unsigned long)page), 0L);
		KUNIT_ASSERT_EQ(test, copy_from_user(&actual, page, sizeof(actual)), 0UL);
		KUNIT_EXPECT_EQ(test, actual, expected);
	}
	KUNIT_EXPECT_EQ(test, m->atomic_copies, 0U);
	kunit_info(test, "Video cold user mappings: %zu\n", ARRAY_SIZE(getters));
}
static void fire_irq(u32 event, unsigned int channel)
{
	unsigned long flags;
	m->native->regs[VID_INT_TYPE_REG] = event | (channel << 28);
	m->native->irq_regs[VID_HOST_INT] = 1;
	local_irq_save(flags); irq_enter_rcu(); csm_vid_irq(20, NULL); irq_exit_rcu(); local_irq_restore(flags);
}
static void irq_during_wait_registration_is_seen_by_the_same_poll_call(struct kunit *test)
{
	seed(0);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ENABLE | VIDEO_NOTIFY_TYPE_TIMECODE), 0L);
	m->wait_irq = VID_INT_NEWTIMECODE;
	KUNIT_EXPECT_EQ(test, vfs_poll(m->file, &m->poll.pt), (__poll_t)(POLLIN | POLLWRNORM));
	KUNIT_EXPECT_GT(test, m->poll.inline_index, 0);
}
static void repeated_poll_registers_and_preserves_readiness_until_acknowledged(struct kunit *test)
{
	seed(0);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ENABLE | VIDEO_NOTIFY_TYPE_DECODERERROR), 0L);
	fire_irq(VID_INT_FINDDECODERERROR, 0);
	KUNIT_EXPECT_EQ(test, vfs_poll(m->file, &m->poll.pt), (__poll_t)(POLLIN | POLLWRNORM));
	KUNIT_EXPECT_GT(test, m->poll.inline_index, 0);
	KUNIT_EXPECT_EQ(test, vfs_poll(m->file, NULL), (__poll_t)(POLLIN | POLLWRNORM));
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
	KUNIT_EXPECT_EQ(test, user_word(test), (u32)VIDEO_NOTIFY_TYPE_DECODERERROR);
	KUNIT_EXPECT_EQ(test, vfs_poll(m->file, NULL), (__poll_t)0);
}
static void copying_notifications_keeps_new_irqs_and_requeues_faulted_events(struct kunit *test)
{
	for (unsigned int same = 0; same < 2; same++) {
		seed(0); vid_flags.bits.decodeerror_status = vid_flags.bits.underflow_report_status = 1;
		fire_irq(VID_INT_FINDDECODERERROR, 0); m->copy_irq = same ? VID_INT_FINDDECODERERROR : VID_INT_UNDERFLOW;
		KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
		KUNIT_EXPECT_EQ(test, user_word(test), (u32)VIDEO_NOTIFY_TYPE_DECODERERROR);
		KUNIT_EXPECT_EQ(test, m->blocked_injection, 0U);
		KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
		KUNIT_EXPECT_EQ(test, user_word(test), (u32)(same ? VIDEO_NOTIFY_TYPE_DECODERERROR : VIDEO_NOTIFY_TYPE_UNDERFLOW));
	}
	seed(0); vid_flags.bits.timecode_status = vid_flags.bits.decodeerror_status = 1;
	fire_irq(VID_INT_NEWTIMECODE, 0); vfs_poll(m->file, &m->poll.pt); m->poll.triggered = 0;
	m->copy_irq = VID_INT_FINDDECODERERROR;
	KUNIT_EXPECT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, 0), -EFAULT);
	KUNIT_EXPECT_EQ(test, m->poll.triggered, 1);
	KUNIT_EXPECT_EQ(test, (unsigned int)vid_flags.bits.timecode_status, 1U);
	KUNIT_EXPECT_EQ(test, vfs_poll(m->file, NULL), (__poll_t)(POLLIN | POLLWRNORM));
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
	KUNIT_EXPECT_EQ(test, user_word(test), (u32)(VIDEO_NOTIFY_TYPE_TIMECODE | VIDEO_NOTIFY_TYPE_DECODERERROR));
}
struct waiter { struct completion ready, done; struct task_struct *task; __poll_t mask; int result; };
static int poll_worker(void *data)
{
	struct waiter *waiter = data; struct poll_wqueues queue;
	ktime_t until = ktime_add_ms(ktime_get(), 2000);

	poll_initwait(&queue); waiter->mask = vfs_poll(m->file, &queue.pt); complete(&waiter->ready);
	if (!waiter->mask && !kthread_should_stop()) {
		waiter->result = poll_schedule_timeout(&queue, TASK_INTERRUPTIBLE, &until, 0);
		waiter->mask = vfs_poll(m->file, NULL);
	}
	poll_freewait(&queue); complete_all(&waiter->done); return 0;
}
static void stop_worker(void *data) { struct task_struct *task = data; kthread_stop(task); put_task_struct(task); }
static void a_blocked_linux_poll_waiter_wakes_for_decode_finished(struct kunit *test)
{
	struct waiter *waiter = kunit_kzalloc(test, sizeof(*waiter), GFP_KERNEL);
	unsigned long inactive, deadline;

	KUNIT_ASSERT_NOT_NULL(test, waiter); seed(0);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ENABLE | VIDEO_NOTIFY_TYPE_DECODE_FINISHED), 0L);
	init_completion(&waiter->ready); init_completion(&waiter->done);
	waiter->task = kthread_create(poll_worker, waiter, "cnc-video-poll");
	KUNIT_ASSERT_FALSE(test, IS_ERR(waiter->task)); get_task_struct(waiter->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_worker, waiter->task), 0); wake_up_process(waiter->task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&waiter->ready, HZ), 0UL);
	deadline = jiffies + HZ;
	do { inactive = wait_task_inactive(waiter->task, TASK_INTERRUPTIBLE); if (inactive) break; cond_resched(); } while (time_before(jiffies, deadline));
	KUNIT_ASSERT_NE(test, inactive, 0UL); fire_irq(VID_INT_DECODE_FINISH, 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&waiter->done, 3 * HZ), 0UL);
	KUNIT_EXPECT_EQ(test, waiter->result, -EINTR);
	KUNIT_EXPECT_EQ(test, waiter->mask, (__poll_t)(POLLIN | POLLWRNORM));
}
static void valid_channel_irqs_match_sdk_except_enabled_decode_finished(struct kunit *test)
{
	static const u32 events[] = { VID_INT_CMDACCEPT, VID_INT_NEWVIDEOFORMAT, VID_INT_NEWASPECTRATIO,
		VID_INT_STARTSENDCMDTODF, VID_INT_NEWTIMECODE, VID_INT_FINDUSERDATA, VID_INT_ADDFRMTOSWFIFO,
		VID_INT_FINDDECODERERROR, VID_INT_DPB_SIZE_SCANTY, VID_INT_M2VDRESET, VID_INT_VIBERROR,
		VID_INT_UD_EXCEED, VID_INT_DF0, VID_INT_DF1, VID_INT_SRCFORMAT, VID_INT_UNDERFLOW,
		VID_INT_YUVADDRALLOCATED, VID_INT_FILEPLAYERROR, VID_INT_CODA_RESET, VID_INT_DECODE_FINISH, 0x1fffff };
	unsigned int vectors = 0, corrected = 0;

	for (unsigned int pattern = 0; pattern < 4; pattern++) {
	 for (unsigned int channel = 0; channel < MAX_CHANNEL_NUM; channel++) {
	  for (unsigned int i = 0; i < ARRAY_SIZE(events); i++) {
		unsigned long flags; bool completion_enabled;
		seed(pattern); set_pending(0); completion_enabled = vid_flags.bits.decode_finished_status;
		m->sdk->regs[VID_INT_TYPE_REG] = events[i] | (channel << 28); m->sdk->irq_regs[VID_HOST_INT] = 1;
		local_irq_save(flags); irq_enter_rcu(); sdk_csm_vid_irq(20, NULL); irq_exit_rcu(); local_irq_restore(flags);
		fire_irq(events[i], channel);
		if ((events[i] & VID_INT_DECODE_FINISH) && completion_enabled) { sdk_vid_flags.bits.decode_finished_irq = 1; corrected++; }
		KUNIT_ASSERT_EQ_MSG(test, vid_flags.val, sdk_vid_flags.val, "pattern %u channel %u event %x", pattern, channel, events[i]);
		KUNIT_ASSERT_EQ(test, fix_bug_av_sync, sdk_fix_bug_av_sync);
		KUNIT_ASSERT_MEMEQ(test, m->native, m->sdk, sizeof(*m->native)); vectors++;
	  }
	 }
	}
	KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "Video original C IRQ vectors: %u\n", vectors);
	kunit_info(test, "Video decode-finished corrections: %u\n", corrected);
}
static void invalid_channels_and_missing_host_do_not_read_channel_storage(struct kunit *test)
{
	for (unsigned int channel = MAX_CHANNEL_NUM; channel < 16; channel++) {
		u32 before;
		seed(0); vid_flags.bits.sync_status = 1;
		before = vid_flags.val; m->host_reads = 0;
		fire_irq(VID_INT_STARTSENDCMDTODF, channel);
		KUNIT_EXPECT_EQ(test, m->host_reads, 0U);
		KUNIT_ASSERT_EQ(test, vid_flags.val, before);
		KUNIT_EXPECT_EQ(test, m->native->irq_regs[VID_HOST_INT], 0U);
		KUNIT_EXPECT_EQ(test, m->native->regs[VID_INT_TYPE_REG], 0U);
		/* The channel tag does not invalidate independent global events. */
		fire_irq(VID_INT_CODA_RESET, channel);
		KUNIT_EXPECT_EQ(test, m->native->coda_resets, 2U);
	}
	seed(0); vid_flags.bits.sync_status = 1; host2videofw_if = NULL;
	fire_irq(VID_INT_STARTSENDCMDTODF | VID_INT_CODA_RESET, 0);
	KUNIT_EXPECT_EQ(test, (unsigned int)vid_flags.bits.sync_irq, 0U);
	KUNIT_EXPECT_EQ(test, m->native->coda_resets, 2U);
	KUNIT_EXPECT_EQ(test, m->native->irq_regs[VID_HOST_INT], 0U);
	host2videofw_if = &m->native->interface.host;
}

struct control_worker { struct completion started, done; struct task_struct *task; bool setter; long result; };
static int control_worker(void *data)
{
	struct control_worker *worker = data;

	kthread_use_mm(m->mm); complete(&worker->started);
	worker->result = worker->setter ? control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ASPECTRATIO) : control(CSVID_IOC_GET_NOTIFY_TYPE, 0);
	kthread_unuse_mm(m->mm); complete_all(&worker->done); return 0;
}
static void faulted_reader_cannot_undo_a_concurrent_notification_change(struct kunit *test)
{
	struct control_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers); seed(0);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ENABLE | VIDEO_NOTIFY_TYPE_ASPECTRATIO), 0L);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_SET_NOTIFY_TYPE, VIDEO_NOTIFY_TYPE_ENABLE | VIDEO_NOTIFY_TYPE_DECODERERROR), 0L);
	fire_irq(VID_INT_NEWASPECTRATIO, 0); m->hold_copy = true;
	for (unsigned int i = 0; i < 2; i++) {
		workers[i].setter = i; init_completion(&workers[i].started); init_completion(&workers[i].done);
		workers[i].task = kthread_create(control_worker, &workers[i], "cnc-video-control-%u", i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(workers[i].task)); get_task_struct(workers[i].task);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_worker, workers[i].task), 0);
	}
	wake_up_process(workers[0].task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->copy_entered, HZ), 0UL);
	wake_up_process(workers[1].task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].started, HZ), 0UL);
	unsigned long inactive, deadline = jiffies + HZ;
	do { inactive = wait_task_inactive(workers[1].task, TASK_INTERRUPTIBLE); if (inactive) break; cond_resched(); } while (time_before(jiffies, deadline));
	KUNIT_EXPECT_NE(test, inactive, 0UL);
	fire_irq(VID_INT_FINDDECODERERROR, 0); complete_all(&m->copy_allowed);
	for (unsigned int i = 0; i < 2; i++) KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, 3 * HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, -EFAULT); KUNIT_EXPECT_EQ(test, workers[1].result, 0L);
	KUNIT_EXPECT_EQ(test, (unsigned int)vid_flags.bits.aspectratio_status, 0U);
	KUNIT_EXPECT_EQ(test, (unsigned int)vid_flags.bits.aspectratio_irq, 0U);
	KUNIT_ASSERT_EQ(test, control(CSVID_IOC_GET_NOTIFY_TYPE, (unsigned long)m->user), 0L);
	KUNIT_EXPECT_EQ(test, user_word(test), (u32)VIDEO_NOTIFY_TYPE_DECODERERROR);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(scalar_and_notification_controls_match_original_sdk),
	KUNIT_CASE(user_faults_preserve_notification_and_enable_state),
	KUNIT_CASE(cold_user_pages_are_copied_outside_irq_spinlocks),
	KUNIT_CASE(irq_during_wait_registration_is_seen_by_the_same_poll_call),
	KUNIT_CASE(repeated_poll_registers_and_preserves_readiness_until_acknowledged),
	KUNIT_CASE(copying_notifications_keeps_new_irqs_and_requeues_faulted_events),
	KUNIT_CASE(a_blocked_linux_poll_waiter_wakes_for_decode_finished),
	KUNIT_CASE(valid_channel_irqs_match_sdk_except_enabled_decode_finished),
	KUNIT_CASE(invalid_channels_and_missing_host_do_not_read_channel_storage),
	KUNIT_CASE(faulted_reader_cannot_undo_a_concurrent_notification_change), {}
};
static struct kunit_suite suite = { .name = "cnc1800l-video-control", .init = init_case, .test_cases = cases };
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
