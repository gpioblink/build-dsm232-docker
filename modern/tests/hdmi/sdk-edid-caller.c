/* Actual SDK state and worker calls; only sink/register/HPD/CEC peers differ. */
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../../overlay/drivers/celestial/hdmi/EDID.h"
#include "edid-vectors.h"
#include "../../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
extern unsigned char *EDID_Raw_Data,EDID_ERROR;
extern int EDID_Raw_Data_Length;
extern unsigned char EDID_Data[3];
extern const unsigned char *CSTVOUT_GetHDMIEdidRawData(unsigned int *);
extern void free(void *);
extern struct cnc_hdmi_ddc_io edid_peer_io;
extern unsigned short (*edid_get_pa)(void);
extern void (*edid_set_pa)(unsigned short);
extern void (*edid_unexpected_init)(void);
static struct {
    unsigned int id,segment,offset,requested,remaining,position,commands,bases;
    unsigned int premature,invalid,pa_writes;
    unsigned char header[5];
    unsigned char *previous;int previous_length;
    unsigned short physical;
} sink;
static void observation(void)
{
    if(EDID_Raw_Data!=sink.previous || EDID_Raw_Data_Length!=sink.previous_length)sink.premature++;
}
unsigned char edid_read_byte(unsigned char slave,unsigned char reg)
{
    observation();if(slave!=0x39)sink.invalid++;
    if(reg==9)return 2; /* Connected pin for the real task's unplug poll. */
    if(reg==0xee)return sink.segment;
    if(reg==0xf2)return sink.id==10 && sink.commands==2?0x20:0;
    if(reg==0xf5)return sink.remaining && !(sink.id==10 && sink.commands==2 && sink.position>=16);
    sink.invalid++;return 0;
}
unsigned char edid_write_byte(unsigned char slave,unsigned char reg,unsigned char value)
{
    observation();if(slave!=0x39)sink.invalid++;
    if(reg==0xee)sink.segment=value;
    else if(reg!=0xf3 && reg!=0xec)sink.invalid++;
    return 0;
}
void edid_write_block(unsigned char slave,unsigned char reg,unsigned char count,unsigned char *data)
{
    observation();if(slave!=0x39)sink.invalid++;
    if(reg==0xed && count==5) {
        for(unsigned int i=0;i<5;i++)sink.header[i]=data[i];
    } else if(reg==0xf3 && count==1) {
        if(sink.header[0]!=0xa0 || (data[0]!=2 && data[0]!=4))sink.invalid++;
        sink.offset=sink.header[1]*256+sink.header[2];
        sink.requested=sink.remaining=sink.header[3];sink.position=0;sink.commands++;
        if(!sink.offset && sink.requested==128)sink.bases++;
    } else sink.invalid++;
}
void edid_read_block(unsigned char slave,unsigned char reg,unsigned char count,unsigned char *data)
{
    unsigned char block[128];
    observation();if(slave!=0x39 || reg!=0xf4 || count!=1 || !sink.remaining)sink.invalid++;
    unsigned int offset=sink.offset+sink.position;
    edid_block(sink.id,offset/128,block);
    if(sink.id==11 && !sink.offset && sink.requested==128 && sink.bases>=2) {
        block[10]^=1;block[127]--;
    }
    data[0]=block[offset%128];sink.position++;if(sink.remaining)sink.remaining--;
}
unsigned short edid_get_address(void) {return sink.physical;}
void edid_set_address(unsigned short value) {sink.physical=value;sink.pa_writes++;}
void edid_send_cp(unsigned char on) {if(on!=1)sink.invalid++;}
void edid_encryption(unsigned char on) {if(on)sink.invalid++;}
static void edid_bad_init(void) {sink.invalid++;}
unsigned int sdk_edid_case(unsigned int id,unsigned int task,unsigned int record[17],unsigned char state[16])
{
    free(EDID_Raw_Data);EDID_Raw_Data=0;EDID_Raw_Data_Length=0;
    unsigned char *s=(unsigned char *)&sink;
    for(unsigned int i=0;i<sizeof(sink);i++)s[i]=0;
    sink.id=id;sink.physical=0xabcd;
    edid_peer_io.read_byte=edid_read_byte;edid_peer_io.write_byte=edid_write_byte;
    edid_peer_io.read_block=edid_read_block;edid_peer_io.write_block=edid_write_block;
    edid_peer_io.send_cp=edid_send_cp;edid_peer_io.encryption=edid_encryption;
    edid_get_pa=edid_get_address;edid_set_pa=edid_set_address;edid_unexpected_init=edid_bad_init;
    for(unsigned int i=0;i<16;i++)((unsigned char *)&siiTX)[i]=0xa5;
    for(unsigned int i=0;i<3;i++)EDID_Data[i]=0xa5;
    siiTX.siiTXInputVideoType=id==17?0:2;siiTX.siiTXOutputState=1;
    siiTX.siiTXHDCPEnable=0;siiTX.is_first_time=1;
    EDID_ERROR=0xa5;
    if(task)siiTXTaskHandler();else EDIDProcessing();
    unsigned int length=0;
    const unsigned char *raw=CSTVOUT_GetHDMIEdidRawData(&length);
    if(raw!=EDID_Raw_Data || length!=(unsigned int)EDID_Raw_Data_Length || (!length && raw))sink.invalid++;
    record[0]=id;record[1]=siiTX.siiTXOutputState;record[2]=siiTX.siiTXOutputVideoType;
    record[3]=siiTX.siiTXOutputColorDepth;record[4]=EDID_ERROR;record[5]=length;
    record[6]=EDID_Data[2];record[7]=EDID_Data[0];record[8]=EDID_Data[1];
    record[9]=sink.physical;record[10]=sink.pa_writes;record[11]=sink.premature;
    record[12]=sink.invalid;record[13]=sink.segment;record[14]=sink.commands;record[15]=sink.bases;
    record[16]=2166136261U;
    for(unsigned int i=0;i<length;i++)record[16]=(record[16]^raw[i])*16777619U;
    for(unsigned int i=0;i<16;i++)state[i]=((unsigned char *)&siiTX)[i];
    free(EDID_Raw_Data);EDID_Raw_Data=0;EDID_Raw_Data_Length=0;
    edid_get_pa=0;edid_set_pa=0;edid_unexpected_init=0;
    return 0;
}
