/* The original SDK performs video-path, DE and TMDS/PLL setup. PIC data
 * references keep its private BSS and public state at the same address.
 */
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-dvi.h"
#include "dvi-model.h"
extern struct cnc_hdmi_dvi_ops dvi_peer;
extern void *dlsym(void *,const char *);
typedef struct {const char *name;void *base;const char *symbol;void *address;} caller_info;
extern int dladdr(const void *,caller_info *);
static unsigned int dvi_input(void) {return siiTX.siiTXInputVideoType;}
unsigned int sdk_dvi_case(unsigned int id,unsigned int outer,unsigned int record[13],unsigned char state[32],unsigned char regs[512])
{
    dvi_begin(id);dvi_peer.reset=dvi_reset;dvi_peer.write_byte=dvi_write;
    /* read_byte is carried separately because the production DVI dispatcher
     * delegates to real SDK helpers, whose I/O calls reach the executable.
     */
    extern unsigned char (*dvi_read_peer)(unsigned char,unsigned char);
    dvi_read_peer=dvi_read;dvi_peer.sleep_us=dvi_pause;
    for(unsigned int i=0;i<16;i++)((unsigned char *)&siiTX)[i]=0xa5;
    siiTX.siiTXInputClockEdge=1;siiTX.siiTXInputColorDepth=0;siiTX.siiTXOutputColorDepth=0;
    siiTX.siiTXOutputMode=2;siiTX.siiTXOutputState=5;siiTX.siiTXDEMode=1;
    siiTX.siiTXHDCPEnable=0;siiTX.is_first_time=0;
    DownStreamAuthState=9;
    ChangeInitVideoMode(id<29?id+1:11);
    if(id==30)siiTX.siiTXInputVideoMode=90;
    if(id==31)siiTX.siiTXInputVideoMode=100;
    if(id==32)siiTX.siiTXInputVideoMode=255;
    if(id==33)siiTX.siiTXInputVideoType=7;
    if(id==34)siiTX.siiTXInputVideoType=255;
    if(id>=35)siiTX.siiTXInputVideoType=id-35;
    unsigned int mode=siiTX.siiTXInputVideoMode,input=siiTX.siiTXInputVideoType;
    caller_info provider;
    if(!dladdr((void *)siiTX_DVI_Init,&provider) || !provider.name)return 1;
    unsigned int patched=0;
    for(unsigned int i=0;provider.name[i];i++)if(provider.name[i]=='c' && provider.name[i+1]=='n' && provider.name[i+2]=='c')patched=1;
    for(unsigned int i=0;i<16;i++)state[i]=((unsigned char *)&siiTX)[i];
    if(outer)siiTX_HDMI_Init();else siiTX_DVI_Init();
    record[0]=id;record[1]=outer;record[2]=patched;record[3]=mode;record[4]=input;
    record[5]=dvi.observed_input;record[6]=DownStreamAuthState;record[7]=dvi.resets;
    record[8]=dvi.sleeps;record[9]=dvi.usecs;record[10]=dvi.invalid;record[11]=dvi.trace;record[12]=dvi.events;
    for(unsigned int i=0;i<16;i++)state[16+i]=((unsigned char *)&siiTX)[i];
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)dvi.registers)[i];
    dvi_read_peer=0;dvi_peer.reset=0;dvi_peer.sleep_us=0;return 0;
}
