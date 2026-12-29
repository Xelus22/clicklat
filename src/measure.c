#include "measure.h"

#include <string.h>

/* Edges this close together, while no report has come yet, are one press: late bounce, or the pulses of an optical switch
 * in a mouse that is still waking up. The first one counts. */
#define SAME_PRESS_MS 50u

void measure_init(struct measure *m, uint32_t ticks_per_ms)
{
	memset(m, 0, sizeof(*m));
	m->ms = ticks_per_ms;
	pair_init(&m->pair, MEASURE_MAX_LAT_MS * ticks_per_ms, MEASURE_MAX_NEG_MS * ticks_per_ms);
	measure_clear(m);
}

void measure_clear(struct measure *m)
{
	pair_clear(&m->pair);
	m->edge_hidden = m->hidden = -1;
	m->hidden_n = 0;
	m->hidden_mean = 0.0;
}

void measure_mode(struct measure *m, uint8_t motion)
{
	m->motion = motion;
	measure_clear(m);
}

void measure_device(struct measure *m, uint8_t ready)
{
	m->ready = ready;
	m->moving = 0;
	m->pair.have_edge = m->pair.have_rep = 0;
	memset(m->prev, 0, sizeof(m->prev));
}

static int sample(struct measure *m)
{
	m->hidden = m->edge_hidden;
	if (m->hidden >= 0) {
		m->hidden_n++;
		m->hidden_mean += (m->hidden - m->hidden_mean) / m->hidden_n;
	}
	return 1;
}

/* Edges that cannot be the start of anything. Clicks: an optical switch pulses while it is held, and in a mouse's light
 * sleep the pulses can be further apart than the rest time. A report still waiting for its edge is the exception. */
static int ignored(struct measure *m, uint32_t t)
{
	uint32_t gap = t - m->last_edge;

	m->last_edge = t;
	if (!m->ready)
		return 1;
	if (m->motion)
		return m->moving && (int32_t)(t - m->last_motion) < (int32_t)(MEASURE_MOTION_REST_MS * m->ms);
	return (hid_held(m->prev) && !m->pair.have_rep) || (m->pair.have_edge && gap < SAME_PRESS_MS * m->ms);
}

int measure_edge(struct measure *m, uint32_t t, int32_t hidden)
{
	if (ignored(m, t))
		return 0;
	m->edge_hidden = m->motion ? -1 : hidden;
	return pair_edge(&m->pair, t) ? sample(m) : 0;
}

int measure_report(struct measure *m, const struct hid_mouse *mouse, uint32_t t, const uint8_t *data, uint16_t len)
{
	int hit;

	if (!hid_is_mouse_report(mouse, data, len))
		return 0;
	/* A second button while one is held: PA0's edges are ignored then, so it must not wait for one. */
	hit = hid_new_press(mouse, m->prev, data, len) == 1;
	if (hid_has_motion(mouse, data, len)) {
		m->moving = 1;
		m->last_motion = t;
		if (m->motion)
			hit = m->pair.have_edge;	/* only the first report after an edge means anything */
	} else if (m->motion) {
		hit = 0;
	}
	return hit && pair_report(&m->pair, t) ? sample(m) : 0;
}

int measure_tick(struct measure *m, uint32_t now, uint8_t all_read)
{
	/* Only so that last_motion never gets old enough to look recent again; signed: a report can be newer than "now". */
	if (m->moving && (int32_t)(now - m->last_motion) >= (int32_t)(1000u * m->ms))
		m->moving = 0;
	return all_read && pair_expire(&m->pair, now);
}
