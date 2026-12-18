/* Register/FIFO/receiver and elapsed-delay peers, not hardware or keys.
 * The actual native/SDK routines perform the handshake and comparisons.
 */
#define CNC_RI_VECTORS 13
static struct {
    unsigned char regs[2][256], rx[256], header[5], fifo[255];
    unsigned int id, phase, phase_reads, polls, waits, escape, waiting;
    unsigned int position, remaining, writes, commands, invalid, hpd_checks;
    unsigned int trace, sleeps, usecs, generation_delays;
    unsigned int clock_on, clock_off;
    unsigned int transfers, fault_stage, fault_status, saw_error, encrypted_after_error, status_reads;
    unsigned int write_profile, profile;
} ri;
static void ri_trace(unsigned int v) { ri.trace=(ri.trace^v)*16777619U; }
static unsigned int ri_bank(unsigned char s)
{ if(s==0x39)return 0;if(s==0x3d)return 1;ri.invalid++;return 0; }
static unsigned char ri_read(unsigned char s,unsigned char r)
{
    unsigned int bank=ri_bank(s);unsigned char value=ri.regs[bank][r];
    if(!bank) {
        if(r==0x70)value=0;
        if(r==9)value=ri.id==9?0:2;
        if(r==0x71) { ri.hpd_checks++;value=ri.id==9 || (ri.id==11 && ri.phase==2)?0x40:0; }
        if(r==0xf2) {
            ri.status_reads++;
            value=ri.fault_stage==ri.transfers?ri.fault_status:0;
            if(ri.write_profile) {
                unsigned int id=ri.profile;
                if(id==6)value=ri.status_reads<=2?0x10:0;
                if(id==7)value=0x10;
                if(id==8)value=0x20;
                if(id==9)value=0x40;
                if(id==10)value=8;
                if(id==11)value=0x60;
                if(id==12)value=ri.status_reads==1?0x20:0;
                if(id==16)value=ri.status_reads==2?0x10:0;
                if(id==17)value=ri.status_reads<8?0x10:0;
                if(id==18)value=0x80;
            }
            if(value&0x78)ri.saw_error=1;
        }
        if(r==0xf5)value=!!ri.remaining;
        if(r==0x0f && ri.phase==1) {
            ri.phase_reads++;
            if(ri.phase_reads==1)value|=ri.id==10?0x20:0;
            else {
                static const unsigned int delays[CNC_RI_VECTORS]={0,1,10,998,999,1000,~0U,0,0,0,0,0,0};
                ri.polls++;
                if(ri.polls>delays[ri.id])value|=2;
                /* Explicitly release the original unbounded loop. New
                 * bounded implementations must never need this escape.
                 */
                if(ri.id==6 && ri.polls>1000){ri.escape++;value|=2;}
            }
        }
    }
    ri_trace(1);ri_trace(bank);ri_trace(r);ri_trace(value);return value;
}
static unsigned char ri_write(unsigned char s,unsigned char r,unsigned char v)
{
    unsigned int bank=ri_bank(s);
    ri_trace(2);ri_trace(bank);ri_trace(r);ri_trace(v);
    if(!bank && r==0x0f && (v&1) && ri.saw_error)ri.encrypted_after_error++;
    if(!bank && r==0x0f)v&=~2U; /* Ri-ready is receiver status, not writable. */
    ri.regs[bank][r]=v;
    if(!bank && r==0xf3 && v==9)ri.position=ri.remaining=0;
    if(!bank && r==0xf3 && v==6) {
        for(unsigned int i=0;i<ri.position;i++)ri.rx[(ri.header[2]+i)&255]=ri.fifo[i];
        ri.writes++;ri.transfers++;
    }
    return 0;
}
static void ri_read_block(unsigned char s,unsigned char r,unsigned char n,unsigned char *p)
{
    ri_trace(5);ri_trace(s);ri_trace(r);ri_trace(n);
    if(s==0x39 && r==0xf4) {
        for(unsigned int i=0;i<n;i++) {
            if(!ri.remaining)ri.invalid++;
            p[i]=ri.rx[(ri.header[2]+ri.position++)&255];if(ri.remaining)ri.remaining--;
            ri_trace(3);ri_trace(p[i]);
        }
    } else {
        if(s==0x39 && r==0x22)ri.phase=2;
        for(unsigned int i=0;i<n;i++)p[i]=ri_read(s,r+i);
    }
}
static void ri_write_block(unsigned char s,unsigned char r,unsigned char n,unsigned char *p)
{
    ri_trace(4);ri_trace(s);ri_trace(r);ri_trace(n);
    for(unsigned int i=0;i<n;i++)ri_trace(p[i]);
    if(s==0x39 && r==0xed && n==5) {
        for(unsigned int i=0;i<5;i++)ri.header[i]=p[i];
        if(p[0]!=0x74 || p[1] || p[4])ri.invalid++;
    } else if(s==0x39 && r==0xf3 && n==1 && p[0]==2) {
        ri.remaining=ri.header[3];ri.position=0;ri.commands++;ri.transfers++;
    } else if(s==0x39 && r==0xf4) {
        for(unsigned int i=0;i<n;i++)ri.fifo[ri.position++]=p[i];
    } else {
        for(unsigned int i=0;i<n;i++)ri_write(s,r+i,p[i]);
        if(s==0x39 && r==0x10 && n==5){ri.phase=1;ri.phase_reads=0;}
    }
}
static int ri_pause(unsigned int us)
{
    ri.sleeps++;ri.usecs+=us;
    if(ri.phase==1 && us==1000)ri.waits++;
    if(us==10000 || us==1000000)ri.generation_delays++;
    return 0;
}
static inline void ri_clock(int on) { if(on)ri.clock_on++;else ri.clock_off++; }
static void ri_begin(unsigned int id,unsigned int hdmi)
{
    for(unsigned int i=0;i<sizeof(ri);i++)((unsigned char *)&ri)[i]=0;
    ri.id=id;ri.trace=2166136261U;ri.regs[1][0x2f]=hdmi;
    /* Twenty-one/zero ones are rejected; otherwise exactly twenty ones. */
    ri.rx[0]=0xff;ri.rx[1]=0xff;ri.rx[2]=id==8?0x1f:0x0f;
    for(unsigned int i=0;i<8;i++)ri.regs[0][0x15+i]=0x30+i;
    for(unsigned int i=0;i<5;i++)ri.regs[0][0x1d+i]=ri.rx[i];
    ri.rx[0x40]=id==12?0x40:0;
    ri.rx[8]=0x34;ri.rx[9]=0x12;
    ri.regs[0][0x22]=id==7?0x35:0x34;ri.regs[0][0x23]=0x12;
}
