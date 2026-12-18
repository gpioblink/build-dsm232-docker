// SPDX-License-Identifier: GPL-2.0-only
/* Actual Linux firmware loader, ath6kl types/parser/upload/BMI code.
 * Only the HIF byte transport and target replies/sinks are fixtures. The
 * compressed streams are captured, never decompressed or executed.
 */
#include <kunit/test.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/sizes.h>
#include <linux/vmalloc.h>
#include "../../drivers/net/wireless/ath/ath6kl/core.h"
#include "../../drivers/net/wireless/ath/ath6kl/debug.h"
#include "cnc-wifi-logs.h"
#include "../../drivers/net/wireless/ath/ath6kl/bmi.c"
#include "cnc-wifi-upload.h"

#define CONTROL_BASE 0x540000
#define BOARD_ADDRESS 0x570000
#define APP_ENTRY 0x944c00
struct bmi_model {
	struct ath6kl ar;
	struct platform_device *device;
	u8 *memory, *streams[2];
	u32 stream_length[2], streams_opened, stream;
	u32 pending_address, pending_length, pending_command;
	u32 calls, fail_at, post_failure, executed, start_address;
	u32 executed_address, executed_parameter;
	struct { u32 address, value; } registers[32];
	u32 register_count;
	bool failed, invalid, board_ready_at_execute;
};

static u8 *control(struct bmi_model *m, u32 address, u32 length)
{
	if (address < CONTROL_BASE || address - CONTROL_BASE > SZ_256K ||
	    length > SZ_256K - (address - CONTROL_BASE)) {
		m->invalid = true;
		return NULL;
	}
	return m->memory + address - CONTROL_BASE;
}
static u32 word(const u8 *buffer) { return get_unaligned_le32(buffer); }
static void store_word(struct bmi_model *m, u32 address, u32 value)
{
	u8 *p = control(m, address, 4);
	if (p) put_unaligned_le32(value, p);
}
static u32 load_word(struct bmi_model *m, u32 address)
{
	u8 *p = control(m, address, 4);
	return p ? word(p) : 0;
}
static bool transfer_fault(struct bmi_model *m)
{
	m->calls++;
	if (m->failed) m->post_failure++;
	if (m->calls == m->fail_at) {
		m->failed = true;
		return true;
	}
	return false;
}
static u32 register_read(struct bmi_model *m, u32 address)
{
	for (u32 i = 0; i < m->register_count; i++)
		if (m->registers[i].address == address) return m->registers[i].value;
	return 0x11223344 ^ address;
}
static void register_write(struct bmi_model *m, u32 address, u32 value)
{
	for (u32 i = 0; i < m->register_count; i++) {
		if (m->registers[i].address == address) {
			m->registers[i].value = value;
			return;
		}
	}
	if (m->register_count == ARRAY_SIZE(m->registers)) { m->invalid = true; return; }
	m->registers[m->register_count].address = address;
	m->registers[m->register_count++].value = value;
}
static int transport_write(struct ath6kl *ar, u8 *buffer, u32 length)
{
	struct bmi_model *m = ar->hif_priv;
	u32 command, address, bytes;
	u8 *destination;

	if (transfer_fault(m)) return -EIO;
	if (length < 4 || length > 268 || m->pending_length) goto invalid;
	command = word(buffer);
	address = length >= 8 ? word(buffer + 4) : 0;
	bytes = length >= 12 ? word(buffer + 8) : 0;
	switch (command) {
	case BMI_READ_MEMORY:
		if (length != 12 || !control(m, address, bytes)) goto invalid;
		m->pending_length = bytes;
		break;
	case BMI_WRITE_MEMORY:
		if (length != 12 + bytes || (bytes & 3)) goto invalid;
		destination = control(m, address, bytes);
		if (!destination) goto invalid;
		memcpy(destination, buffer + 12, bytes);
		break;
	case BMI_READ_SOC_REGISTER:
		if (length != 8) goto invalid;
		m->pending_length = 4;
		break;
	case BMI_WRITE_SOC_REGISTER:
		if (length != 12) goto invalid;
		register_write(m, address, bytes);
		break;
	case BMI_EXECUTE:
		if (length != 12 || address != APP_ENTRY) goto invalid;
		m->executed++;
		m->executed_address = address;
		m->executed_parameter = bytes;
		m->board_ready_at_execute =
			load_word(m, ath6kl_get_hi_item_addr(ar, HI_ITEM(hi_board_data_initialized))) == 1;
		m->pending_length = 4;
		break;
	case BMI_SET_APP_START:
		if (length != 8) goto invalid;
		m->start_address = address;
		break;
	case BMI_LZ_STREAM_START:
		if (length != 8 || (address && address != ar->hw.app_load_addr)) goto invalid;
		if (address) {
			if (m->streams_opened >= 2) goto invalid;
			m->stream = m->streams_opened++;
		}
		break;
	case BMI_LZ_DATA:
		bytes = address;
		if (length != 8 + bytes || !m->streams_opened ||
		    bytes > SZ_128K - m->stream_length[m->stream]) goto invalid;
		memcpy(m->streams[m->stream] + m->stream_length[m->stream], buffer + 8, bytes);
		m->stream_length[m->stream] += bytes;
		break;
	default:
		goto invalid;
	}
	m->pending_command = command;
	m->pending_address = address;
	return 0;
invalid:
	m->invalid = true;
	return -EINVAL;
}
static int transport_read(struct ath6kl *ar, u8 *buffer, u32 length)
{
	struct bmi_model *m = ar->hif_priv;
	u8 *source;

	if (transfer_fault(m)) return -EIO;
	if (!length || length != m->pending_length) goto invalid;
	switch (m->pending_command) {
	case BMI_READ_MEMORY:
		source = control(m, m->pending_address, length);
		if (!source) goto invalid;
		memcpy(buffer, source, length);
		break;
	case BMI_READ_SOC_REGISTER:
		put_unaligned_le32(register_read(m, m->pending_address), buffer);
		break;
	case BMI_EXECUTE:
		put_unaligned_le32(0, buffer); /* Synthetic response, no code executed. */
		break;
	default:
		goto invalid;
	}
	m->pending_length = 0;
	return 0;
invalid:
	m->invalid = true;
	return -EINVAL;
}
static const struct ath6kl_hif_ops transport = {
	.bmi_write = transport_write, .bmi_read = transport_read,
};
static void reset_target(struct bmi_model *m, u32 fail_at)
{
	m->calls = m->post_failure = m->executed = m->start_address = 0;
	m->executed_address = m->executed_parameter = 0;
	m->streams_opened = m->stream = m->pending_length = m->register_count = 0;
	m->stream_length[0] = m->stream_length[1] = 0;
	m->failed = m->invalid = m->board_ready_at_execute = false;
	m->fail_at = fail_at;
	m->ar.hw.app_start_override_addr = 0;
	memset(m->memory, 0xa5, SZ_256K);
	store_word(m, ath6kl_get_hi_item_addr(&m->ar, HI_ITEM(hi_board_data)), BOARD_ADDRESS);
	store_word(m, ath6kl_get_hi_item_addr(&m->ar, HI_ITEM(hi_board_ext_data)), m->ar.hw.board_ext_data_addr);
	store_word(m, ath6kl_get_hi_item_addr(&m->ar, HI_ITEM(hi_app_start)), APP_ENTRY);
	ath6kl_bmi_reset(&m->ar);
}
static void release_model(void *data)
{
	struct bmi_model *m = data;
	ath6kl_bmi_cleanup(&m->ar);
	kfree(m->ar.fw_board); kfree(m->ar.fw_otp); vfree(m->ar.fw); kfree(m->ar.fw_patch);
	kfree(m->ar.fw_testscript);
	vfree(m->memory); vfree(m->streams[0]); vfree(m->streams[1]);
	if (m->device) platform_device_unregister(m->device);
}
static int setup_model(struct kunit *test)
{
	struct bmi_model *m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL);
	int ret;

	if (!m) return -ENOMEM;
	test->priv = m;
	ret = kunit_add_action_or_reset(test, release_model, m);
	if (ret) return ret;
	m->memory = vzalloc(SZ_256K);
	m->streams[0] = vzalloc(SZ_128K); m->streams[1] = vzalloc(SZ_128K);
	m->ar.wiphy = kunit_kzalloc(test, sizeof(*m->ar.wiphy), GFP_KERNEL);
	if (!m->memory || !m->streams[0] || !m->streams[1] || !m->ar.wiphy) return -ENOMEM;
	m->device = platform_device_register_simple("cnc-wifi-bmi-test", -1, NULL, 0);
	if (IS_ERR(m->device)) { ret = PTR_ERR(m->device); m->device = NULL; return ret; }
	m->ar.dev = &m->device->dev;
	m->ar.hif_type = ATH6KL_HIF_TYPE_SDIO;
	m->ar.hif_ops = &transport; m->ar.hif_priv = m;
	m->ar.target_type = TARGET_TYPE_AR6003;
	m->ar.version.target_ver = AR6003_HW_2_1_1_VERSION;
	m->ar.vif_max = m->ar.max_norm_iface = 1;
	m->ar.bmi.max_data_size = 256;
	ret = ath6kl_init_hw_params(&m->ar);
	if (ret) return ret;
	return ath6kl_bmi_init(&m->ar);
}
static int fetch_region(struct bmi_model *m, const char *path)
{
	kfree(m->ar.fw_board); m->ar.fw_board = NULL;
	m->ar.hw.fw_board = path;
	if (m->ar.fw) return ath6kl_fetch_board_file(&m->ar);
	return ath6kl_init_fetch_firmwares(&m->ar);
}
static void release_reference(void *data) { release_firmware(data); }
static void real_firmware_bytes_reach_bmi_streams_and_board_memory(struct kunit *test)
{
	static const char *const files[] = {
		"ath6k/AR6003/hw2.1.1/bdata_us.bin", "ath6k/AR6003/hw2.1.1/bdata_gb.bin",
		"ath6k/AR6003/hw2.1.1/bdata_jp.bin",
	};
	struct bmi_model *m = test->priv;
	struct ath6kl *ar = &m->ar;
	static const char *const references[] = {"otp", "image", "patch"};
	const struct firmware *gold[3];
	char path[80];

	for (u32 i = 0; i < ARRAY_SIZE(references); i++) {
		snprintf(path, sizeof(path), "cnc-bmi-reference/%s.bin", references[i]);
		KUNIT_ASSERT_EQ(test, request_firmware(&gold[i], path, ar->dev), 0);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, release_reference, (void *)gold[i]), 0);
	}

	for (u32 region = 0; region < ARRAY_SIZE(files); region++) {
		KUNIT_ASSERT_EQ(test, fetch_region(m, files[region]), 0);
		KUNIT_ASSERT_EQ(test, ar->fw_api, 3U);
		KUNIT_ASSERT_EQ(test, ar->fw_otp_len, (size_t)3998);
		KUNIT_ASSERT_EQ(test, ar->fw_len, (size_t)102215);
		KUNIT_ASSERT_EQ(test, ar->fw_patch_len, (size_t)388);
		KUNIT_ASSERT_EQ(test, ar->fw_otp_len, gold[0]->size);
		KUNIT_ASSERT_EQ(test, ar->fw_len, gold[1]->size);
		KUNIT_ASSERT_EQ(test, ar->fw_patch_len, gold[2]->size);
		KUNIT_EXPECT_MEMEQ(test, ar->fw_otp, gold[0]->data, gold[0]->size);
		KUNIT_EXPECT_MEMEQ(test, ar->fw, gold[1]->data, gold[1]->size);
		KUNIT_EXPECT_MEMEQ(test, ar->fw_patch, gold[2]->data, gold[2]->size);
		reset_target(m, 0);
		KUNIT_ASSERT_EQ(test, ath6kl_init_upload(ar), 0);
		KUNIT_EXPECT_EQ(test, m->streams_opened, 2U);
		KUNIT_EXPECT_EQ(test, m->stream_length[0], ALIGN(ar->fw_otp_len, 4));
		KUNIT_EXPECT_EQ(test, m->stream_length[1], ALIGN(ar->fw_len, 4));
		KUNIT_EXPECT_MEMEQ(test, m->streams[0], gold[0]->data, gold[0]->size);
		KUNIT_EXPECT_MEMEQ(test, m->streams[1], gold[1]->data, gold[1]->size);
		for (u32 i = ar->fw_otp_len; i < m->stream_length[0]; i++) KUNIT_EXPECT_EQ(test, m->streams[0][i], (u8)0);
		for (u32 i = ar->fw_len; i < m->stream_length[1]; i++) KUNIT_EXPECT_EQ(test, m->streams[1][i], (u8)0);
		KUNIT_EXPECT_MEMEQ(test, control(m, BOARD_ADDRESS, AR6003_BOARD_DATA_SZ), ar->fw_board, AR6003_BOARD_DATA_SZ);
		KUNIT_EXPECT_MEMEQ(test, control(m, ar->hw.board_ext_data_addr, ar->fw_board_len - AR6003_BOARD_DATA_SZ),
			ar->fw_board + AR6003_BOARD_DATA_SZ, ar->fw_board_len - AR6003_BOARD_DATA_SZ);
		KUNIT_EXPECT_MEMEQ(test, control(m, ar->hw.dataset_patch_addr, ar->fw_patch_len), gold[2]->data, gold[2]->size);
		KUNIT_EXPECT_EQ(test, m->executed, 1U);
		KUNIT_EXPECT_EQ(test, m->executed_address, (u32)APP_ENTRY);
		KUNIT_EXPECT_EQ(test, m->executed_parameter, 0U);
		KUNIT_EXPECT_TRUE(test, m->board_ready_at_execute);
		KUNIT_EXPECT_EQ(test, m->start_address, (u32)APP_ENTRY);
		KUNIT_EXPECT_EQ(test, load_word(m, ath6kl_get_hi_item_addr(ar, HI_ITEM(hi_board_data_initialized))), 1U);
		KUNIT_EXPECT_EQ(test, load_word(m, ath6kl_get_hi_item_addr(ar, HI_ITEM(hi_dset_list_head))), ar->hw.dataset_patch_addr);
		KUNIT_EXPECT_FALSE(test, m->invalid);
	}
}
static void every_bmi_transfer_failure_stops_upload(struct kunit *test)
{
	struct bmi_model *m = test->priv;
	u32 transfers;

	KUNIT_ASSERT_EQ(test, fetch_region(m, "ath6k/AR6003/hw2.1.1/bdata_us.bin"), 0);
	reset_target(m, 0);
	KUNIT_ASSERT_EQ(test, ath6kl_init_upload(&m->ar), 0);
	transfers = m->calls;
	for (u32 failure = 1; failure <= transfers; failure++) {
		reset_target(m, failure);
		KUNIT_EXPECT_EQ_MSG(test, ath6kl_init_upload(&m->ar), -EIO, "BMI call %u", failure);
		KUNIT_EXPECT_EQ_MSG(test, m->post_failure, 0U, "BMI call %u", failure);
		KUNIT_EXPECT_TRUE(test, m->failed);
		KUNIT_EXPECT_FALSE(test, m->invalid);
	}
	reset_target(m, 0);
	KUNIT_EXPECT_EQ(test, ath6kl_init_upload(&m->ar), 0);
	KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "BMI transfer failure points: %u\n", transfers);
}

#ifdef CNC_DSM232_OTP_BOARD_DATA
static const struct property_entry dsm232_properties[] = {
	PROPERTY_ENTRY_BOOL("dlink,preserve-otp-board-data"),
	{}
};

static void dsm232_otp_uses_vendor_board_data_flags(struct kunit *test)
{
	struct bmi_model *m = test->priv;
	struct ath6kl *ar = &m->ar;

	KUNIT_ASSERT_EQ(test, device_create_managed_software_node(ar->dev, dsm232_properties, NULL), 0);
	KUNIT_ASSERT_EQ(test, fetch_region(m, "ath6k/AR6003/hw2.1.1/bdata_jp.bin"), 0);
	reset_target(m, 0);
	KUNIT_ASSERT_EQ(test, ath6kl_init_upload(ar), 0);
	KUNIT_EXPECT_EQ(test, m->executed, 1U);
	KUNIT_EXPECT_EQ(test, m->executed_address, (u32)APP_ENTRY);
	KUNIT_EXPECT_EQ(test, m->executed_parameter, 3U);
	KUNIT_EXPECT_EQ(test, m->start_address, (u32)APP_ENTRY);
	KUNIT_EXPECT_TRUE(test, m->board_ready_at_execute);
	KUNIT_EXPECT_MEMEQ(test, control(m, BOARD_ADDRESS, AR6003_BOARD_DATA_SZ),
			   ar->fw_board, AR6003_BOARD_DATA_SZ);
	KUNIT_EXPECT_MEMEQ(test, control(m, ar->hw.board_ext_data_addr,
					ar->fw_board_len - AR6003_BOARD_DATA_SZ),
			   ar->fw_board + AR6003_BOARD_DATA_SZ,
			   ar->fw_board_len - AR6003_BOARD_DATA_SZ);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}

static void dsm232_otp_rejects_incompatible_targets(struct kunit *test)
{
	struct bmi_model *m = test->priv;
	struct ath6kl *ar = &m->ar;
	u8 *otp;

	KUNIT_ASSERT_EQ(test, device_create_managed_software_node(ar->dev, dsm232_properties, NULL), 0);
	KUNIT_ASSERT_EQ(test, fetch_region(m, "ath6k/AR6003/hw2.1.1/bdata_jp.bin"), 0);
	reset_target(m, 0);

	ar->hif_type = ATH6KL_HIF_TYPE_USB;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->hif_type = ATH6KL_HIF_TYPE_SDIO;
	ar->target_type = TARGET_TYPE_AR6004;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->target_type = TARGET_TYPE_AR6003;
	ar->version.target_ver = AR6003_HW_2_0_VERSION;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->version.target_ver = AR6003_HW_2_1_1_VERSION;
	ar->fw_api = 2;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->fw_api = 3;
	ar->fw_otp_len--;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->fw_otp_len++;
	otp = ar->fw_otp;
	ar->fw_otp = NULL;
	KUNIT_EXPECT_EQ(test, ath6kl_upload_otp(ar), -EINVAL);
	ar->fw_otp = otp;
	KUNIT_EXPECT_EQ(test, m->calls, 0U);
	KUNIT_EXPECT_EQ(test, m->executed, 0U);
}
#endif

static struct kunit_case bmi_cases[] = {
	KUNIT_CASE(real_firmware_bytes_reach_bmi_streams_and_board_memory),
	KUNIT_CASE(every_bmi_transfer_failure_stops_upload),
#ifdef CNC_DSM232_OTP_BOARD_DATA
	KUNIT_CASE(dsm232_otp_uses_vendor_board_data_flags),
	KUNIT_CASE(dsm232_otp_rejects_incompatible_targets),
#endif
	{}
};
static struct kunit_suite bmi_suite = {
	.name = "cnc1800l-wifi-bmi-upload", .init = setup_model, .test_cases = bmi_cases,
};
kunit_test_suite(bmi_suite);
MODULE_LICENSE("GPL");
