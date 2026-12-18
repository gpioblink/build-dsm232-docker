/* Execute the real saved SDK allocator/free routines under original glibc.
 * Device ioctl/mmap/munmap results are fixtures; malloc/free and the loader
 * are the actual SDK glibc operations. No graphics hardware is emulated.
 */
typedef unsigned int u32;
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int dlclose(void *);
extern void free(void *);
extern int *__errno_location(void);
static u32 handle[10], memory[16];
static u32 requested, allocated, cookie, scenario, invalid;
static u32 alloc_calls, free_calls, map_calls, unmap_calls, mapped_fd;
static u32 *last_descriptor;
static struct {
    u32 global, cycle, size, cookie, scenario;
    u32 returned, descriptor, free_result, saved_errno;
    u32 allocations, frees, maps, unmaps, fd, invalid;
} record;

static void finish(u32 status) __attribute__((noreturn));
static void finish(u32 status)
{
    register u32 r0 __asm__("r0") = status;
    register u32 r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
static void output(void)
{
    register u32 r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = &record;
    register u32 r2 __asm__("r2") = sizeof(record);
    register u32 r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    if (r0 != sizeof(record)) finish(13);
}
int printf(const char *format, ...) { return 0; }
int puts(const char *text) { return 0; }

int ioctl(int fd, unsigned long command, ...)
{
    __builtin_va_list arguments;
    __builtin_va_start(arguments, command);
    u32 *data = __builtin_va_arg(arguments, u32 *);
    __builtin_va_end(arguments);
    if (fd != 67) invalid++;
    if (command == 0x40044207) {
        alloc_calls++; last_descriptor = data;
        if (data[0] || data[1] || data[2] || data[3] || data[4] != requested) invalid++;
        if (scenario == 1) { *__errno_location() = 12; return -1; }
        data[0] = 0x01234000; data[1] = cookie; data[2] = allocated;
        return 0;
    }
    if (command == 0x40044208) {
        free_calls++;
        if (data != last_descriptor || data[0] != 0x01234000 || data[1] != cookie ||
            data[2] != allocated || data[4] != requested ||
            data[3] != (scenario == 2 ? ~0U : (u32)memory)) invalid++;
        data[0] = data[1] = data[2] = 0;
        return 0;
    }
    invalid++; return -1;
}
void *mmap64(void *address, unsigned long length, int prot, int flags, int fd, long long offset)
{
    map_calls++; mapped_fd = fd;
    if (address || length != allocated || prot != 3 || flags != 1 || offset != 0x01234000) invalid++;
    if (scenario == 2) { *__errno_location() = 22; return (void *)~0U; }
    return memory;
}
int munmap(void *address, unsigned long length)
{
    unmap_calls++;
    if (address != memory || length != allocated) invalid++;
    return 0;
}
void _start(void)
{
    static const u32 sizes[] = {0, 1, 4095, 4096, 4097, 131072};
    for (u32 global = 0; global < 2; global++) {
      for (u32 cycle = 0; cycle < 2; cycle++) {
        void *library = dlopen("libcsblit.so", 2 | (global ? 0x100 : 0));
        if (!library) finish(10);
        u32 (*allocate)(void *, void **, u32, void **) = dlsym(library, "CSBLIT_Malloc_DMA_Buffer");
        int (*release)(void *, void *) = dlsym(library, "CSBLIT_Free_DMA_Buffer");
        int *mem_fd = dlsym(library, "mem_fd");
        if (!allocate || !release || !mem_fd) finish(11);
        mem_fd[0] = 9; mem_fd[1] = 4096;
        for (u32 i = 0; i < 6; i++) {
          for (u32 c = 0; c < 2; c++) {
            for (scenario = 0; scenario < 3; scenario++) {
                void *user = (void *)0, *descriptor = (void *)0;
                for (u32 k = 0; k < 10; k++) handle[k] = 0;
                handle[0] = 'B'; handle[1] = 67;
                requested = sizes[i]; allocated = 4096;
                while (allocated < requested) allocated *= 2;
                cookie = c ? 0xdeadbeef : 0;
                invalid = alloc_calls = free_calls = map_calls = unmap_calls = mapped_fd = 0;
                last_descriptor = (void *)0; *__errno_location() = 0;
                record.global = global; record.cycle = cycle; record.size = requested;
                record.cookie = cookie; record.scenario = scenario;
                record.returned = allocate(handle, &user, requested, &descriptor);
                record.descriptor = descriptor != (void *)0;
                record.free_result = 0;
                if (descriptor) {
                    if (user != memory || !record.returned) invalid++;
                    record.free_result = release(handle, descriptor);
                } else if (scenario == 2 && requested && last_descriptor) {
                    /* The SDK's mmap-error path frees kernel storage but
                     * leaves its small heap descriptor. Reclaim that fixture
                     * after the call without changing the library itself.
                     */
                    free(last_descriptor);
                }
                record.saved_errno = *__errno_location();
                record.allocations = alloc_calls; record.frees = free_calls;
                record.maps = map_calls; record.unmaps = unmap_calls;
                record.fd = mapped_fd; record.invalid = invalid;
                output();
            }
          }
        }
        if (dlclose(library)) finish(12);
      }
    }
    finish(0);
}
