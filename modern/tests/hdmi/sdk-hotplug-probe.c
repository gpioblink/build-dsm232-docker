/* Global I/O thunks remain visible to an SDK loaded in a local scope. */
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
struct cnc_hdmi_ddc_io plug_io;
void (*plug_reset_peer)(void);
void (*plug_clock_peer)(int);
unsigned short (*plug_get_peer)(void);
void (*plug_set_peer)(unsigned short);
unsigned char hlReadByte_8BA(unsigned char s, unsigned char r) { return plug_io.read_byte(s,r); }
unsigned char hlWriteByte_8BA(unsigned char s, unsigned char r, unsigned char v) { return plug_io.write_byte(s,r,v); }
void siiReadBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p) { plug_io.read_block(s,r,n,p); }
void siiWriteBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p) { plug_io.write_block(s,r,n,p); }
unsigned char HDMI_I2C_SeqRead(unsigned char s,unsigned char r,unsigned char *p,unsigned int n)
{ for(unsigned int i=0;i<n;i++)p[i]=plug_io.read_byte(s,r+i); return 0; }
unsigned char HDMI_I2C_SeqWrite(unsigned char s,unsigned char r,unsigned char *p,unsigned int n)
{ for(unsigned int i=0;i<n;i++)plug_io.write_byte(s,r+i,p[i]); return 0; }
void siiTXHardwareReset(void) { plug_reset_peer(); }
void hdmi_ena_tmds_clock(int enabled) { plug_clock_peer(enabled); }
unsigned short SI_CecGetDevicePA(void) { return plug_get_peer(); }
void SI_CecSetDevicePA(unsigned short value) { plug_set_peer(value); }
int CECIsSupported(void) { return 0; }
int usleep(unsigned int usecs) { return plug_io.sleep_us(usecs); }
int printf(const char *format,...) { return 0; }
int puts(const char *text) { return 0; }
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern int dlclose(void *);
static void finish(unsigned int status) __attribute__((noreturn));
static void finish(unsigned int status)
{
    register unsigned int r0 __asm__("r0")=status;
    register unsigned int r7 __asm__("r7")=1;
    __asm__ volatile("svc 0"::"r"(r0),"r"(r7):"memory"); __builtin_unreachable();
}
static void output(const void *data,unsigned int size)
{
    register unsigned int r0 __asm__("r0")=1;
    register const void *r1 __asm__("r1")=data;
    register unsigned int r2 __asm__("r2")=size;
    register unsigned int r7 __asm__("r7")=4;
    __asm__ volatile("svc 0":"+r"(r0):"r"(r1),"r"(r2),"r"(r7):"memory","cc");
    if(r0!=size)finish(20);
}
#ifndef PLUG_LATE
extern unsigned int sdk_hotplug_begin(unsigned int);
extern unsigned int sdk_hotplug_step(unsigned int,unsigned int[19],unsigned char[16]);
extern void sdk_hotplug_end(void);
#endif
void _start(void)
{
    for(unsigned int global=0;global<2;global++)for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef PLUG_LATE
        void *library=dlopen("/sdk-hotplug-caller.so",2|(global?0x100:0));
        if(!library)finish(21);
        unsigned int (*begin)(unsigned int)=dlsym(library,"sdk_hotplug_begin");
        unsigned int (*step)(unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_hotplug_step");
        void (*end)(void)=dlsym(library,"sdk_hotplug_end");
        if(!begin || !step || !end || (!global && dlsym(0,"siiTX")))finish(22);
#else
        unsigned int (*begin)(unsigned int)=sdk_hotplug_begin;
        unsigned int (*step)(unsigned int,unsigned int *,unsigned char *)=sdk_hotplug_step;
        void (*end)(void)=sdk_hotplug_end;
#endif
        for(unsigned int scenario=0;scenario<4;scenario++) {
            if(begin(scenario))finish(23);
            for(unsigned int id=0;id<7;id++) {
                unsigned int record[19];unsigned char state[16];
                if(step(id,record,state))finish(24);
                output(&scenario,sizeof(scenario));output(record,sizeof(record));output(state,sizeof(state));
            }
            end();
        }
#ifdef PLUG_LATE
        if(dlclose(library))finish(25);
#endif
    }
    finish(0);
}
