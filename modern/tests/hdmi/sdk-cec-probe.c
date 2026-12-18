/* Original SDK glibc loader and ARM parser binding. Only physical CEC access
 * and diagnostic printing are capture peers; EDID memory ends at PROT_NONE.
 */
extern void *mmap(void *, unsigned int, int, int, int, long);
extern int mprotect(void *, unsigned int, int);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int dlclose(void *);
int printf(const char *format, ...) {return 0;}
int puts(const char *text) {return 0;}
static void finish(unsigned int status) __attribute__((noreturn));
static void finish(unsigned int status)
{
    register unsigned int r0 __asm__("r0") = status;
    register unsigned int r7 __asm__("r7") = 1;
    __asm__ volatile("svc 0" : : "r"(r0), "r"(r7) : "memory");
    __builtin_unreachable();
}
unsigned char *cec_guarded_buffer(void)
{
    static unsigned char *buffer;
    if (!buffer) {
        unsigned char *area = mmap(0, 8192, 3, 0x22, -1, 0);
        if (area == (void *)-1 || mprotect(area+4096, 4096, 0)) finish(20);
        buffer = area+4096-128;
    }
    return buffer;
}
static void output(const void *data, unsigned int size)
{
    register unsigned int r0 __asm__("r0") = 1;
    register const void *r1 __asm__("r1") = data;
    register unsigned int r2 __asm__("r2") = size;
    register unsigned int r7 __asm__("r7") = 4;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    if (r0 != size) finish(21);
}
#ifndef CEC_LATE
extern unsigned int sdk_cec_case(unsigned int, unsigned int[7]);
#endif
void _start(void)
{
    for (unsigned int scope = 0; scope < 2; scope++) {
      for (unsigned int cycle = 0; cycle < 2; cycle++) {
#ifdef CEC_LATE
        void *library = dlopen("/sdk-cec-caller.so", 2 | (scope ? 0x100 : 0));
        if (!library) finish(22);
        unsigned int (*run)(unsigned int, unsigned int *) = dlsym(library, "sdk_cec_case");
        if (!run || (!scope && (dlsym(0, "EDID_Data") ||
            dlsym(0, "SI_CecGetDevicePA") || dlsym(0, "SI_CecSetDevicePA")))) finish(23);
#else
        unsigned int (*run)(unsigned int, unsigned int *) = sdk_cec_case;
#endif
        for (unsigned int id = 0; id < CEC_COUNT; id++) {
            unsigned int record[7];
            if (run(id, record)) finish(24);
            output(record, sizeof(record));
        }
#ifdef CEC_LATE
        if (dlclose(library)) finish(25);
#endif
      }
    }
    finish(0);
}
