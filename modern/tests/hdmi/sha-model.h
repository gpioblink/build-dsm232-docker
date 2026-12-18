/* Synthetic repeater stream/register peers. Expected V is generated separately
 * with Python hashlib, never by the implementation under test. */
#include "sha-vectors.h"
static struct {
    unsigned char regs[2][256], header[7], ksv[635], mx[8], bstatus[2], v[20];
    unsigned int id, position, remaining, address, occurrence[256], transfers;
    unsigned int waits, usecs, chunk_waits, reads, empty_reads, invalid, trace;
    unsigned int status_reads, count_reads, aborts, fault_seen, block_waits;
    unsigned int override_reg, override_occurrence, override_status, override_starve;
    unsigned char caps;
} sha_peer;
static void sha_trace(unsigned int v) { sha_peer.trace=(sha_peer.trace^v)*16777619U; }
static unsigned int sha_bank(unsigned char s)
{if(s==0x39)return 0;if(s==0x3d)return 1;sha_peer.invalid++;return 0;}
static int sha_target(void)
{
    const unsigned int *v=sha_vectors[sha_peer.id];
    return sha_peer.address==v[1] && sha_peer.occurrence[sha_peer.address]==v[2] && sha_peer.position>=v[3];
}
static unsigned char sha_read(unsigned char s,unsigned char r)
{
    unsigned int bank=sha_bank(s);unsigned char value=sha_peer.regs[bank][r];
    const unsigned int *v=sha_vectors[sha_peer.id];
    if(!bank && r==0xf2) {
        sha_peer.status_reads++;
        value=sha_target()?v[5]:sha_peer.remaining?0x10:0;
        if(sha_peer.address==sha_peer.override_reg && sha_peer.occurrence[sha_peer.address]==sha_peer.override_occurrence)
            value=sha_peer.override_status;
        if(value&0x60)sha_peer.fault_seen++;
    }
    if(!bank && r==0xf5) {
        sha_peer.count_reads++;
        value=sha_peer.remaining>32?32:sha_peer.remaining;
        if(sha_target() && (v[6] || sha_peer.chunk_waits<v[4]))value=0;
        if(sha_peer.address==sha_peer.override_reg && sha_peer.occurrence[sha_peer.address]==sha_peer.override_occurrence && sha_peer.override_starve)value=0;
    }
    sha_trace(1);sha_trace(bank);sha_trace(r);sha_trace(value);return value;
}
static unsigned char sha_write(unsigned char s,unsigned char r,unsigned char value)
{
    unsigned int bank=sha_bank(s);
    sha_trace(2);sha_trace(bank);sha_trace(r);sha_trace(value);
    sha_peer.regs[bank][r]=value;
    if(!bank && r==0xf3 && value==0x0f)sha_peer.aborts++;
    if(!bank && r==0xf3 && value==9)sha_peer.position=sha_peer.remaining=0;
    return 0;
}
static void sha_read_block(unsigned char s,unsigned char r,unsigned char n,unsigned char *data)
{
    sha_trace(3);sha_trace(s);sha_trace(r);sha_trace(n);
    if(s==0x39 && r==0xf4)for(unsigned int i=0;i<n;i++) {
        int empty=sha_target() && (sha_vectors[sha_peer.id][6] || sha_peer.chunk_waits<sha_vectors[sha_peer.id][4]);
        unsigned int pos=sha_peer.position++;unsigned char value=0xee;
        if(!sha_peer.remaining)sha_peer.invalid++;else sha_peer.remaining--;
        if(empty)sha_peer.empty_reads++;
        if(sha_peer.address==0x43 && pos<sizeof(sha_peer.ksv))value=sha_peer.ksv[pos];
        else if(sha_peer.address==0x41 && pos<2)value=sha_peer.bstatus[pos];
        else if(sha_peer.address==0x42 && !pos)value=sha_peer.bstatus[1];
        else if(sha_peer.address==0x40 && !pos)value=sha_peer.caps;
        else if(sha_peer.address==0x20 && pos<20)value=sha_peer.v[pos];
        else sha_peer.invalid++;
        data[i]=value;sha_peer.reads++;sha_trace(value);
    } else for(unsigned int i=0;i<n;i++)data[i]=sha_read(s,r+i);
}
static void sha_write_block(unsigned char s,unsigned char r,unsigned char n,unsigned char *data)
{
    sha_trace(4);sha_trace(s);sha_trace(r);sha_trace(n);
    for(unsigned int i=0;i<n;i++)sha_trace(data[i]);
    if(s==0x39 && r==0xed && n==5) {
        for(unsigned int i=0;i<5;i++)sha_peer.header[i]=data[i];
        if(data[0]!=0x74 || data[1])sha_peer.invalid++;
    } else if(s==0x39 && r==0xf3 && n==1 && data[0]==2) {
        sha_peer.position=sha_peer.chunk_waits=0;
        sha_peer.remaining=sha_peer.header[3]+(sha_peer.header[4]<<8);
        sha_peer.address=sha_peer.header[2];sha_peer.occurrence[sha_peer.address]++;sha_peer.transfers++;
    } else for(unsigned int i=0;i<n;i++)sha_write(s,r+i,data[i]);
}
static int sha_pause(unsigned int us)
{sha_peer.waits++;sha_peer.chunk_waits++;sha_peer.usecs+=us;if(us==1200 || us==2000)sha_peer.block_waits++;return 0;}
static void sha_begin(unsigned int id)
{
    for(unsigned int i=0;i<sizeof(sha_peer);i++)((unsigned char *)&sha_peer)[i]=0;
    sha_peer.id=id;sha_peer.trace=2166136261U;
    unsigned int count=sha_vectors[id][0];
    static const unsigned char ksv[5]={0xff,0xff,0x0f,0,0};
    for(unsigned int i=0;i<count*5;i++)sha_peer.ksv[i]=ksv[(i+i/5)%5];
    sha_peer.bstatus[0]=count;sha_peer.bstatus[1]=0x10|(count&7);
    for(unsigned int i=0;i<8;i++)sha_peer.mx[i]=0x31+i*17;
    for(unsigned int i=0;i<20;i++)sha_peer.v[i]=sha_expected[count][i];
    if(sha_vectors[id][7])sha_peer.v[(sha_vectors[id][7]-1)*4]^=1;
    sha_peer.regs[0][0xf]=1;sha_peer.regs[0][0x75]=4;sha_peer.regs[1][0x2f]=sha_vectors[id][9];
    if(sha_vectors[id][8])sha_peer.regs[0][0x71]=0x40;
    sha_peer.regs[0][9]=sha_vectors[id][8]==1?0:2;
}
