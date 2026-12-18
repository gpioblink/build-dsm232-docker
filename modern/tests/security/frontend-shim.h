/* SPDX-License-Identifier: GPL-2.0-only */
/* Host-only primitives for executing the actual ioctl/read/write frontend.
 * These are explicit test substitutes for kernel locking, usercopy and MMIO,
 * not a hardware emulator. Probe/remove are compiled by the real ARM kernel.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include "cnc1800l-sec-channel.h"
typedef uint64_t u64;
typedef uint32_t __le32;
typedef uint32_t __poll_t;
typedef int64_t ktime_t;
typedef long ssize_t;
#define __user
#define __iomem
#define ERESTARTSYS 512
#define GFP_KERNEL 0
#define THIS_MODULE NULL
#define CNC_SEC_TEST_CRYPTO ((void *)(uintptr_t)0xf8240000)
#define container_of(pointer, type, member) ((type *)((char *)(pointer) - offsetof(type, member)))
#define min(a,b) ({ __typeof__(a) _a=(a); __typeof__(b) _b=(b); _a<_b?_a:_b; })
#define min_t(type,a,b) min((type)(a),(type)(b))
#define DIV_ROUND_UP(a,b) (((a)+(b)-1)/(b))
#define cpu_to_le32(value) (value)
#define READ_ONCE(value) (value)
struct mutex { int ignored; };
#define DEFINE_MUTEX(name) struct mutex name = {0}
#define EXPORT_SYMBOL_GPL(symbol)
typedef int spinlock_t;
struct kref { int count; };
typedef struct { int value; } atomic_t;
typedef int wait_queue_head_t;
typedef void poll_table;
typedef int irqreturn_t;
#define IRQ_HANDLED 1
#define IRQ_NONE 0
struct inode { int ignored; };
struct file { void *private_data; unsigned int f_flags; };
struct file_operations {
 void *owner;
 int (*open)(struct inode *, struct file *);
 int (*release)(struct inode *, struct file *);
 ssize_t (*read)(struct file *, char *, size_t, loff_t *);
 ssize_t (*write)(struct file *, const char *, size_t, loff_t *);
 long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
 __poll_t (*poll)(struct file *, poll_table *);
};
struct miscdevice { const struct file_operations *fops; };
struct regmap { int unused; };
static int current;
static ktime_t test_time;
static void *test_user_base;
static size_t test_user_size;
static struct cnc_sec_io test_io;
static int test_fault;
static unsigned long test_bytes_to_user;
static inline void mutex_lock(struct mutex *m) {}
static inline void mutex_unlock(struct mutex *m) {}
static inline int mutex_lock_interruptible(struct mutex *m) { return 0; }
#define spin_lock_irqsave(lock,flags) do { (flags)=0; } while (0)
#define spin_unlock_irqrestore(lock,flags) do { (void)(flags); } while (0)
static inline void kref_get(struct kref *r) { r->count++; }
static inline void kref_put(struct kref *r, void (*release)(struct kref *)) { if (!--r->count) release(r); }
static inline void atomic_set(atomic_t *a, int n) { a->value=n; }
static inline int atomic_xchg(atomic_t *a, int n) { int old=a->value; a->value=n; return old; }
static inline void atomic_or(int n, atomic_t *a) { a->value |= n; }
static inline void wake_up_all(wait_queue_head_t *w) {}
static inline void wake_up_interruptible(wait_queue_head_t *w) {}
static inline void poll_wait(struct file *f, wait_queue_head_t *w, poll_table *p) {}
static inline int nonseekable_open(struct inode *i, struct file *f) { return 0; }
static inline ktime_t ktime_get(void) { return test_time; }
static inline ktime_t ktime_add_ms(ktime_t t, int ms) { return t+(ktime_t)ms*1000; }
static inline bool ktime_after(ktime_t a, ktime_t b) { return a>b; }
static inline void usleep_range(int a,int b) { test_time += b; }
static inline void msleep(int ms) { test_time += (ktime_t)ms*1000; }
static inline bool signal_pending(int c) { return false; }
static inline void kfree(void *p) { free(p); }
static inline void *kvmalloc(size_t n, int flags) { return malloc(n); }
static inline void kvfree_sensitive(void *p, size_t n) { memset(p,0,n); free(p); }
static inline void memzero_explicit(void *p, size_t n) { memset(p,0,n); }
static inline u32 get_unaligned_le32(const void *p) {
 const u8 *b=p; return (u32)b[0] | (u32)b[1]<<8 | (u32)b[2]<<16 | (u32)b[3]<<24;
}
static inline bool valid_user(const void *p, size_t n) {
 return !test_fault && (uintptr_t)p >= (uintptr_t)test_user_base &&
  (uintptr_t)p-(uintptr_t)test_user_base <= test_user_size &&
  n <= test_user_size-((uintptr_t)p-(uintptr_t)test_user_base);
}
static inline size_t copy_from_user(void *to, const void *from, size_t n) {
 if (!valid_user(from,n)) return n;
 memcpy(to,from,n); return 0;
}
static inline size_t copy_to_user(void *to, const void *from, size_t n) {
 if (!valid_user(to,n)) return n;
 memcpy(to,from,n); test_bytes_to_user+=n; return 0;
}
#define get_user(value,pointer) ({ int _ret=-EFAULT; if(valid_user(pointer,sizeof(*(pointer)))) { (value)=*(pointer); _ret=0; } _ret; })
#define put_user(value,pointer) ({ int _ret=-EFAULT; if(valid_user(pointer,sizeof(*(pointer)))) { *(pointer)=(value); test_bytes_to_user+=sizeof(*(pointer)); _ret=0; } _ret; })
static inline void memcpy_toio(void *to, const void *from, size_t n) { memcpy(to,from,n); }
static inline void memcpy_fromio(void *to, const void *from, size_t n) { memcpy(to,from,n); }
static inline void wmb(void) {}
static inline void rmb(void) {}
static inline u32 readl(const void *p) {
 return test_io.read(test_io.context,CNC_SEC_CRYPTO,(uintptr_t)p-(uintptr_t)CNC_SEC_TEST_CRYPTO);
}
static inline void writel(u32 n, void *p) {
 test_io.write(test_io.context,CNC_SEC_CRYPTO,(uintptr_t)p-(uintptr_t)CNC_SEC_TEST_CRYPTO,n);
}
static inline int regmap_read(struct regmap *r, u32 off, u32 *value) { *value=0; return 0; }
static inline int regmap_write(struct regmap *r, u32 off, u32 value) { return 0; }
