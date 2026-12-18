/* The caller reserves MAX_WPA_DATA + 1 bytes and rejects MSG_TRUNC. */
static int wpa_event_is(const char *text, const char *event)
{
	size_t length = strlen(event);
	return !strncmp(text, event, length) &&
		(!text[length] || text[length] == ' ' || text[length] == '\n');
}

static int wpa_receive_packet(unsigned char *data, int len, int response)
{
	char buf[MAX_WPA_DATA + 1], *event = (char *)data, *end, *value;
	int pos;

	if (len <= 0 || len > MAX_WPA_DATA || memchr(data, '\0', len))
		return 0;
	data[len] = '\0';
	/* Events can arrive between a command and its reply. They must not
	 * complete that command or be parsed as its STATUS response.
	 */
	if (!strncmp(event, "IFNAME=", 7)) {
		end = strchr(event, ' ');
		if (!end || (size_t)(end - event - 7) != strlen(wifi_device) ||
		    strncmp(event + 7, wifi_device, end - event - 7))
			return 0;
		event = end + 1;
	}
	if (*event == '<') {
		end = strchr(event, '>');
		if (!end || end == event + 1)
			return 0;
		for (value = event + 1; value < end; value++)
			if (!isdigit((unsigned char)*value)) return 0;
		event = end + 1;
		if (wpa_event_is(event, "CTRL-EVENT-CONNECTED"))
			wpa_connected((char *)data);
		else if (wpa_event_is(event, "CTRL-EVENT-DISCONNECTED"))
			wpa_disconnected((char *)data);
		else if (wpa_event_is(event, "WPS-TIMEOUT"))
			wps_timeout((char *)data);
		return 0;
	}
	if (event != (char *)data)
		return 0;
	if (response == WPA_CMD_STATUS) {
		apinfo_cmd info;
		memset(&info, 0, sizeof(info));
		for (pos = 0; pos < len;) {
			pos = PoolGetLine((char *)data, pos, len, buf, sizeof(buf), 0);
			if (pos < 0) break;
			value = strchr(buf, '=');
			if (!value) continue;
			*value++ = '\0';
			if (!strcmp(buf, "ssid")) {
				memset(info.ssid, 0, sizeof(info.ssid));
				memcpy(info.ssid, value, strnlen(value, sizeof(info.ssid)));
			} else if (!strcmp(buf, "bssid")) {
				memset(info.bssid, 0, sizeof(info.bssid));
				memcpy(info.bssid, value, strnlen(value, sizeof(info.bssid)));
			} else if (!strcmp(buf, "key_mgmt")) info.encryption = encryption_type(value);
			else if (!strcmp(buf, "group_cipher")) info.group_cipher = cypher_type(value);
			else if (!strcmp(buf, "pairwise_cipher")) info.pair_cipher = cypher_type(value);
		}
		if (!info.encryption && (info.group_cipher == 1 || info.group_cipher == 5)) {
			info.encryption = 1;
			info.group_cipher = info.pair_cipher = 0;
		}
		dump_apinfo(&info);
	} else if (response == WPA_CMD_WPASTATE) {
		int state = WPA_UNKNOWN;
		for (pos = 0; pos < len;) {
			pos = PoolGetLine((char *)data, pos, len, buf, sizeof(buf), 0);
			if (pos < 0) break;
			value = strchr(buf, '=');
			if (!value) continue;
			*value++ = '\0';
			if (!strcmp(buf, "wpa_state")) state = wpa_state(value);
		}
		current_wpa_state = state;
		printf("state:%s\n", wpastate_str[state]);
	}
	if (len == 5 && !memcmp(data, "PONG\n", 5)) pong_received = 1;
	return 1;
}

void wpa_recv(unsigned char *data, int len)
{
	(void)wpa_receive_packet(data, len, 0);
}
