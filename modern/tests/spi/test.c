// SPDX-License-Identifier: GPL-2.0-only
/* Complete DW core and actual Linux SPI-mem/NOR/MTD, with a synthetic
 * register/FIFO/NOR backend. No physical SPI, native DT probe or flash I/O. */
#include <kunit/test.h>
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/highmem.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/spi/spi-mem.h>
#include <linux/spi/flash.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/string.h>
#include <linux/of.h>
#include <linux/timekeeping.h>
#include <linux/pm_runtime.h>
#include <linux/platform_device.h>
#include <linux/version.h>
#include "../../drivers/spi/internals.h"

static u32 model_read(const volatile void __iomem *address);
static u32 model_read16(const volatile void __iomem *address);
static void model_write(u32 value, volatile void __iomem *address);
static void model_write16(u32 value, volatile void __iomem *address);
#undef __raw_readl
#undef __raw_writel
#undef __raw_readw
#undef __raw_writew
#undef readl_relaxed
#undef writel_relaxed
#undef readw_relaxed
#undef writew_relaxed
#define __raw_readl model_read
#define __raw_writel model_write
#define __raw_readw model_read16
#define __raw_writew model_write16
#define readl_relaxed model_read
#define writel_relaxed model_write
#define readw_relaxed model_read16
#define writew_relaxed model_write16
#include "../../drivers/spi/spi-dw.h"
struct dw_spi_mmio { struct dw_spi dws; };
#include "cnc-spi-mmio-glue.h"
#undef __raw_readl
#undef __raw_writel
#undef __raw_readw
#undef __raw_writew
#undef readl_relaxed
#undef writel_relaxed
#undef readw_relaxed
#undef writew_relaxed

#define FLASH_BYTES 65536
#define DEPTH 32
enum fault { NONE, TX_STALL, RX_STALL, TX_EMPTY, RX_OVERFLOW, TX_INVALID, RX_INVALID };
struct spi_model {
	struct kunit *test;
	struct device *parent;
	struct dw_spi dws;
	struct spi_device *spi;
	struct mtd_info *mtd, *env, *boot;
	u32 registers[0x100/4];
	u8 flash[FLASH_BYTES], tx[DEPTH], command[1024];
	unsigned int queued, command_len, returned, available;
	unsigned int transactions, commands[256], io_errors, escape, allocations, frees;
	unsigned int irq_observed, polls;
	u64 fault_started;
	u64 release_after;
	enum fault fault;
	bool wel, registered, fail_alloc, halfword_alias;
	unsigned int word32_reads, word32_writes, halfword_reads, halfword_writes;
	int irq;
};
static struct spi_model *m;

static void drain(unsigned int count)
{
	count=min(count,m->queued);
	for (unsigned int i=0;i<count;i++) {
		if (m->command_len<sizeof(m->command)) m->command[m->command_len++]=m->tx[i];
		else m->io_errors++;
	}
	m->queued-=count;memmove(m->tx,m->tx+count,m->queued);
}
static u32 address(void)
{
	if (m->command_len<4) return 0;
	return (m->command[1]<<16)|(m->command[2]<<8)|m->command[3];
}
static void finish(void)
{
	u32 offset;
	if (!m->command_len) return;
	m->transactions++;m->commands[m->command[0]]++;
	offset=address();
	switch (m->command[0]) {
	case 0x06:m->wel=true;break;
	case 0x04:m->wel=false;break;
	case 0x02:
		if (m->wel && offset<FLASH_BYTES && m->command_len>=4 &&
		    m->command_len-4<=FLASH_BYTES-offset) {
			for (unsigned int i=4;i<m->command_len;i++)m->flash[offset+i-4]&=m->command[i];
			m->wel=false;
		}
		break;
	case 0x20:case 0xd8:
		if (m->wel) {
			unsigned int size=m->command[0]==0x20?4096:65536;
			offset=round_down(offset,size);
			if(offset<=FLASH_BYTES-size)memset(m->flash+offset,0xff,size);
			else m->io_errors++;
			m->wel=false;
		}
		break;
	default:break;
	}
}
/* Original unbounded code must not hang the test kernel. After 100 ms the
 * explicit fixture escape releases the stall, and the negative test fails.
 * Patched production timeouts must run before this escape is reached. */
static bool stalled(enum fault fault)
{
	if (m->fault!=fault)return false;
	if(!m->fault_started)m->fault_started=ktime_get_ns();
	m->polls++;
	if(m->release_after && ktime_get_ns()-m->fault_started>=m->release_after) {
		m->fault=NONE;return false;
	}
	if(ktime_get_ns()-m->fault_started<100*NSEC_PER_MSEC)return true;
	m->escape++;m->fault=NONE;return false;
}
static u32 response(void)
{
	u32 value=0xff,offset=address();
	if (!m->available) {m->io_errors++;return value;}
	m->available--;
	switch(m->command[0]) {
	case 0x9f: {
		static const u8 id[]={0xc2,0x20,0x10,0,0,0};
		if(m->returned<sizeof(id))value=id[m->returned];
		break;
	}
	case 0x05:value=m->wel?2:0;break;
	case 0x35:case 0x15:value=0;break;
	case 0x03:case 0x0b:
		if(offset<FLASH_BYTES && m->returned<FLASH_BYTES-offset)value=m->flash[offset+m->returned];
		else m->io_errors++;
		break;
	default:break;
	}
	m->returned++;return value;
}
static u32 model_read_raw(const volatile void __iomem *pointer)
{
	unsigned long offset=(unsigned long)pointer-(unsigned long)m->registers;
	if(offset>=sizeof(m->registers)||offset%4){m->io_errors++;return 0;}
	if (!m->registers[DW_SPI_SER/4]) return m->registers[offset/4];
	if(irqs_disabled())m->irq_observed++;
	switch(offset) {
	case DW_SPI_TXFLR:
		if (m->fault==TX_EMPTY)return 0;
		if (m->fault==TX_INVALID)return DEPTH+1;
		if (stalled(TX_STALL))return DEPTH;
		drain(1);return m->queued;
	case DW_SPI_RXFLR: {
		unsigned int total=m->registers[DW_SPI_CTRLR1/4]+1;
		if(stalled(RX_STALL)||m->fault==RX_OVERFLOW)return 0;
		drain(DEPTH);
		if(m->returned<total)m->available=min(DEPTH,total-m->returned);
		return m->fault==RX_INVALID?DEPTH+1:m->available;
	}
	case DW_SPI_DR:return response();
	case DW_SPI_SR:drain(DEPTH);return DW_SPI_SR_TF_EMPT;
	case DW_SPI_RISR:return m->fault==RX_OVERFLOW?DW_SPI_INT_RXOI:0;
	case DW_SPI_ICR:return 0;
	default:return m->registers[offset/4];
	}
}
static void model_write_raw(u32 value,volatile void __iomem *pointer)
{
	unsigned long offset=(unsigned long)pointer-(unsigned long)m->registers;
	if(offset>=sizeof(m->registers)||offset%4){m->io_errors++;return;}
	if(offset==DW_SPI_DR) {
		if(m->queued<DEPTH)m->tx[m->queued++]=value;
		else m->io_errors++;
		return;
	}
	if(offset==DW_SPI_SER && !value && m->registers[offset/4])finish();
	if(offset==DW_SPI_SER && value && !m->registers[offset/4]) {
		m->command_len=m->returned=m->available=0;
	}
	if(offset==DW_SPI_SSIENR && !value)m->queued=m->available=0;
	if(offset==DW_SPI_CTRLR0)value&=0xffff;
	if(offset==DW_SPI_TXFTLR && value>=DEPTH)value=DEPTH-1;
#ifdef DW_SPI_SPI_CTRLR0
	if(offset==DW_SPI_SPI_CTRLR0)value=0;
#endif
	m->registers[offset/4]=value;
}
/* The real CNC APB bridge repeats the low halfword on 32-bit reads.
 * This is an observed bus behavior, not a replacement for the driver logic. */
static u32 model_read(const volatile void __iomem *pointer)
{
	u32 value=model_read_raw(pointer);
	m->word32_reads++;
	return m->halfword_alias ? (value&0xffff)*0x10001 : value;
}
static u32 model_read16(const volatile void __iomem *pointer)
{
	m->halfword_reads++;
	return model_read_raw(pointer)&0xffff;
}
static void model_write(u32 value,volatile void __iomem *pointer)
{
	m->word32_writes++;
	model_write_raw(m->halfword_alias ? value&0xffff : value,pointer);
}
static void model_write16(u32 value,volatile void __iomem *pointer)
{
	m->halfword_writes++;
	model_write_raw(value&0xffff,pointer);
}
static void *buffer_alloc(size_t size,gfp_t flags)
{
	if(m->fail_alloc)return NULL;
	m->allocations++;return kzalloc(size,flags);
}
static void buffer_free(const void *pointer)
{
	if(pointer)m->frees++;
	kfree(pointer);
}
#define readl_relaxed model_read
#define writel_relaxed model_write
#define readw_relaxed model_read16
#define writew_relaxed model_write16
#undef kzalloc
#define kzalloc buffer_alloc
#define kfree buffer_free
#include "cnc-spi-body.h"
#undef readl_relaxed
#undef writel_relaxed
#undef readw_relaxed
#undef writew_relaxed
#undef kzalloc
#undef kfree

/* API spellings differ between the two exact, hash-pinned kernel versions. */
#if LINUX_VERSION_CODE < KERNEL_VERSION(7, 0, 0)
#define dw_spi_add_controller dw_spi_add_host
#define dw_spi_remove_controller dw_spi_remove_host
#define MODEL_CONTROLLER(dws) ((dws)->host)
#else
#define MODEL_CONTROLLER(dws) ((dws)->ctlr)
#endif

static void irq_noop(struct irq_data *data) {}
static struct irq_chip model_chip={.name="cnc-spi-fixture",.irq_mask=irq_noop,.irq_unmask=irq_noop};
static struct mtd_partition parts[]={
	{.name="cnc-spi-boot",.offset=0,.size=0xc000,.mask_flags=MTD_WRITEABLE},
	{.name="cnc-spi-env1",.offset=0xc000,.size=0x2000},
	{.name="cnc-spi-env2",.offset=0xe000,.size=0x2000},
};
static const struct flash_platform_data flash_data={.name="cnc-spi-model-flash",.parts=parts,.nr_parts=ARRAY_SIZE(parts)};
static void cleanup(struct kunit *test)
{
	if(!m)return;
	if(!IS_ERR_OR_NULL(m->boot))put_mtd_device(m->boot);
	if(!IS_ERR_OR_NULL(m->env))put_mtd_device(m->env);
	if(m->registered)dw_spi_remove_controller(&m->dws);
	if(m->irq>=0) {irq_set_chip_and_handler(m->irq,NULL,NULL);irq_free_descs(m->irq,1);}
	if(!IS_ERR_OR_NULL(m->parent)) {
		pm_runtime_disable(m->parent);
		root_device_unregister(m->parent);
	}
	m=NULL;
}
static int setup_common(struct kunit *test,bool alias,bool halfword,bool probe)
{
	struct spi_board_info info={.modalias="spi-nor",.max_speed_hz=11812500,.chip_select=0,
		.mode=SPI_MODE_3,.platform_data=(void *)&flash_data};
	int ret;
	m=kunit_kzalloc(test,sizeof(*m),GFP_KERNEL);if(!m)return -ENOMEM;
	m->test=test;m->irq=-1;test->priv=m;m->halfword_alias=alias;
	memset(m->flash,0xff,sizeof(m->flash));
	m->parent=root_device_register("cnc-spi-model");if(IS_ERR(m->parent))return PTR_ERR(m->parent);
	ret=pm_runtime_set_active(m->parent);if(ret)return ret;
	pm_runtime_enable(m->parent);
	m->irq=irq_alloc_descs(-1,0,1,NUMA_NO_NODE);if(m->irq<0)return m->irq;
	irq_set_chip_and_handler(m->irq,&model_chip,handle_simple_irq);
	m->dws.regs=(void __iomem *)m->registers;m->dws.irq=m->irq;
	m->dws.ip=DW_PSSI_ID;m->dws.ver=0x3130312a;m->dws.fifo_len=DEPTH;
	m->dws.reg_io_width=4;m->dws.num_cs=1;m->dws.bus_num=117;m->dws.max_freq=94500000;
	if(alias) {
		m->dws.ver=0;m->dws.fifo_len=0;
		m->registers[DW_SPI_VERSION/4]=0x302a;
		if(halfword) {
			struct dw_spi_mmio mmio={.dws=m->dws};
			ret=dw_spi_cnc1800l_init(NULL,&mmio);if(ret)return ret;
			m->dws=mmio.dws;
		}
	}

	ret=dw_spi_add_controller(m->parent,&m->dws);if(ret)return ret;m->registered=true;
	if(!probe)return 0;
	info.bus_num=MODEL_CONTROLLER(&m->dws)->bus_num;
	m->spi=spi_new_device(MODEL_CONTROLLER(&m->dws),&info);if(!m->spi)return -ENODEV;
	m->env=get_mtd_device_nm("cnc-spi-env1");if(IS_ERR(m->env))return PTR_ERR(m->env);
	m->boot=get_mtd_device_nm("cnc-spi-boot");if(IS_ERR(m->boot))return PTR_ERR(m->boot);
	return 0;
}
static int setup(struct kunit *test) { return setup_common(test,false,false,true); }
static struct spi_mem *memory(void) {return dev_get_drvdata(&m->spi->dev);}
static void retry_read(struct kunit *test)
{
	u8 readback[16];size_t got=0;
	m->fault=NONE;
	KUNIT_EXPECT_EQ(test,mtd_read(m->env,0,sizeof(readback),&got,readback),0);
	KUNIT_EXPECT_EQ(test,got,sizeof(readback));
	KUNIT_EXPECT_MEMEQ(test,readback,m->flash+0xc000,sizeof(readback));
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_SER/4],0U);
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_SSIENR/4],1U);
	KUNIT_EXPECT_EQ(test,m->queued,0U);KUNIT_EXPECT_EQ(test,m->available,0U);
}
static void controller_and_nor(struct kunit *test)
{
	KUNIT_EXPECT_NOT_NULL(test,m->spi->dev.driver);
	KUNIT_EXPECT_EQ(test,m->env->size,0x2000ULL);
	KUNIT_EXPECT_EQ(test,m->env->erasesize,4096U);
	KUNIT_EXPECT_FALSE(test,m->boot->flags&MTD_WRITEABLE);
	KUNIT_EXPECT_GE(test,m->commands[0x9f],1U);
	KUNIT_EXPECT_EQ(test,m->dws.current_freq,11812500U);
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_BAUDR/4],8U);
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_CTRLR0/4]&(DW_PSSI_CTRLR0_SCPOL|DW_PSSI_CTRLR0_SCPHA),DW_PSSI_CTRLR0_SCPOL|DW_PSSI_CTRLR0_SCPHA);
	KUNIT_EXPECT_EQ(test,m->io_errors,0U);
}
static void environment_read(struct kunit *test)
{
	u8 *buffer=kunit_kmalloc(test,0x2000,GFP_KERNEL);size_t got=0;
	KUNIT_ASSERT_NOT_NULL(test,buffer);
	for(unsigned int i=0;i<0x2000;i++)m->flash[0xc000+i]=(i*29+7)&255;
	KUNIT_EXPECT_EQ(test,mtd_read(m->env,0,0x2000,&got,buffer),0);
	KUNIT_EXPECT_EQ(test,got,0x2000UL);KUNIT_EXPECT_MEMEQ(test,buffer,m->flash+0xc000,0x2000);
	KUNIT_EXPECT_GT(test,m->irq_observed,0U);KUNIT_EXPECT_EQ(test,m->io_errors,0U);
}
static void erase_program_read(struct kunit *test)
{
	struct erase_info erase={.addr=0,.len=4096};size_t done=0;
	u8 data[700],readback[700];
	memset(m->flash+0xc000,0,4096);
	for(unsigned int i=0;i<sizeof(data);i++)data[i]=(i*17+3)&255;
	KUNIT_ASSERT_EQ(test,mtd_erase(m->env,&erase),0);
	KUNIT_ASSERT_EQ(test,mtd_write(m->env,240,sizeof(data),&done,data),0);
	KUNIT_EXPECT_EQ(test,done,sizeof(data));done=0;
	KUNIT_ASSERT_EQ(test,mtd_read(m->env,240,sizeof(readback),&done,readback),0);
	KUNIT_EXPECT_EQ(test,done,sizeof(readback));KUNIT_EXPECT_MEMEQ(test,readback,data,sizeof(data));
	KUNIT_EXPECT_EQ(test,m->flash[0xc000+239],0xff);KUNIT_EXPECT_EQ(test,m->flash[0xc000+940],0xff);
	KUNIT_EXPECT_GE(test,m->commands[0x02],4U);KUNIT_EXPECT_GE(test,m->commands[0x20],1U);
	KUNIT_EXPECT_EQ(test,m->io_errors,0U);
}
static void partition_protection(struct kunit *test)
{
	u8 value=0;size_t done=99;unsigned int commands=m->transactions;
	KUNIT_EXPECT_EQ(test,mtd_write(m->boot,0,1,&done,&value),-EROFS);
	KUNIT_EXPECT_EQ(test,m->transactions,commands);
	KUNIT_EXPECT_EQ(test,mtd_read(m->env,0x2001,1,&done,&value),-EINVAL);
	KUNIT_EXPECT_EQ(test,m->transactions,commands);
}
static void fault_case(struct kunit *test,enum fault fault,int error)
{
	u8 *data=kunit_kzalloc(test,300,GFP_KERNEL);
	struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(0x00,1),SPI_MEM_OP_ADDR(3,0xc000,1),
		SPI_MEM_OP_NO_DUMMY,SPI_MEM_OP_DATA_OUT(300,data,1));
	unsigned int preempt=preempt_count();bool disabled=irqs_disabled();u64 start;
	unsigned int allocated=m->allocations,freed=m->frees;
	KUNIT_ASSERT_NOT_NULL(test,data);
	if(fault==RX_STALL||fault==RX_OVERFLOW||fault==RX_INVALID) {
		op.cmd.opcode=0x03;op.data.dir=SPI_MEM_DATA_IN;op.data.buf.in=data;op.data.nbytes=64;
	}
	m->fault=fault;m->fault_started=0;start=ktime_get_ns();
	KUNIT_EXPECT_EQ(test,spi_mem_exec_op(memory(),&op),error);
	KUNIT_EXPECT_EQ(test,irqs_disabled(),disabled);KUNIT_EXPECT_EQ(test,preempt_count(),preempt);
	KUNIT_EXPECT_EQ(test,m->escape,0U);
	KUNIT_EXPECT_LT(test,ktime_get_ns()-start,80ULL*NSEC_PER_MSEC);
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_SER/4],0U);
	KUNIT_EXPECT_EQ(test,m->registers[DW_SPI_SSIENR/4],1U);
	KUNIT_EXPECT_EQ(test,m->allocations-allocated,m->frees-freed);
	retry_read(test);
}
static void tx_timeout(struct kunit *test) {fault_case(test,TX_STALL,-ETIMEDOUT);}
static void rx_timeout(struct kunit *test) {fault_case(test,RX_STALL,-ETIMEDOUT);}
static void tx_cs_loss(struct kunit *test) {fault_case(test,TX_EMPTY,-EIO);}
static void rx_overflow(struct kunit *test) {fault_case(test,RX_OVERFLOW,-EIO);}
static void invalid_tx_level(struct kunit *test) {fault_case(test,TX_INVALID,-EIO);}
static void invalid_rx_level(struct kunit *test) {fault_case(test,RX_INVALID,-EIO);}
static void allocation_failure(struct kunit *test)
{
	u8 *data=kunit_kzalloc(test,300,GFP_KERNEL);unsigned int commands=m->transactions;
	struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(0,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_NO_DUMMY,
		SPI_MEM_OP_DATA_OUT(300,data,1));
	KUNIT_ASSERT_NOT_NULL(test,data);
	m->fail_alloc=true;KUNIT_EXPECT_EQ(test,spi_mem_exec_op(memory(),&op),-ENOMEM);m->fail_alloc=false;
	KUNIT_EXPECT_EQ(test,m->transactions,commands);retry_read(test);
}
static void size_and_width(struct kunit *test)
{
	u8 *data=kunit_kmalloc(test,65536,GFP_KERNEL);
	struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(0x03,1),SPI_MEM_OP_ADDR(3,0,1),
		SPI_MEM_OP_NO_DUMMY,SPI_MEM_OP_DATA_IN(70000,data,1));
	KUNIT_ASSERT_NOT_NULL(test,data);
	KUNIT_ASSERT_EQ(test,spi_mem_adjust_op_size(memory(),&op),0);
	KUNIT_EXPECT_EQ(test,op.data.nbytes,65536U);
	op.data.buswidth=2;KUNIT_EXPECT_FALSE(test,spi_mem_supports_op(memory(),&op));
	op.data.buswidth=1;op.cmd.buswidth=2;KUNIT_EXPECT_FALSE(test,spi_mem_supports_op(memory(),&op));
}
static void divided_clock_progress(struct kunit *test)
{
	u8 *data=kunit_kzalloc(test,300,GFP_KERNEL);
	struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(0,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_NO_DUMMY,
		SPI_MEM_OP_DATA_OUT(300,data,1));
	KUNIT_ASSERT_NOT_NULL(test,data);
	op.max_freq=500000;m->fault=TX_STALL;m->release_after=4*NSEC_PER_MSEC;
	KUNIT_EXPECT_EQ(test,spi_mem_exec_op(memory(),&op),0);
	KUNIT_EXPECT_EQ(test,m->escape,0U);KUNIT_EXPECT_GT(test,m->polls,0U);
	KUNIT_EXPECT_LE(test,m->dws.current_freq,500000U);
	KUNIT_EXPECT_EQ(test,m->io_errors,0U);retry_read(test);
}
#ifndef CNC_SPI_BASELINE
static void native_halfword_autodetection_and_nor(struct kunit *test)
{
	/* Old 32-bit control access sees 0x00010001 when probing threshold 1,
	 * so the unchanged real autodetection computes FIFO depth zero. */
	cleanup(test);
	KUNIT_ASSERT_EQ(test,setup_common(test,true,false,false),0);
	KUNIT_EXPECT_EQ(test,m->dws.fifo_len,0U);
	KUNIT_EXPECT_GT(test,m->word32_reads,0U);
	cleanup(test);
	/* Exact production CNC glue, real generic FIFO autodetection and NOR
	 * registration now work on the same replicated-halfword fixture. */
	KUNIT_ASSERT_EQ(test,setup_common(test,true,true,true),0);
	KUNIT_EXPECT_EQ(test,m->dws.reg_ctrl_width,2);
	KUNIT_EXPECT_EQ(test,m->dws.reg_io_width,2U);
	KUNIT_EXPECT_EQ(test,m->dws.fifo_len,32U);
	controller_and_nor(test);environment_read(test);
	fault_case(test,RX_STALL,-ETIMEDOUT);
	KUNIT_EXPECT_EQ(test,m->word32_reads,0U);
	KUNIT_EXPECT_EQ(test,m->word32_writes,0U);
	KUNIT_EXPECT_GT(test,m->halfword_reads,0U);
	KUNIT_EXPECT_GT(test,m->halfword_writes,0U);
}
#endif
static struct kunit_case cases[]={
	KUNIT_CASE(controller_and_nor),KUNIT_CASE(environment_read),KUNIT_CASE(erase_program_read),
	KUNIT_CASE(partition_protection),KUNIT_CASE(tx_timeout),KUNIT_CASE(rx_timeout),
	KUNIT_CASE(tx_cs_loss),KUNIT_CASE(rx_overflow),KUNIT_CASE(invalid_tx_level),
	KUNIT_CASE(invalid_rx_level),KUNIT_CASE(allocation_failure),KUNIT_CASE(size_and_width),
	KUNIT_CASE(divided_clock_progress),
#ifndef CNC_SPI_BASELINE
	KUNIT_CASE(native_halfword_autodetection_and_nor),
#endif
	{}
};
static struct kunit_suite suite={.name="cnc1800l-spi",.init=setup,.exit=cleanup,.test_cases=cases};
kunit_test_suite(suite);
