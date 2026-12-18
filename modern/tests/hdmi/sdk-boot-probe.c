/* Execute actual SDK HDMIInit and the worker prefix up to its first TX tick. Device access
 * and pthread creation are fixtures; mutex operations use the real SDK libc.
 * This probe does not launch the application or a physical transmitter.
 */
typedef unsigned char byte;
extern int HDMIInit(int);
extern int HDMISetVideo(unsigned int, unsigned int);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
static byte *tx_state;
static unsigned int *aspect;
static volatile unsigned int *terminate;
static void *(*worker)(void *);
static byte security_page[4096] __attribute__((aligned(4096)));
static struct {
    int mode;
    unsigned int secure;
    int selected_mode;
    unsigned int selected_aspect;
    int init_result;
    unsigned int ticks;
    byte state[16];
    unsigned int aspect, invalid, cp, crypto, clock_on, clock_off;
} record;
static void finish(unsigned int status) __attribute__((noreturn));
static void finish(unsigned int status)
{
    register unsigned int r0 __asm__("r0") = status;
    register unsigned int r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
static void output(const void *data, unsigned int size)
{
    register unsigned int r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = data;
    register unsigned int r2 __asm__("r2") = size;
    register unsigned int r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    if (r0 != size) finish(13);
}
static int number(const char *text)
{
    int negative = *text == '-', value = 0;
    if (negative) text++;
    while (*text) {
        if (*text < '0' || *text > '9') finish(11);
        value = value * 10 + *text++ - '0';
    }
    return negative ? -value : value;
}
int printf(const char *format, ...) { return 0; }
int puts(const char *text) { return 0; }
int HDMI_REG_Init(void) { return 0; }
void hdmi_ena_tmds_clock(int enabled)
{
    if (enabled) record.clock_on++; else record.clock_off++;
}
void siiTXSendCP_Packet(byte enabled) { if (enabled != 1) record.invalid++; record.cp++; }
void siiTXSetEncryption(byte enabled) { if (enabled != 0) record.invalid++; record.crypto++; }
int CECIsSupported(void) { return 0; }
byte hlReadByte_8BA(byte address, byte reg)
{
    if (address != 0x39 || reg != 9) record.invalid++;
    return 2;
}
int open64(const char *path, int flags, ...)
{
    static const char expected[] = "/dev/mem";
    for (unsigned int i=0; i<sizeof(expected); i++)
        if (path[i] != expected[i]) { record.invalid++; break; }
    if (flags != 0x1002) record.invalid++;
    return 3;
}
void *mmap64(void *address, unsigned int length, int prot, int flags, int fd, unsigned long long offset)
{
    if (address || length != 4096 || prot != 1 || flags != 2 || fd != 3 || offset != 0xfffff000ULL)
        record.invalid++;
    ((unsigned int *)security_page)[0x14/4] = record.secure;
    return security_page;
}
int close(int fd) { if (fd != 3) record.invalid++; return 0; }
int pthread_create(unsigned long *id, const void *attributes, void *(*start)(void *), void *arg)
{
    if (attributes || arg || worker) record.invalid++;
    *id=1; worker=start; return 0;
}
void siiTXTaskHandler(void)
{
    record.ticks++;
    for (unsigned int i=0; i<16; i++) record.state[i]=tx_state[i];
    record.aspect=*aspect;
    /* Stop before the transmitter state machine or later worker branches.
     * This records the actual worker's input, not simulated output pixels.
     */
    output(&record,sizeof(record));
    finish(0);
}
void boot_main(unsigned int *stack)
{
    if (stack[0] != 5) finish(10);
    const char **arguments=(const char **)(stack+1);
    record.mode=number(arguments[1]); record.secure=number(arguments[2]);
    record.selected_mode=number(arguments[3]); record.selected_aspect=number(arguments[4]);
    /* The SDK worker accesses its termination flag through its private data
     * base. Avoid an executable COPY relocation creating a second flag.
     */
    void *sdk=dlopen("libcstvout.so", 1 | 4); /* LAZY | NOLOAD */
    if (!sdk) finish(14);
    tx_state=dlsym(sdk, "siiTX");
    aspect=dlsym(sdk, "PictureAspectRatio");
    terminate=dlsym(sdk, "hdmi_terminate_flag");
    if (!tx_state || !aspect || !terminate) finish(15);
    *terminate=1;
    record.init_result=HDMIInit(record.mode);
    if (record.init_result || !worker) finish(12);
    if (record.selected_mode >= 0 &&
        HDMISetVideo(record.selected_mode,record.selected_aspect) != 1) record.invalid++;
    worker((void *)0);
    finish(16);
}
void _start(void) __attribute__((naked,noreturn));
void _start(void) { __asm__ volatile("mov r0, sp\n\tb boot_main"); }
