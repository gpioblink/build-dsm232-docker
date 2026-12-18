"""Compile the shipped supplicant's actual LIST_NETWORKS pagination formatter.

Types and SSID printing are explicit test substitutes; no interface or WPS
state machine is emulated. The formatter and its LAST_ID logic are verbatim.
"""
from pathlib import Path

def prepare(root, directory):
    path = root / 'kernel/userspace/wpa_supplicant-2.12/wpa_supplicant/ctrl_iface.c'
    source = path.read_text()
    start = source.index('static int wpa_supplicant_ctrl_iface_list_networks(')
    body = source[start:source.index('\n}', start) + 3]
    definitions = r'''
#define os_snprintf snprintf
#define os_snprintf_error(size, result) ((result) < 0 || (size_t)(result) >= (size_t)(size))
#define os_strncmp strncmp
#define MACSTR "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC2STR(mac) (mac)[0],(mac)[1],(mac)[2],(mac)[3],(mac)[4],(mac)[5]
struct wpa_ssid {
    int id, bssid_set, disabled;
    struct { long sec; } disabled_until;
    unsigned char bssid[6];
    unsigned char *ssid;
    size_t ssid_len;
    struct wpa_ssid *next;
};
struct wpa_config { struct wpa_ssid *ssid; };
struct wpa_supplicant { struct wpa_config *conf; struct wpa_ssid *current_ssid; };
static const char *wpa_ssid_txt(const unsigned char *ssid, size_t length)
{ (void)length; return (const char *)ssid; }
'''
    target = directory / 'wps-upstream.inc'
    target.write_text(definitions + body + '\n#undef os_snprintf\n#undef os_snprintf_error\n#undef os_strncmp\n#undef MACSTR\n#undef MAC2STR\n')
    return target
