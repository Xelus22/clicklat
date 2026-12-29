#include "pair.h"

void pair_init(struct pair *p, uint32_t max_lat, uint32_t max_neg)
{
	p->max_lat = max_lat;
	p->max_neg = max_neg;
	pair_clear(p);
}

void pair_clear(struct pair *p)
{
	p->have_edge = p->have_rep = 0;
	p->n = p->missed = p->orphan = 0;
	p->last = p->min = p->max = 0;
	p->mean = p->m2 = 0.0;
}

/* Returns 1 if the pending edge and report belong together. If not, the older one can never match and is dropped. */
static int match(struct pair *p)
{
	int32_t lat = (int32_t)(p->rep - p->edge);
	double d;

	if (!p->have_edge || !p->have_rep)
		return 0;
	if (lat < -(int32_t)p->max_neg) {
		p->orphan++;
		p->have_rep = 0;
		return 0;
	}
	if (lat > (int32_t)p->max_lat) {
		p->missed++;
		p->have_edge = 0;
		return 0;
	}
	p->have_edge = p->have_rep = 0;
	p->last = lat;
	if (p->n == 0u || lat < p->min)
		p->min = lat;
	if (p->n == 0u || lat > p->max)
		p->max = lat;
	p->n++;
	d = lat - p->mean;
	p->mean += d / p->n;
	p->m2 += d * (lat - p->mean);
	return 1;
}

int pair_edge(struct pair *p, uint32_t t)
{
	if (p->have_edge)
		p->missed++;
	p->edge = t;
	p->have_edge = 1;
	return match(p);
}

int pair_report(struct pair *p, uint32_t t)
{
	if (p->have_rep)
		p->orphan++;
	p->rep = t;
	p->have_rep = 1;
	return match(p);
}

int pair_expire(struct pair *p, uint32_t now)
{
	/* signed ages: an event newer than "now" must not look 29 s old */
	if (p->have_rep && (int32_t)(now - p->rep) > (int32_t)p->max_neg) {
		p->have_rep = 0;
		p->orphan++;
	}
	if (p->have_edge && (int32_t)(now - p->edge) > (int32_t)p->max_lat) {
		p->have_edge = 0;
		p->missed++;
		return 1;
	}
	return 0;
}

int32_t pair_dus(double t, uint32_t ticks_per_us)
{
	t = t * 10.0 / ticks_per_us;
	return (int32_t)(t < 0 ? t - 0.5 : t + 0.5);
}

int32_t pair_ticks_dus(int32_t t, uint32_t ticks_per_us)
{
	uint32_t a = t < 0 ? 0u - (uint32_t)t : (uint32_t)t, whole = a / ticks_per_us;
	uint32_t d = whole * 10u + ((a - whole * ticks_per_us) * 10u + ticks_per_us / 2u) / ticks_per_us;

	return t < 0 ? -(int32_t)d : (int32_t)d;
}

int32_t pair_stdev_dus(const struct pair *p, uint32_t ticks_per_us)
{
	double v, x;
	int i;

	if (p->n < 2u || p->m2 <= 0.0)
		return 0;
	v = p->m2 / p->n;
	/* Newton, from above: stops when it no longer falls. No deviation exceeds half the range. */
	x = 0.5 * ((double)p->max - p->min) + 1.0;
	for (i = 0; i < 60; i++) {
		double y = 0.5 * (x + v / x);

		if (y >= x)
			break;
		x = y;
	}
	return pair_dus(x, ticks_per_us);
}
