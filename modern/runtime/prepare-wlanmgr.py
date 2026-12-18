#!/usr/bin/env python3
"""Apply the nl80211/single-interface adapter to a fresh copy of SDK sources."""
from pathlib import Path
import shutil
import sys

root = Path(__file__).resolve().parents[2]
source = root / 'runtime/vendor-sources/dlink/wlanmgr'
destination = Path(sys.argv[1])
destination.mkdir(parents=True, exist_ok=True)
for path in sorted(source.iterdir()):
    if path.suffix in ('.c', '.h'):
        shutil.copy2(path, destination / path.name)
for name in ('wifi-mode.c', 'wifi-mode.h', 'wifi-station.c', 'wifi-station.h', 'wifi-control.c', 'wifi-control.h', 'wifi-wps.c', 'wifi-wps.h', 'wifi-ap.c', 'wifi-ap.h', 'wifi-channel.c', 'wifi-channel.h', 'factory-env.c', 'factory-env.h', 'wifi-gateway.h', 'wifi-ping.h', 'wifi-dhcp.c', 'wifi-dhcp.h', 'command-control.c', 'command-control.h', 'command-protocol.h'):
    shutil.copy2(root / 'modern/runtime' / name, destination / name)
shutil.copy2(root / 'modern/runtime/wifi-gateway.c', destination / 'mygateway.c')
shutil.copy2(root / 'modern/runtime/wifi-ping.c', destination / 'myping.c')
shutil.copy2(root / 'modern/runtime/wifi-syscmd.c', destination / 'syscmd.c')
shutil.copy2(root / 'modern/runtime/wifi-syscmd.h', destination / 'syscmd.h')


def replace(text, old, new, count=1):
    assert text.count(old) == count, 'SDK source changed: ' + old
    return text.replace(old, new)


path = destination / 'wlanmgr.h'
text = path.read_text()
text = replace(text, '-Dar6003', '-Dnl80211')
text = replace(text, '#define MAX_WPA_DATA\t\t256', '#define MAX_WPA_DATA\t\t4096')
text = replace(text, '-c %s -B', '-c %s -B -P /var/run/wpa_supplicant.pid')
text = replace(text, 'void hostapd_start(', 'int hostapd_start(')
text = replace(text, 'void hostapd_stop(', 'int hostapd_stop(')
text = replace(text, 'hostapd -t %s -B', 'hostapd -t %s -B -P /var/run/hostapd.pid')
text = replace(text, '/cavium/atheros/olca31/image/sta.conf', '/runconfig/sta.conf')
text = replace(text, '/cavium/atheros/olca31/image/softap.conf', '/runconfig/softap.conf')
path.write_text("#ifndef CNC_SDK_WLANMGR_H\n#define CNC_SDK_WLANMGR_H\n" + text + "\n#endif\n")
path = destination / 'wlanmgr.c'
text = path.read_text()
text = replace(text, '#include "env.h"', '#include "factory-env.h"')
text = replace(text, 'int main(int argc, char **argv[])', 'int main(int argc, char **argv)')
text = replace(text, '\tsyscmd_init();', '\tif (syscmd_init()) { perror("Cannot initialize SDK command client"); return 1; }')
text = replace(text, 'void connect_process(char *dev)', 'int connect_process(char *dev)')
text = replace(text, '\tmysystem("killall udhcpc > /dev/null;");', '\tif (cnc_wifi_stop_dhcp()) return -1;')
start = text.index('int connect_process(char *dev)')
end = text.index('\n#define WPS_FLAG', start)
connection = text[start:end]
connection = replace(connection, '\tmygateway(gateway);', '\tif (cnc_wifi_gateway(dev, gateway, sizeof(gateway))) return -1;')
connection = connection.replace('\tmysystem(', '\tif (mysystem(')
connection = connection.replace('remotectl_pipe");', 'remotectl_pipe")) return -1;')
connection = connection.replace('mysystem(cmd);', 'mysystem(cmd)) return -1;')
connection = replace(connection, '\tif(!strcmp(dev, STA_DEVICE))\n\t\tsprintf(cmd, "udhcpc -n -t6 -i %s -s /dlink/udhcp_script/udhcpc.script", dev);\n\telse\n\t\tsprintf(cmd, "udhcpc -n -t20 -i %s -s /dlink/udhcp_script/udhcpc.script", dev);\n\tif (mysystem(cmd)) return -1;',
    '\tif (cnc_wifi_dhcp_start(dev, !strcmp(dev, STA_DEVICE) ? 6 : 20, mysystem, cnc_wifi_stop_dhcp)) return -1;')
connection = connection.replace('    pthread_detach(ping_task_pid);', '    pthread_detach(ping_task_pid);\n\treturn 0;')
text = text[:start] + connection + text[end:]
text = replace(text, '\tconnect_process(STA_DEVICE);', '''\tif (connect_process(STA_DEVICE)) {
        int error = errno;
        atomic_store(&connection_flag, 0);
        struct cnc_wifi_control *control = wpa_get_control();
        if (control) { cnc_wifi_control_fail(control, error); wpa_put_control(); }
        errno = error; perror("Cannot configure station network"); return;
    }''')
text = replace(text, '\t\tconnect_process(eth_dev);', '\t\tif (connect_process(eth_dev)) { perror("Cannot configure wired network"); return 1; }')
text = replace(text, '\tmysystem("echo httpd_restart > /cavium/remotectl_pipe");', '\tif (mysystem("echo httpd_restart > /cavium/remotectl_pipe")) return 1;')
text = replace(text, '#include "wlanmgr.h"', '#include "wlanmgr.h"\n#include "wifi-mode.h"\n#include "wifi-station.h"\n#include "wifi-control.h"\n#include "wifi-wps.h"\n#include "wifi-ap.h"\n#include "wifi-channel.h"\n#include "wifi-gateway.h"\n#include "wifi-dhcp.h"\n#include <stdatomic.h>')
text = replace(text, '#include <stdatomic.h>', '#include <stdatomic.h>\nstatic struct cnc_wifi_control *wpa_get_control(void);\nstatic void wpa_put_control(void);')
# Choose after the SDK reads the actual factory mode, before it starts either
# daemon. The same rule handles the GUI's temporary AP argument.
text = replace(text, '\tenv_init();\n\tenv_get_value("wifimode", (unsigned char*)&buf);\n\tenv_get_value_int("FIRST_BOOT", &firstboot);\n\tenv_fin();\n', '''
    if (cnc_factory_wifi(CNC_FACTORY_ENV_DEVICE,
                         argc > 1 && !strcmp(argv[1], "tmp"),
                         buf, sizeof(buf), &firstboot)) {
        perror("Cannot read factory Wi-Fi mode");
        return 1;
    }
    if (cnc_wifi_select_mode((argc > 1 && !strcmp((char *)argv[1], "tmp")) ||
                             strcmp(buf, "sta"))) {
        perror("Cannot select Wi-Fi STA/AP interface");
        return 1;
    }
''')
# The old initial WEXT command targets a second interface and is unnecessary:
# the mode helper brings down the selected interface before renaming it.
text = replace(text, '\tsprintf(cmd, "ifconfig %s down;ifconfig %s down;iwconfig %s essid off", STA_DEVICE, AP_DEVICE, AP_DEVICE);\n\tmysystem(cmd);\n', '')
text = replace(text, 'static const char *wpastate_str[8]', 'static const char *wpastate_str[9]')
text = replace(text, '"ASSOCIATED", "4WAY_HANDSHAKE", "GROUP_HANDSHAKE", "COMPLETED"};',
               '"ASSOCIATED", "4WAY_HANDSHAKE", "GROUP_HANDSHAKE", "COMPLETED", "UNKNOWN"};')
text = replace(text, 'printf("SSID:%s\\n", ai_cmd->ssid);', 'printf("SSID:%.*s\\n", (int)sizeof(ai_cmd->ssid), ai_cmd->ssid);')
text = replace(text, 'printf("BSSID:%s\\n", ai_cmd->bssid);', 'printf("BSSID:%.*s\\n", (int)sizeof(ai_cmd->bssid), ai_cmd->bssid);')
a = text.index('void strip_other_ap(')
b = text.index('\nint mygateway(', a)
text = text[:a] + 'static int wpa_save_wps(void);\n' + text[b:]
for name in ('WPS_FLAG', 'WPS_CONNECT'):
    lines = text.splitlines(keepends=True)
    definitions = [line for line in lines if line.startswith('#define ' + name) and line.split()[1] == name]
    assert len(definitions) == 1
    text = replace(text, definitions[0], '#ifndef ' + name + '\n' + definitions[0] + '#endif\n')
a = text.index('\t\tstrip_other_ap(STA_DEVICE);')
b = text.index('\n\t}', a)
text = text[:a] + '''        if (wpa_save_wps()) {
            perror("Cannot save WPS station settings");
        } else {
            int fd = open(WPS_CONNECT, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            if (fd < 0) perror("Cannot mark saved WPS settings");
            else if (close(fd)) perror("Cannot close WPS marker");
            else if (unlink(WPS_FLAG)) perror("Cannot remove completed WPS flag");
        }''' + text[b:]
text = replace(text, 'void wpa_connected(char *data)\n{\n\tchar cmd[256];', 'void wpa_connected(char *data)\n{')
a = text.index('void wpa_recv(')
b = text.index('\nint wpa_send(', a)
text = text[:a] + (root / 'modern/runtime/wifi-receive.inc').read_text() + text[b:]
# The parser takes an explicit reply phase; event delivery never shares one.
a = text.index('int wpa_send(')
b = text.index('\nvoid wpa_reconfigure(', a)
text = text[:a] + (root / 'modern/runtime/wifi-control-glue.inc').read_text() + text[b:]
a = text.index('void *wpa_counter(')
b = text.index('#define DEFAULT_ACS_OUTPUT', a)
text = text[:a] + (root / 'modern/runtime/wifi-station-worker.inc').read_text() + '\n' + text[b:]
a = text.index('void wpa_waiting_response(')
b = text.index('#define AP_CR', a)
text = text[:a] + text[b:]
for line in ('static int wpa_s = 0;\n', 'struct sockaddr_un wpa_local, wpa_dest;\n',
             'static const char *ctrl_iface_dir = "/var/run/wpa_supplicant";\n',
             'static unsigned char waiting_response = 0;\n'):
    text = replace(text, line, '')
for name in ('connection_flag', 'pong_received', 'wifi_counter'):
    text = replace(text, 'static unsigned char ' + name, 'static _Atomic int ' + name)
text = replace(text, 'pthread_t wpa_task_pid, ping_task_pid;',
               'static _Atomic int current_wpa_state = WPA_UNKNOWN;')
text = replace(text, '\tif(connection_flag)\n\t\treturn;\n\tconnection_flag = 1;',
               '\tif (atomic_exchange(&connection_flag, 1)) return;')
text = replace(text, '\t\twpa_start(STA_DEVICE);',
               '\t\tif (wpa_start(STA_DEVICE)) { perror("Cannot attach to supplicant"); return 1; }')
text = replace(text, '\t\twhile(wpa_s)\n\t\t\tsleep(1);',
               '\t\twhile (wpa_is_active()) sleep(1);\n\t\terrno = wpa_last_error();\n\t\tperror("Station control stopped");\n\t\twpa_stop();\n\t\treturn 1;')
a = text.index('#define DEFAULT_ACS_OUTPUT')
b = text.index('void start_wpa_supplicant(', a)
text = text[:a] + (root / 'modern/runtime/wifi-ap-glue.inc').read_text() + '\n' + text[b:]
text = replace(text, '\t\twpa_reinit();\n\t\thostapd_start(AP_DEVICE, 0);',
               '\t\tif (hostapd_start(AP_DEVICE, 0)) { perror("Cannot start access point"); return 1; }', count=2)
a = text.index('void start_wpa_supplicant(')
b = text.index('\nint check_skip_eth(', a)
text = text[:a] + """int start_wpa_supplicant(char *ifname)
{
    return cnc_wifi_start_station("/usr/sbin/wpa_supplicant", ifname, STA_CONF,
                                  "/var/run/wpa_supplicant.pid");
}
""" + text[b:]
text = replace(text, '\t\tstart_wpa_supplicant(STA_DEVICE);',
               '\t\tif (start_wpa_supplicant(STA_DEVICE)) { perror("Cannot start station supplicant"); return 1; }')
text = replace(text, 'void *ping_task(void *parm);',
               '#include \"wifi-ping.h\"\n' + (root / 'modern/runtime/wifi-ping-lifetime.inc').read_text())
text = replace(text, '    pthread_create(&ping_task_pid, NULL, ping_task, NULL);\n    pthread_detach(ping_task_pid);',
               '    wpa_start_ping(dev);')
text = replace(text, '\tif(ping_task_pid)\n\t{\n\t\tpthread_cancel(ping_task_pid);\n\t\tping_task_pid = 0;\n\t}',
               '\twpa_stop_ping();')
# STATUS catch-up and events can invoke these bodies on different threads.
# Serialize their UI/DHCP/ping side effects as well as the atomic flags.
text = replace(text, 'void wpa_connected(char *data)', 'static void wpa_connected_locked(char *data)')
text = replace(text, 'void wpa_disconnected(char *data)', 'static void wpa_disconnected_locked(char *data)')
text = replace(text, 'void wps_timeout(char *data)', """static pthread_mutex_t wpa_connection_lock = PTHREAD_MUTEX_INITIALIZER;
void wpa_connected(char *data)
{
    pthread_mutex_lock(&wpa_connection_lock);
    wpa_connected_locked(data);
    pthread_mutex_unlock(&wpa_connection_lock);
}
void wpa_disconnected(char *data)
{
    pthread_mutex_lock(&wpa_connection_lock);
    wpa_disconnected_locked(data);
    pthread_mutex_unlock(&wpa_connection_lock);
}
void wps_timeout(char *data)""")
path.write_text(text)
