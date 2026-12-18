/* SPDX-License-Identifier: GPL-2.0-only */
/* Input recipes shared by the independent ARM SDK executable and Linux tests. */
enum payload_kind { PAYLOAD_TS, PAYLOAD_SECTION, PAYLOAD_PES };
enum payload_difference { PAYLOAD_SAME, PAYLOAD_VIDEO,
	PAYLOAD_SHORT_PES, PAYLOAD_PADDING, PAYLOAD_SHORT_TS };
struct payload_scenario {
	u32 kind, index, wrap, first, second, declared, next, request, difference;
};
static const struct payload_scenario payload_scenarios[] = {
	{ PAYLOAD_TS, 0, 0, 376, 0, 0, 0, 376 },
	{ PAYLOAD_TS, 31, 100, 564, 0, 0, 0, 376 },
	{ PAYLOAD_TS, 36, 188, 376, 0, 0, 0, 188 },
	{ PAYLOAD_TS, 62, 0, 564, 0, 0, 0, 564 },
	{ PAYLOAD_TS, 0, 0, 188, 0, 0, 0, 10 },
	{ PAYLOAD_SECTION, 0, 0, 3, 0, 0, 0, 8192 },
	{ PAYLOAD_SECTION, 31, 0, 8, 0, 0, 0, 8192 },
	{ PAYLOAD_SECTION, 36, 4096, 4096, 0, 0, 0, 8192 },
	{ PAYLOAD_SECTION, 62, 4096, 16, 0, 0, 0, 8192 },
	{ PAYLOAD_PES, 0, 0, 10, 0, 4, 1, 8192 },
	{ PAYLOAD_PES, 31, 0, 100, 50, 144, 0, 8192 },
	{ PAYLOAD_PES, 36, 4096, 4092, 40, 4126, 0, 8192 },
	{ PAYLOAD_PES, 62, 4096, 100, 0, 0, 1, 8192 },
	{ PAYLOAD_PES, 31, 0, 60, 20, 74, 1, 8192 },
	{ PAYLOAD_PES, 36, 0, 4092, 4092, 8178, 0, 8192 },
	{ PAYLOAD_SECTION, 32, 0, 4095, 0, 0, 0, 8192 },
	{ PAYLOAD_PES, 0, 0, 32, 0, 26, 0, 8192 },
	/* Deliberate corrections, asserted separately from compatibility. */
	{ PAYLOAD_PES, 31, 4096, 100, 70, 0, 1, 8192, PAYLOAD_VIDEO },
	{ PAYLOAD_PES, 36, 0, 100, 0, 94, 1, 13, PAYLOAD_SHORT_PES },
	{ PAYLOAD_PES, 62, 4096, 100, 0, 26, 1, 8192, PAYLOAD_PADDING },
	{ PAYLOAD_TS, 0, 100, 188, 0, 0, 0, 8192, PAYLOAD_SHORT_TS },
};
#define PAYLOAD_ORACLE_MAGIC 0x434e4350
#define PAYLOAD_ORACLE_WORDS 8
#define PAYLOAD_ORACLE_BYTES 8192

static u32 payload_next(u32 pointer, u32 bytes, u32 base, u32 top)
{
	u32 address = pointer & 0x7fffffff, phase = pointer & 0x80000000;

	address += bytes;
	if (address >= top) {
		address = base + address - top;
		phase ^= 0x80000000;
	}
	return phase | address;
}

static void payload_bucket(unsigned char *memory, u32 pointer, u32 bytes,
			   int first, u32 declared, u32 seed)
{
	unsigned char *bucket = memory + (pointer & 0x7fffffff) - XPORT_MEM_BASE;
	u32 header = (bytes + 4) | (first ? 0x10000 : 0);

	memcpy(bucket, &header, 4);
	for (u32 i = 0; i < bytes; i++)
		bucket[i + 4] = (i + seed) * 29 + 17;
	if (first) {
		bucket[4] = bucket[5] = 0;
		bucket[6] = 1;
		bucket[7] = 0xe0;
		bucket[8] = declared >> 8;
		bucket[9] = declared;
	}
}

static void payload_prepare(const struct payload_scenario *s, unsigned char *memory)
{
	u32 base = get_filter_buf_base_addr(s->index), top = get_filter_buf_top_addr(s->index);
	u32 rp = s->wrap ? top - s->wrap : base, wp;

	if (s->kind == PAYLOAD_TS) {
		u32 p = rp;

		for (u32 i = 0; i < s->first; i++) {
			memory[(p & 0x7fffffff) - XPORT_MEM_BASE] = i * 29 + 11;
			p = payload_next(p, 1, base, top);
		}
		wp = p;
	} else if (s->kind == PAYLOAD_SECTION) {
		unsigned char *section = memory + rp - XPORT_MEM_BASE;

		for (u32 i = 0; i < s->first; i++)
			section[i] = i * 29 + 11;
		section[1] = 0xb0 | ((s->first - 3) >> 8);
		section[2] = s->first - 3;
		wp = payload_next(rp, 4096, base, top);
	} else {
		payload_bucket(memory, rp, s->first, 1, s->declared, 0);
		wp = payload_next(rp, 4096, base, top);
		if (s->second) {
			payload_bucket(memory, wp, s->second, 0, 0, s->first);
			wp = payload_next(wp, 4096, base, top);
		}
		if (s->next) {
			payload_bucket(memory, wp, 10, 1, 4, 0);
			wp = payload_next(wp, 4096, base, top);
		}
	}
	xport_writel(FLT_BUF_RP_ADDR(s->index), rp);
	xport_writel(FLT_BUF_WP_ADDR(s->index), wp);
}

static int payload_ready(const struct payload_scenario *s)
{
	switch (s->kind) {
	case PAYLOAD_TS: return xport_filter_check_data_size(s->index);
	case PAYLOAD_SECTION: return xport_filter_check_section_number(s->index);
	default: return xport_filter_check_pes_size(s->index);
	}
}

static int payload_read(const struct payload_scenario *s, char __user *buffer)
{
	switch (s->kind) {
	case PAYLOAD_TS: return xport_filter_read_data(s->index, buffer, s->request);
	case PAYLOAD_SECTION: return xport_filter_read_section_data(s->index, buffer, s->request);
	default: return xport_filter_read_pes_data(s->index, buffer, s->request);
	}
}
