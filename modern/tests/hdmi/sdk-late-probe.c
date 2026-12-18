/* The executable has no libcstvout dependency. Load a real SDK client after
 * preload relocation, exercise LOCAL/GLOBAL scopes, then unload and reopen.
 */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int dlclose(void *);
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
void _start(void)
{
    for (unsigned int global = 0; global < 2; global++) {
      for (unsigned int cycle = 0; cycle < 2; cycle++) {
        void *library = dlopen("/sdk-late-caller.so", 2 | (global ? 0x100 : 0));
        if (!library) finish(10);
        void (*convert)(unsigned int, unsigned char *) = dlsym(library, "late_mode");
        if (!convert) finish(11);
        void (*boot)(unsigned int, unsigned int, unsigned char *) = dlsym(library, "late_boot_mode");
        if (!boot) finish(16);
        unsigned int (*initial)(unsigned char *) = dlsym(library, "late_initial_state");
        if (!initial) finish(14);
        if (!global && dlsym(0, "siiTX")) finish(15);
        unsigned char cold_state[16];
        unsigned int first[] = {global, cycle, initial(cold_state)};
        output(first, sizeof(first)); output(cold_state, sizeof(cold_state));
        for (unsigned int mode = 0; mode < 31; mode++) {
            unsigned char state[16];
            unsigned int record[] = {global, cycle, mode};
            convert(mode, state);
            output(record, sizeof(record)); output(state, sizeof(state));
        }
        for (unsigned int mode = 0; mode < 31; mode++) {
          for (unsigned int first_time = 0; first_time < 2; first_time++) {
            unsigned char state[20];
            unsigned int record[] = {global, cycle, mode, first_time};
            boot(mode, first_time, state);
            output(record, sizeof(record)); output(state, sizeof(state));
          }
        }
        if (dlclose(library)) finish(12);
      }
    }
    finish(0);
}
