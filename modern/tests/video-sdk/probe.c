/* Execute the saved libcsvid.so with its original glibc/pthread loader.
 * ioctl, device-flag checking and the host/MMIO bytes are explicit fixtures.
 * Mutex lock/unlock/trylock are the real SDK libpthread operations.
 */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int dlclose(void *);
extern int pthread_mutex_init(void *, const void *);
extern int pthread_mutex_destroy(void *);
extern int pthread_mutex_trylock(void *);
extern int pthread_mutex_unlock(void *);
extern int *__errno_location(void);
typedef unsigned int u32;
typedef unsigned char u8;
static u32 handle[16] __attribute__((aligned(8)));
static u32 host[512], mmio[256];
static int ioctl_result, ioctl_errno;
static u32 invalid, calls, checks;
static struct {
    u32 global, cycle, channel, stream;
    int requested_result, requested_errno, result, saved_errno;
    u32 calls, checks, unlocked, host_stream, flags, update_bits, invalid;
} record;

static void finish(u32 status) __attribute__((noreturn));
static void finish(u32 status)
{
    register u32 r0 __asm__("r0") = status;
    register u32 r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
static void output(const void *data, u32 size)
{
    register u32 r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = data;
    register u32 r2 __asm__("r2") = size;
    register u32 r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    if (r0 != size) finish(13);
}
int printf(const char *format, ...) { return 0; }
int __update_video_dev_flag_check(u32 channel)
{
    checks++;
    if (channel != handle[0]) invalid++;
    return 0;
}
int ioctl(int fd, unsigned long command, ...)
{
    __builtin_va_list arguments;
    __builtin_va_start(arguments, command);
    u32 value = __builtin_va_arg(arguments, u32);
    __builtin_va_end(arguments);
    calls++;
    if (fd != 67 || command != 0x40047a0c || value != 1) invalid++;
    /* A successful trylock would mean the SDK lost its lifecycle lock. */
    int status = pthread_mutex_trylock((u8 *)handle + 20);
    if (status != 16) {
        invalid++;
        if (!status) pthread_mutex_unlock((u8 *)handle + 20);
    }
    *__errno_location() = ioctl_errno;
    return ioctl_result;
}
void _start(void)
{
    for (u32 global = 0; global < 2; global++) {
      for (u32 cycle = 0; cycle < 2; cycle++) {
        void *library = dlopen("libcsvid.so", 2 | (global ? 0x100 : 0));
        if (!library) finish(10);
        int (*set_stream)(void *, u32) = dlsym(library, "CSVID_SetStreamType");
        u8 *base = dlsym(library, "host_fw_if");
        if (!set_stream || !base) finish(11);
        *(u32 **)base = host;
        *(u32 **)(base + 0xa54) = mmio;
        *(int *)(base + 0x9d4) = 67;
        for (u32 channel = 0; channel < 8; channel++) {
          /* All libc ioctl error forms used by the new kernel paths, plus
           * zero/positive success and an unrelated stream type control.
           */
          static const int errors[] = {0, 0, 16, 5, 19, 12, 22, 110};
          for (u32 scenario = 0; scenario < 9; scenario++) {
            for (u32 i = 0; i < 512; i++) host[i] = 0x55555555;
            for (u32 i = 0; i < 256; i++) mmio[i] = 0xa5a5a500;
            for (u32 i = 0; i < 16; i++) handle[i] = 0;
            handle[0] = channel;
            void *mutex = (u8 *)handle + 20;
            if (pthread_mutex_init(mutex, (void *)0)) finish(12);
            calls = checks = invalid = 0;
            ioctl_result = scenario == 1 ? 1 : scenario >= 2 && scenario < 8 ? -1 : 0;
            ioctl_errno = scenario < 8 ? errors[scenario] : 0;
            *__errno_location() = 0;
            record.global = global; record.cycle = cycle; record.channel = channel;
            record.stream = scenario == 8 ? 7 : 10;
            record.requested_result = ioctl_result; record.requested_errno = ioctl_errno;
            record.result = set_stream(handle, record.stream);
            record.saved_errno = *__errno_location();
            int lock_result = pthread_mutex_trylock(mutex);
            record.unlocked = lock_result == 0;
            if (!lock_result) pthread_mutex_unlock(mutex);
            if (lock_result || pthread_mutex_destroy(mutex)) invalid++;
            record.calls = calls; record.checks = checks;
            record.host_stream = host[(88 * channel + 0x30) / 4];
            record.flags = ((u8 *)host)[88 * channel + 0x47];
            record.update_bits = mmio[0xe4 / 4]; record.invalid = invalid;
            output(&record, sizeof(record));
          }
        }
        if (dlclose(library)) finish(14);
      }
    }
    finish(0);
}
