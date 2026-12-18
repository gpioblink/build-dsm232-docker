/* Actual SDK loader/data-symbol binding and AVI code, without device access. */
typedef unsigned char byte;
extern byte siiTX[16];
extern unsigned int PictureAspectRatio;
extern void siiTXSetAVIInfoFramePacket(void);
static void output(const void *data, unsigned int size)
{
    register unsigned int r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = data;
    register unsigned int r2 __asm__("r2") = size;
    register unsigned int r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
}
byte siiTXSendInfoFrame(byte type, byte *data)
{
    output(data, 13);
    return 0;
}
void _start(void)
{
    for (unsigned int i = 0; i < 16; i++) siiTX[i] = 0;
    siiTX[1] = 2;
    PictureAspectRatio = 1;
    for (unsigned int i = 0; i < 100; i++) {
        siiTX[0] = i;
        siiTXSetAVIInfoFramePacket();
    }
    register unsigned int r0 __asm__("r0") = 0;
    register unsigned int r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
