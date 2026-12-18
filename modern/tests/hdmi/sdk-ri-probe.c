/* Only hardware I/O and elapsed-time thunks; no authentication substitution. */
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
struct cnc_hdmi_ddc_io ri_io;
void (*ri_clock_peer)(int);
void hdmi_ena_tmds_clock(int on){ri_clock_peer(on);}
unsigned char hlReadByte_8BA(unsigned char s,unsigned char r){return ri_io.read_byte(s,r);}
unsigned char hlWriteByte_8BA(unsigned char s,unsigned char r,unsigned char v){return ri_io.write_byte(s,r,v);}
void siiReadBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p){ri_io.read_block(s,r,n,p);}
void siiWriteBlockHDMI(unsigned char s,unsigned char r,unsigned char n,unsigned char *p){ri_io.write_block(s,r,n,p);}
unsigned char HDMI_I2C_SeqRead(unsigned char s,unsigned char r,unsigned char *p,unsigned int n)
{for(unsigned int i=0;i<n;i++)p[i]=ri_io.read_byte(s,r+i);return 0;}
unsigned char HDMI_I2C_SeqWrite(unsigned char s,unsigned char r,unsigned char *p,unsigned int n)
{for(unsigned int i=0;i<n;i++)ri_io.write_byte(s,r+i,p[i]);return 0;}
static void finish(unsigned int status) __attribute__((noreturn));
int ri_time_seconds=1000,ri_time_usecs,ri_time_error;
int gettimeofday(long *value,void *zone)
{
    if(zone)finish(25); /* The rewritten post-Ri loop must leave r6 == 0. */
    value[0]=ri_time_seconds;value[1]=ri_time_usecs;return ri_time_error;
}
int usleep(unsigned int us){return ri_io.sleep_us(us);}
int CECIsSupported(void){return 0;}
int printf(const char *f,...){return 0;}
int puts(const char *s){return 0;}
extern void *mmap(void *,unsigned int,int,int,int,long);
extern int mprotect(void *,unsigned int,int);
static unsigned char *ri_guard;
unsigned char *ri_guarded_buffer(unsigned int length)
{
    if(!ri_guard) {
        ri_guard=mmap(0,8192,3,0x22,-1,0);
        if(ri_guard==(void *)-1 || mprotect(ri_guard+4096,4096,0))finish(26);
    }
    if(length>255 || mprotect(ri_guard,4096,3))finish(27);
    return ri_guard+4096-length;
}
void ri_read_only(void) {if(mprotect(ri_guard,4096,1))finish(28);}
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
static void output(const void *p,unsigned int size)
{
    register unsigned int r0 __asm__("r0")=1;
    register const void *r1 __asm__("r1")=p;
    register unsigned int r2 __asm__("r2")=size;
    register unsigned int r7 __asm__("r7")=4;
    __asm__ volatile("svc 0":"+r"(r0):"r"(r1),"r"(r2),"r"(r7):"memory","cc");
    if(r0!=size)finish(20);
}
#ifndef RI_LATE
extern void sdk_ri_warmup(void);
extern unsigned int sdk_ri_case(unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *);
#endif
extern unsigned int sdk_ddc_auth_case(unsigned int,unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *);
extern unsigned int sdk_ddc_write_case(unsigned int,unsigned int *);
#ifndef RI_IO_ONLY
void _start(void)
{
    for(unsigned int global=0;global<2;global++)for(unsigned int cycle=0;cycle<2;cycle++) {
#ifdef RI_LATE
        void *library=dlopen("/sdk-ri-caller.so",2|(global?0x100:0));
        if(!library)finish(21);
        void (*warmup)(void)=dlsym(library,"sdk_ri_warmup");
        unsigned int (*run)(unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_ri_case");
        if(!warmup || !run || (!global && dlsym(0,"siiTX")))finish(22);
#else
        void (*warmup)(void)=sdk_ri_warmup;
        unsigned int (*run)(unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *)=sdk_ri_case;
#endif
#ifdef DDC_AUTH_FAULTS
#ifdef RI_LATE
        unsigned int (*fault)(unsigned int,unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *)=dlsym(library,"sdk_ddc_auth_case");
        if(!fault)finish(29);
#else
        unsigned int (*fault)(unsigned int,unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *)=sdk_ddc_auth_case;
#endif
        warmup();
        for(unsigned int task=0;task<3;task++)for(unsigned int hdmi=0;hdmi<2;hdmi++)
            for(unsigned int stage=1;stage<=(task==2?1:7);stage++)for(unsigned int kind=0;kind<4;kind++) {
                static const unsigned int status[4]={0x20,0x40,8,0x10};
                unsigned int record[21];unsigned char regs[512];
                if(fault(stage,status[kind],hdmi,task,record,regs))finish(30);
                output(record,sizeof(record));output(regs,sizeof(regs));
            }
#elif defined(DDC_WRITE_CASES)
#ifdef RI_LATE
        unsigned int (*write_case)(unsigned int,unsigned int *)=dlsym(library,"sdk_ddc_write_case");
        if(!write_case)finish(31);
#else
        unsigned int (*write_case)(unsigned int,unsigned int *)=sdk_ddc_write_case;
#endif
        for(unsigned int id=0;id<21;id++) {
#ifdef WRITE_CONTROL
            if(id==14 || id==15)continue;
#endif
            unsigned int record[14];if(write_case(id,record))finish(32);output(record,sizeof(record));
        }
#else
        warmup();
        for(unsigned int task=0;task<2;task++)for(unsigned int hdmi=0;hdmi<2;hdmi++)for(unsigned int id=0;id<13;id++) {
            unsigned int record[17];unsigned char regs[512];
            if(run(id,hdmi,task,record,regs))finish(23);
            output(record,sizeof(record));output(regs,sizeof(regs));
        }
#endif
#ifdef RI_LATE
        if(dlclose(library))finish(24);
#endif
    }
    finish(0);
}
#endif
