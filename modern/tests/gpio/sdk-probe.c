/* Run the saved libcsgpio with its real old libc/pthread loader. Device
 * syscalls, CSEVT lifetime and diagnostic logging are explicit fixtures.
 */
typedef unsigned int u32;
extern void *CSGPIO_Open(u32);
extern int CSGPIO_SetDirection(void *, u32);
extern int CSGPIO_Read(void *, unsigned char *);
extern int CSGPIO_Write(void *, u32);
extern int CSGPIO_Close(void *);
extern int CSGPIO_EnableInterrupt(void *, u32);
extern int sdk_disable_poisoned(void *, u32);
static struct {
    u32 pin, command, directions, writes, read_byte, flags, invalid;
    int results[7];
    u32 irq_command, irq_words[4], event_init, event_term;
    int irq_results[4];
} row;
static u32 opens, controls, irq_controls, reads, writes, closes;
/* The pinned SDK DisableInterrupt reads its new stack frame's sp+4 without
 * initializing it. Seed that word in an allocated scratch area before the
 * actual call, so the compatibility check is independent of incidental
 * stack contents. This is a binary probe, not a replacement SDK function.
 */
__asm__(".text\n.align 2\n.global sdk_disable_poisoned\n"
        ".type sdk_disable_poisoned,%function\n"
        "sdk_disable_poisoned:\n"
        "push {r4,lr}\nsub sp,sp,#24\nstr r1,[sp,#4]\nadd sp,sp,#24\n"
        "bl CSGPIO_DisableInterrupt\npop {r4,pc}\n"
        ".size sdk_disable_poisoned,.-sdk_disable_poisoned\n");
static void finish(u32 status) __attribute__((noreturn));
static void finish(u32 status)
{
    register u32 r0 __asm__("r0")=status, r7 __asm__("r7")=1;
    __asm__ volatile("svc 0" : : "r"(r0),"r"(r7) : "memory");
    __builtin_unreachable();
}
static void output(void)
{
    register u32 r0 __asm__("r0")=1, r2 __asm__("r2")=sizeof(row), r7 __asm__("r7")=4;
    register const void *r1 __asm__("r1")=&row;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r7) : "memory","cc");
    if (r0!=sizeof(row)) finish(13);
}
int printf(const char *format, ...) { return 0; }
int puts(const char *message) { return 0; }
void *CSEVT_Init(void) { row.event_init++; return (void *)0x12340000; }
int CSEVT_Term(void *handle)
{
    if (handle!=(void *)0x12340000) row.invalid++;
    row.event_term++;
    return 0;
}
int open64(const char *name, int flags, ...)
{
    const char *p="/dev/gpio";
    u32 pin=0;
    while (*p) if (*name++!=*p++) { row.invalid++; return -1; }
    while (*name>='0' && *name<='9') pin=pin*10+*name++-'0';
    if (*name || pin!=row.pin || opens++) row.invalid++;
    row.flags=flags;
    return 100+pin;
}
int close(int fd)
{
    if (fd!=(int)(100+row.pin) || closes++) row.invalid++;
    return 0;
}
int ioctl(int fd, u32 command, u32 arg)
{
    if (command==0x40044704) {
        if (fd!=(int)(100+row.pin) || irq_controls>=4) { row.invalid++; return -1; }
        row.irq_command=command;
        row.irq_words[irq_controls++]=*(const u32 *)arg;
        return 0;
    }
    if (fd!=(int)(100+row.pin) || controls>=2 || arg!=controls) row.invalid++;
    if (controls && command!=row.command) row.invalid++;
    row.command=command; row.directions|=arg<<(8*controls++);
    return 0;
}
int read(int fd, unsigned char *buffer, u32 count)
{
    if (fd!=(int)(100+row.pin) || count!=1 || reads++) row.invalid++;
    *buffer='0'+(row.pin&1); row.read_byte=*buffer;
    return 1;
}
int write(int fd, const unsigned char *buffer, u32 count)
{
    if (fd!=(int)(100+row.pin) || count!=1 || writes>=2) row.invalid++;
    row.writes|=*buffer<<(8*writes++);
    return 1;
}
void _start(void)
{
    for (u32 pin=0;pin<64;pin++) {
        unsigned char value=0xff;
        opens=controls=irq_controls=reads=writes=closes=0;
        row.pin=pin; row.invalid=row.command=row.directions=row.writes=0;
        row.irq_command=row.event_init=row.event_term=0;
        void *handle=CSGPIO_Open(pin);
        if (!handle) finish(10);
        row.results[0]=CSGPIO_SetDirection(handle,0);
        row.results[1]=CSGPIO_Read(handle,&value);
        if (value!=(pin&1)) row.invalid++;
        row.results[2]=CSGPIO_SetDirection(handle,1);
        row.results[3]=CSGPIO_Write(handle,0);
        row.results[4]=CSGPIO_Write(handle,1);
        row.results[5]=CSGPIO_Write(handle,2);
        row.irq_results[0]=CSGPIO_EnableInterrupt(handle,0);
        row.irq_results[1]=sdk_disable_poisoned(handle,0xa55a<<1);
        row.irq_results[2]=CSGPIO_EnableInterrupt(handle,1);
        row.irq_results[3]=sdk_disable_poisoned(handle,0xa55a<<1);
        row.results[6]=CSGPIO_Close(handle);
        if (opens!=1 || controls!=2 || irq_controls!=4 || reads!=1 || writes!=2 || closes!=1) row.invalid++;
        output();
    }
    finish(0);
}
