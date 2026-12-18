/* Synthetic sink advertisements, with independently chosen expected outcomes. */
#ifndef CNC_EDID_VECTORS_H
#define CNC_EDID_VECTORS_H
#define CNC_EDID_VECTOR_COUNT 18
static unsigned int edid_extensions(unsigned int id)
{
    if(id==0 || id==15)return 0;
    if(id==4 || id==5)return 2;
    if(id==6)return 3;
    if(id==12)return 255;
    if(id==13)return 254;
    return 1;
}
static void edid_block(unsigned int id,unsigned int block,unsigned char data[128])
{
    unsigned int i;unsigned char sum=0;
    for(i=0;i<128;i++)data[i]=0;
    if(!block) {
        for(i=1;i<7;i++)data[i]=255;
        data[8]=0x12;data[9]=0x34;data[18]=id==14?2:1;data[19]=id==15?2:3;
        data[20]=0x80;data[126]=edid_extensions(id);
        for(i=38;i<54;i++)data[i]=1;
    } else if((id==5 || id==6) && block==1) {
        data[0]=0xf0;data[1]=2;data[2]=2;
    } else if(id==13 && block!=254) {
        data[0]=0x70;data[1]=block;
    } else {
        unsigned int offset=4;
        unsigned int physical=id==4?0x2300:id==5?0x3400:id==6?0x4500:id==13?0x7a00:0x1200;
        unsigned int hdmi=!((id==4 && block==1) || (id==6 && block==2) || id==16);
        data[0]=2;data[1]=3;data[3]=(id==4 || id==6)?0x10:0x20;
        if(id==2) {
            unsigned char other[6]={0x65,0xaa,0xbb,0xcc,0xfe,0xdc};
            for(i=0;i<6;i++)data[offset++]=other[i];
        }
        if(hdmi) {
            data[offset++]=0x65;data[offset++]=3;data[offset++]=12;data[offset++]=0;
            data[offset++]=physical>>8;data[offset++]=physical;
        }
        if(id==3) {
            unsigned char other[6]={0x65,0xaa,0xbb,0xcc,0xfe,0xdc};
            for(i=0;i<6;i++)data[offset++]=other[i];
        }
        data[2]=offset;
        if(id==9){data[2]=10;data[4]=0x7f;}
    }
    for(i=0;i<127;i++)sum+=data[i];
    data[127]=-sum;
    if((id==7 && !block) || (id==8 && block==1))data[127]++;
}
#endif
