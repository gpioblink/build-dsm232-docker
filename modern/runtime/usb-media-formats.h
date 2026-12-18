#include <stdbool.h>
#include <string.h>
#include <strings.h>

static inline bool usb_media_supported(const char *name)
{
	const char *extension = strrchr(name, '.');

	return extension && (!strcasecmp(extension, ".ts") || !strcasecmp(extension, ".mp4"));
}
