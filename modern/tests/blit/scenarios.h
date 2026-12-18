/* SPDX-License-Identifier: GPL-2.0-only */
/* Identical inputs for the original ARM SDK C and production Linux ioctl. */
#define BLIT_REFERENCE_CASES 384
#define BLIT_REFERENCE_WORDS 512
#ifndef BLIT_ADDRESS
#define BLIT_ADDRESS(value) ((u32)(value))
#endif
union blit_arguments {
	CSBLIT_FillRectParams_t fill;
	CSBLIT_CopyRectParams_t copy;
	CSBLIT_ScalorParams_t scale;
	CSBLIT_CompParams_t comp;
};
static unsigned int scenario(unsigned int id, union blit_arguments *p, size_t *length)
{
	unsigned int op = id % 6, variant = id / 24;
	static const CSBLIT_ColorType_t formats[] = {0, 3, 1, 6, 4, 5};
	CSBLIT_Bitmap_t src = {formats[(id / 24) % 6], 256, 128, 1024, 0, BLIT_ADDRESS(0x08000000), 131072};
	CSBLIT_Bitmap_t dst = {formats[(id / 6) % 4], 256, 128, 1024, 0, BLIT_ADDRESS(0x0f000000), 131072};
	CSBLIT_Rectangle_t rect = {2, 3, 32, 16};
	CSBLIT_Color_t color = {.Type = CSBLIT_COLOR_TYPE_ARGB8888, .Value.ARGB8888 = {0x99, 0x56, 0x78, 0xab}};
	CSBLIT_Source_t source;
	CSBLIT_Destination_t dest;

	/* Data_p is a pointer only in the saved ARM SDK header. */
	if (variant == 8) rect.PositionX = -1;
	if (variant == 9) rect.Width = 260;
	if (variant == 10) rect.PositionY = 129;
	if (variant == 11) dst.ColorType = CSBLIT_COLOR_TYPE_A0;
	if (variant == 12) rect.Width = 0;
	if (variant == 13) rect.Height = 0;
	if (variant == 14) src.Offset = 16;
	if (variant == 15) src.Data_p = dst.Data_p;
	memset(p, 0, sizeof(*p)); memset(&source, 0, sizeof(source)); memset(&dest, 0, sizeof(dest));
	source.Type = CSBLIT_SOURCE_TYPE_BITMAP; source.Data.Bitmap = src;
	source.Rectangle = rect; source.VReverse = variant & 1; source.DefaultColor = color;
	dest.Bitmap = dst; dest.Rectangle = rect; dest.VReverse = (variant >> 1) & 1;
	switch (op) {
	case 0:
		p->fill.Bitmap = dst; p->fill.Rectangle = rect; p->fill.Color = color;
		p->fill.AluMode = variant; *length = sizeof(p->fill); return 1;
	case 1:
		p->copy.SrcBitmap = src; p->copy.DstBitmap = dst; p->copy.SrcRectangle = rect;
		p->copy.DstPositionX = rect.PositionX + 1; p->copy.DstPositionY = rect.PositionY;
		p->copy.AluMode = variant; *length = sizeof(p->copy); return 2;
	case 2:
		p->scale.Src = source; p->scale.Dst = dest;
		p->scale.VInitialPhase = variant; p->scale.HInitialPhase = variant ^ 7;
		p->scale.AluMode = variant; *length = sizeof(p->scale); return 3;
	default:
		p->comp.Src0 = p->comp.Src1 = source; p->comp.Src1.Data.Bitmap.Data_p = BLIT_ADDRESS(0x09000000);
		if (op == 4) { p->comp.Src0.Type = CSBLIT_SOURCE_TYPE_COLOR; p->comp.Src0.Data.Color = color; }
		if (op == 5) { p->comp.Src1.Type = CSBLIT_SOURCE_TYPE_COLOR; p->comp.Src1.Data.Color = color; }
		p->comp.Dst = dest; p->comp.BlendEnable = variant & 1;
		p->comp.IsS0OnTopS1 = (variant >> 1) & 1; p->comp.ROPAlphaCtrl = variant >> 2;
		p->comp.AluMode = variant; *length = sizeof(p->comp); return 4;
	}
}
