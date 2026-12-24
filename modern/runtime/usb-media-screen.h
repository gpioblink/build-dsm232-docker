/* Tiny printable ASCII OSD. Pixels outside the card are transparent. */
#include <linux/fb.h>
#include <sys/mman.h>

#define GFX_ON _IOW('F', 0x21, uint32_t)
#define SCREEN "/run/media.screen"

static const unsigned char glyphs[95][5] = {
	{0}, {0,0,95}, {0,7,0,7}, {20,127,20,127,20},
	{36,42,127,42,18}, {35,19,8,100,98}, {54,73,86,32,80}, {0,0,7},
	{0,28,34,65}, {0,65,34,28}, {20,8,62,8,20}, {8,8,62,8,8},
	{0,64,48}, {8,8,8,8,8}, {0,96,96}, {32,16,8,4,2},
	{62,81,73,69,62}, {0,66,127,64}, {98,81,73,73,70}, {34,65,73,73,54},
	{24,20,18,127,16}, {39,69,69,69,57}, {60,74,73,73,48}, {1,113,9,5,3},
	{54,73,73,73,54}, {6,73,73,41,30}, {0,54,54}, {0,64,54},
	{8,20,34,65}, {20,20,20,20,20}, {65,34,20,8}, {2,1,81,9,6},
	{62,65,93,85,30}, {126,9,9,9,126}, {127,73,73,73,54}, {62,65,65,65,34},
	{127,65,65,34,28}, {127,73,73,73,65}, {127,9,9,9,1}, {62,65,73,73,122},
	{127,8,8,8,127}, {0,65,127,65}, {32,64,65,63,1}, {127,8,20,34,65},
	{127,64,64,64,64}, {127,2,12,2,127}, {127,4,8,16,127}, {62,65,65,65,62},
	{127,9,9,9,6}, {62,65,81,33,94}, {127,9,25,41,70}, {38,73,73,73,50},
	{1,1,127,1,1}, {63,64,64,64,63}, {31,32,64,32,31}, {127,32,24,32,127},
	{99,20,8,20,99}, {3,4,120,4,3}, {97,81,73,69,67}, {0,127,65,65},
	{2,4,8,16,32}, {0,65,65,127}, {4,2,1,2,4}, {64,64,64,64,64},
	{0,1,2}, {32,84,84,84,120}, {127,72,68,68,56}, {56,68,68,68,40},
	{56,68,68,72,127}, {56,84,84,84,24}, {8,126,9,1,2}, {12,82,82,82,62},
	{127,8,4,4,120}, {0,68,125,64}, {32,64,68,61}, {127,16,40,68},
	{0,65,127,64}, {124,4,24,4,120}, {124,8,4,4,120}, {56,68,68,68,56},
	{124,20,20,20,8}, {8,20,20,20,124}, {124,8,4,4,8}, {72,84,84,84,36},
	{4,63,68,64,32}, {60,64,64,32,124}, {28,32,64,32,28}, {60,64,48,64,60},
	{68,40,16,40,68}, {12,80,80,80,60}, {68,100,84,76,68}, {8,54,65},
	{0,0,127}, {65,54,8}, {8,4,8,16,8}
};

static void fill_rect(uint32_t *fb, unsigned stride, unsigned x, unsigned y,
		      unsigned width, unsigned height, uint32_t color)
{
	for (unsigned j = y; j < y + height; j++)
		for (unsigned i = x; i < x + width; i++)
			fb[j * stride + i] = color;
}

static void draw_card(uint32_t *fb, unsigned stride, unsigned w, unsigned h, FILE *text)
{
	char line[256];
	unsigned scale = w / 310;
	if (scale > h / 90)
		scale = h / 90;
	unsigned width = 266 * scale, height = 72 * scale;
	unsigned x = (w - width) / 2, y = (h - height) / 2;
	fill_rect(fb, stride, 0, 0, w, h, 0);
	fill_rect(fb, stride, x, y, width, height, 0xff102035);
	fill_rect(fb, stride, x, y, width, scale, 0xff51e2cc);
	for (unsigned j = 0; j < 6 && fgets(line, sizeof(line), text); j++) {
		for (unsigned i = 0; i < 42 && line[i] && line[i] != '\n'; i++) {
			unsigned c = (unsigned char)line[i];
			if (c < 32 || c > 126)
				c = '?';
			for (unsigned a = 0; a < 5; a++)
				for (unsigned b = 0; b < 7; b++)
					if (glyphs[c - 32][a] & (1 << b))
						fill_rect(fb, stride, x + (7 + 6*i + a)*scale,
							  y + (5 + 11*j + b)*scale, scale, scale,
							  j ? 0xffffffff : 0xff51e2cc);
		}
	}
}

static bool show_card(bool show)
{
	int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	struct fb_fix_screeninfo f;
	struct fb_var_screeninfo v;
	bool ok = false;
	if (fd < 0)
		return false;
	if (ioctl(fd, FBIOGET_FSCREENINFO, &f) || strncmp(f.id, "cncfb", sizeof(f.id)))
		goto out;
	if (show) {
		if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || v.bits_per_pixel != 32 ||
		    v.transp.offset != 24 || v.xres < 310 || v.yres < 90 ||
		    f.line_length % 4 || (uint64_t)v.xoffset + v.xres > f.line_length / 4 ||
		    (uint64_t)v.yoffset + v.yres > f.smem_len / f.line_length)
			goto out;
		FILE *text = fopen(SCREEN, "r");
		if (!text)
			goto out;
		uint32_t *fb = mmap(NULL, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (fb != MAP_FAILED) {
			unsigned stride = f.line_length / 4;
			draw_card(fb + v.yoffset * stride + v.xoffset, stride, v.xres, v.yres, text);
			munmap(fb, f.smem_len);
		}
		fclose(text);
		if (fb == MAP_FAILED)
			goto out;
	}
	ok = !ioctl(fd, GFX_ON, (unsigned long)show);
out:
	close(fd);
	return ok;
}
