/* Execute the genuine SDK SHA/task callers and their register helpers. */
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "sha-model.h"
extern struct cnc_hdmi_ddc_io ri_io;
extern unsigned char EDID_ERROR,MX_TX[8],KSV_BUF[155];
static void sha_setup(unsigned int id)
{
    sha_begin(id);
    ri_io.read_byte=sha_read;ri_io.write_byte=sha_write;
    ri_io.read_block=sha_read_block;ri_io.write_block=sha_write_block;ri_io.sleep_us=sha_pause;
    siiTXInitParameter();ChangeInitVideoMode(11);
    siiTX.siiTXOutputState=sha_vectors[id][9]?6:7;siiTX.siiTXOutputMode=sha_vectors[id][9]?2:1;
    siiTX.siiTXHDCPEnable=1;siiTX.is_first_time=0;
    DownStreamAuthState=REQ_SHA_CALC;EDID_ERROR=0;AssertedDSAuthPart2=0;TimeOutForDSAuthPart2=0;
    for(unsigned int i=0;i<8;i++)MX_TX[i]=sha_peer.mx[i];
}
unsigned int sdk_sha_case(unsigned int id,unsigned int task,unsigned int record[19],unsigned char regs[512])
{
    sha_setup(id);
    unsigned int result;
    if(task){siiTXTaskHandler();result=DownStreamAuthState;}else result=SHAHandler();
    record[0]=id;record[1]=task;record[2]=result;record[3]=EDID_ERROR;
    record[4]=sha_peer.regs[0][0xf]&1;record[5]=sha_peer.regs[0][0x75]&4;
    record[6]=sha_peer.transfers;record[7]=sha_peer.reads;record[8]=sha_peer.empty_reads;
    record[9]=sha_peer.invalid;record[10]=sha_peer.waits;record[11]=sha_peer.usecs;
    record[12]=sha_peer.trace;record[13]=sha_peer.position;record[14]=sha_peer.remaining;
    record[15]=sha_peer.status_reads;record[16]=sha_peer.aborts;
    record[17]=record[18]=2166136261U;
    for(unsigned int i=0;i<155;i++)record[17]=(record[17]^KSV_BUF[i])*16777619U;
    for(unsigned int i=0;i<8;i++)record[18]=(record[18]^MX_TX[i])*16777619U;
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)sha_peer.regs)[i];
    return 0;
}
