/* SPDX-License-Identifier: GPL-2.0-only */
/* Appended to the verbatim, include-stripped frontend before sec_probe. */
static struct sec_device test_device;
void sec_test_init(struct cnc_sec_io *io, void *user, size_t bytes)
{
	struct sec_device *sec=&test_device;
	if (sec->memory) free(sec->memory);
	memset(sec,0,sizeof(*sec));
	test_time=0; test_bytes_to_user=0; test_fault=0;
	test_user_base=user; test_user_size=bytes;
	test_io=*io;
	sec->io=*io;
	sec->ref.count=1;
	sec->alive=true;
	sec->crypto=CNC_SEC_TEST_CRYPTO;
	sec->memory=calloc(3,SEC_CHANNEL_BYTES);
	for (unsigned int id=0;id<3;id++) {
		struct sec_channel *c=&sec->channel[id];
		u32 base=0x0ec00000+id*SEC_CHANNEL_BYTES;
		c->memory=sec->memory+id*SEC_CHANNEL_BYTES;
		c->state.input=(struct cnc_sec_ring){base,SEC_RING_BYTES,base,base};
		base+=SEC_RING_BYTES;
		c->state.output=(struct cnc_sec_ring){base,SEC_RING_BYTES,base,base};
		c->state.stream=!!id;
		sec_reset_state(c);
	}
	for (unsigned int id=0;id<4;id++) {
		sec->endpoint[id].sec=sec;
		sec->endpoint[id].minor=id;
	}
	(void)sec_fops;
}
long sec_test_ioctl(unsigned int minor,unsigned int cmd,void *arg)
{
	struct file file={.private_data=&test_device.endpoint[minor]};
	return sec_ioctl(&file,cmd,(unsigned long)arg);
}
long sec_test_transfer(unsigned int minor,void *user,size_t n,bool writing,unsigned int flags)
{
	struct file file={.private_data=&test_device.endpoint[minor],.f_flags=flags};
	return sec_transfer(&file,user,n,writing);
}
long sec_test_open(unsigned int minor)
{
	struct file file={.private_data=&test_device.endpoint[minor].misc};
	return sec_open(NULL,&file);
}
void *sec_test_dma(unsigned int id) { return test_device.channel[id].memory; }
void sec_test_rings(unsigned int id, u32 in_write, u32 in_read, u32 out_write, u32 out_read, u32 written)
{
	struct sec_channel *c=&test_device.channel[id];
	c->state.input.write=in_write; c->state.input.read=in_read;
	c->state.output.write=out_write; c->state.output.read=out_read;
	c->written=written; c->read=0;
}
void sec_test_fault(int fault) { test_fault=fault; }
unsigned long sec_test_copied(void) { return test_bytes_to_user; }
void sec_test_close(unsigned int minor)
{
	struct file file={.private_data=&test_device.endpoint[minor]};
	sec_release(NULL,&file);
}
unsigned int sec_test_irq_poll(unsigned int minor)
{
	struct file file={.private_data=&test_device.endpoint[minor]};
	sec_irq(26,&test_device);
	return sec_poll(&file,NULL);
}
