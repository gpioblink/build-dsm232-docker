/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared inputs, separate from either implementation. */
static unsigned int tve_case_output(unsigned int id)
{
	if (id < TVE_MODE_CASES) return (id / TVE_MODES) & 1;
	if (id < TVE_MODE_CASES + TVE_PICTURE_CASES) return (id - TVE_MODE_CASES) / 256;
	return (id - TVE_MODE_CASES - TVE_PICTURE_CASES) & 1;
}
static void tve_prepare(unsigned int id)
{
	memset(&tve_state, 0, sizeof(tve_state));
	memset(&tve_state.host, 0xa5, sizeof(tve_state.host));
	tve_state.magic = TVE_MAGIC;
	tve_state.id = id;
	tve_state.host_size = sizeof(tve_state.host);
	tve_state.df[(DISP_COMP_COLOR_ADJUST - DISP_REG_BASE) / 4] = 0xa5963cc3;
	host2videofw_if = &tve_state.host;
	df_output_config = (DF_OUTPUT_CONFIG_t){{0,0}, {0,1,0}, {DF_OUTPUT_YPBPR, DF_OUTPUT_YPBPR}};
	for (unsigned int i = 0; i < 9; i++) df_dev[i].tve_format = TVOUT_MODE_720P60;
	__Is_first = id < TVE_MODE_CASES ? id / (TVE_MODES * 2) : 1;
	__Is_TV = 1;
	__Is_ColorBar = 0;
	__Is_hd2sd = 0;
	outputmode = TVOUT_MODE_720P60;
	tve_ticks = tve_failure = 0;
	tve_pinmux_error = tve_clock_check_error = tve_disp_clock_error = tve_hdmi_clock_error = 0;
	tve_clock_error_output = 2;
	tve_power_error = tve_dac_error = 0;
	tve_power_calls = tve_dac_calls = 0;
#if CNC_TVE_CLOCK_CHECKED
	memset(tve_clock_failed, 0, sizeof(tve_clock_failed));
#endif
	if (id >= TVE_MODE_CASES + TVE_PICTURE_CASES) {
		tve_failure = (id - TVE_MODE_CASES - TVE_PICTURE_CASES) / 2 + 1;
		if (tve_failure == 1)
			tve_state.video[DF_STATUS_SWITCH_REG] = 7U << (tve_case_output(id) ? 29 : 13);
	}
}

typedef int (*tve_invoke_fn)(unsigned int, unsigned long, unsigned int);
static int tve_run(unsigned int id, char __user *user, tve_invoke_fn invoke)
{
	unsigned int output = tve_case_output(id), minor = DF_MINOR_TVE0 + output;
	unsigned int v = (id - TVE_MODE_CASES) % 256;
	int ret;

	if (id < TVE_MODE_CASES || id >= TVE_MODE_CASES + TVE_PICTURE_CASES)
		return invoke(CSTVE_IOC_SET_MODE, id < TVE_MODE_CASES ? id % TVE_MODES : TVOUT_MODE_720P60, minor);
#define TVE_CALL(command, argument) do { ret = invoke(command, (unsigned long)(argument), minor); if (ret) return ret; } while (0)
	TVE_CALL(CSDF_IOC_SET_BRIGHTNESS, v);
	TVE_CALL(CSDF_IOC_GET_BRIGHTNESS, user);
	TVE_CALL(CSDF_IOC_SET_SATURATION, v);
	TVE_CALL(CSDF_IOC_GET_SATURATION, user + 4);
	TVE_CALL(CSDF_IOC_SET_CONTRAST, v);
	TVE_CALL(CSDF_IOC_GET_CONTRAST, user + 8);
	TVE_CALL(CSTVE_IOC_SET_WHILE_LEVEL, (v << 2) | 3);
	TVE_CALL(CSTVE_IOC_GET_WHILE_LEVEL, user + 12);
	TVE_CALL(CSTVE_IOC_SET_BLACK_LEVEL, (v << 2) | 1);
	TVE_CALL(CSTVE_IOC_GET_BLACK_LEVEL, user + 16);
	TVE_CALL(CSTVE_IOC_SET_SATURATION_LEVEL, v);
	TVE_CALL(CSTVE_IOC_GET_SATURATION_LEVEL, user + 20);
	TVE_CALL(CSTVE_IOC_GET_MODE, user + 24);
	TVE_CALL(CSDF_IOC_GET_IDCS_DDR_DIV_VAL, user + 28);
#undef TVE_CALL
	return 0;
}
static void tve_complete(int ret)
{
	tve_state.result = ret;
	tve_state.output_mode = outputmode;
	tve_state.first = __Is_first;
	tve_state.is_tv = __Is_TV;
	tve_state.is_hd2sd = __Is_hd2sd;
	tve_state.live_modes[0] = df_dev[DF_MINOR_TVE0].tve_format;
	tve_state.live_modes[1] = df_dev[DF_MINOR_TVE1].tve_format;
	tve_state.bindings = df_output_config;
}
