/* Matches click edges with USB reports and keeps the statistics. Portable, host-tested.
 * Times are 32-bit ticks that wrap; events may be fed slightly out of order. */
#ifndef PAIR_H_
#define PAIR_H_

#include <stdint.h>

struct pair {
	uint32_t max_lat;	/* an edge without a report after this many ticks is a missed click */
	uint32_t max_neg;	/* a report may come this much before our edge (slow or low-voltage edges) */
	uint8_t have_edge, have_rep;
	uint32_t edge, rep;

	uint32_t n;
	uint32_t missed;	/* edge, no report */
	uint32_t orphan;	/* report, no edge */
	int32_t last, min, max;	/* ticks */
	double mean, m2;	/* Welford */
};

void pair_init(struct pair *p, uint32_t max_lat, uint32_t max_neg);
void pair_clear(struct pair *p);
/* Both return 1 when they complete a sample (then in p->last). */
int pair_edge(struct pair *p, uint32_t t);
int pair_report(struct pair *p, uint32_t t);
/* Call often. Returns 1 when a pending edge just became a missed click. */
int pair_expire(struct pair *p, uint32_t now);
/* Tenths of a microsecond, rounded. */
int32_t pair_dus(double t, uint32_t ticks_per_us);
int32_t pair_ticks_dus(int32_t t, uint32_t ticks_per_us);	/* the same without floating point, which is slow here */
int32_t pair_stdev_dus(const struct pair *p, uint32_t ticks_per_us);

#endif
