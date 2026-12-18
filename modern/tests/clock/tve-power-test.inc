/* SPDX-License-Identifier: GPL-2.0-only */
/* Actual clock core and exact DF power cases. Only the regmap bus/registers
 * and delays are modeled. misc/VFS/locks/threads are real Linux operations. */
#if CNC_CLOCK_SHARED
#include "cnc-clock-tve-callers.h"
static unsigned int power_variant, power_output;
static long power_ioctl(struct file *file,unsigned int cmd,unsigned long arg)
{return native_tve_power[power_variant](power_output,cmd);}
static const struct file_operations power_test_fops={.owner=THIS_MODULE,.unlocked_ioctl=power_ioctl};
static struct miscdevice power_test_misc={.minor=MISC_DYNAMIC_MINOR,.name="cnc_tve_power_test",.fops=&power_test_fops};
static bool power_misc_live;
static void tve_power_cleanup(void)
{if(power_misc_live){misc_deregister(&power_test_misc);power_misc_live=false;}}
static void power_seed(void)
{seed(0x15379bdf);m->reads=m->writes=m->fail_read=m->fail_write=0;}
static void tve_callers_propagate_each_output_sequence_error(struct kunit *test)
{
 struct file *file;unsigned int vectors=0;
 KUNIT_ASSERT_EQ(test,misc_register(&power_test_misc),0);power_misc_live=true;
 file=misc_file(test,&power_test_misc);KUNIT_ASSERT_FALSE(test,IS_ERR(file));
 KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,close_file,file),0);
 for(power_variant=0;power_variant<4;power_variant++)for(power_output=0;power_output<2;power_output++)for(unsigned int on=0;on<2;on++) {
  unsigned int cmd=on?CSTVE_IOC_ENABLE:CSTVE_IOC_DISABLE;
  power_seed();KUNIT_ASSERT_EQ(test,file->f_op->unlocked_ioctl(file,cmd,0),0L);
  int counts[]={m->reads,m->writes};
  for(unsigned int kind=0;kind<2;kind++)for(int point=1;point<=counts[kind];point++) {
   power_seed();if(kind)m->fail_write=point;else m->fail_read=point;
   KUNIT_ASSERT_EQ_MSG(test,file->f_op->unlocked_ioctl(file,cmd,0),-EIO,
    "variant %u output %u on %u %s %d",power_variant,power_output,on,kind?"write":"read",point);
   KUNIT_EXPECT_EQ(test,kind?m->writes:m->reads,point);
   m->fail_read=m->fail_write=0;
   KUNIT_ASSERT_EQ(test,file->f_op->unlocked_ioctl(file,cmd,0),0L);vectors++;
  }
 }
 kunit_info(test,"TVE actual caller error/retry points: %u\n",vectors);
 KUNIT_EXPECT_FALSE(test,m->invalid);
}
#if CNC_CLOCK_TVE_CHECKED
static int native_power(unsigned int vector)
{
 if(vector<8)return cnc1800l_tve_enable(vector>>2,(vector>>1)&1,vector&1);
 vector-=8;return cnc1800l_dac_power(vector>>1,vector&1);
}
static int reference_power(unsigned int vector)
{
 if(vector<8) {
  unsigned int output=vector>>2,on=(vector>>1)&1,analog=vector&1;
  unsigned int variant=output?(analog?2:0):(analog?1:0);
  return sdk_tve_power[variant](output,on?CSTVE_IOC_ENABLE:CSTVE_IOC_DISABLE);
 }
 vector-=8;
 if(vector>>1)sdk_clock_dispset_dac1mode((vector&1)?_clock_wake:_clock_sleep);
 else sdk_clock_dispset_dac0mode((vector&1)?_clock_wake:_clock_sleep);
 return 0;
}
static void tve_output_success_matches_exact_sdk_sequences(struct kunit *test)
{
 unsigned int vectors=0;
 for(unsigned int vector=0;vector<12;vector++) {
  power_seed();KUNIT_ASSERT_EQ(test,reference_power(vector),0);
  KUNIT_ASSERT_EQ(test,native_power(vector),0);
  KUNIT_EXPECT_TRUE_MSG(test,images_match(test),"power vector %u",vector);vectors++;
 }
 for(unsigned int variant=0;variant<4;variant++)for(unsigned int output=0;output<2;output++)for(unsigned int on=0;on<2;on++) {
  power_seed();unsigned int cmd=on?CSTVE_IOC_ENABLE:CSTVE_IOC_DISABLE;
  KUNIT_ASSERT_EQ(test,sdk_tve_power[variant](output,cmd),0);
  KUNIT_ASSERT_EQ(test,native_tve_power[variant](output,cmd),0);
  KUNIT_EXPECT_TRUE_MSG(test,images_match(test),"variant %u output %u on %u",variant,output,on);vectors++;
 }
 KUNIT_EXPECT_EQ(test,vectors,28U);kunit_info(test,"TVE power SDK vectors: %u\n",vectors);
 KUNIT_EXPECT_FALSE(test,m->invalid);
}
static void tve_output_every_register_failure_stops_and_retry_completes(struct kunit *test)
{
 u32 *expected=kunit_kmalloc(test,sizeof(m->native.regs),GFP_KERNEL);unsigned int vectors=0;
 KUNIT_ASSERT_NOT_NULL(test,expected);
 for(unsigned int vector=0;vector<12;vector++) {
  power_seed();KUNIT_ASSERT_EQ(test,native_power(vector),0);
  int counts[]={m->reads,m->writes};memcpy(expected,m->native.regs,sizeof(m->native.regs));
  for(unsigned int kind=0;kind<2;kind++)for(int point=1;point<=counts[kind];point++) {
   power_seed();if(kind)m->fail_write=point;else m->fail_read=point;
   KUNIT_ASSERT_EQ_MSG(test,native_power(vector),-EIO,"vector %u %s %d",vector,kind?"write":"read",point);
   KUNIT_EXPECT_EQ(test,m->reads,point);KUNIT_EXPECT_EQ(test,m->writes,kind?point:point-1);
   m->fail_read=m->fail_write=0;
   KUNIT_ASSERT_EQ(test,native_power(vector),0);
   KUNIT_EXPECT_MEMEQ(test,m->native.regs,expected,sizeof(m->native.regs));vectors++;
  }
 }
 power_seed();KUNIT_EXPECT_EQ(test,cnc1800l_tve_enable(2,true,true),-EINVAL);
 KUNIT_EXPECT_EQ(test,cnc1800l_dac_power(2,true),-EINVAL);KUNIT_EXPECT_EQ(test,m->reads,0);
 clock_regs=NULL;
 KUNIT_EXPECT_EQ(test,cnc1800l_tve_enable(0,true,false),-ENODEV);
 KUNIT_EXPECT_EQ(test,cnc1800l_dac_power(0,true),-ENODEV);
 KUNIT_EXPECT_EQ(test,cnc1800l_tve_enable(1,true,false),0);clock_regs=m->map;
 KUNIT_EXPECT_EQ(test,m->reads,0);KUNIT_EXPECT_EQ(test,m->writes,0);
 kunit_info(test,"TVE power error/retry points: %u\n",vectors);KUNIT_EXPECT_FALSE(test,m->invalid);
}
struct tve_power_worker {bool display;int result;struct completion done;};
static int tve_power_worker(void *argument)
{
 struct tve_power_worker *worker=argument;
 worker->result=worker->display?cnc1800l_display_setclock(1,_YUV_NTSC,true):cnc1800l_tve_enable(0,true,false);
 complete(&worker->done);return 0;
}
static void tve_output_reset_and_display_programming_share_the_transaction_lock(struct kunit *test)
{
 struct tve_power_worker *workers=kunit_kcalloc(test,2,sizeof(*workers),GFP_KERNEL);
 struct task_struct *first,*second;int reads,writes;
 KUNIT_ASSERT_NOT_NULL(test,workers);init_completion(&workers[0].done);init_completion(&workers[1].done);workers[1].display=true;
 power_seed();m->tve_hold=true;
 first=kthread_create(tve_power_worker,&workers[0],"cnc-tve-power");KUNIT_ASSERT_FALSE(test,IS_ERR(first));
 get_task_struct(first);KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_contender,first),0);wake_up_process(first);
 KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&m->display_half,HZ),0UL);
 reads=m->reads;writes=m->writes;
 second=kthread_create(tve_power_worker,&workers[1],"cnc-tve-display");KUNIT_ASSERT_FALSE(test,IS_ERR(second));
 get_task_struct(second);KUNIT_ASSERT_EQ(test,kunit_add_action_or_reset(test,stop_contender,second),0);
 m->watched_lock=&clock_program_lock;m->watched_pid=second->pid;wake_up_process(second);
 KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&m->tve_lock_attempt,HZ),0UL);
 KUNIT_EXPECT_EQ(test,m->reads,reads);KUNIT_EXPECT_EQ(test,m->writes,writes);
 KUNIT_EXPECT_FALSE(test,completion_done(&workers[1].done));
 complete_all(&m->display_release);
 KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&workers[0].done,HZ),0UL);
 KUNIT_ASSERT_NE(test,wait_for_completion_timeout(&workers[1].done,HZ),0UL);
 m->watched_lock=NULL;
 KUNIT_EXPECT_EQ(test,workers[0].result,0);KUNIT_EXPECT_EQ(test,workers[1].result,0);
 sdk_tve_power[0](0,CSTVE_IOC_ENABLE);
 sdk_clock_dispset_clockmode0(_disp1,_YUV_NTSC);sdk_clock_hdmiset_clockmode(_YUV_NTSC,_1x_disp_clk);
 KUNIT_EXPECT_TRUE(test,images_match(test));KUNIT_EXPECT_FALSE(test,m->invalid);
}
#endif
#endif
