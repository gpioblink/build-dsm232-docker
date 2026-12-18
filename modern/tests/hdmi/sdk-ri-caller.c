/* Full real SDK authentication, including its original key exchange and
 * comparator. All physical access and elapsed waits are explicit peers.
 */
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "ri-model.h"
extern struct cnc_hdmi_ddc_io ri_io;
extern void (*ri_clock_peer)(int);
extern unsigned char EDID_ERROR;
extern int HDMIEnableHDCP(int);
extern void HDCPHandler(void);
static void ri_setup(unsigned int id,unsigned int hdmi)
{
    ri_begin(id,hdmi);
    ri_io.read_byte=ri_read;ri_io.write_byte=ri_write;
    ri_io.read_block=ri_read_block;ri_io.write_block=ri_write_block;ri_io.sleep_us=ri_pause;
    ri_clock_peer=ri_clock;
    siiTXInitParameter();ChangeInitVideoMode(11);
    siiTX.siiTXOutputState=hdmi?6:7;siiTX.siiTXOutputMode=hdmi?2:1;
    siiTX.siiTXHDCPEnable=1;siiTX.is_first_time=0;
    DownStreamAuthState=6;EDID_ERROR=0;AssertedDSAuthPart2=0;TimeOutForDSAuthPart2=0;
    HDMIEnableHDCP(1);
}
void sdk_ri_warmup(void)
{
    /* Establish the SDK's private authentication/mute bookkeeping through
     * a genuine successful modeled exchange, without writing private BSS.
     */
    ri_setup(0,1);siiTXHDCP_AuthenticationPart1();
}
void sdk_ri_resume_repeater(unsigned int hdmi,unsigned char regs[512])
{
    ri_begin(12,hdmi);
    for(unsigned int i=0;i<512;i++)((unsigned char *)ri.regs)[i]=regs[i];
    ri_io.read_byte=ri_read;ri_io.write_byte=ri_write;
    ri_io.read_block=ri_read_block;ri_io.write_block=ri_write_block;ri_io.sleep_us=ri_pause;ri_clock_peer=ri_clock;
    DownStreamAuthState=REQ_AUTHENTICATION;
    /* Keep the live asserted flag and timestamp from the previous exchange. */
    siiTXHDCP_AuthenticationPart1();
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)ri.regs)[i];
}
unsigned int sdk_ri_case(unsigned int id,unsigned int hdmi,unsigned int task,unsigned int record[17],unsigned char regs[512])
{
    ri_setup(id,hdmi);
    if(task)siiTXTaskHandler();else siiTXHDCP_AuthenticationPart1();
    record[0]=id;record[1]=hdmi;record[2]=task;record[3]=DownStreamAuthState;
    record[4]=ri.polls;record[5]=ri.waits;record[6]=ri.escape;record[7]=ri.regs[0][0xf]&1;
    record[8]=ri.regs[0][0x75]&4;record[9]=ri.commands;record[10]=ri.writes;
    record[11]=ri.invalid;record[12]=ri.trace;record[13]=ri.sleeps;record[14]=ri.usecs;record[15]=ri.generation_delays;record[16]=AssertedDSAuthPart2;
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)ri.regs)[i];
    return 0;
}

unsigned int sdk_ddc_auth_case(unsigned int stage,unsigned int status,unsigned int hdmi,unsigned int task,unsigned int record[21],unsigned char regs[512])
{
    ri_setup(0,hdmi);ri.fault_stage=stage;ri.fault_status=status;
    if(task==2) {
        ri.phase=2;ri.regs[0][0xf]=1;ri.regs[0][0x75]=4;
        DownStreamAuthState=9;HDCPHandler();
    } else if(task)siiTXTaskHandler();else siiTXHDCP_AuthenticationPart1();
    record[0]=stage;record[1]=status;record[2]=hdmi;record[3]=task;
    record[4]=DownStreamAuthState;record[5]=ri.regs[0][0xf]&1;record[6]=ri.regs[0][0x75]&4;
    record[7]=ri.transfers;record[8]=ri.commands;record[9]=ri.writes;record[10]=EDID_ERROR;
    record[11]=ri.encrypted_after_error;record[12]=ri.phase;record[13]=ri.invalid;
    record[14]=ri.trace;record[15]=ri.sleeps;record[16]=ri.usecs;
    record[17]=ri.polls;record[18]=ri.waits;record[19]=ri.escape;record[20]=AssertedDSAuthPart2;
    for(unsigned int i=0;i<512;i++)regs[i]=((unsigned char *)ri.regs)[i];
    return 0;
}
extern unsigned char *ri_guarded_buffer(unsigned int);
extern void ri_read_only(void);
unsigned int sdk_ddc_write_case(unsigned int id,unsigned int record[14])
{
    static const unsigned int lengths[21]={0,1,5,8,16,255,8,8,8,8,8,8,8,8,8,8,1,8,8,0,0};
    MDDCType command;unsigned int length=lengths[id];
    unsigned char *data=ri_guarded_buffer(length);unsigned char *bytes=(unsigned char *)&command;
    ri_setup(0,0);ri.write_profile=1;ri.profile=id;
    for(unsigned int i=0;i<sizeof(command);i++)bytes[i]=0xa5;
    command.SlaveAddr=0x74;command.Offset=0;command.RegAddr=0x18;command.NBytesLSB=length;
    command.NBytesMSB=id==13 || id==19;command.Dummy=0;command.Cmd=9;
    for(unsigned int i=0;i<length;i++)data[i]=0x50+i*7;
    data[-1]=0x5a;ri_read_only();
    command.PData=id==14 || id==20?0:data;EDID_ERROR=0xa5;
    BlockWrite_MDDC(id==15?0:&command);
    record[0]=id;record[1]=EDID_ERROR;record[2]=command.NBytesLSB;record[3]=command.NBytesMSB;
    record[4]=ri.position;record[5]=ri.transfers;record[6]=ri.status_reads;
    record[7]=ri.sleeps;record[8]=ri.usecs;record[9]=ri.trace;record[10]=ri.invalid+(data[-1]!=0x5a);
    record[11]=record[12]=2166136261U;
    for(unsigned int i=0;i<length;i++)record[11]=(record[11]^data[i])*16777619U;
    for(unsigned int i=0;i<7;i++)record[12]=(record[12]^bytes[i])*16777619U;
    record[13]=ri.regs[0][0xf]&1;return 0;
}
