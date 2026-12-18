// SPDX-License-Identifier: GPL-2.0-only
#include <kunit/test.h>
#include <linux/device.h>
#include <linux/mmc/card.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sdio_func.h>
#include <linux/regmap.h>
#include "../../drivers/mmc/host/dw_mmc.h"
#include "../../drivers/mmc/core/core.h"
#include "cnc-sdio-sdk-host.h"

struct bank { u32 words[0x200/4], mask; bool fail_read, fail_write; };
struct command_trace { u32 opcode, arg, word, sdk; };
struct sdio_model {
	struct kunit *test;
	struct device *dev;
	struct mmc_host *mmc;
	struct mmc_card card;
	struct sdio_func function;
	struct regmap *maps[2];
	struct bank banks[2];
	struct command_trace trace[64];
	unsigned int calls, delays, unexpected, fail_requests;
	int lookup_failure;
	u32 controller[0x100/4];
};
static struct sdio_model *model;

static int bank_read(void *context, unsigned int reg, unsigned int *value)
{
	struct bank *bank = context;
	if (bank->fail_read) return -EIO;
	*value = bank->words[reg/4] & bank->mask; return 0;
}
static int bank_write(void *context, unsigned int reg, unsigned int value)
{
	struct bank *bank = context;
	if (bank->fail_write) return -EIO;
	bank->words[reg/4] = (bank->words[reg/4] & ~bank->mask) | (value & bank->mask); return 0;
}
static const struct regmap_bus test_bus = {.reg_read = bank_read, .reg_write = bank_write};
static const struct regmap_config test_config[] = {
	{.reg_bits=32, .val_bits=32, .reg_stride=4, .max_register=0x1fc},
	{.reg_bits=32, .val_bits=16, .reg_stride=2, .max_register=0xfe},
};
static struct regmap *lookup(struct device_node *node, const char *name)
{
	int bank = strstr(name, "clock") ? 0 : 1;
	if (model->lookup_failure == bank + 1) return ERR_PTR(-EPROBE_DEFER);
	return model->maps[bank];
}
static void delay(unsigned int milliseconds)
{
	KUNIT_EXPECT_EQ(model->test, milliseconds, 100U); model->delays++;
}
#define syscon_regmap_lookup_by_phandle lookup
#define msleep delay
#include "cnc-sdio-init.h"
#undef syscon_regmap_lookup_by_phandle
#undef msleep

static void mci_send_cmd(struct dw_mci *host, u32 flags, u32 arg) { model->unexpected++; }
#include "cnc-sdio-command.h"

/* SDK command construction is verbatim. Only its timer, transfer setup,
 * status reads and register writes are fixtures; no old kernel is run.
 */
#define DRIVER_NAME "sdk-mshci"
#define MMC_CAP_CLOCK_GATING 0
#define MMC_DATA_STREAM BIT(10)
#define mshci_readl(host,reg) (0U)
#define mshci_writel(host,value,reg) do { if ((reg)==MSHCI_CMD) model->trace[model->calls].sdk=(value); } while (0)
#define mshci_prepare_data(host,data_value) ((host)->data=(data_value))
#define mshci_dumpregs(host) do { model->unexpected++; } while (0)
#define tasklet_schedule(task) do { model->unexpected++; } while (0)
#define mod_timer(timer,expires) ((void)0)
#define del_timer(timer) ((void)0)
#define mshci_set_clock(host,clock) do { model->unexpected++; } while (0)
#include "cnc-sdio-sdk-command.h"
#undef mshci_readl
#undef mshci_writel
#undef mshci_prepare_data
#undef mshci_dumpregs
#undef tasklet_schedule
#undef mod_timer
#undef del_timer
#undef mshci_set_clock

static void request(struct mmc_host *mmc, struct mmc_request *mrq)
{
	struct mmc_command original = *mrq->cmd;
	struct mshci_host sdk = {.mmc=mmc, .mrq=mrq};
	struct command_trace *trace = &model->trace[model->calls];
	KUNIT_ASSERT_LT(model->test, model->calls, ARRAY_SIZE(model->trace));
	trace->opcode=mrq->cmd->opcode; trace->arg=mrq->cmd->arg;
	mshci_send_command(&sdk, &original);
	trace->word=dw_mci_prepare_command(mmc, mrq->cmd);
	/* Current DW deliberately treats aborts and previous-data waiting
	 * differently; compare the shared response/data/direction/opcode bits.
	 */
	KUNIT_EXPECT_EQ(model->test, trace->word & ~(SDMMC_CMD_STOP|SDMMC_CMD_PRV_DAT_WAIT),
		trace->sdk & ~(SDMMC_CMD_START|SDMMC_CMD_PRV_DAT_WAIT));
	KUNIT_EXPECT_EQ(model->test, trace->word & SDMMC_CMD_USE_HOLD_REG, 0U);
	model->calls++;
	mrq->cmd->error = model->fail_requests ? -EIO : 0;
	if (model->fail_requests) model->fail_requests--;
	mrq->cmd->resp[0] = 0x5a; /* explicitly synthetic SDIO byte response */
	/* No data bytes are transferred by this command-framing fixture. */
	if (mrq->data) mrq->data->bytes_xfered = 0;
	mmc_request_done(mmc, mrq);
}
static const struct mmc_host_ops host_ops = {.request = request};
static void cleanup(struct kunit *test);

static int setup(struct kunit *test)
{
	struct sdio_model *m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL);
	struct dw_mci *host;
	int ret;
	if (!m) return -ENOMEM;
	model=m; m->test=test; test->priv=m;
	m->dev = root_device_register("cnc-sdio-test");
	if (IS_ERR(m->dev)) return PTR_ERR(m->dev);
	for (int i=0; i<2; i++) {
		m->banks[i].mask = i ? 0xffff : U32_MAX;
		m->maps[i] = regmap_init(m->dev, &test_bus, &m->banks[i], &test_config[i]);
		if (IS_ERR(m->maps[i])) { ret=PTR_ERR(m->maps[i]); goto fail; }
	}
	m->mmc = mmc_alloc_host(sizeof(*host), m->dev);
	if (!m->mmc) { ret=-ENOMEM; goto fail; }
	m->mmc->ops=&host_ops; m->mmc->card=&m->card;
	m->card.host=m->mmc; m->card.type=MMC_TYPE_SDIO; m->card.cccr.multi_block=1;
	m->function.card=&m->card; m->function.num=1;
	m->function.max_blksize=512; m->function.cur_blksize=128;
	host=mmc_priv(m->mmc); host->mmc=m->mmc; host->dev=m->dev;
	host->regs=(void __iomem *)m->controller;
	m->banks[1].words[0x24/4]=0xa5a5a5a0;
	return 0;
fail:
	cleanup(test);
	return ret;
}
static void cleanup(struct kunit *test)
{
	struct sdio_model *m=test->priv;
	KUNIT_EXPECT_EQ(test,m->unexpected,0U);
	if (m->mmc) { m->mmc->card=NULL; mmc_free_host(m->mmc); }
	for (int i=0; i<2; i++) if (!IS_ERR_OR_NULL(m->maps[i])) regmap_exit(m->maps[i]);
	root_device_unregister(m->dev);
}
static void initialization_preserves_sdk_registers_and_command_path(struct kunit *test)
{
	struct dw_mci *host=mmc_priv(model->mmc);
	KUNIT_ASSERT_EQ(test,cnc_dw_init(host),0);
	KUNIT_EXPECT_EQ(test,model->banks[0].words[0x140/4],0xffffffffU);
	KUNIT_EXPECT_EQ(test,model->banks[1].words[0x24/4],0xa5a5a5a1U);
	KUNIT_EXPECT_EQ(test,model->delays,1U);
	KUNIT_EXPECT_TRUE(test,test_bit(DW_MMC_CARD_NO_USE_HOLD,&host->flags));
}
static void initialization_errors_propagate_and_allow_retry(struct kunit *test)
{
	struct dw_mci *host=mmc_priv(model->mmc);
	for (int failure=1; failure<=5; failure++) {
		model->lookup_failure=failure<=2 ? failure : 0;
		model->banks[0].fail_write=failure==3;
		model->banks[1].fail_read=failure==4;
		model->banks[1].fail_write=failure==5;
		model->banks[1].words[0x24/4]=0;
		KUNIT_EXPECT_EQ(test,cnc_dw_init(host),failure<=2 ? -EPROBE_DEFER : -EIO);
		model->lookup_failure=0;
		model->banks[0].fail_write=false;
		model->banks[1].fail_read=model->banks[1].fail_write=false;
		KUNIT_EXPECT_EQ(test,cnc_dw_init(host),0);
	}
}
static void mmc_core_commands_and_retry_use_sdk_hold_setting(struct kunit *test)
{
	struct dw_mci *host=mmc_priv(model->mmc);
	KUNIT_ASSERT_EQ(test,cnc_dw_init(host),0);
	sdio_claim_host(&model->function);
	for (int i=0; i<2; i++) {
		struct mmc_command cmd={.opcode=SD_IO_SEND_OP_COND,.flags=MMC_RSP_R4|MMC_CMD_BCR};
		model->fail_requests=i;
		KUNIT_EXPECT_EQ(test,mmc_wait_for_cmd(model->mmc,&cmd,1),0);
	}
	sdio_release_host(&model->function);
	KUNIT_EXPECT_EQ(test,model->calls,3U);
	kunit_info(test,"SDK command comparisons: %u",model->calls);
}
static void sdio_api_frames_real_cmd52_and_cmd53_errors(struct kunit *test)
{
	int error;
	u8 *data=kunit_kzalloc(test,1024,GFP_KERNEL);
	struct dw_mci *host=mmc_priv(model->mmc);
	KUNIT_ASSERT_NOT_NULL(test,data);
	KUNIT_ASSERT_EQ(test,cnc_dw_init(host),0);
	sdio_claim_host(&model->function);
	KUNIT_EXPECT_EQ(test,sdio_readb(&model->function,0x1234,&error),(u8)0x5a);
	KUNIT_EXPECT_EQ(test,error,0);
	sdio_writeb(&model->function,0x27,0x1234,&error); KUNIT_EXPECT_EQ(test,error,0);
	for (int length=512; length<=1024; length+=512)
	 for (int write=0; write<2; write++) {
		model->fail_requests=1;
		error=write ? sdio_memcpy_toio(&model->function,0x400,data,length) :
			sdio_memcpy_fromio(&model->function,data,0x400,length);
		KUNIT_EXPECT_EQ(test,error,-EIO);
	}
	sdio_release_host(&model->function);
	KUNIT_EXPECT_EQ(test,model->calls,6U);
	kunit_info(test,"SDK command comparisons: %u",model->calls);
	KUNIT_EXPECT_EQ(test,model->trace[0].opcode,(u32)SD_IO_RW_DIRECT);
	KUNIT_EXPECT_EQ(test,model->trace[0].arg,(1U<<28)|(0x1234U<<9));
	KUNIT_EXPECT_EQ(test,model->trace[1].arg,BIT(31)|(1U<<28)|(0x1234U<<9)|0x27);
	for (int i=2; i<6; i++) {
		KUNIT_EXPECT_EQ(test,model->trace[i].opcode,(u32)SD_IO_RW_EXTENDED);
		/* 512-byte count is encoded as zero in byte mode; 1024 bytes
		 * become eight 128-byte blocks through the real SDIO helper.
		 */
		KUNIT_EXPECT_EQ(test,model->trace[i].arg,((i&1) ? BIT(31) : 0)|(1U<<28)|BIT(26)|(0x400U<<9)|(i>=4 ? BIT(27)|8 : 0));
	}
}
static void sdio_abort_targets_the_original_function_without_hold(struct kunit *test)
{
	struct dw_mci *host=mmc_priv(model->mmc);
	struct mmc_data data={.flags=MMC_DATA_READ};
	KUNIT_ASSERT_EQ(test,cnc_dw_init(host),0);
	for (int function=1; function<=7; function++) {
		struct mmc_command cmd={.opcode=SD_IO_RW_EXTENDED,.arg=function<<28,.data=&data};
		u32 word=dw_mci_prep_stop_abort(host,&cmd);
		KUNIT_EXPECT_EQ(test,word,(u32)(SD_IO_RW_DIRECT|SDMMC_CMD_STOP|SDMMC_CMD_RESP_CRC|SDMMC_CMD_RESP_EXP));
		KUNIT_EXPECT_EQ(test,host->stop_abort.arg,BIT(31)|(SDIO_CCCR_ABORT<<9)|function);
		KUNIT_EXPECT_EQ(test,host->stop_abort.flags,(u32)(MMC_RSP_SPI_R5|MMC_RSP_R5|MMC_CMD_AC));
	}
}
static struct kunit_case cases[]={
	KUNIT_CASE(initialization_preserves_sdk_registers_and_command_path),
	KUNIT_CASE(initialization_errors_propagate_and_allow_retry),
	KUNIT_CASE(mmc_core_commands_and_retry_use_sdk_hold_setting),
	KUNIT_CASE(sdio_api_frames_real_cmd52_and_cmd53_errors),
	KUNIT_CASE(sdio_abort_targets_the_original_function_without_hold),{}
};
static struct kunit_suite suite={.name="cnc1800l-sdio-command",.init=setup,.exit=cleanup,.test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
