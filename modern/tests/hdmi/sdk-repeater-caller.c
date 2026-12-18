/* Begin with actual part-one authentication, retaining its live registers/M0
 * and private SDK timestamp; hand the receiver peer over to a repeater stream.
 */
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "sha-model.h"
#include "repeater-vectors.h"
extern struct cnc_hdmi_ddc_io ri_io;
extern int ri_time_seconds,ri_time_usecs,ri_time_error;
extern unsigned char EDID_ERROR,MX_TX[8];
extern unsigned int sdk_ri_case(unsigned int,unsigned int,unsigned int,unsigned int *,unsigned char *);
extern void sdk_ri_resume_repeater(unsigned int,unsigned char *);
extern unsigned char *ri_guarded_buffer(unsigned int);
extern int getHDCP1xDownstreamInfo(unsigned char *);
static int repeater_setup(unsigned int mode,unsigned int count,unsigned int repeater)
{
    unsigned int record[17];unsigned char regs[512];
    ri_time_seconds=1000;ri_time_usecs=ri_time_error=0;
    sdk_ri_case(repeater?12:0,mode,0,record,regs);
    if(record[3]!=(repeater?10:9))return 1;
    sha_begin(count+mode*(CNC_SHA_VECTORS/2));
    for(unsigned int i=0;i<512;i++)((unsigned char *)sha_peer.regs)[i]=regs[i];
    /* The part-one peer supplies HPD as read-only status, not writable
     * register storage. Preserve the connected pin in the stream peer. */
    sha_peer.regs[0][9]=2;
    for(unsigned int i=0;i<8;i++)sha_peer.mx[i]=MX_TX[i];
    for(unsigned int i=0;i<20;i++)sha_peer.v[i]=repeater_expected[count][i];
    /* Public task configuration and live part-one registers are separate. */
    siiTX.siiTXOutputState=mode?6:7;siiTX.siiTXOutputMode=mode?2:1;
    siiTX.siiTXHDCPEnable=1;siiTX.is_first_time=0;
    sha_peer.caps=repeater?0x60:0;
    ri_io.read_byte=sha_read;ri_io.write_byte=sha_write;
    ri_io.read_block=sha_read_block;ri_io.write_block=sha_write_block;ri_io.sleep_us=sha_pause;
    return 0;
}
static void repeater_record(unsigned int kind,unsigned int id,unsigned int entry,int result,
    unsigned int record[20],unsigned char regs[512])
{
    record[0]=kind;record[1]=id;record[2]=entry;record[3]=result;
    record[4]=DownStreamAuthState;record[5]=EDID_ERROR;
    record[6]=sha_peer.regs[0][0xf]&1;record[7]=sha_peer.regs[0][0x75]&4;
    record[8]=AssertedDSAuthPart2;record[9]=TimeOutForDSAuthPart2;
    record[10]=sha_peer.transfers;record[11]=sha_peer.reads;record[12]=sha_peer.empty_reads;
    record[13]=sha_peer.invalid;record[14]=sha_peer.waits;record[15]=sha_peer.usecs;
    record[16]=sha_peer.trace;record[17]=sha_peer.position;record[18]=sha_peer.remaining;record[19]=0;
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)sha_peer.regs)[i];
}
unsigned int sdk_repeater_task(unsigned int id,unsigned int record[20],unsigned char regs[512])
{
    const int *v=repeater_tasks[id];
    if(repeater_setup(v[0],v[1],1))return 1;
    if(v[11]) {
        ri_time_seconds=1000+v[11]/1000;ri_time_usecs=(v[11]%1000)*1000;
        sdk_ri_resume_repeater(v[0],(unsigned char *)sha_peer.regs);
        if(DownStreamAuthState!=REPEATER_AUTH_REQ)return 2;
        sha_peer.regs[0][9]=2;
        ri_io.read_byte=sha_read;ri_io.write_byte=sha_write;
        ri_io.read_block=sha_read_block;ri_io.write_block=sha_write_block;ri_io.sleep_us=sha_pause;
    }
    sha_peer.caps=v[2]?0x60:0x40;sha_peer.bstatus[0]|=v[3];sha_peer.bstatus[1]|=v[4];
    sha_peer.override_reg=v[6];sha_peer.override_occurrence=1;
    sha_peer.override_status=v[7];sha_peer.override_starve=v[8];
    int milliseconds=v[5]+v[11],seconds=milliseconds/1000,remainder=milliseconds%1000;
    if(remainder<0){seconds--;remainder+=1000;}
    ri_time_seconds=1000+seconds;ri_time_usecs=remainder*1000;ri_time_error=v[9];
    AssertedDSAuthPart2=v[10];
    siiTXTaskHandler();
    repeater_record(0,id,0,DownStreamAuthState,record,regs);return 0;
}
unsigned int sdk_repeater_info(unsigned int id,unsigned int entry,unsigned int record[20],unsigned char regs[512],unsigned char output[164])
{
    const int *v=repeater_info[id];
    if(repeater_setup(v[0],v[1],v[2]))return 1;
    if(v[2]){siiTXTaskHandler();if(DownStreamAuthState!=9)return 2;}
    DownStreamAuthState=v[3];
    sha_peer.bstatus[0]|=v[4]&0x80;sha_peer.bstatus[1]|=(v[4]>>8)&8;
    sha_peer.override_reg=v[5];sha_peer.override_occurrence=sha_peer.occurrence[v[5]]+1;
    sha_peer.override_status=v[6];sha_peer.override_starve=v[7];
    unsigned char *data=ri_guarded_buffer(164);
    for(unsigned int i=0;i<164;i++)data[i]=0xa5;
    data[-1]=0x5a;
    int result=entry?getHDCP1xDownstreamInfo(v[8]?0:data):si_hdmi_tx_hdcp_get_downstream_info(v[8]?0:data);
    repeater_record(1,id,entry,result,record,regs);
    record[19]=data[-1]!=0x5a;
    for(unsigned int i=0;i<164;i++)output[i]=data[i];
    return 0;
}
