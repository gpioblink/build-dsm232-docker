// SPDX-License-Identifier: GPL-2.0-only
/* Real ath6kl structs/scan/probe-table/WMI payload builders and Linux buffers.
 * Scheduled-scan shutdown and the final WMI send are explicit fixtures. */
#include <kunit/test.h>
#include <linux/etherdevice.h>
#include "../../drivers/net/wireless/ath/ath6kl/core.h"
#include "../../drivers/net/wireless/ath/ath6kl/debug.h"
#include "cnc-wifi-scan-logs.h"
struct scan_model {
	struct ath6kl ar;
	struct wmi wmi;
	struct net_device *dev;
	struct ath6kl_vif *vif;
	struct cfg80211_scan_request *request;
	struct ieee80211_channel channels[WMI_MAX_CHANNELS+1];
	struct ieee80211_supported_band band;
	struct ieee80211_rate rates[3];
	struct cfg80211_ssid ssids[2];
	unsigned int calls, fail_at, buffers, fail_buffer, alloc_channels, freed_channels, sscan_stops;
	bool fail_channels, invalid;
	void *channel_buffer;
	struct { enum wmi_cmd_id id; unsigned int length; u8 bytes[256]; } commands[20];
};
static struct scan_model *active;
#include "cnc-wifi-scan-buf.h"
struct sk_buff *ath6kl_buf_alloc(int size)
{
	active->buffers++;
	if (active->buffers==active->fail_buffer) return NULL;
	return cnc_real_buf_alloc(size);
}
int ath6kl_wmi_cmd_send(struct wmi *wmi,u8 idx,struct sk_buff *skb,
		enum wmi_cmd_id id,enum wmi_sync_flag sync)
{
	struct scan_model *m=container_of(wmi,struct scan_model,wmi);
	unsigned int call=m->calls++;
	if(idx!=1||sync!=NO_SYNC_WMIFLAG||call>=ARRAY_SIZE(m->commands)||skb->len>256)m->invalid=true;
	else { m->commands[call].id=id; m->commands[call].length=skb->len; memcpy(m->commands[call].bytes,skb->data,skb->len); }
	dev_kfree_skb(skb);
	return m->calls==m->fail_at?-EIO:0;
}
#include "cnc-wifi-scan-wmi.h"
static void fixture_sscan_disable(struct ath6kl_vif *vif) { active->sscan_stops++; }
static void *channels_alloc(size_t count,size_t size,gfp_t flags)
{
	active->alloc_channels++;
	if(active->fail_channels)return NULL;
	active->channel_buffer=kcalloc(count,size,flags);
	return active->channel_buffer;
}
static void channels_free(const void *pointer)
{
	if(pointer) { active->freed_channels++; if(pointer!=active->channel_buffer)active->invalid=true; }
	kfree(pointer);active->channel_buffer=NULL;
}
#define ath6kl_cfg80211_sscan_disable fixture_sscan_disable
#define kcalloc channels_alloc
#define kfree channels_free
#include "cnc-wifi-scan-cfg.h"
#undef ath6kl_cfg80211_sscan_disable
#undef kcalloc
#undef kfree
static void cleanup(void *pointer) { free_netdev(pointer); }
static struct scan_model *model(struct kunit *test,unsigned int channels)
{
	struct scan_model *m=kunit_kzalloc(test,sizeof(*m),GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test,m);
	m->dev=alloc_etherdev(sizeof(struct ath6kl_vif));KUNIT_ASSERT_NOT_NULL(test,m->dev);
	KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,cleanup,m->dev),0);
	m->vif=netdev_priv(m->dev);m->vif->ar=&m->ar;m->vif->ndev=m->dev;m->vif->fw_vif_idx=1;
	m->ar.wmi=&m->wmi;m->wmi.parent_dev=&m->ar;
	m->ar.wiphy=kunit_kzalloc(test,sizeof(struct wiphy),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,m->ar.wiphy);
	m->ar.fw_capabilities[0]=0x96;
	set_bit(WMI_READY,&m->ar.flag);set_bit(WLAN_ENABLED,&m->vif->flags);
	m->request=kunit_kzalloc(test,struct_size(m->request,channels,channels),GFP_KERNEL);KUNIT_ASSERT_NOT_NULL(test,m->request);
	m->request->wdev=&m->vif->wdev;m->request->n_channels=channels;
	for(unsigned int i=0;i<channels;i++) { m->channels[i].center_freq=i<13?2412+5*i:5180+20*(i-13);m->request->channels[i]=&m->channels[i]; }
	m->rates[0].bitrate=10;m->rates[1].bitrate=20;m->rates[2].bitrate=55;
	m->band.n_bitrates=3;m->band.bitrates=m->rates;m->ar.wiphy->bands[NL80211_BAND_2GHZ]=&m->band;
	m->request->rates[NL80211_BAND_2GHZ]=BIT(0)|BIT(2);m->request->no_cck=true;
	active=m;return m;
}
static int scan(struct scan_model *m) { return ath6kl_cfg80211_scan(m->ar.wiphy,m->request); }
static void ready_checks(struct kunit *test)
{
	struct scan_model *m=model(test,13);
	clear_bit(WMI_READY,&m->ar.flag);KUNIT_EXPECT_EQ(test,scan(m),-EIO);KUNIT_EXPECT_EQ(test,m->calls,0);
	set_bit(WMI_READY,&m->ar.flag);clear_bit(WLAN_ENABLED,&m->vif->flags);KUNIT_EXPECT_EQ(test,scan(m),-EIO);KUNIT_EXPECT_EQ(test,m->sscan_stops,0);
}
static void real_firmware_capabilities_forward_scan_payload(struct kunit *test)
{
	struct scan_model *m=model(test,13);set_bit(CONNECTED,&m->vif->flags);
	KUNIT_ASSERT_EQ(test,scan(m),0);KUNIT_EXPECT_PTR_EQ(test,m->vif->scan_req,m->request);
	KUNIT_ASSERT_EQ(test,m->calls,19);KUNIT_EXPECT_EQ(test,m->commands[0].id,WMI_SET_BSS_FILTER_CMDID);
	for(int i=1;i<=16;i++) { struct wmi_probed_ssid_cmd *p=(void *)m->commands[i].bytes;
		KUNIT_EXPECT_EQ(test,m->commands[i].id,WMI_SET_PROBED_SSID_CMDID);KUNIT_EXPECT_EQ(test,p->entry_index,i-1);KUNIT_EXPECT_EQ(test,p->flag,DISABLE_SSID_FLAG); }
	struct wmi_begin_scan_cmd *cmd=(void *)m->commands[18].bytes;
	KUNIT_EXPECT_EQ(test,m->commands[18].id,WMI_BEGIN_SCAN_CMDID);KUNIT_EXPECT_EQ(test,cmd->num_ch,13);
	KUNIT_EXPECT_EQ(test,le32_to_cpu(cmd->force_fg_scan),1);KUNIT_EXPECT_EQ(test,le32_to_cpu(cmd->no_cck),1);
	KUNIT_EXPECT_EQ(test,le32_to_cpu(cmd->force_scan_intvl),ATH6KL_FG_SCAN_INTERVAL);
	for(int i=0;i<13;i++)KUNIT_EXPECT_EQ(test,le16_to_cpu(cmd->ch_list[i]),2412+5*i);
	KUNIT_EXPECT_EQ(test,cmd->supp_rates[0].nrates,2);KUNIT_EXPECT_EQ(test,cmd->supp_rates[0].rates[0],2);KUNIT_EXPECT_EQ(test,cmd->supp_rates[0].rates[1],11);
	KUNIT_EXPECT_EQ(test,m->alloc_channels,1);KUNIT_EXPECT_EQ(test,m->freed_channels,1);KUNIT_EXPECT_FALSE(test,m->invalid);
}
static void legacy_firmware_scan_payload(struct kunit *test)
{
	struct scan_model *m=model(test,0);clear_bit(ATH6KL_FW_CAPABILITY_STA_P2PDEV_DUPLEX,m->ar.fw_capabilities);
	KUNIT_ASSERT_EQ(test,scan(m),0);KUNIT_EXPECT_EQ(test,m->commands[18].id,WMI_START_SCAN_CMDID);
	struct wmi_start_scan_cmd *cmd=(void *)m->commands[18].bytes;
	KUNIT_EXPECT_EQ(test,cmd->num_ch,0);KUNIT_EXPECT_EQ(test,le32_to_cpu(cmd->force_fg_scan),0);KUNIT_EXPECT_EQ(test,m->alloc_channels,0);
}
static void channel_limit_and_upstream_scan_all_fallback(struct kunit *test)
{
	for(unsigned int count=32;count<=33;count++) {
		struct scan_model *m=model(test,count);KUNIT_ASSERT_EQ(test,scan(m),0);
		struct wmi_begin_scan_cmd *cmd=(void *)m->commands[18].bytes;
		KUNIT_EXPECT_EQ(test,cmd->num_ch,count==32?32:0);KUNIT_EXPECT_EQ(test,m->alloc_channels,count==32?1:0);KUNIT_EXPECT_FALSE(test,m->invalid);
	}
}
static void directed_request(struct scan_model *m)
{
	memcpy(m->ssids[0].ssid,"home",4);m->ssids[0].ssid_len=4;
	m->request->ssids=m->ssids;m->request->n_ssids=2;
}
static void every_wmi_error_stops_before_next_command(struct kunit *test)
{
	for(unsigned int point=1;point<=19;point++) {
		struct scan_model *m=model(test,13);m->fail_at=point;directed_request(m);
		KUNIT_EXPECT_EQ(test,scan(m),-EIO);KUNIT_EXPECT_EQ(test,m->calls,point);KUNIT_EXPECT_PTR_EQ(test,m->vif->scan_req,NULL);KUNIT_EXPECT_PTR_EQ(test,m->channel_buffer,NULL);KUNIT_EXPECT_FALSE(test,m->invalid);
	}
	kunit_info(test,"scan WMI failure points: 19\n");
}
static void every_command_allocation_failure_is_reported(struct kunit *test)
{
	for(unsigned int point=1;point<=19;point++) {
		struct scan_model *m=model(test,13);m->fail_buffer=point;directed_request(m);
		KUNIT_EXPECT_EQ(test,scan(m),-ENOMEM);KUNIT_EXPECT_EQ(test,m->calls,point-1);KUNIT_EXPECT_PTR_EQ(test,m->vif->scan_req,NULL);KUNIT_EXPECT_PTR_EQ(test,m->channel_buffer,NULL);
	}
}
static void user_filter_is_preserved(struct kunit *test)
{
	struct scan_model *m=model(test,13);m->ar.usr_bss_filter=1;set_bit(CLEAR_BSSFILTER_ON_BEACON,&m->vif->flags);
	KUNIT_ASSERT_EQ(test,scan(m),0);KUNIT_EXPECT_EQ(test,m->calls,18);KUNIT_EXPECT_EQ(test,m->commands[0].id,WMI_SET_PROBED_SSID_CMDID);KUNIT_EXPECT_TRUE(test,test_bit(CLEAR_BSSFILTER_ON_BEACON,&m->vif->flags));
}
static void probe_table_flags_and_matches_are_preserved(struct kunit *test)
{
	struct scan_model *m=model(test,13);struct cfg80211_match_set match[2]={0};
	memcpy(m->ssids[0].ssid,"home",4);m->ssids[0].ssid_len=4;
	match[0].ssid=m->ssids[0];memcpy(match[1].ssid.ssid,"other",5);match[1].ssid.ssid_len=5;
	KUNIT_ASSERT_EQ(test,ath6kl_set_probed_ssids(&m->ar,m->vif,m->ssids,2,match,2),0);
	struct wmi_probed_ssid_cmd *p=(void *)m->commands[0].bytes;
	KUNIT_EXPECT_EQ(test,p->flag,SPECIFIC_SSID_FLAG|MATCH_SSID_FLAG);KUNIT_EXPECT_EQ(test,p->ssid_len,4);KUNIT_EXPECT_MEMEQ(test,p->ssid,"home",4);
	p=(void *)m->commands[1].bytes;KUNIT_EXPECT_EQ(test,p->flag,ANY_SSID_FLAG);
	p=(void *)m->commands[2].bytes;KUNIT_EXPECT_EQ(test,p->flag,MATCH_SSID_FLAG);KUNIT_EXPECT_MEMEQ(test,p->ssid,"other",5);
	KUNIT_EXPECT_EQ(test,m->calls,16);
	KUNIT_EXPECT_EQ(test,ath6kl_set_probed_ssids(&m->ar,m->vif,NULL,MAX_PROBED_SSIDS+1,NULL,0),-EINVAL);KUNIT_EXPECT_EQ(test,m->calls,16);
}
static void channel_allocation_failure_leaves_no_scan_request(struct kunit *test)
{
	struct scan_model *m=model(test,13);m->fail_channels=true;
	KUNIT_EXPECT_EQ(test,scan(m),-ENOMEM);KUNIT_EXPECT_EQ(test,m->calls,18);KUNIT_EXPECT_EQ(test,m->alloc_channels,1);KUNIT_EXPECT_EQ(test,m->freed_channels,0);KUNIT_EXPECT_PTR_EQ(test,m->vif->scan_req,NULL);
}
static struct kunit_case cases[]={
	KUNIT_CASE(ready_checks),KUNIT_CASE(real_firmware_capabilities_forward_scan_payload),
	KUNIT_CASE(legacy_firmware_scan_payload),KUNIT_CASE(channel_limit_and_upstream_scan_all_fallback),
	KUNIT_CASE(every_wmi_error_stops_before_next_command),KUNIT_CASE(every_command_allocation_failure_is_reported),
	KUNIT_CASE(user_filter_is_preserved),KUNIT_CASE(probe_table_flags_and_matches_are_preserved),
	KUNIT_CASE(channel_allocation_failure_leaves_no_scan_request),{}
};
static struct kunit_suite suite={.name="cnc1800l-wifi-scan",.test_cases=cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
