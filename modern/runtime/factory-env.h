/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_FACTORY_ENV_H
#define CNC_FACTORY_ENV_H
#include <stddef.h>
#define CNC_FACTORY_ENV_BYTES 8192
#ifndef CNC_FACTORY_ENV_DEVICE
#define CNC_FACTORY_ENV_DEVICE "/dev/mtd1"
#endif
struct cnc_factory_env {
	unsigned char image[CNC_FACTORY_ENV_BYTES];
	size_t first, limit;
	int valid;
};
/* Fixed ARM format: little-endian CRC32, then 8188 payload bytes. Both the
 * SDK's leading-NUL list and ordinary NUL-separated key/value lists work.
 * parse/read/get return 0 or a nonnegative value length; errors return -1.
 * Reads consume exactly the first 8192 bytes, even on a larger partition.
 */
int cnc_factory_env_parse(struct cnc_factory_env *env, const void *image, size_t size);
int cnc_factory_env_read(struct cnc_factory_env *env, const char *path);
int cnc_factory_env_get(const struct cnc_factory_env *env, const char *key, char *value, size_t capacity);
/* A valid environment with absent/empty mode retains the SDK setup-AP
 * default; absent/empty FIRST_BOOT defaults to zero. Corruption, unknown
 * nonempty mode and invalid/overflowing decimal integers fail. Explicit tmp
 * AP selection needs neither persisted mode nor FIRST_BOOT and skips reading.
 */
int cnc_factory_wifi(const char *path, int temporary_ap, char *mode, size_t capacity, int *first_boot);
#endif
