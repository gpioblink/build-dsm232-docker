/* The actual old loader owns all allocations. Delay/logging are capture peers. */
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern int dlclose(void *);
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
struct cnc_hdmi_ddc_io edid_peer_io;
unsigned short (*edid_get_pa)(void);
void (*edid_set_pa)(unsigned short);
void (*edid_unexpected_init)(void);
unsigned char hlReadByte_8BA(unsigned char s,unsigned char r) {return edid_peer_io.read_byte(s,r);}
unsigned char hlWriteByte_8BA(unsigned char s,unsigned char r,unsigned char v) {return edid_peer_io.write_byte(s,r,v);}
void siiReadBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p) {edid_peer_io.read_block(s,r,n,p);}
void siiWriteBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p) {edid_peer_io.write_block(s,r,n,p);}
void siiTXSendCP_Packet(unsigned char on) {edid_peer_io.send_cp(on);}
void siiTXSetEncryption(unsigned char on) {edid_peer_io.encryption(on);}
unsigned short SI_CecGetDevicePA(void) {return edid_get_pa();}
void SI_CecSetDevicePA(unsigned short value) {edid_set_pa(value);}
void siiTXInterruptHandler(void) {}
void HotPlugInOrOut(void) {}
int CECIsSupported(void) {return 0;}
void siiTX_HDMI_Init(void) {edid_unexpected_init();}
int usleep(unsigned int usecs) {return 0;}
int printf(const char *format,...) {return 0;}
int puts(const char *text) {return 0;}
static void finish(unsigned int status) __attribute__((noreturn));
static void finish(unsigned int status)
{
    register unsigned int r0 __asm__("r0")=status;
    register unsigned int r7 __asm__("r7")=1;
    __asm__ volatile("svc 0"::"r"(r0),"r"(r7):"memory");__builtin_unreachable();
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
#ifndef EDID_LATE
extern unsigned int sdk_edid_case(unsigned int,unsigned int,unsigned int[17],unsigned char[16]);
#endif
void _start(void)
{
    for(unsigned int global=0;global<2;global++) {
      for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef EDID_LATE
        void *library=dlopen("/sdk-edid-caller.so",2|(global?0x100:0));
        if(!library)finish(21);
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_edid_case");
        if(!run || (!global && (dlsym(0,"EDID_Raw_Data") || dlsym(0,"siiTX"))))finish(22);
#else
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *)=sdk_edid_case;
#endif
        for(unsigned int task=0;task<2;task++) {
          for(unsigned int id=0;id<18;id++) {
#ifdef EDID_BEFORE
            if(task || id>8)continue;
#endif
            if(task && id!=1 && id!=2 && id!=4)continue;
            unsigned int record[17];unsigned char state[16];
            if(run(id,task,record,state))finish(23);
            output(&task,sizeof(task));output(record,sizeof(record));output(state,sizeof(state));
          }
        }
#ifdef EDID_LATE
        if(dlclose(library))finish(24);
#endif
      }
    }
    finish(0);
}
