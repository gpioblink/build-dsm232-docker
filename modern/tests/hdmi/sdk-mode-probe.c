/* Execute the real SDK mode/DE code through its original dynamic loader.
 * Device ioctl and transmitter register access are explicit test fixtures.
 */
typedef unsigned char byte;
extern byte siiTX[16];
extern int CSTVOUT_SetMode(void *, unsigned int);
extern void ChangeInitVideoMode(unsigned int);
extern void UpdateTX_DE(void);
extern void siiTXSetAVIInfoFramePacket(void);
extern unsigned int PictureAspectRatio;
static unsigned int timing, aspect, calls, ioctls, failure, invalid;
static byte registers[256];
static byte avi[13];
static void output(const void *data, unsigned int size)
{
    register unsigned int r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = data;
    register unsigned int r2 __asm__("r2") = size;
    register unsigned int r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
}
int ioctl(int fd, unsigned int request, unsigned int argument)
{
    ioctls++;
    if (fd != 3) invalid++;
    if (request == 0x40046501) return failure ? -1 : 0;
    if (request != 0x40046520) { invalid++; return -1; }
    unsigned int *binding = (unsigned int *)argument;
    binding[0] = binding[1] = 0;
    return 0;
}
int HDMISetVideo(unsigned int t, unsigned int a)
{
    timing = t; aspect = a; calls++;
    return 1;
}
void HDMI_PowerDown(void) {}
byte siiTXSendInfoFrame(byte type, byte *data)
{
    if (type != 0x82) invalid++;
    for (unsigned int i = 0; i < 13; i++) avi[i] = data[i];
    return 0;
}
byte hlReadByte_8BA(byte address, byte reg)
{
    if (address != 0x39) invalid++;
    return registers[reg];
}
byte hlWriteByte_8BA(byte address, byte reg, byte value)
{
    if (address != 0x39) invalid++;
    registers[reg] = value;
    return 0;
}
void hlWriteWord_8BA(byte address, byte reg, unsigned short value)
{
    hlWriteByte_8BA(address, reg, value);
    hlWriteByte_8BA(address, reg + 1, value >> 8);
}
void _start(void)
{
    /* Changed/repeated modes, both outputs, success/failure of real SDK's
     * first ioctl. SDK control and its error return execute unchanged.
     */
    for (unsigned int output_id = 0; output_id < 2; output_id++)
      for (unsigned int repeat = 0; repeat < 2; repeat++)
       for (failure = 0; failure < 2; failure++)
        for (unsigned int mode = 0; mode < 29; mode++) {
            unsigned int handle[8] = {0x65, 3, -1U, -1U, 0, repeat ? mode : 29, output_id, 0};
            timing = aspect = -1U; calls = ioctls = invalid = 0;
            int result = CSTVOUT_SetMode(handle, mode);
            unsigned int record[] = {output_id, repeat, failure, mode, result,
                                    calls, timing, aspect, ioctls, handle[4], invalid};
            output(record, sizeof(record));
        }
    /* No VModeTables reference in this executable: avoid ELF COPY
     * relocations truncating the larger interposed SDK data object.
     */
    for (unsigned int mode = 0; mode < 31; mode++) {
        for (unsigned int i = 0; i < 16; i++) siiTX[i] = 0xa5;
        siiTX[5] = 0;
        for (unsigned int i = 0; i < 256; i++) registers[i] = 0xa5;
        invalid = 0;
        ChangeInitVideoMode(mode);
        UpdateTX_DE();
        PictureAspectRatio = mode >= 20 && mode <= 22 ? 2 : 1;
        siiTXSetAVIInfoFramePacket();
        output(&mode, sizeof(mode)); output(siiTX, 16);
        output(registers, sizeof(registers)); output(&invalid, sizeof(invalid));
        output(avi, sizeof(avi));
    }
    register unsigned int r0 __asm__("r0") = 0;
    register unsigned int r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
