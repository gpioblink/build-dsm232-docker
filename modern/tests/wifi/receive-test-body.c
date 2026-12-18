/* Appended to extracted production parser/receive task and SDK helpers. */
static void packet(const char *text, int pending)
{
	size_t n = strlen(text); unsigned char *data = malloc(n + 2); assert(data);
	memcpy(data, text, n); data[n] = 0xcc; data[n + 1] = 0x6d;
	waiting_response = pending; wpa_recv(data, n); assert(data[n + 1] == 0x6d); free(data);
}
int main(int argc, char **argv)
{
	if (argc > 1) {
		/* Exact SDK receive capacity: the old callback wrote byte 256. */
		unsigned char *data = malloc(MAX_WPA_DATA); assert(data);
		memset(data, 'x', MAX_WPA_DATA); waiting_response = 0;
		wpa_recv(data, MAX_WPA_DATA); free(data); return 0;
	}
	int cases = 0; strcpy(wifi_device, "wlan0");
	packet("key_mgmt=WPA2-PSK\ngroup_cipher=CCMP\npairwise_cipher=CCMP\nbssid=02:11:22:aa:bb:cc\nssid=12345678901234567890123456789012\n", WPA_CMD_STATUS);
	assert(!waiting_response && !memcmp(last_info.ssid, "12345678901234567890123456789012", 32));
	assert(!memcmp(last_info.bssid, "02:11:22:aa:bb:cc", 17) && last_info.encryption == 3 && last_info.group_cipher == 4); cases++;
	packet("ssid=a=b=c\nbssid=00:00:00:00:00:01\n", WPA_CMD_STATUS); assert(!memcmp(last_info.ssid, "a=b=c", 6)); cases++;
	packet("ssid=12345678901234567890123456789012\nssid=x\n", WPA_CMD_STATUS);
	assert(last_info.ssid[0] == 'x' && !last_info.ssid[1]); cases++;
	packet("ssid=\nkey_mgmt=unrecognized\n", WPA_CMD_STATUS); assert(!last_info.ssid[0] && !last_info.encryption); cases++;
	packet("key_mgmt=NONE\ngroup_cipher=WEP-40\n", WPA_CMD_STATUS); assert(last_info.encryption == 1 && !last_info.group_cipher); cases++;
	const char *states[] = {"DISCONNECTED", "INACTIVE", "SCANNING", "ASSOCIATING", "ASSOCIATED", "4WAY_HANDSHAKE", "GROUP_HANDSHAKE", "COMPLETED", "AUTHENTICATING", "INTERFACE_DISABLED", "unknown"};
	for (unsigned int i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
		char text[128]; snprintf(text, sizeof(text), "wpa_state=%s\n", states[i]); packet(text, WPA_CMD_WPASTATE); assert(!waiting_response); cases++;
	}
	packet("key=missing-state\n", WPA_CMD_WPASTATE); assert(!waiting_response); cases++;
	packet("<3>CTRL-EVENT-CONNECTED - Connection completed\n", WPA_CMD_STATUS); assert(connected == 1 && waiting_response == WPA_CMD_STATUS); cases++;
	packet("ssid=reply-after-event\n", WPA_CMD_STATUS); assert(!waiting_response && !memcmp(last_info.ssid, "reply-after-event", 17)); cases++;
	packet("<3>CTRL-EVENT-DISCONNECTED reason=3\n", WPA_CMD_WPASTATE); assert(disconnected == 1 && waiting_response == WPA_CMD_WPASTATE); cases++;
	packet("IFNAME=wlan0 <3>WPS-TIMEOUT\n", WPA_CMD_STATUS); assert(timeouts == 1 && waiting_response == WPA_CMD_STATUS); cases++;
	packet("IFNAME=wlan1 <3>WPS-TIMEOUT\n", WPA_CMD_STATUS); assert(timeouts == 1 && waiting_response == WPA_CMD_STATUS); cases++;
	packet("ssid=CTRL-EVENT-CONNECTED\n", WPA_CMD_STATUS); assert(connected == 1); cases++;
	packet("<3>CTRL-EVENT-CONNECTEDNESS\n", WPA_CMD_STATUS); assert(connected == 1 && waiting_response == WPA_CMD_STATUS); cases++;
	packet("<bad>CTRL-EVENT-CONNECTED\n", WPA_CMD_STATUS); assert(connected == 1 && waiting_response == WPA_CMD_STATUS); cases++;
	packet("PONG\n", WPA_CMD_PING); assert(pong_received && !waiting_response); cases++;
	unsigned char invalid[] = {'x', 0, 'y'}; waiting_response = WPA_CMD_STATUS;
	wpa_recv(invalid, 3); wpa_recv(invalid, 0); wpa_recv(invalid, -1); wpa_recv(invalid, MAX_WPA_DATA + 1);
	assert(waiting_response == WPA_CMD_STATUS); cases++;
	unsigned char *full = malloc(MAX_WPA_DATA + 1); assert(full); memset(full, 'x', MAX_WPA_DATA);
	waiting_response = 0; wpa_recv(full, MAX_WPA_DATA); assert(!full[MAX_WPA_DATA]); free(full); cases++;
	printf("PASSED_CASES=%d\n", cases); return 0;
}
