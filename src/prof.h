/* "make PROFILE=1": times the hot paths on the chip itself, printed with 's'. Costs a few cycles, so not for measuring mice. */
#ifndef PROF_H_
#define PROF_H_

#include "system.h"

enum { PROF_USBH, PROF_EDGE, PROF_LOOP, PROF_N };

#if PROFILE
struct prof {
	uint32_t n, sum, min, max;
};
extern struct prof g_prof[PROF_N];

static inline __attribute__((always_inline)) void PROF_END(uint32_t what, uint32_t t0)
{
	struct prof *p = &g_prof[what];
	uint32_t d = ticks() - t0;

	if (p->n == 0u || d < p->min)
		p->min = d;
	if (d > p->max)
		p->max = d;
	p->n++;
	p->sum += d;
}
#else
#define PROF_END(what, t0) ((void)0)
#endif

#endif
