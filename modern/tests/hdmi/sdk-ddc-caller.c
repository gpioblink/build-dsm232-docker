/* Production ABI calls with explicit register/FIFO and delay capture peers. */
#include "../../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../../overlay/drivers/celestial/hdmi/EDID.h"
#include "ddc-model.h"
extern unsigned char EDID_ERROR;
extern unsigned char *ddc_guarded_buffer(unsigned int);
extern int (*ddc_sleep_sink)(unsigned int);
unsigned int sdk_ddc_case(unsigned int id,unsigned int record[17])
{
    MDDCType command;
    unsigned int length=ddc_length(id),api=id>=17 && id<=20;
    unsigned char *data=ddc_guarded_buffer(length);
    unsigned char *header=api?(unsigned char *)&TmpD:(unsigned char *)&command;
    ddc_begin(id);ddc_sleep_sink=ddc_pause;
    for(unsigned int i=0;i<sizeof(command);i++)((unsigned char *)&command)[i]=0xa5;
    for(unsigned int i=0;i<sizeof(TmpD);i++)((unsigned char *)&TmpD)[i]=0xa5;
    command.SlaveAddr=0xa0;command.Offset=0;command.RegAddr=0x80;
    command.NBytesLSB=length;command.NBytesMSB=(id==15 || id==21)?1:0;
    command.Dummy=0;command.Cmd=2;
    for(unsigned int i=0;i<length;i++)data[i]=0xa5;
    data[-1]=0x5a;EDID_ERROR=0xa5;
    unsigned int result=0xffffffffU;
    if(api)result=BlockReadEDID(length,0x80,data);
    else BlockRead_MDDC(&command,id==16?0:data);
    record[0]=id;record[1]=api;record[2]=result;record[3]=EDID_ERROR;
    record[4]=header[3];record[5]=ddc.reads;record[6]=ddc.fifo;
    record[7]=ddc.statuses;record[8]=ddc.delays;record[9]=ddc.usecs;
    record[10]=ddc.writes;record[11]=ddc.cp;record[12]=ddc.encryption;
    record[13]=ddc.invalid+(data[-1]!=0x5a);record[14]=ddc.trace;
    record[15]=record[16]=2166136261U;
    for(unsigned int i=0;i<length;i++)record[15]=(record[15]^data[i])*16777619U;
    for(unsigned int i=0;i<7;i++)record[16]=(record[16]^header[i])*16777619U;
    ddc_sleep_sink=0;
    return 0;
}
