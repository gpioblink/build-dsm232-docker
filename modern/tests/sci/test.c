// SPDX-License-Identifier: GPL-2.0-only
/* Real Linux APIs; registers, card/FIFO actions and failures are fixtures. */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/kthread.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/rwsem.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "cnc-sci-compat.h"
#include "cnc-sci-proc.h"
#define PA_SCI_BASE 0x801f0000
#define IRQ_SMART_CART 14
#define PCLK_FREQ 47250000

enum failure { NONE, CLAIM, MAP, IRQ_MAP, IRQ_REQUEST, PROC, DEVICE };
struct model {
	struct resource memory_root;
	u16 registers[0x1000 / 2], sdk_registers[0x1000 / 2];
	struct {u16 reg, value;} writes[512], sdk_writes[512];
	unsigned int nwrites, nsdk_writes, reads, rxhead, rxcount, txcount, ntx;
	u8 rx[32], tx[2048];
	struct fwnode_handle *node;
	struct irq_domain *domain;
	unsigned int irq;
	bool claimed, mapped, irq_requested, proc, device, invalid, stuck_mode, remove_during_copy;
	int early_open, early_proc;
	enum failure failure;
	struct file *files[16]; unsigned int nfiles;
	struct vfsmount *proc_mount;
	void __user *user;
};
static struct model *m;
#define check(c) do { if (!(c)) m->invalid = true; } while (0)
static int sci_proc_write(struct file *, const char *, unsigned long, void *);
static struct file *open_node(int flags)
{
	struct file *file;
	#ifdef scoped_with_init_fs
	scoped_with_init_fs() file = filp_open("/dev/smartcard", O_RDWR | flags, 0);
#else
	file = filp_open("/dev/smartcard", O_RDWR | flags, 0);
#endif
	return file;
}
static struct resource *claim(resource_size_t base, resource_size_t size, const char *name)
{
	if (m->failure == CLAIM) return NULL;
	struct resource *r = __request_region(&m->memory_root, base, size, name, 0);
	m->claimed = !!r; return r;
}
static void release(resource_size_t base, resource_size_t size)
{
	check(m->claimed && !m->mapped); __release_region(&m->memory_root, base, size); m->claimed = false;
}
static void __iomem *map(resource_size_t base, size_t size)
{
	check(m->claimed && base == PA_SCI_BASE && size == 0x1000);
	if (m->failure == MAP) return NULL;
	m->mapped = true; return m->registers;
}
static void unmap(volatile void __iomem *p)
{
	check(m->mapped && p == m->registers && !m->irq_requested && !m->proc && !m->device);
	check(m->registers[0x6c / 2] == 0); m->mapped = false;
}
static unsigned long offset(const volatile void __iomem *p)
{
	unsigned long n = (unsigned long)p - (unsigned long)m->registers;
	check(m->mapped && n < sizeof(m->registers) && !(n & 1)); return n;
}
static u16 read16(const volatile void __iomem *p)
{
	unsigned long n = offset(p); m->reads++;
	if (n >= sizeof(m->registers)) return 0;
	if (n == 0x68) return m->rxcount;
	if (n == 0x64) return m->txcount;
	if (!n && m->rxcount) { m->rxcount--; return m->rx[m->rxhead++ % 32]; }
	return m->registers[n / 2];
}
static void write16(u16 value, volatile void __iomem *p)
{
	unsigned long n = offset(p);
	if (n >= sizeof(m->registers)) return;
	if (m->nwrites < ARRAY_SIZE(m->writes)) m->writes[m->nwrites] = (typeof(m->writes[0])){n, value};
	m->nwrites++;
	if (n == 0x08 && m->stuck_mode) return;
	m->registers[n / 2] = value;
	if (n == 0x78) m->registers[0x70 / 2] &= ~value;
	if (n == 0x68) m->rxcount = m->rxhead = 0;
	if (n == 0x64) m->txcount = 0;
	if (!n) {
		check(m->txcount < 32 && m->ntx < sizeof(m->tx));
		if (m->ntx < sizeof(m->tx)) m->tx[m->ntx++] = value;
		m->txcount++;
	}
}
static unsigned int map_irq(unsigned int hwirq)
{
	check(hwirq == 14); return m->failure == IRQ_MAP ? 0 : m->irq;
}
static int request(unsigned int irq, irq_handler_t handler, unsigned long flags, const char *name, void *data)
{
	check(m->mapped && !m->registers[0x6c / 2]);
	if (m->failure == IRQ_REQUEST) return -EBUSY;
	int ret = request_irq(irq, handler, flags, name, data);
	if (!ret) {
		m->irq_requested = true;
		m->registers[0x70 / 2] = BIT(13);
		check(!generic_handle_irq_safe(irq));
	}
	return ret;
}
static void free(unsigned int irq, void *data)
{
	check(m->mapped && !m->registers[0x6c / 2]); free_irq(irq, data); m->irq_requested = false;
}
static struct proc_dir_entry *create_proc(const char *name, umode_t mode, struct proc_dir_entry *parent,
	cnc_proc_read_fn read, cnc_proc_write_fn write, void *data)
{
	if (m->failure == PROC) return NULL;
	struct proc_dir_entry *p = cnc_proc_create(name, mode, parent, read, write, data);
	if (p) { m->proc = true; m->early_proc = sci_proc_write(NULL, "get 0", 5, NULL); }
	return p;
}
static void remove_proc(const char *name, struct proc_dir_entry *parent)
{ cnc_proc_remove(name, parent); m->proc = false; }
static int register_device(struct miscdevice *dev)
{
	if (m->failure == DEVICE) return -ENOMEM;
	int ret = misc_register(dev);
	if (!ret) {
		m->device = true; struct file *f = open_node(0);
		m->early_open = IS_ERR(f) ? PTR_ERR(f) : 0;
		if (!IS_ERR(f)) { filp_close(f, NULL); flush_delayed_fput(); }
	}
	return ret;
}
static void unregister_device(struct miscdevice *dev) { misc_deregister(dev); m->device = false; }
static unsigned long copy_in(void *destination, const void __user *source, unsigned long count)
{
	unsigned long ret = copy_from_user(destination, source, count);
	if (!ret && m->remove_during_copy) {
		m->remove_during_copy = false;
		m->registers[0x70 / 2] = BIT(1);
		check(!generic_handle_irq_safe(m->irq));
	}
	return ret;
}
#undef request_mem_region
#undef release_mem_region
#define request_mem_region claim
#define release_mem_region release
#undef ioremap
#undef iounmap
#undef readw
#undef writew
#define ioremap map
#define iounmap unmap
#define readw read16
#define writew write16
#define cnc_irq_map map_irq
#define request_irq request
#define free_irq free
#define cnc_proc_create create_proc
#define cnc_proc_remove remove_proc
#define misc_register register_device
#define misc_deregister unregister_device
#define copy_from_user copy_in
#include "cnc-sci-body.h"
#undef request_mem_region
#undef release_mem_region
#undef ioremap
#undef iounmap
#undef readw
#undef writew
#undef cnc_irq_map
#undef request_irq
#undef free_irq
#undef cnc_proc_create
#undef cnc_proc_remove
#undef misc_register
#undef misc_deregister
#undef copy_from_user

static u16 sdk_read(unsigned int reg, unsigned int channel) { check(!channel); return m->sdk_registers[reg / 2]; }
static void sdk_write(unsigned int reg, unsigned int channel, u16 value)
{
	check(!channel); m->sdk_registers[reg / 2] = value;
	if (m->nsdk_writes < ARRAY_SIZE(m->sdk_writes)) m->sdk_writes[m->nsdk_writes] = (typeof(m->sdk_writes[0])){reg, value};
	m->nsdk_writes++;
}
#undef sci_get_regs
#undef sci_set_regs
#define sci_get_regs sdk_read
#define sci_set_regs sdk_write
#include "cnc-sci-sdk.h"
#undef sci_get_regs
#undef sci_set_regs
static struct file *tracked(struct kunit *test, struct file *f)
{
	KUNIT_ASSERT_FALSE(test, IS_ERR_OR_NULL(f)); KUNIT_ASSERT_LT(test, m->nfiles, (unsigned int)ARRAY_SIZE(m->files));
	m->files[m->nfiles++] = f; return f;
}
static void close_file(struct file *file)
{
	for (unsigned int i = 0; i < m->nfiles; i++) if (m->files[i] == file) {
		m->files[i] = NULL; filp_close(file, NULL); flush_delayed_fput(); return;
	}
	m->invalid = true;
}
static void chip_nop(struct irq_data *data) {}
static struct irq_chip chip = {.name="sci-model", .irq_mask=chip_nop, .irq_unmask=chip_nop, .irq_ack=chip_nop};
static int domain_map(struct irq_domain *domain, unsigned int irq, irq_hw_number_t hwirq)
{ irq_set_chip_and_handler(irq, &chip, handle_level_irq); return 0; }
static const struct irq_domain_ops domain_ops = {.map=domain_map, .xlate=irq_domain_xlate_onecell};
static void cleanup(void *unused)
{
	cs_sci_exit();
	for (unsigned int i = 0; i < m->nfiles; i++) if (m->files[i]) { filp_close(m->files[i], NULL); flush_delayed_fput(); }
	if (!IS_ERR_OR_NULL(m->proc_mount)) kern_unmount(m->proc_mount);
	if (m->irq) irq_dispose_mapping(m->irq);
	if (m->domain) irq_domain_remove(m->domain);
	if (m->node) irq_domain_free_fwnode(m->node);
}
static int init_case(struct kunit *test)
{
	wait_for_initramfs(); m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	m->memory_root = (struct resource){.name="sci-model", .start=0, .end=UINT_MAX, .flags=IORESOURCE_MEM};
	int ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->node = irq_domain_alloc_named_fwnode("sci-model"); if (!m->node) return -ENOMEM;
	m->domain = irq_domain_create_linear(m->node, 32, &domain_ops, NULL); if (!m->domain) return -ENOMEM;
	m->irq = irq_create_mapping(m->domain, 14); if (!m->irq) return -ENOMEM;
	m->user = (void __user *)kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	return IS_ERR_OR_NULL(m->user) ? -ENOMEM : 0;
}
static long ioctl_call(struct file *file, unsigned int command, unsigned long argument)
{ return file->f_op->unlocked_ioctl(file, command, argument); }
static struct file *device_file(struct kunit *test, int flags)
{ return tracked(test, open_node(flags)); }
static struct file *proc_file(struct kunit *test)
{
	if (!m->proc_mount) {
		struct file_system_type *type = get_fs_type("proc"); KUNIT_ASSERT_NOT_NULL(test, type);
		m->proc_mount = kern_mount(type); put_filesystem(type); KUNIT_ASSERT_FALSE(test, IS_ERR(m->proc_mount));
	}
	struct path root = {.mnt=m->proc_mount, .dentry=m->proc_mount->mnt_root};
	return tracked(test, file_open_root(&root, "sci_io", O_WRONLY, 0));
}
static ssize_t command(struct file *file, const char *text)
{
	size_t count = strlen(text); loff_t pos = 0;
	if (copy_to_user(m->user, text, count)) return -EFAULT;
	return file->f_op->write(file, m->user, count, &pos);
}
static void dispatch(struct kunit *test, u16 events)
{
	m->registers[SCI_RIS / 2] = events;
	KUNIT_ASSERT_EQ(test, generic_handle_irq_safe(m->irq), 0); tasklet_kill(&sci_tasklet);
}
static bool released(void) { return !m->claimed && !m->mapped && !m->irq_requested && !m->proc && !m->device; }
static void real_misc_open_is_exclusive_and_dup_keeps_session(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); KUNIT_EXPECT_EQ(test, m->early_open, -ENODEV); KUNIT_EXPECT_EQ(test, m->early_proc, -ENODEV);
	struct file *file = device_file(test, 0), *next = open_node(0);
	KUNIT_ASSERT_TRUE(test, IS_ERR(next)); KUNIT_EXPECT_EQ(test, PTR_ERR(next), -EBUSY);
	struct file *dup = get_file(file); close_file(file);
	KUNIT_EXPECT_TRUE(test, sci_opened); filp_close(dup, NULL); flush_delayed_fput();
	KUNIT_EXPECT_FALSE(test, sci_opened); close_file(device_file(test, 0)); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void six_registration_failures_unwind_and_retry(struct kunit *test)
{
	for (enum failure failure = CLAIM; failure <= DEVICE; failure++) {
		m->failure = failure; KUNIT_EXPECT_LT(test, cs_sci_init(), 0);
		KUNIT_EXPECT_TRUE(test, released()); KUNIT_EXPECT_FALSE(test, sci_ready); KUNIT_EXPECT_PTR_EQ(test, sci_base, NULL);
		m->failure = NONE; KUNIT_ASSERT_EQ(test, cs_sci_init(), 0);
		KUNIT_EXPECT_EQ(test, cs_sci_init(), -EBUSY); KUNIT_EXPECT_TRUE(test, sci_ready);
		cs_sci_exit(); KUNIT_EXPECT_TRUE(test, released());
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SCI registration failure stages: 6\n");
}
static void held_files_cannot_reach_a_new_generation(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *old = device_file(test, O_NONBLOCK), *proc = proc_file(test);
	cs_sci_exit(); unsigned int writes = m->nwrites; loff_t pos = 0;
	KUNIT_EXPECT_EQ(test, ioctl_call(old, SCI_IOC_SET_PARITY, 1), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, old->f_op->read(old, m->user, 1, &pos), (ssize_t)-ENODEV);
	KUNIT_EXPECT_EQ(test, old->f_op->write(old, m->user, 1, &pos), (ssize_t)-ENODEV);
	KUNIT_EXPECT_TRUE(test, old->f_op->poll(old, NULL) & EPOLLHUP);
	KUNIT_EXPECT_LT(test, command(proc, "get 0"), (ssize_t)0); KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *next = device_file(test, O_NONBLOCK);
	KUNIT_EXPECT_EQ(test, ioctl_call(old, SCI_IOC_SET_PARITY, 1), (long)-ENODEV);
	close_file(old); KUNIT_EXPECT_TRUE(test, sci_opened); close_file(next); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void valid_math_matches_128_sdk_vectors(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0);
	for (unsigned int i = 0; i < 64; i++) {
		unsigned int frequency = 100000 + i * 100000;
		KUNIT_ASSERT_EQ(test, _sci_set_sc_clock(0, frequency), 0); sdk__sci_set_sc_clock(0, frequency);
		KUNIT_EXPECT_EQ(test, m->registers[SCI_CLKICC / 2], m->sdk_registers[SCI_CLKICC / 2]);
		m->registers[SCI_VALUE / 2] = m->sdk_registers[SCI_VALUE / 2] = 8;
		KUNIT_ASSERT_EQ(test, _sci_set_etu(0, 372 + i, 1 + (i % 4)), 0); sdk__sci_set_etu(0, 372 + i, 1 + (i % 4));
		KUNIT_EXPECT_EQ(test, m->registers[SCI_BAUD / 2], m->sdk_registers[SCI_BAUD / 2]);
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SCI SDK configuration vectors: 128\n");
}
static void initialization_matches_64_sdk_write_traces(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0);
	for (unsigned int i = 0; i < 64; i++) {
		clkicc_value = sdk_clkicc_value = 1 + i; baud_value = sdk_baud_value = 1000 + i; sci_clock_configured = true;
		m->registers[SCI_CR0 / 2] = m->sdk_registers[SCI_CR0 / 2] = i;
		m->nwrites = m->nsdk_writes = 0; _sci_set_init_value(0); sdk__sci_set_init_value(0);
		KUNIT_ASSERT_EQ(test, m->nwrites, m->nsdk_writes);
		KUNIT_EXPECT_MEMEQ(test, m->writes, m->sdk_writes, m->nwrites * sizeof(m->writes[0]));
	}
	KUNIT_EXPECT_FALSE(test, m->invalid); kunit_info(test, "SCI SDK initialization traces: 64\n");
}
static void invalid_math_and_usercopy_do_not_write_registers(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, 0);
	unsigned int writes = m->nwrites;
	KUNIT_EXPECT_EQ(test, ioctl_call(file, SCI_IOC_SET_SC_CLOCK, 0), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, ioctl_call(file, SCI_IOC_SET_SC_CLOCK, UINT_MAX), (long)-ERANGE);
	KUNIT_EXPECT_EQ(test, ioctl_call(file, SCI_IOC_SET_SC_CLOCK, 1), (long)-ERANGE);
	unsigned int args[][2] = {{0,1},{1,0},{65536,1},{1,65536},{1,65535}};
	for (unsigned int i = 0; i < ARRAY_SIZE(args); i++) {
		KUNIT_ASSERT_EQ(test, copy_to_user(m->user, args[i], sizeof(args[i])), 0UL);
		KUNIT_EXPECT_LT(test, ioctl_call(file, SCI_IOC_SET_ETU, (unsigned long)m->user), 0L);
	}
	const unsigned int commands[] = {SCI_IOC_SET_ETU, SCI_IOC_ISPRESENT, SCI_IOC_GET_SC_CLOCK, SCI_IOC_GET_TXRETRY,
		SCI_IOC_GET_RXRETRY, SCI_IOC_GET_CHGUARD, SCI_IOC_GET_BLOCKGUARD, SCI_IOC_GET_RXTIMEOUT,
		SCI_IOC_GET_RXRDYSIZE, SCI_IOC_GET_TXRDYSIZE, SCI_IOC_GET_RXFIFO_THRESHOLD, SCI_IOC_GET_TXFIFO_THRESHOLD};
	for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++) KUNIT_EXPECT_EQ(test, ioctl_call(file, commands[i], 1), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, ioctl_call(file, 0xffffffff, 0), (long)-EINVAL); KUNIT_EXPECT_EQ(test, m->nwrites, writes);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void zero_clock_divisor_persists_across_reopen(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, 0);
	KUNIT_ASSERT_EQ(test, ioctl_call(file, SCI_IOC_SET_SC_CLOCK, PCLK_FREQ / 2), 0L);
	KUNIT_EXPECT_EQ(test, clkicc_value, 0); close_file(file);
	file = device_file(test, 0); KUNIT_EXPECT_EQ(test, m->registers[SCI_CLKICC / 2], (u16)0);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void proc_is_bounded_and_excludes_active_session(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *proc = proc_file(test);
	const char *bad[] = {"", "get", "set 0", "get 79", "get 2", "get 1000", "get 0 x", "set 4 10000", "set -1 ff", "unknown 0"};
	unsigned int writes = m->nwrites;
	for (unsigned int i = 0; i < ARRAY_SIZE(bad); i++) KUNIT_EXPECT_EQ(test, command(proc, bad[i]), (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, m->nwrites, writes); KUNIT_EXPECT_EQ(test, command(proc, "set 54 ab"), (ssize_t)9);
	KUNIT_EXPECT_EQ(test, m->registers[SCI_CHGUARD / 2], (u16)0xab);
	struct file *file = device_file(test, 0);
	KUNIT_EXPECT_EQ(test, command(proc, "get 0"), (ssize_t)-EBUSY); KUNIT_EXPECT_EQ(test, command(proc, "set 54 1"), (ssize_t)-EBUSY);
	close_file(file); KUNIT_EXPECT_EQ(test, command(proc, "get 54"), (ssize_t)6); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void real_irq_receive_and_faulting_read_preserve_bytes(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, O_NONBLOCK); loff_t pos = 0;
	dispatch(test, INT_IN); m->rxcount = 32; for (unsigned int i = 0; i < 32; i++) m->rx[i] = i ^ 0xa5;
	dispatch(test, INT_RXTIDE); KUNIT_EXPECT_EQ(test, LEFT(rq), 32U);
	KUNIT_EXPECT_EQ(test, file->f_op->read(file, (char __user *)1, 32, &pos), (ssize_t)-EFAULT);
	KUNIT_EXPECT_EQ(test, LEFT(rq), 32U); KUNIT_EXPECT_EQ(test, file->f_op->read(file, m->user, 5000, &pos), (ssize_t)32);
	u8 bytes[32]; KUNIT_ASSERT_EQ(test, copy_from_user(bytes, m->user, 32), 0UL);
	for (unsigned int i = 0; i < 32; i++) KUNIT_EXPECT_EQ(test, bytes[i], (u8)(i ^ 0xa5));
	KUNIT_EXPECT_EQ(test, file->f_op->read(file, m->user, 1, &pos), (ssize_t)-EAGAIN);
	for (unsigned int i = 0; i < 16; i++) {
		m->rxhead = 0; m->rxcount = 32; dispatch(test, INT_RXTIDE);
	}
	KUNIT_EXPECT_EQ(test, LEFT(rq), 511U); KUNIT_EXPECT_EQ(test, receive_exception, 1);
	KUNIT_EXPECT_EQ(test, file->f_op->read(file, m->user, 511, &pos), (ssize_t)511);
	u8 all[511]; KUNIT_ASSERT_EQ(test, copy_from_user(all, m->user, sizeof(all)), 0UL);
	for (unsigned int i = 0; i < 511; i++) KUNIT_EXPECT_EQ(test, all[i], (u8)((i % 32) ^ 0xa5));
	m->rxhead = 0; m->rxcount = 200; dispatch(test, INT_RXTIDE);
	KUNIT_EXPECT_EQ(test, LEFT(rq), 32U); KUNIT_EXPECT_EQ(test, m->rxcount, 168U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void real_irq_transmit_waits_for_fifo_drain(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, O_NONBLOCK); loff_t pos = 0;
	dispatch(test, INT_IN); u8 bytes[80]; for (unsigned int i = 0; i < 80; i++) bytes[i] = 3 + i;
	KUNIT_ASSERT_EQ(test, copy_to_user(m->user, bytes, sizeof(bytes)), 0UL);
	KUNIT_ASSERT_EQ(test, file->f_op->write(file, m->user, 80, &pos), (ssize_t)80);
	dispatch(test, INT_TXTIDE); KUNIT_EXPECT_EQ(test, m->ntx, 32U); KUNIT_EXPECT_TRUE(test, sci_output_active);
	file->f_flags &= ~O_NONBLOCK;
	unsigned int before = m->nwrites;
	KUNIT_EXPECT_EQ(test, file->f_op->write(file, (const char __user *)1, 0, &pos), (ssize_t)0);
	KUNIT_EXPECT_EQ(test, m->nwrites, before); file->f_flags |= O_NONBLOCK;
	m->txcount = 0; dispatch(test, INT_TXTIDE); m->txcount = 0; dispatch(test, INT_TXTIDE);
	KUNIT_EXPECT_EQ(test, m->ntx, 80U); KUNIT_EXPECT_TRUE(test, sci_output_active);
	m->txcount = 0; dispatch(test, INT_TXTIDE); KUNIT_EXPECT_FALSE(test, sci_output_active);
	KUNIT_EXPECT_MEMEQ(test, bytes, m->tx, sizeof(bytes));
	m->remove_during_copy = true;
	KUNIT_EXPECT_EQ(test, file->f_op->write(file, m->user, 1, &pos), (ssize_t)-ENODEV);
	KUNIT_EXPECT_TRUE(test, EMPTY(tq)); KUNIT_EXPECT_EQ(test, m->ntx, 80U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
struct worker {
	struct task_struct *task; struct mm_struct *mm; struct file *file;
	struct completion done; bool read; ssize_t result; size_t count;
};
static int work(void *arg)
{
	struct worker *w = arg; loff_t pos = 0;
	allow_signal(SIGUSR1); kthread_use_mm(w->mm);
	w->result = w->read ? w->file->f_op->read(w->file, m->user, w->count, &pos) :
		w->file->f_op->write(w->file, m->user, w->count, &pos);
	kthread_unuse_mm(w->mm); complete(&w->done); return 0;
}
static void stop_worker(void *arg)
{
	struct worker *w = arg;
	if (!IS_ERR_OR_NULL(w->task)) {
		if (!completion_done(&w->done)) send_sig(SIGUSR1, w->task, 1);
		kthread_stop(w->task); put_task_struct(w->task);
	}
	mmput(w->mm);
}
static struct worker *start_worker(struct kunit *test, struct file *file, bool read, size_t count)
{
	struct worker *w = kunit_kzalloc(test, sizeof(*w), GFP_KERNEL); KUNIT_ASSERT_NOT_NULL(test, w);
	w->mm = current->mm; mmget(w->mm); w->file = file; w->read = read; w->count = count; init_completion(&w->done);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_worker, w), 0);
	w->task = kthread_create(work, w, "sci-io-model"); KUNIT_ASSERT_FALSE(test, IS_ERR(w->task));
	get_task_struct(w->task); wake_up_process(w->task); return w;
}
static void long_write_keeps_all_1400_bytes_in_order(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, 0); dispatch(test, INT_IN);
	u8 *bytes = kunit_kmalloc(test, 1400, GFP_KERNEL); KUNIT_ASSERT_NOT_NULL(test, bytes);
	for (unsigned int i = 0; i < 1400; i++) bytes[i] = (i * 197 + (i >> 8)) & 0xff;
	KUNIT_ASSERT_EQ(test, copy_to_user(m->user, bytes, 1400), 0UL);
	struct worker *w = start_worker(test, file, false, 1400);
	for (unsigned int i = 0; i < 200 && !completion_done(&w->done); i++) {
		usleep_range(1000, 2000); m->txcount = 0; dispatch(test, INT_TXTIDE);
	}
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&w->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, w->result, (ssize_t)1400); KUNIT_EXPECT_EQ(test, m->ntx, 1400U);
	KUNIT_EXPECT_MEMEQ(test, bytes, m->tx, 1400); KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "SCI queued transmit bytes: 1400\n");
}
static void shutdown_wakes_a_real_blocked_read(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, 0); dispatch(test, INT_IN);
	KUNIT_EXPECT_TRUE(test, file->f_op->poll(file, NULL) & EPOLLPRI);
	struct worker *w = start_worker(test, file, true, 1);
	for (unsigned int i = 0; i < 100 && !waitqueue_active(&rq_queue); i++) usleep_range(1000, 2000);
	KUNIT_ASSERT_TRUE(test, waitqueue_active(&rq_queue));
	KUNIT_EXPECT_TRUE(test, file->f_op->poll(file, NULL) & EPOLLOUT);
	KUNIT_EXPECT_FALSE(test, completion_done(&w->done)); cs_sci_exit();
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&w->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, w->result, (ssize_t)-ENODEV); KUNIT_EXPECT_TRUE(test, released()); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void shutdown_wakes_a_real_blocked_write(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, 0); dispatch(test, INT_IN);
	u8 *bytes = kunit_kzalloc(test, 1400, GFP_KERNEL); KUNIT_ASSERT_NOT_NULL(test, bytes);
	KUNIT_ASSERT_EQ(test, copy_to_user(m->user, bytes, 1400), 0UL);
	struct worker *w = start_worker(test, file, false, 1400);
	for (unsigned int i = 0; i < 100 && !waitqueue_active(&tq_queue); i++) usleep_range(1000, 2000);
	KUNIT_ASSERT_TRUE(test, waitqueue_active(&tq_queue)); cs_sci_exit();
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&w->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, w->result, (ssize_t)511); KUNIT_EXPECT_EQ(test, m->ntx, 0U);
	KUNIT_EXPECT_TRUE(test, released()); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void stuck_direction_switch_times_out_and_retries(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, cs_sci_init(), 0); struct file *file = device_file(test, O_NONBLOCK); dispatch(test, INT_IN); loff_t pos = 0;
	KUNIT_ASSERT_EQ(test, put_user((u8)0xab, (u8 __user *)m->user), 0); m->stuck_mode = true;
	KUNIT_EXPECT_EQ(test, file->f_op->write(file, m->user, 1, &pos), (ssize_t)-ETIMEDOUT);
	KUNIT_EXPECT_TRUE(test, EMPTY(tq)); KUNIT_EXPECT_EQ(test, m->registers[SCI_IMSC / 2] & INT_TXTIDE, 0);
	m->stuck_mode = false; KUNIT_EXPECT_EQ(test, file->f_op->write(file, m->user, 1, &pos), (ssize_t)1);
	m->txcount = 0; dispatch(test, INT_TXTIDE); m->txcount = 0; dispatch(test, INT_TXTIDE); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(real_misc_open_is_exclusive_and_dup_keeps_session), KUNIT_CASE(six_registration_failures_unwind_and_retry),
	KUNIT_CASE(held_files_cannot_reach_a_new_generation), KUNIT_CASE(valid_math_matches_128_sdk_vectors),
	KUNIT_CASE(initialization_matches_64_sdk_write_traces), KUNIT_CASE(invalid_math_and_usercopy_do_not_write_registers),
	KUNIT_CASE(zero_clock_divisor_persists_across_reopen), KUNIT_CASE(proc_is_bounded_and_excludes_active_session),
	KUNIT_CASE(real_irq_receive_and_faulting_read_preserve_bytes), KUNIT_CASE(real_irq_transmit_waits_for_fifo_drain),
	KUNIT_CASE(long_write_keeps_all_1400_bytes_in_order), KUNIT_CASE(shutdown_wakes_a_real_blocked_read), KUNIT_CASE(shutdown_wakes_a_real_blocked_write),
	KUNIT_CASE(stuck_direction_switch_times_out_and_retries), {}};
static struct kunit_suite suite = {.name="cnc1800l-sci", .init=init_case, .test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
