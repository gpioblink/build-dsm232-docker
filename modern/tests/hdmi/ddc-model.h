/* Explicit transmitter FIFO/status/packet peer, shared by native and SDK
 * instruction probes. No real DDC, sink, firmware or timing is simulated as
 * proof of hardware. All waits are capture callbacks in these fixtures.
 */
#define CNC_DDC_VECTOR_COUNT 22
#ifndef CNC_DDC_PAUSE_US
#define CNC_DDC_PAUSE_US 1200
#endif
struct ddc_model {
    unsigned int id, requested, reads, fifo, statuses, delays, usecs;
    unsigned int writes, cp, encryption, invalid, trace;
};
static struct ddc_model ddc;
static void ddc_trace(unsigned int value) {ddc.trace = (ddc.trace ^ value) * 16777619U;}
static unsigned int ddc_length(unsigned int id)
{
    static const unsigned int lengths[CNC_DDC_VECTOR_COUNT] = {
        0,1,8,128,253,255,4,4,4,4,4,4,4,4,4,4,4,4,4,4,0,0};
    return lengths[id];
}
static void ddc_begin(unsigned int id)
{
    unsigned char *p = (unsigned char *)&ddc;
    for (unsigned int i=0;i<sizeof(ddc);i++) p[i]=0;
    ddc.id=id;ddc.requested=ddc_length(id);ddc.trace=2166136261U;
}
static void ddc_check(unsigned int condition) {if(!condition) ddc.invalid++;}
unsigned char hlReadByte_8BA(unsigned char slave, unsigned char reg)
{
    unsigned char value=0;
    ddc_check(slave==0x39);
    if(reg==0xee) value=ddc.id==17?2:0;
    else if(reg==0xf5) {
        ddc.fifo++;
        value=1;
        if((ddc.id==6 && ddc.fifo<=2) || ddc.id==7 || ddc.id==18 ||
           (ddc.id==8 && ddc.reads>=2)) value=0;
    } else if(reg==0xf2) {
        ddc.statuses++;
        if(ddc.id==9 || ddc.id==19)value=0x20;
        if(ddc.id==10)value=0x40;
        if(ddc.id==11)value=8;
        if(ddc.id==12 || (ddc.id==13 && ddc.statuses<=2))value=0x10;
        if(ddc.id==14)value=0x60;
    } else ddc.invalid++;
    ddc_trace(1);ddc_trace(reg);ddc_trace(value);
    return value;
}
unsigned char hlWriteByte_8BA(unsigned char slave,unsigned char reg,unsigned char value)
{
    ddc_check(slave==0x39 && (reg==0xec || reg==0xf3));
    ddc.writes++;ddc_trace(2);ddc_trace(reg);ddc_trace(value);
    return 0;
}
void siiReadBlockHDMI(unsigned char slave,unsigned char reg,unsigned char count,unsigned char *data)
{
    ddc_check(slave==0x39 && reg==0xf4 && count==1);
    data[0]=0x30+ddc.reads*7;ddc.reads++;
    ddc_trace(3);ddc_trace(data[0]);
}
void siiWriteBlockHDMI(unsigned char slave,unsigned char reg,unsigned char count,unsigned char *data)
{
    ddc_check(slave==0x39 && ((reg==0xed && count==5) || (reg==0xf3 && count==1)));
    ddc.writes++;ddc_trace(4);ddc_trace(reg);ddc_trace(count);
    for(unsigned int i=0;i<count;i++)ddc_trace(data[i]);
}
static int ddc_pause(unsigned int usecs)
{
    ddc_check(usecs==CNC_DDC_PAUSE_US);ddc.delays++;ddc.usecs+=usecs;
    ddc_trace(5);ddc_trace(usecs);return 0;
}
void siiTXSendCP_Packet(unsigned char on)
{ddc_check(on==1);ddc.cp++;ddc_trace(6);ddc_trace(on);}
void siiTXSetEncryption(unsigned char on)
{ddc_check(on==0);ddc.encryption++;ddc_trace(7);ddc_trace(on);}

/* Hand-written expected effects. The trace is additionally compared with
 * original SDK ARM execution on unchanged successful transfers.
 */
static void ddc_expected(unsigned int id,unsigned int record[17])
{
    unsigned int length=ddc_length(id),error=0,remaining=0,reads=length;
    unsigned int fifo=length,statuses=1,delays=0,writes=3,cp=0,encryption=0;
    unsigned int api=id>=17 && id<=20;
    if(id==6){delays=2;fifo+=2;}
    if(id==7 || id==18){error=1;remaining=length;reads=0;fifo=delays=7;}
    if(id==8){error=1;remaining=2;reads=2;fifo=9;delays=7;}
    if(id==9 || id==19){error=1;cp=encryption=1;}
    if(id==10 || id==11 || id==14)error=1;
    if(id==12){error=1;statuses=8;delays=7;}
    if(id==13){statuses=3;delays=2;}
    if(error && !cp)writes+=3;
    if(id==0 || id==15 || id==16 || id==20 || id==21){
        reads=fifo=statuses=delays=writes=0;
        remaining=id==20?0xa5:length;
        error=id==20?0xa5:id?1:0;
    }
    record[0]=id;record[1]=api;record[2]=api?(id==20?0:error):0xffffffffU;
    record[3]=error;record[4]=remaining;record[5]=reads;record[6]=fifo;
    record[7]=statuses;record[8]=delays;record[9]=delays*CNC_DDC_PAUSE_US;
    record[10]=writes;record[11]=cp;record[12]=encryption;
    record[13]=0;record[14]=0;record[15]=0;record[16]=0;
}
