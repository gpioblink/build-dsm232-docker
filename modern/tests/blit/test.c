// SPDX-License-Identifier: GPL-2.0-only
#include <kunit/test.h>
#include <linux/dma-mapping.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/delay.h>
#include <linux/completion.h>
#include <linux/kthread.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include "blit_ioctl.h"
#include "cnc-blit-board.h"

#define VA_IO_GRAPHICS_BASE 0xfb000000U
#define IO_GRAPHICS_SIZE 0x200
#include "cnc-blit-ioctl-compat.h"
typedef int (*cnc_proc_read_fn)(char *, char **, off_t, int, int *, void *);
typedef int (*cnc_proc_write_fn)(struct file *, const char *, unsigned long, void *);
struct proc_dir_entry *cnc_proc_create(const char *, umode_t, struct proc_dir_entry *, cnc_proc_read_fn, cnc_proc_write_fn, void *);
void cnc_proc_remove(const char *, struct proc_dir_entry *);
#include "cnc-blit-proc.h"

struct blit_model {
	u32 regs[IO_GRAPHICS_SIZE / 4], words[8192];
	unsigned int count;
	unsigned int dma_allocs, dma_frees, alloc_calls, fail_alloc;
	int stop_after, init_fail;
	bool fail_dma, busy_after_start;
	struct workqueue_struct *workqueue;
	struct mm_struct *mm;
	struct task_struct *copy_task;
	struct completion copy_entered, copy_allowed, copy_done;
	long copy_result;
	unsigned int locked_copies;
	struct file *file, *second;
	void __user *user, *readonly;
};
static struct blit_model *m;
static unsigned int nodes;
static unsigned long model_copy_to(void __user *, const void *, unsigned long);
static unsigned long model_copy_from(void *, const void __user *, unsigned long);
static u32 model_read(const volatile void __iomem *address)
{
	unsigned long offset = (unsigned long)address - VA_IO_GRAPHICS_BASE;
	if (WARN_ON(offset >= IO_GRAPHICS_SIZE || (offset & 3))) return 0;
	if (offset == BLIT_REG_CMDQUE_EMPTY_CNT && m->stop_after >= 0 && m->count >= m->stop_after) return 0;
	return m->regs[offset / 4];
}
static void model_write(u32 value, volatile void __iomem *address)
{
	unsigned long offset = (unsigned long)address - VA_IO_GRAPHICS_BASE;
	if (WARN_ON(offset >= IO_GRAPHICS_SIZE || (offset & 3))) return;
	if (offset == BLIT_REG_CMD_QUE) {
		if (m->count < ARRAY_SIZE(m->words)) m->words[m->count++] = value;
		if (m->busy_after_start && !(value >> CMD_IDX_LSB)) m->regs[BLIT_REG_STATUS / 4] = 0;
	} else if (offset != BLIT_REG_SW_RESET) m->regs[offset / 4] = value;
}
static void *model_kzalloc(size_t size, gfp_t flags)
{
	return ++m->alloc_calls == m->fail_alloc ? NULL : kzalloc(size, flags);
}
static void *model_dma_alloc(struct device *dev, size_t size, dma_addr_t *handle, gfp_t flags)
{
	void *cpu = m->fail_dma ? NULL : dma_alloc_coherent(dev, size, handle, flags);
	if (cpu) m->dma_allocs++;
	return cpu;
}
static void model_dma_free(struct device *dev, size_t size, void *cpu, dma_addr_t handle)
{
	m->dma_frees++; dma_free_coherent(dev, size, cpu, handle);
}
static struct platform_device *model_platform(const struct platform_device_info *info)
{
	return m->init_fail == 2 ? ERR_PTR(-ENOMEM) : platform_device_register_full(info);
}
static int model_mask(struct device *dev, u64 mask)
{
	return m->init_fail == 3 ? -EIO : dma_set_mask_and_coherent(dev, mask);
}
static bool model_can_mmap(struct device *dev) { return m->init_fail != 4 && dma_can_mmap(dev); }
static int model_misc(struct miscdevice *dev)
{
	struct file pending = {};
	int ret = dev->fops->open(NULL, &pending);
	if (WARN_ON(ret != -ENODEV)) { if (!ret) dev->fops->release(NULL, &pending); }
	return m->init_fail == 6 ? -EBUSY : misc_register(dev);
}
static struct proc_dir_entry *model_proc(const char *name, umode_t mode, struct proc_dir_entry *parent,
	cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	return m->init_fail == 7 ? NULL : cnc_proc_create(name, mode, parent, read, write, data);
}
#undef ioread32
#undef iowrite32
#define ioread32(address) model_read((void __iomem *)(unsigned long)(address))
#define iowrite32(value, address) model_write(value, (void __iomem *)(unsigned long)(address))
#include "blit_hw.c"
#include "blit_ioctl.c"
#undef kzalloc
#define kzalloc model_kzalloc
#define copy_to_user model_copy_to
#define copy_from_user model_copy_from
#define schedule_delayed_work(work, delay) queue_delayed_work(m->workqueue, work, delay)
#define dma_alloc_coherent model_dma_alloc
#define dma_free_coherent model_dma_free
#define platform_device_register_full model_platform
#define dma_set_mask_and_coherent model_mask
#define dma_can_mmap model_can_mmap
#define misc_register model_misc
#define cnc_proc_create model_proc
#include "cnc18xx_blit.c"
#undef kzalloc
#undef copy_to_user
#undef copy_from_user
#undef schedule_delayed_work
#undef dma_alloc_coherent
#undef dma_free_coherent
#undef platform_device_register_full
#undef dma_set_mask_and_coherent
#undef dma_can_mmap
#undef misc_register
#undef cnc_proc_create
#undef ioread32
#undef iowrite32
#include "scenarios.h"
#include "cnc-blit-reference.h"

static unsigned long model_copy_to(void __user *to, const void *from, unsigned long count)
{
	m->locked_copies += mutex_is_locked(&blit_lock);
	if (current == m->copy_task) {
		complete(&m->copy_entered);
		if (!wait_for_completion_timeout(&m->copy_allowed, 2 * HZ)) return count;
	}
	return copy_to_user(to, from, count);
}
static unsigned long model_copy_from(void *to, const void __user *from, unsigned long count)
{
	m->locked_copies += mutex_is_locked(&blit_lock);
	return copy_from_user(to, from, count);
}

static void healthy(void)
{
	m->stop_after = -1; m->busy_after_start = false;
	m->regs[BLIT_REG_STATUS / 4] = BIT(BLIT_STATUS_BIT);
	m->regs[BLIT_REG_CMDQUE_EMPTY_CNT / 4] = 128 << BLIT_REG_CMDQUE_EMPTY_CNT_LSB;
}
static struct file *open_device(void)
{
	struct path parent; struct dentry *child; struct file *file; int ret;
	char name[64];

	snprintf(name, sizeof(name), "/dev/blit-test-%u", nodes++);
	scoped_with_init_fs() {
		child = start_creating_path(AT_FDCWD, name, &parent, 0);
		if (IS_ERR(child)) return ERR_CAST(child);
		ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
			S_IFCHR | 0600, MKDEV(MISC_MAJOR, cs_blit_miscdev.minor), NULL);
		end_creating_path(&parent, child);
	}
	if (ret) return ERR_PTR(ret);
	scoped_with_init_fs() file = filp_open(name, O_RDWR, 0);
	return file;
}
static void cleanup(void *unused)
{
	healthy();
	if (!IS_ERR_OR_NULL(m->second)) filp_close(m->second, NULL);
	if (!IS_ERR_OR_NULL(m->file)) filp_close(m->file, NULL);
	flush_delayed_fput();
	/* These tests explicitly unmap successful VMAs before teardown. */
	if (m->workqueue) { flush_workqueue(m->workqueue); destroy_workqueue(m->workqueue); }
	if (pblit_dev) blit_exit();
	if (m->mm) mmput(m->mm);
}
static int init_case(struct kunit *test)
{
	int ret;

	wait_for_initramfs();
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->workqueue = alloc_workqueue("cnc-blit-test-retire", WQ_UNBOUND, 0);
	if (!m->workqueue) return -ENOMEM;
	healthy(); ret = blit_init(); if (ret) return ret;
	m->file = open_device(); if (IS_ERR(m->file)) return PTR_ERR(m->file);
	m->second = open_device(); if (IS_ERR(m->second)) return PTR_ERR(m->second);
	m->user = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	m->readonly = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE,
		PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	m->mm = current->mm; mmget(m->mm);
	init_completion(&m->copy_entered); init_completion(&m->copy_allowed); init_completion(&m->copy_done);
	return IS_ERR_OR_NULL(m->user) ? -ENOMEM : 0;
}
static long control(struct file *file, unsigned int cmd)
{
	return file->f_op->unlocked_ioctl(file, cmd, (unsigned long)m->user);
}
static BLIT_DMA_BUFFER_STUFF_t allocate(struct kunit *test, u32 size)
{
	BLIT_DMA_BUFFER_STUFF_t buffer = {.user_needed_size = size};

	KUNIT_EXPECT_EQ(test, copy_to_user(m->user, &buffer, sizeof(buffer)), 0UL);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_MALLOC_DMA), 0L);
	KUNIT_EXPECT_EQ(test, copy_from_user(&buffer, m->user, sizeof(buffer)), 0UL);
	return buffer;
}
static void coherent_mapping_smoke(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t buffer = allocate(test, PAGE_SIZE + 1);
	struct blit_file *context = m->file->private_data;
	struct blit_buffer *owned = list_first_entry(&context->buffers, struct blit_buffer, owner);
	unsigned long address;
	u32 value = 0x1977abcd;

	KUNIT_ASSERT_EQ(test, buffer.kernel_needed_size, (u32)PAGE_SIZE * 2);
	KUNIT_ASSERT_EQ(test, buffer.kernel_virt_addr, 0U);
	KUNIT_ASSERT_EQ(test, buffer.phy_addr, (u32)owned->dma);
	KUNIT_EXPECT_PTR_EQ(test, memchr_inv(owned->cpu, 0, owned->size), NULL);
	address = vm_mmap(m->file, 0, PAGE_SIZE * 2, PROT_READ | PROT_WRITE, MAP_SHARED, buffer.phy_addr);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR_VALUE(address), "dma mmap: %ld", (long)address);
	KUNIT_EXPECT_EQ(test, copy_to_user((void __user *)address, &value, sizeof(value)), 0UL);
	KUNIT_EXPECT_EQ(test, *(u32 *)owned->cpu, value);
	KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE * 2), 0);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
	KUNIT_EXPECT_TRUE(test, list_empty(&context->buffers));
}
static struct blit_buffer *first_buffer(struct file *file)
{
	struct blit_file *context = file->private_data;
	return list_first_entry_or_null(&context->buffers, struct blit_buffer, owner);
}
static void ownership_is_per_open_and_dup_shares_the_file(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, 1);
	struct blit_buffer *buffer = first_buffer(m->file);
	struct file *duplicate = get_file(m->file);

	KUNIT_EXPECT_EQ(test, control(m->second, BLIT_FREE_DMA), (long)-ENOENT);
	filp_close(m->second, NULL); m->second = NULL; flush_delayed_fput();
	KUNIT_EXPECT_PTR_EQ(test, first_buffer(m->file), buffer);
	KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	filp_close(duplicate, NULL); flush_delayed_fput();
	KUNIT_EXPECT_PTR_EQ(test, first_buffer(m->file), buffer);
	KUNIT_EXPECT_EQ(test, buffer->dma, (dma_addr_t)desc.phy_addr);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
}
static void forged_free_pointer_and_size_never_select_memory(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE);

	desc.kernel_virt_addr = 0xdeadbeef; desc.kernel_needed_size = ~0U;
	KUNIT_ASSERT_EQ(test, copy_to_user(m->user, &desc, sizeof(desc)), 0UL);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&desc, m->user, sizeof(desc)), 0UL);
	KUNIT_EXPECT_EQ(test, desc.phy_addr | desc.kernel_virt_addr | desc.kernel_needed_size, 0U);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), (long)-ENOENT);
	flush_workqueue(m->workqueue); KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
}
static void user_faults_roll_back_allocations_and_preserve_free(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = {.user_needed_size = PAGE_SIZE};
	unsigned long partial = (unsigned long)m->user + PAGE_SIZE - sizeof(desc);
	struct blit_buffer *owned;

	KUNIT_EXPECT_EQ(test, m->file->f_op->unlocked_ioctl(m->file, BLIT_MALLOC_DMA, 1), (long)-EFAULT);
	KUNIT_ASSERT_EQ(test, copy_to_user((void __user *)partial, &desc, sizeof(desc)), 0UL);
	/* This real mapping was populated then protected read-only. */
	KUNIT_ASSERT_EQ(test, sys_mprotect(partial & PAGE_MASK, PAGE_SIZE, PROT_READ), 0);
	KUNIT_EXPECT_EQ(test, m->file->f_op->unlocked_ioctl(m->file, BLIT_MALLOC_DMA, partial), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, m->dma_allocs, 1U); KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
	KUNIT_ASSERT_EQ(test, sys_mprotect(partial & PAGE_MASK, PAGE_SIZE, PROT_READ | PROT_WRITE), 0);
	desc = allocate(test, PAGE_SIZE); owned = first_buffer(m->file);
	KUNIT_ASSERT_EQ(test, sys_mprotect((unsigned long)m->user, PAGE_SIZE, PROT_READ), 0);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), (long)-EFAULT);
	KUNIT_EXPECT_PTR_EQ(test, first_buffer(m->file), owned);
	KUNIT_ASSERT_EQ(test, sys_mprotect((unsigned long)m->user, PAGE_SIZE, PROT_READ | PROT_WRITE), 0);
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
}
static void allocation_bounds_and_failures_do_not_publish_buffers(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc;
	static const u32 sizes[] = {0, ~0U, 1U << 31};

	for (unsigned int i = 0; i < ARRAY_SIZE(sizes); i++) {
		desc = (BLIT_DMA_BUFFER_STUFF_t){.user_needed_size = sizes[i]};
		KUNIT_ASSERT_EQ(test, copy_to_user(m->user, &desc, sizeof(desc)), 0UL);
		KUNIT_EXPECT_EQ(test, control(m->file, BLIT_MALLOC_DMA), i ? (long)-E2BIG : (long)-EINVAL);
	}
	desc.user_needed_size = PAGE_SIZE;
	KUNIT_ASSERT_EQ(test, copy_to_user(m->user, &desc, sizeof(desc)), 0UL);
	m->fail_alloc = m->alloc_calls + 1;
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_MALLOC_DMA), (long)-ENOMEM); m->fail_alloc = 0;
	m->fail_dma = true;
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_MALLOC_DMA), (long)-ENOMEM); m->fail_dma = false;
	KUNIT_EXPECT_PTR_EQ(test, first_buffer(m->file), NULL);
	KUNIT_EXPECT_EQ(test, m->dma_allocs, 0U);
}
static void mappings_check_owner_offsets_and_full_length(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE * 2);
	unsigned long address;

	address = vm_mmap(m->second, 0, PAGE_SIZE, PROT_READ, MAP_SHARED, desc.phy_addr);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-ENOENT);
	address = vm_mmap(m->file, 0, PAGE_SIZE * 2, PROT_READ, MAP_SHARED, desc.phy_addr + PAGE_SIZE);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-EINVAL);
	address = vm_mmap(m->file, 0, PAGE_SIZE, PROT_READ, MAP_SHARED, desc.phy_addr + PAGE_SIZE * 2);
	KUNIT_EXPECT_EQ(test, (long)address, (long)-ENOENT);
	address = vm_mmap(m->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, desc.phy_addr + PAGE_SIZE);
	KUNIT_ASSERT_FALSE(test, IS_ERR_VALUE(address));
	KUNIT_EXPECT_EQ(test, put_user(0xabcdef01U, (u32 __user *)address), 0);
	KUNIT_EXPECT_EQ(test, *(u32 *)(first_buffer(m->file)->cpu + PAGE_SIZE), 0xabcdef01U);
	KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE), 0);
}
static void explicit_free_keeps_mapped_storage_until_last_vma(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE * 4);
	struct blit_buffer *buffer = first_buffer(m->file);
	unsigned long address = vm_mmap(m->file, 0, PAGE_SIZE * 4, PROT_READ | PROT_WRITE, MAP_SHARED, desc.phy_addr);

	KUNIT_ASSERT_FALSE(test, IS_ERR_VALUE(address));
	KUNIT_EXPECT_EQ(test, kref_read(&buffer->refs), 2U);
	KUNIT_EXPECT_EQ(test, vm_munmap(address + PAGE_SIZE, PAGE_SIZE), 0);
	KUNIT_EXPECT_EQ(test, kref_read(&buffer->refs), 3U); /* owner + split VMAs */
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
	flush_workqueue(m->workqueue); KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	KUNIT_EXPECT_EQ(test, put_user(0x77665544U, (u32 __user *)(address + PAGE_SIZE * 2)), 0);
	KUNIT_EXPECT_EQ(test, *(u32 *)(buffer->cpu + PAGE_SIZE * 2), 0x77665544U);
	KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE), 0);
	KUNIT_EXPECT_EQ(test, kref_read(&buffer->refs), 1U);
	KUNIT_EXPECT_EQ(test, vm_munmap(address + PAGE_SIZE * 2, PAGE_SIZE * 2), 0);
	flush_workqueue(m->workqueue); KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
}
static void closing_fd_keeps_the_vma_and_backend_alive(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE);
	unsigned long address = vm_mmap(m->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, desc.phy_addr);
	struct blit_buffer *buffer = first_buffer(m->file);

	KUNIT_ASSERT_FALSE(test, IS_ERR_VALUE(address));
	filp_close(m->file, NULL); m->file = NULL; flush_delayed_fput();
	KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	KUNIT_EXPECT_EQ(test, put_user(0x12345678U, (u32 __user *)address), 0);
	KUNIT_EXPECT_EQ(test, *(u32 *)buffer->cpu, 0x12345678U);
	KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE), 0);
	flush_delayed_fput(); flush_workqueue(m->workqueue);
	KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
}
static void busy_or_error_hardware_quarantines_retired_dma(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE);
	struct blit_buffer *buffer = first_buffer(m->file);

	(void)desc;
	m->regs[BLIT_REG_STATUS / 4] = 0;
	KUNIT_ASSERT_EQ(test, control(m->file, BLIT_FREE_DMA), 0L);
	flush_delayed_work(&buffer->retire); KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	KUNIT_EXPECT_TRUE(test, delayed_work_pending(&buffer->retire));
	m->regs[BLIT_REG_STATUS / 4] = BIT(BLIT_STATUS_BIT) | BIT(BLIT_AHB_ERR_BIT);
	flush_delayed_work(&buffer->retire); KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	healthy(); m->regs[BLIT_REG_CMDQUE_EMPTY_CNT / 4] = 127 << BLIT_REG_CMDQUE_EMPTY_CNT_LSB;
	flush_delayed_work(&buffer->retire); KUNIT_EXPECT_EQ(test, m->dma_frees, 0U);
	healthy(); flush_delayed_work(&buffer->retire); KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
}
static void original_arm_commands_and_uapi_layout_match(struct kunit *test)
{
	const u32 *layout = (const u32 *)blit_reference;
	const unsigned char *next = blit_reference + 7 * sizeof(u32);
	CSBlit_HW_Device_t *hw = &pblit_dev->hwdev;
	union blit_arguments arg;
	size_t length;
	unsigned int successes = 0;

	KUNIT_ASSERT_EQ(test, layout[0], (u32)sizeof(CSBLIT_Bitmap_t));
	KUNIT_ASSERT_EQ(test, layout[1], (u32)sizeof(CSBLIT_FillRectParams_t));
	KUNIT_ASSERT_EQ(test, layout[2], (u32)sizeof(CSBLIT_CopyRectParams_t));
	KUNIT_ASSERT_EQ(test, layout[3], (u32)sizeof(CSBLIT_ScalorParams_t));
	KUNIT_ASSERT_EQ(test, layout[4], (u32)sizeof(CSBLIT_CompParams_t));
	KUNIT_ASSERT_EQ(test, layout[5], (u32)offsetof(CSBlit_HW_Device_t, error));
	KUNIT_ASSERT_EQ(test, layout[6], (u32)offsetof(CSBLIT_Bitmap_t, Data_p));
	for (unsigned int id = 0; id < BLIT_REFERENCE_CASES; id++) {
		const u32 *expected = (const u32 *)next;
		unsigned int cmd = scenario(id, &arg, &length);
		long ret;

		memset(hw, 0, sizeof(*hw)); hw->RegBaseAddr = VA_IO_GRAPHICS_BASE; hw->BlitType = BLIT_TYPE_1200;
		healthy(); KUNIT_ASSERT_EQ(test, blit_initialize(hw), 0); m->count = 0;
		KUNIT_ASSERT_EQ(test, copy_to_user(m->user, &arg, length), 0UL);
		ret = control(m->file, _IOW('B', cmd, int));
		KUNIT_ASSERT_EQ_MSG(test, ret, (long)(s32)expected[0], "scenario %u", id);
		KUNIT_ASSERT_EQ_MSG(test, m->count, expected[1], "scenario %u words", id);
		KUNIT_ASSERT_MEMEQ_MSG(test, m->words, expected + 2, m->count * sizeof(u32), "scenario %u commands", id);
		KUNIT_ASSERT_MEMEQ_MSG(test, hw, next + 8 + BLIT_REFERENCE_WORDS * 4, layout[5], "scenario %u state", id);
		KUNIT_EXPECT_EQ(test, hw->error, 0); successes += ret == 0;
		next += 8 + BLIT_REFERENCE_WORDS * 4 + layout[5];
	}
	kunit_info(test, "Blitter original ARM vectors: %u, successful: %u", BLIT_REFERENCE_CASES, successes);
}
static long drawing(struct kunit *test, unsigned int id)
{
	union blit_arguments arg; size_t length;
	unsigned int cmd = scenario(id, &arg, &length);

	KUNIT_EXPECT_EQ(test, copy_to_user(m->user, &arg, length), 0UL);
	return control(m->file, _IOW('B', cmd, int));
}
static void fifo_timeout_stops_every_remaining_command_and_retry_reinitializes(struct kunit *test)
{
	unsigned int vectors = 0;

	for (unsigned int op = 0; op < 6; op++) {
		healthy(); m->count = 0; KUNIT_ASSERT_EQ(test, drawing(test, op), 0L);
		unsigned int length = m->count;
		for (unsigned int prefix = 0; prefix < length; prefix++) {
			healthy(); m->count = 0; m->stop_after = prefix;
			KUNIT_ASSERT_EQ(test, drawing(test, op), (long)-ETIMEDOUT);
			KUNIT_ASSERT_EQ(test, m->count, prefix);
			KUNIT_EXPECT_TRUE(test, pblit_dev->faulted);
			healthy(); m->count = 0;
			KUNIT_ASSERT_EQ(test, drawing(test, op), 0L);
			KUNIT_EXPECT_FALSE(test, pblit_dev->faulted);
			vectors++;
		}
	}
	kunit_info(test, "Blitter command prefix failures/retries: %u", vectors);
}
static void idle_and_scaler_timeouts_propagate_and_do_not_reload_after_failure(struct kunit *test)
{
	unsigned long start;

	for (unsigned int op = 0; op < 3; op++) {
		healthy(); m->count = 0; m->busy_after_start = true;
		start = jiffies;
		KUNIT_EXPECT_EQ(test, drawing(test, op), (long)-ETIMEDOUT);
		KUNIT_EXPECT_LE(test, jiffies - start, msecs_to_jiffies(2000));
		KUNIT_ASSERT_GT(test, m->count, 0U);
		KUNIT_EXPECT_EQ(test, m->words[m->count - 1] >> CMD_IDX_LSB, (u32)CMD_STARTUP);
		healthy(); KUNIT_ASSERT_EQ(test, drawing(test, op), 0L);
	}
}
static void hardware_errors_and_bad_empty_count_are_reported(struct kunit *test)
{
	for (unsigned int bit = BLIT_ERR_BIT; bit <= BLIT_AHB_ERR_BIT; bit++) {
		healthy(); m->count = 0; m->regs[BLIT_REG_STATUS / 4] |= BIT(bit);
		KUNIT_EXPECT_EQ(test, drawing(test, 0), (long)-EIO);
		KUNIT_EXPECT_EQ(test, m->count, 0U);
		healthy(); KUNIT_ASSERT_EQ(test, drawing(test, 0), 0L);
	}
	m->regs[BLIT_REG_CMDQUE_EMPTY_CNT / 4] = 129 << BLIT_REG_CMDQUE_EMPTY_CNT_LSB;
	KUNIT_EXPECT_EQ(test, WaitCMDQueueEmpty(&pblit_dev->hwdev), 0);
	KUNIT_EXPECT_EQ(test, pblit_dev->hwdev.error, -EIO);
}
static void initialization_failures_unwind_publication_and_allow_retry(struct kunit *test)
{
	filp_close(m->second, NULL); m->second = NULL;
	filp_close(m->file, NULL); m->file = NULL; flush_delayed_fput(); blit_exit();
	for (unsigned int stage = 1; stage <= 8; stage++) {
		healthy(); m->init_fail = stage;
		if (stage == 1) m->fail_alloc = m->alloc_calls + 1;
		if (stage == 5) m->regs[BLIT_REG_STATUS / 4] |= BIT(BLIT_AHB_ERR_BIT);
		if (stage == 8) m->regs[BLIT_REG_CMDQUE_EMPTY_CNT / 4] = 0;
		KUNIT_EXPECT_LT_MSG(test, blit_init(), 0, "stage %u", stage);
		KUNIT_EXPECT_PTR_EQ(test, pblit_dev, NULL);
		KUNIT_EXPECT_TRUE(test, list_empty(&cnc_proc_entries));
		healthy(); m->init_fail = 0; m->fail_alloc = 0;
		KUNIT_ASSERT_EQ_MSG(test, blit_init(), 0, "retry %u", stage);
		KUNIT_EXPECT_EQ(test, blit_init(), -EBUSY);
		blit_exit();
	}
}
static void stopped_files_and_mappings_pin_dma_device_until_retirement(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE);
	struct blit_buffer *buffer = first_buffer(m->file);
	struct device *dev = get_device(&pblit_dev->pdev->dev);
	unsigned long address = vm_mmap(m->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, desc.phy_addr);

	KUNIT_ASSERT_FALSE(test, IS_ERR_VALUE(address));
	blit_exit();
	KUNIT_EXPECT_TRUE(test, device_is_registered(dev));
	KUNIT_EXPECT_EQ(test, control(m->file, BLIT_FREE_DMA), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, drawing(test, 0), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, put_user(0xfedcba98U, (u32 __user *)address), 0);
	KUNIT_EXPECT_EQ(test, *(u32 *)buffer->cpu, 0xfedcba98U);
	filp_close(m->file, NULL); m->file = NULL;
	filp_close(m->second, NULL); m->second = NULL; flush_delayed_fput();
	KUNIT_EXPECT_TRUE(test, device_is_registered(dev));
	KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE), 0);
	flush_delayed_fput(); flush_workqueue(m->workqueue);
	KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
	KUNIT_EXPECT_FALSE(test, device_is_registered(dev)); put_device(dev);
}
static void proc_commands_cannot_allocate_free_or_access_unbounded_registers(struct kunit *test)
{
	static const char *invalid[] = {"rl 200", "rl 3", "rl ffffffff", "rl -4", "rl 0 x", "rl", "", "unknown", " \t\n"};
	static const char *unsupported[] = {"page_malloc", "page_free 100", "wl 0 1"};

	for (unsigned int i = 0; i < ARRAY_SIZE(invalid); i++)
		KUNIT_EXPECT_EQ(test, blit_proc_write(NULL, invalid[i], strlen(invalid[i]), NULL), -EINVAL);
	for (unsigned int i = 0; i < ARRAY_SIZE(unsupported); i++)
		KUNIT_EXPECT_EQ(test, blit_proc_write(NULL, unsupported[i], strlen(unsupported[i]), NULL), -EOPNOTSUPP);
	KUNIT_EXPECT_EQ(test, blit_proc_write(NULL, "rl 0", 4, NULL), 4);
	KUNIT_EXPECT_EQ(test, blit_proc_write(NULL, "rl 0\0x", 6, NULL), -EINVAL);
}
static int free_worker(void *unused)
{
	kthread_use_mm(m->mm);
	m->copy_result = control(m->file, BLIT_FREE_DMA);
	kthread_unuse_mm(m->mm);
	complete(&m->copy_done);
	return 0;
}
static void release_copy_worker(void *unused)
{
	complete(&m->copy_allowed);
	if (m->copy_task) { kthread_stop(m->copy_task); put_task_struct(m->copy_task); m->copy_task = NULL; }
}
static void faultable_free_response_does_not_block_real_mmap(struct kunit *test)
{
	BLIT_DMA_BUFFER_STUFF_t desc = allocate(test, PAGE_SIZE);
	unsigned long address = 0;
	bool unlocked;

	m->copy_task = kthread_create(free_worker, NULL, "cnc-blit-free");
	KUNIT_ASSERT_FALSE(test, IS_ERR(m->copy_task)); get_task_struct(m->copy_task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, release_copy_worker, NULL), 0);
	wake_up_process(m->copy_task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->copy_entered, HZ), 0UL);
	unlocked = mutex_trylock(&blit_lock);
	KUNIT_EXPECT_TRUE(test, unlocked);
	if (unlocked) {
		mutex_unlock(&blit_lock);
		address = vm_mmap(m->file, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, desc.phy_addr);
		KUNIT_EXPECT_FALSE(test, IS_ERR_VALUE(address));
	}
	complete(&m->copy_allowed);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&m->copy_done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, m->copy_result, 0L);
	KUNIT_EXPECT_EQ(test, m->locked_copies, 0U);
	if (address && !IS_ERR_VALUE(address)) {
		KUNIT_EXPECT_EQ(test, put_user(0xaabbccddU, (u32 __user *)address), 0);
		KUNIT_EXPECT_EQ(test, vm_munmap(address, PAGE_SIZE), 0);
	}
	flush_workqueue(m->workqueue); KUNIT_EXPECT_EQ(test, m->dma_frees, 1U);
}
static void framebuffer_getters_and_bad_user_arguments_propagate_faults(struct kunit *test)
{
	static const struct { unsigned int cmd; u32 value; } getters[] = {
		{BLIT_GET_FB0_ADDR, FB0_REGION}, {BLIT_GET_FB1_ADDR, FB1_REGION},
		{BLIT_GET_FB0_SIZE, FB0_SIZE}, {BLIT_GET_FB1_SIZE, FB1_SIZE},
		{CSBLIT_GET_FB2_ADDR, FB2_REGION}, {CSBLIT_GET_FB2_SIZE, FB2_SIZE},
		{CSBLIT_GET_FB3_ADDR, FB3_REGION}, {CSBLIT_GET_FB3_SIZE, FB3_SIZE},
	};
	u32 value;
	unsigned int commands = m->count;

	for (unsigned int i = 0; i < ARRAY_SIZE(getters); i++) {
		KUNIT_EXPECT_EQ(test, control(m->file, getters[i].cmd), 0L);
		KUNIT_ASSERT_EQ(test, get_user(value, (u32 __user *)m->user), 0);
		KUNIT_EXPECT_EQ(test, value, getters[i].value);
		KUNIT_EXPECT_EQ(test, m->file->f_op->unlocked_ioctl(m->file, getters[i].cmd, 1), (long)-EFAULT);
		KUNIT_EXPECT_EQ(test, m->file->f_op->unlocked_ioctl(m->file, getters[i].cmd, (unsigned long)m->readonly), (long)-EFAULT);
	}
	for (unsigned int cmd = 1; cmd <= 4; cmd++)
		KUNIT_EXPECT_EQ(test, m->file->f_op->unlocked_ioctl(m->file, _IOW('B', cmd, int), 1), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, control(m->file, _IOW('X', 1, int)), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, m->count, commands);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(coherent_mapping_smoke),
	KUNIT_CASE(ownership_is_per_open_and_dup_shares_the_file),
	KUNIT_CASE(forged_free_pointer_and_size_never_select_memory),
	KUNIT_CASE(user_faults_roll_back_allocations_and_preserve_free),
	KUNIT_CASE(allocation_bounds_and_failures_do_not_publish_buffers),
	KUNIT_CASE(mappings_check_owner_offsets_and_full_length),
	KUNIT_CASE(explicit_free_keeps_mapped_storage_until_last_vma),
	KUNIT_CASE(closing_fd_keeps_the_vma_and_backend_alive),
	KUNIT_CASE(busy_or_error_hardware_quarantines_retired_dma),
	KUNIT_CASE(original_arm_commands_and_uapi_layout_match),
	KUNIT_CASE(fifo_timeout_stops_every_remaining_command_and_retry_reinitializes),
	KUNIT_CASE(idle_and_scaler_timeouts_propagate_and_do_not_reload_after_failure),
	KUNIT_CASE(hardware_errors_and_bad_empty_count_are_reported),
	KUNIT_CASE(initialization_failures_unwind_publication_and_allow_retry),
	KUNIT_CASE(stopped_files_and_mappings_pin_dma_device_until_retirement),
	KUNIT_CASE(proc_commands_cannot_allocate_free_or_access_unbounded_registers),
	KUNIT_CASE(faultable_free_response_does_not_block_real_mmap),
	KUNIT_CASE(framebuffer_getters_and_bad_user_arguments_propagate_faults), {}
};
static struct kunit_suite suite = {
	.name = "cnc1800l-blit", .init = init_case, .test_cases = cases,
};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
