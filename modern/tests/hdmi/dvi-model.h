/* Explicit transmitter registers, reset and elapsed-time peers. Both native
 * C and actual SDK helpers perform the color/DE/PLL programming themselves.
 */
#define CNC_DVI_VECTOR_COUNT 42
struct dvi_model {
    unsigned char registers[2][256];
    unsigned int fault, resets, sleeps, usecs, invalid, trace, events, observed_input;
};
static struct dvi_model dvi;
static unsigned int dvi_input(void);
static void dvi_trace(unsigned int value) {dvi.trace=(dvi.trace^value)*16777619U;}
static unsigned int dvi_bank(unsigned char slave)
{
    if(slave==0x39)return 0;
    if(slave==0x3d)return 1;
    dvi.invalid++;return 0;
}
static unsigned char dvi_read(unsigned char slave,unsigned char reg)
{
    unsigned int bank=dvi_bank(slave);unsigned char value=dvi.registers[bank][reg];
    if(!bank && reg==0x4a && dvi.observed_input==0xffffffffU)dvi.observed_input=dvi_input();
    dvi_trace(1);dvi_trace(bank);dvi_trace(reg);dvi_trace(value);dvi.events++;
    return value;
}
static unsigned char dvi_write(unsigned char slave,unsigned char reg,unsigned char value)
{
    unsigned int bank=dvi_bank(slave);dvi.registers[bank][reg]=value;
    dvi_trace(2);dvi_trace(bank);dvi_trace(reg);dvi_trace(value);dvi.events++;
    return 0;
}
static void dvi_reset(void)
{
    for(unsigned int i=0;i<512;i++)((unsigned char *)dvi.registers)[i]=0;
    if(dvi.fault)dvi.registers[0][0x49]=0x80;
    dvi.resets++;dvi_trace(3);dvi.events++;
}
static int dvi_pause(unsigned int usecs)
{
    dvi.sleeps++;dvi.usecs+=usecs;return 0;
}
static void dvi_begin(unsigned int id)
{
    for(unsigned int i=0;i<sizeof(dvi);i++)((unsigned char *)&dvi)[i]=0;
    for(unsigned int i=0;i<512;i++)((unsigned char *)dvi.registers)[i]=0xa5;
    dvi.fault=id==29;dvi.trace=2166136261U;dvi.observed_input=0xffffffffU;
}
