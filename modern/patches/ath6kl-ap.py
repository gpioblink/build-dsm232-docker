"""Match the stock JP AR6003 AP configuration before profile commit."""
import hashlib
from pathlib import Path

SOURCE = 'drivers/net/wireless/ath/ath6kl/wmi.c'
BASE = '53a8d7ae95ca672427f839a823e0d9b6219670ded0d2b8a5c16b56e45e912d60'
ANCHOR = 'int ath6kl_wmi_ap_profile_commit('
HELPER = r'''#include <linux/property.h>
#include <linux/moduleparam.h>

static unsigned int dsm232_ap_setup = 3;
module_param(dsm232_ap_setup, uint, 0600);

static int dsm232_ap_prepare(struct wmi *wmi, u8 idx)
{
	struct ath6kl *ar = wmi->parent_dev;
	static const u8 country[] = { 'J', 'P', ' ' };
	/* No channel list override. The host channel still comes from cfg80211. */
	static const u8 phy[] = { 0, 0, WMI_11G_MODE, 0, 0, 0 };
	struct sk_buff *skb;
	int ret;

	if (!device_property_read_bool(ar->dev, "dlink,preserve-otp-board-data") ||
	    ar->fw_board_len != 1792 || !ar->fw_board ||
	    get_unaligned_le16(ar->fw_board + 12) != 0xc188)
		return 0;

	if (dsm232_ap_setup & 1) {
		skb = ath6kl_wmi_get_new_buf(sizeof(country));
		if (!skb)
			return -ENOMEM;
		memcpy(skb->data, country, sizeof(country));
		ret = ath6kl_wmi_cmd_send(wmi, idx, skb, WMI_AP_SET_COUNTRY_CMDID,
					  NO_SYNC_WMIFLAG);
		if (ret)
			return ret;
	}
	if (dsm232_ap_setup & 2) {
		skb = ath6kl_wmi_get_new_buf(sizeof(phy));
		if (!skb)
			return -ENOMEM;
		memcpy(skb->data, phy, sizeof(phy));
		if (dsm232_ap_setup & 4)
			skb->data[2] = WMI_11G_HT20;
		return ath6kl_wmi_cmd_send(wmi, idx, skb, WMI_SET_CHANNEL_PARAMS_CMDID,
					    NO_SYNC_WMIFLAG);
	}
	return 0;
}

'''
CALL = '\tres = dsm232_ap_prepare(wmip, if_idx);\n\tif (res)\n\t\treturn res;\n\n'

def prepare(tree, version):
    assert version == '7.3'
    path = Path(tree) / SOURCE
    current = path.read_text()
    original = current.replace(HELPER, '').replace(CALL, '')
    assert hashlib.sha256(original.encode()).hexdigest() == BASE
    before, after = original.split(ANCHOR)
    after = after.replace('\tskb = ath6kl_wmi_get_new_buf(sizeof(*cm));', CALL + '\tskb = ath6kl_wmi_get_new_buf(sizeof(*cm));', 1)
    patched = before + HELPER + ANCHOR + after
    assert patched.count(CALL) == 1
    if patched != current:
        path.write_text(patched)
