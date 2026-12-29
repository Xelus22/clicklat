/* What counts as a click or the start of a movement, and the statistics. No hardware in here: host-tested.
 * Feed edges and reports in the order they happened. */
#ifndef MEASURE_H_
#define MEASURE_H_

#include <stdint.h>
#include "hid.h"
#include "pair.h"

struct measure {
	struct pair pair;
	uint32_t ms;			/* ticks per millisecond */
	uint8_t motion;			/* timing movements, not clicks */
	uint8_t ready;			/* a mouse is being polled */
	uint8_t moving;			/* last_motion is valid */
	uint32_t last_motion, last_edge;
	uint8_t prev[HID_REPORT_MAX];	/* buttons in the last report */

	int32_t edge_hidden;		/* of the edge that waits for its report */
	int32_t hidden;			/* of the last sample: ticks the press may have been earlier, -1 = unknown */
	uint32_t hidden_n;		/* samples where it is known, and their mean */
	double hidden_mean;
};

#define MEASURE_MAX_LAT_MS     500u
#define MEASURE_MAX_NEG_MS     5u
/* How long PA0 must have rested before an edge counts. Motion: also how long the mouse must have reported no movement.
 * The MOTION pin toggles with every sensor read and the last reports of a movement come after its last edge, so only
 * the start of a movement can be timed. */
#define MEASURE_CLICK_REST_MS  5u
#define MEASURE_MOTION_REST_MS 50u

void measure_init(struct measure *m, uint32_t ticks_per_ms);
void measure_clear(struct measure *m);			/* statistics */
void measure_mode(struct measure *m, uint8_t motion);
void measure_device(struct measure *m, uint8_t ready);	/* the mouse came or went: forget its buttons and pending events */

/* Both return 1 when they complete a sample: m->pair.last, m->hidden. */
int measure_edge(struct measure *m, uint32_t t, int32_t hidden);
int measure_report(struct measure *m, const struct hid_mouse *mouse, uint32_t t, const uint8_t *data, uint16_t len);
/* Often. all_read: no report is waiting to be fed. Returns 1 when an edge just turned out to have no report. */
int measure_tick(struct measure *m, uint32_t now, uint8_t all_read);

#endif
