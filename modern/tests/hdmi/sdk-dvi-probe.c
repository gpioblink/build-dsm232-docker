/* The real SDK still owns its helpers/state. Only physical I/O/reset/CEC and
 * elapsed delays are capture peers, present before initial or late SDK load.
 */
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-dvi.h"
struct cnc_hdmi_dvi_ops dvi_peer;
unsigned char (*dvi_read_peer)(unsigned char,unsigned char);
unsigned char hlReadByte_8BA(unsigned char slave,unsigned char reg) {return dvi_read_peer(slave,reg);}
unsigned char hlWriteByte_8BA(unsigned char slave,unsigned char reg,unsigned char value) {return dvi_peer.write_byte(slave,reg,value);}
unsigned char HDMI_I2C_SeqRead(unsigned char slave,unsigned char reg,unsigned char *data,unsigned int count)
{
    for(unsigned int i=0;i<count;i++)data[i]=dvi_read_peer(slave,reg+i);
    return 0;
}
unsigned char HDMI_I2C_SeqWrite(unsigned char slave,unsigned char reg,unsigned char *data,unsigned int count)
{
    for(unsigned int i=0;i<count;i++)dvi_peer.write_byte(slave,reg+i,data[i]);
    return 0;
}
void siiTXHardwareReset(void) {dvi_peer.reset();}
int usleep(unsigned int usecs) {return dvi_peer.sleep_us(usecs);}
int CECIsSupported(void) {return 0;}
int printf(const char *format,...) {return 0;}
int puts(const char *text) {return 0;}
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern int dlclose(void *);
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
#ifndef DVI_LATE
extern unsigned int sdk_dvi_case(unsigned int,unsigned int,unsigned int[13],unsigned char[32],unsigned char[512]);
#endif
void _start(void)
{
    for(unsigned int global=0;global<2;global++) {
      for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef DVI_LATE
        void *library=dlopen("/sdk-dvi-caller.so",2|(global?0x100:0));
        if(!library)finish(21);
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *,unsigned char *)=dlsym(library,"sdk_dvi_case");
        if(!run || (!global && (dlsym(0,"siiTX") || dlsym(0,"DownStreamAuthState"))))finish(22);
#else
        unsigned int (*run)(unsigned int,unsigned int,unsigned int *,unsigned char *,unsigned char *)=sdk_dvi_case;
#endif
        for(unsigned int outer=0;outer<2;outer++) {
          for(unsigned int id=0;id<42;id++) {
#ifdef DVI_CONTROL
            if(id>=31 && id<=34)continue;
#endif
            if(outer && id!=0 && id!=10 && id!=19 && id!=29 && id!=30)continue;
            unsigned int record[13];unsigned char state[32],regs[512];
            if(run(id,outer,record,state,regs))finish(23);
            output(record,sizeof(record));output(state,sizeof(state));output(regs,sizeof(regs));
          }
        }
#ifdef DVI_LATE
        if(dlclose(library))finish(24);
#endif
      }
    }
    finish(0);
}
