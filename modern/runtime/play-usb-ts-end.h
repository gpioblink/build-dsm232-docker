/* The older SDK can report PLAY even after its hardware end-of-stream event. */
#include <stdbool.h>
#include <stdint.h>

struct media_progress {
	uint32_t furthest;
	uint32_t position;
	uint32_t duration;
	uint64_t moved_at;
	uint64_t near_end_at;
	bool near_end;
};

enum media_outcome { MEDIA_PROGRESS, MEDIA_NEAR_END, MEDIA_STALLED };

static inline enum media_outcome media_progress_sample(struct media_progress *progress,
						       uint64_t now, uint32_t position,
						       uint32_t duration, bool running)
{
	if (position > progress->furthest) {
		progress->furthest = position;
		progress->moved_at = now;
	}
	if (running && duration && progress->furthest >= 500 &&
	    position <= duration && duration - position <= 350) {
		if (!progress->near_end || progress->position != position ||
		    progress->duration != duration)
			progress->near_end_at = now;
		progress->near_end = true;
		if (now - progress->near_end_at >= 2500)
			return MEDIA_NEAR_END;
	} else {
		progress->near_end = false;
	}
	progress->position = position;
	progress->duration = duration;

	return now - progress->moved_at >= 30000 ? MEDIA_STALLED : MEDIA_PROGRESS;
}
