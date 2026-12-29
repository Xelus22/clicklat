/* Host tests for the portable parts: report parser, click matching and measurement rules. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hid.h"
#include "measure.h"
#include "pair.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* 5 buttons, 16-bit X/Y, wheel, no report ID */
static const uint8_t plain[] = {
	0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x09,0x01, 0xA1,0x00,
	0x05,0x09, 0x19,0x01, 0x29,0x05, 0x15,0x00, 0x25,0x01, 0x95,0x05, 0x75,0x01, 0x81,0x02,
	0x95,0x01, 0x75,0x03, 0x81,0x03,
	0x05,0x01, 0x09,0x30, 0x09,0x31, 0x16,0x01,0x80, 0x26,0xFF,0x7F, 0x75,0x10, 0x95,0x02, 0x81,0x06,
	0x09,0x38, 0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x06,
	0xC0, 0xC0
};
/* keyboard report 1, consumer report 3, then the mouse as report 2 with 12-bit X/Y and Push/Pop */
static const uint8_t combo[] = {
	0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01,
	0x75,0x01, 0x95,0x08, 0x81,0x02, 0x75,0x08, 0x95,0x06, 0x19,0x00, 0x29,0x65, 0x81,0x00, 0xC0,
	0x05,0x0C, 0x09,0x01, 0xA1,0x01, 0x85,0x03, 0x75,0x10, 0x95,0x01, 0x19,0x00, 0x2A,0x3C,0x02, 0x81,0x00, 0xC0,
	0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,0x02, 0x09,0x01, 0xA1,0x00,
	0xA4, 0x05,0x09, 0x19,0x01, 0x29,0x08, 0x75,0x01, 0x95,0x08, 0x81,0x02, 0xB4,
	0x09,0x30, 0x09,0x31, 0x75,0x0C, 0x95,0x02, 0x81,0x06,
	0xC0, 0xC0
};
static const uint8_t kbd[] = {
	0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x75,0x01, 0x95,0x08, 0x81,0x02, 0xC0
};
/* vendor collection with buttons but no X/Y must not count; a gamepad scores below a mouse */
static const uint8_t pad[] = {
	0x05,0x01, 0x09,0x05, 0xA1,0x01, 0x05,0x09, 0x19,0x01, 0x29,0x08, 0x75,0x01, 0x95,0x08, 0x81,0x02,
	0x05,0x01, 0x09,0x30, 0x09,0x31, 0x75,0x08, 0x95,0x02, 0x81,0x02, 0xC0
};
static const uint8_t vend[] = {
	0x06,0x00,0xFF, 0x09,0x01, 0xA1,0x01, 0x05,0x09, 0x19,0x01, 0x29,0x08, 0x75,0x01, 0x95,0x08, 0x81,0x02, 0xC0
};

static void test_hid(void)
{
	struct hid_mouse m;
	uint8_t prev[HID_REPORT_MAX] = { 0 };
	uint8_t junk[96];
	int i, k;

	CHECK(hid_find_mouse(plain, sizeof(plain), &m) == 2);
	CHECK(m.report_id == 0 && m.buttons == 5 && m.btn[0] == 0x1F && m.btn[1] == 0);
	CHECK(m.xy[0] == 0 && m.xy[1] == 0xFF && m.xy[4] == 0xFF && m.xy[5] == 0);

	{
		const uint8_t r0[6] = { 0 }, r1[6] = { 1 }, r2[6] = { 1, 5 }, r3[6] = { 3 }, pad3[6] = { 0xE3 };

		CHECK(!hid_new_press(&m, prev, r0, 6) && !hid_held(prev));
		CHECK(hid_new_press(&m, prev, r1, 6) && hid_held(prev));
		CHECK(!hid_new_press(&m, prev, r2, 6) && hid_held(prev));	/* still held, moving */
		CHECK(hid_has_motion(&m, r2, 6) && !hid_has_motion(&m, r1, 6));
		CHECK(hid_new_press(&m, prev, r3, 6));	/* second button */
		CHECK(!hid_new_press(&m, prev, pad3, 6));	/* padding bits are not buttons */
		CHECK(!hid_new_press(&m, prev, r0, 6) && !hid_held(prev));
		CHECK(hid_new_press(&m, prev, r1, 6));
	}

	CHECK(hid_find_mouse(combo, sizeof(combo), &m) == 2);
	CHECK(m.report_id == 2 && m.buttons == 8 && m.btn[0] == 0 && m.btn[1] == 0xFF && m.btn[2] == 0);
	CHECK(m.xy[2] == 0xFF && m.xy[3] == 0xFF && m.xy[4] == 0xFF && m.xy[5] == 0);
	{
		const uint8_t key[3] = { 1, 1 }, mouse[3] = { 2, 1 };

		CHECK(!hid_is_mouse_report(&m, key, 3) && hid_is_mouse_report(&m, mouse, 3));
	}

	CHECK(hid_find_mouse(kbd, sizeof(kbd), &m) == 0);
	CHECK(hid_find_mouse(pad, sizeof(pad), &m) == 1);
	CHECK(hid_find_mouse(vend, sizeof(vend), &m) == 0);

	/* truncated and random descriptors: only the sanitizers judge */
	for (i = 0; i <= (int)sizeof(combo); i++)
		hid_find_mouse(combo, (uint16_t)i, &m);
	srand(1);
	for (i = 0; i < 300000; i++) {
		uint16_t n = (uint16_t)(rand() % sizeof(junk));
		uint8_t *h = malloc(n + 1u);

		for (k = 0; k < n; k++)
			h[k] = (i & 1) ? (uint8_t)rand() : combo[(size_t)rand() % sizeof(combo)];
		hid_find_mouse(h, n, &m);
		free(h);
	}
}

#define US 144u
static void test_pair(void)
{
	struct pair p;
	double sum = 0, sq = 0;
	uint32_t t = 0xFFFFF000u;	/* the clock wraps during the test */
	int i;

	pair_init(&p, 500000u * US, 5000u * US);
	for (i = 0; i < 2000; i++) {
		uint32_t lat = (uint32_t)(300 + (i * 7919) % 900) * US;

		if (i % 3 == 0) {		/* events delivered in the other order */
			CHECK(!pair_report(&p, t + lat));
			CHECK(pair_edge(&p, t));
		} else {
			CHECK(!pair_edge(&p, t));
			CHECK(!pair_expire(&p, t + 10));
			CHECK(pair_report(&p, t + lat));
		}
		CHECK(p.last == (int32_t)lat);
		sum += lat;
		sq += (double)lat * lat;
		t += 200000u * US;
	}
	CHECK(p.n == 2000 && p.missed == 0 && p.orphan == 0);
	CHECK(fabs(p.mean - sum / 2000) < 1e-3);
	CHECK(abs(pair_stdev_dus(&p, US) - (int)lround(sqrt(sq / 2000 - sum / 2000 * sum / 2000) / 14.4)) <= 1);
	CHECK(pair_dus(p.min, US) >= 3000 && pair_dus(p.max, US) < 12000);

	pair_clear(&p);
	pair_edge(&p, t);			/* missed click */
	CHECK(!pair_expire(&p, t + 499999u * US));
	CHECK(pair_expire(&p, t + 500001u * US));
	CHECK(p.missed == 1 && !p.have_edge);
	pair_edge(&p, t);			/* missed, seen because the next click comes first */
	pair_edge(&p, t + 100000u * US);
	CHECK(p.missed == 2 && pair_report(&p, t + 101000u * US) && p.last == (int32_t)(1000u * US));

	pair_clear(&p);
	pair_report(&p, t);			/* report before the edge: negative latency */
	CHECK(pair_edge(&p, t + 200u * US) && p.last == -(int32_t)(200u * US));
	CHECK(pair_dus(p.last, US) == -2000);
	pair_report(&p, t);			/* report nobody clicked for */
	CHECK(!pair_expire(&p, t + 6000u * US) && p.orphan == 1 && !p.have_rep);

	pair_clear(&p);				/* too far apart: only the older of the two is dropped */
	pair_edge(&p, t);
	CHECK(!pair_report(&p, t - 6000u * US) && p.orphan == 1 && p.missed == 0);
	CHECK(pair_report(&p, t + 700u * US) && p.last == (int32_t)(700u * US));
	pair_report(&p, t);
	CHECK(!pair_edge(&p, t - 600000u * US) && p.orphan == 1 && p.missed == 1);
	CHECK(pair_edge(&p, t - 300u * US) && p.last == (int32_t)(300u * US) && p.n == 2);

	for (i = 0; i < 200000; i++) {		/* integer and floating point agree */
		int32_t v = (int32_t)(((uint32_t)rand() << 16) ^ (uint32_t)rand());

		v = i < 100000 ? i - 50000 : v;
		if (pair_ticks_dus(v, US) != pair_dus(v, US))
			break;
	}
	CHECK(i == 200000);

	pair_clear(&p);				/* identical samples: no rounding noise in stdev */
	for (i = 0; i < 1000; i++) {
		pair_edge(&p, t);
		pair_report(&p, t + 123456u);
	}
	CHECK(pair_stdev_dus(&p, US) == 0 && pair_dus(p.mean, US) == 8573);
}

static uint32_t rnd(uint32_t n)
{
	return (uint32_t)rand() % n;
}

/* The slow and obvious version of hid_new_press, hid_held and hid_has_motion: one bit at a time. */
static int bit(const uint8_t *p, uint32_t b)
{
	return p[b / 8u] >> (b % 8u) & 1;
}

static int ref_press(const uint8_t *btn, uint8_t *prev, const uint8_t *r, uint16_t len)
{
	uint8_t now[HID_REPORT_MAX] = { 0 };
	uint32_t b;
	int hit = 0;

	for (b = 0; b < HID_REPORT_MAX * 8u && b < len * 8u; b++) {
		if (!bit(btn, b) || !bit(r, b))
			continue;
		now[b / 8u] |= (uint8_t)(1u << (b % 8u));
		if (!bit(prev, b))
			hit = 1;
	}
	memcpy(prev, now, sizeof(now));
	return hit;
}

static int ref_any(const uint8_t *mask, const uint8_t *r, uint16_t len)
{
	uint32_t b;

	for (b = 0; b < HID_REPORT_MAX * 8u && b < len * 8u; b++)
		if (bit(mask, b) && bit(r, b))
			return 1;
	return 0;
}

static int ref_held(const uint8_t *prev)
{
	return ref_any(prev, prev, HID_REPORT_MAX);
}

/* Appends one Input item to a descriptor and, if mask is given, its bits to the mask. Fields that do not fit in
 * HID_REPORT_MAX do not count. Returns 1 if any did. */
static int add_input(uint8_t *d, uint16_t *n, uint32_t *off, uint8_t size, uint8_t count, uint8_t flags, uint8_t *mask)
{
	const uint8_t item[] = { 0x75, size, 0x95, count, 0x81, flags };
	uint32_t i, b;
	int any = 0;

	memcpy(d + *n, item, sizeof(item));
	*n = (uint16_t)(*n + sizeof(item));
	for (i = 0; i < count; i++, *off += size) {
		if (mask == 0 || *off + size > HID_REPORT_MAX * 8u)
			continue;
		any = 1;
		for (b = *off; b < *off + size; b++)
			mask[b / 8u] |= (uint8_t)(1u << (b % 8u));
	}
	return any;
}

#define ADD(...) do { const uint8_t x_[] = { __VA_ARGS__ }; memcpy(d + n, x_, sizeof(x_)); n += sizeof(x_); } while (0)
/* Random mouse: buttons, X/Y, wheel and padding in any order and number, other reports in between */
static uint16_t random_mouse(uint8_t *d, struct hid_mouse *want, int *found)
{
	uint16_t n = 0;
	uint32_t off = 0, other = 0, i, items = 1u + rnd(8);
	uint8_t id = rnd(2) ? (uint8_t)(1u + rnd(255)) : 0u, c;

	memset(want, 0, sizeof(*want));
	*found = 0;
	want->report_id = id;
	ADD(0x05,0x01, 0x09,0x02, 0xA1,0x01);
	if (id != 0u) {
		ADD(0x85, id);
		off = 8;
	}
	for (i = 0; i < items; i++) {
		switch (rnd(6)) {
		case 0:
		case 1:
			c = (uint8_t)(1u + rnd(20));
			ADD(0x05,0x09, 0x19,0x01, 0x29, c);
			*found |= add_input(d, &n, &off, 1, c, 0x02, want->btn);
			break;
		case 2:
		case 3:
			c = (uint8_t)(1u + rnd(2));
			ADD(0x05,0x01, 0x09,0x30, 0x09,0x31);
			add_input(d, &n, &off, (uint8_t)(1u + rnd(16)), c, 0x06, want->xy);
			break;
		case 4:
			ADD(0x05,0x01, 0x09,0x38);
			add_input(d, &n, &off, rnd(4) ? (uint8_t)(1u + rnd(12)) : 8, rnd(4) ? 1 : (uint8_t)(1u + rnd(60)),
				  rnd(2) ? 0x06 : 0x03, 0);
			break;
		default:
			if (id != 0u) {
				ADD(0x85, id ^ 0x80u ? id ^ 0x80u : 1u, 0x05,0x01, 0x09,0x30);
				add_input(d, &n, &other, 8, 2, 0x06, 0);
				ADD(0x85, id);
			}
			break;
		}
	}
	ADD(0xC0);
	return n;
}

static void test_hid_random(void)
{
	uint32_t mice = 0, hits = 0, shorter = 0;
	int i, k, j, bad = 0;

	srand(2);
	for (i = 0; i < 60000; i++) {
		uint8_t d[256], prev[HID_REPORT_MAX] = { 0 }, ref[HID_REPORT_MAX] = { 0 };
		struct hid_mouse m = { 0 }, want;
		uint16_t n, len, old = 0;
		int found;

		if (i % 4 != 0) {
			n = random_mouse(d, &want, &found);
			CHECK(hid_find_mouse(d, n, &m) == (found ? 2 : 0));
			if (!found)
				continue;
			if (m.report_id != want.report_id || memcmp(m.btn, want.btn, sizeof(m.btn)) != 0 ||
			    memcmp(m.xy, want.xy, sizeof(m.xy)) != 0)
				bad++;
		} else {			/* damaged: the masks it finds are taken as they are */
			n = sizeof(combo);
			memcpy(d, combo, n);
			for (k = 1 + (int)rnd(4); k > 0; k--)
				d[rnd(n)] = (uint8_t)rand();
			if (hid_find_mouse(d, n, &m) == 0)
				continue;
		}
		mice++;
		for (j = 0; j < 12; j++) {
			uint8_t *r;
			int h;

			len = (uint16_t)(rnd(3) ? rnd(12) : rnd(HID_REPORT_MAX + 12u));
			r = malloc(len + !len);		/* exact size: reading past the end is caught */
			for (k = 0; k < len; k++)
				r[k] = rnd(3) ? (uint8_t)(rand() & rand()) : 0u;
			shorter += len < old;
			old = len;
			h = ref_press(m.btn, ref, r, len);
			hits += (uint32_t)h;
			if ((hid_new_press(&m, prev, r, len) != 0) != h || memcmp(prev, ref, sizeof(ref)) != 0 ||
			    (hid_held(prev) != 0) != ref_held(ref) ||
			    (hid_has_motion(&m, r, len) != 0) != ref_any(m.xy, r, len))
				bad++;
			free(r);
		}
	}
	CHECK(bad == 0);
	CHECK(mice > 20000 && hits > 20000 && shorter > 20000);
}

#define TMS (1000u * US)
static struct hid_mouse mouse;		/* plain[] */

/* One report of the plain[] mouse */
static int rep(struct measure *m, uint32_t t, uint8_t buttons, uint8_t dx)
{
	const uint8_t r[6] = { buttons, dx };

	return measure_report(m, &mouse, t, r, sizeof(r));
}

static void start(struct measure *m, uint8_t motion)
{
	measure_init(m, TMS);
	measure_mode(m, motion);
	measure_device(m, 1);
}

#define COUNTS(a, b, c) (m.pair.n == (a) && m.pair.missed == (b) && m.pair.orphan == (c))

static void test_clicks(uint32_t t)
{
	struct measure m;
	uint32_t i;

	start(&m, 0);
	CHECK(!measure_edge(&m, t, 0) && rep(&m, t + 700u * US, 1, 0));
	CHECK(COUNTS(1, 0, 0) && m.pair.last == (int32_t)(700u * US));
	for (i = 1; i < 10; i++)		/* held: pulses near and far apart */
		CHECK(!measure_edge(&m, t + i * i * 7u * TMS, 0) && !rep(&m, t + i * i * 7u * TMS + US, 1, 3));
	t += 1000u * TMS;
	CHECK(!measure_tick(&m, t, 1) && COUNTS(1, 0, 0));
	CHECK(!rep(&m, t, 0, 0));		/* release, press again */
	CHECK(!measure_edge(&m, t + 10u * TMS, 0) && rep(&m, t + 11u * TMS, 1, 0) && COUNTS(2, 0, 0));

	/* second button while the first is held: neither its edge nor its report counts */
	CHECK(!measure_edge(&m, t + 100u * TMS, 0) && !m.pair.have_edge && !rep(&m, t + 101u * TMS, 3, 0));
	CHECK(!measure_tick(&m, t + 107u * TMS, 1) && COUNTS(2, 0, 0));
	CHECK(!rep(&m, t + 200u * TMS, 0, 0));

	/* report before its edge, although the button is already held by then */
	t += 300u * TMS;
	CHECK(!rep(&m, t, 1, 0) && measure_edge(&m, t + 200u * US, 0) && m.pair.last == -(int32_t)(200u * US));
	CHECK(!measure_edge(&m, t + 300u * US, 0) && !m.pair.have_edge && COUNTS(3, 0, 0));
	rep(&m, t + TMS, 0, 0);

	/* waking up: each pulse less than 50 ms after the one before belongs to the first */
	t += 100u * TMS;
	CHECK(!measure_edge(&m, t, 0) && !measure_edge(&m, t + 10u * TMS, 0) && !measure_edge(&m, t + 59u * TMS, 0));
	CHECK(!measure_edge(&m, t + 109u * TMS - 1u, 0));
	CHECK(rep(&m, t + 120u * TMS, 1, 0) && m.pair.last == (int32_t)(120u * TMS) && COUNTS(4, 0, 0));
	rep(&m, t + 121u * TMS, 0, 0);
	t += 300u * TMS;			/* exactly 50 ms: a new press, the first was missed */
	CHECK(!measure_edge(&m, t, 0) && !measure_edge(&m, t + 50u * TMS, 0) && COUNTS(4, 1, 0));
	CHECK(rep(&m, t + 51u * TMS, 1, 0) && m.pair.last == (int32_t)TMS && COUNTS(5, 1, 0));
	rep(&m, t + 52u * TMS, 0, 0);

	/* missed click: not while reports wait to be read, and told only once */
	t += 300u * TMS;
	measure_edge(&m, t, 0);
	CHECK(!measure_tick(&m, t + 500u * TMS, 1) && !measure_tick(&m, t + 501u * TMS, 0));
	CHECK(measure_tick(&m, t + 501u * TMS, 1) && !measure_tick(&m, t + 502u * TMS, 1) && COUNTS(5, 2, 0));

	/* movement alone, an empty report and buttons that stay down are no clicks */
	t += 600u * TMS;
	measure_edge(&m, t, 0);
	CHECK(!rep(&m, t + US, 0, 5) && !measure_report(&m, &mouse, t + US, 0, 0) && m.pair.have_edge);
	CHECK(rep(&m, t + 2u * TMS, 1, 5) && COUNTS(6, 2, 0));

	/* a second button while one is held, then a pulse of the first one's optical switch: no click of -1 ms */
	CHECK(!rep(&m, t + 3u * TMS, 3, 0) && !m.pair.have_rep && !measure_edge(&m, t + 4u * TMS, 0) && COUNTS(6, 2, 0));
	rep(&m, t + 5u * TMS, 0, 0);

	/* replug: the held button and the pending events are forgotten, the statistics stay */
	CHECK(!rep(&m, t + 6u * TMS, 1, 0) && m.pair.have_rep);
	measure_device(&m, 0);
	CHECK(!m.pair.have_rep && !hid_held(m.prev) && COUNTS(6, 2, 0));
	t += 100u * TMS;
	CHECK(!measure_edge(&m, t, 0) && !m.pair.have_edge);	/* no mouse, no clicks */
	measure_device(&m, 1);
	CHECK(!measure_edge(&m, t + TMS, 0) && rep(&m, t + 2u * TMS, 1, 0) && COUNTS(7, 2, 0));
	rep(&m, t + 3u * TMS, 0, 0);
	measure_edge(&m, t + 100u * TMS, 0);
	measure_device(&m, 0);
	measure_device(&m, 1);
	CHECK(!measure_tick(&m, t + 700u * TMS, 1) && COUNTS(7, 2, 0));

	/* reports with another ID are not looked at */
	{
		struct hid_mouse two;
		const uint8_t key[5] = { 1, 1, 9, 9, 9 }, press[5] = { 2, 1 };

		hid_find_mouse(combo, sizeof(combo), &two);
		t += 1000u * TMS;
		measure_edge(&m, t, 0);
		CHECK(!measure_report(&m, &two, t + US, key, 5) && !m.moving && !hid_held(m.prev));
		CHECK(measure_report(&m, &two, t + 2u * US, press, 5));
	}
}

static void test_motion(uint32_t t)
{
	struct measure m;
	uint32_t i;

	start(&m, 1);
	CHECK(!measure_edge(&m, t, 0) && !rep(&m, t + 100u * US, 1, 0));	/* a click is not a movement */
	CHECK(m.pair.have_edge && rep(&m, t + 900u * US, 1, 4) && m.pair.last == (int32_t)(900u * US));
	for (i = 1; i < 100; i++) {		/* on the move: only the start counts */
		CHECK(!measure_edge(&m, t + i * TMS, 0) && !m.pair.have_edge);
		CHECK(!rep(&m, t + i * TMS + US, 0, 1) && !measure_tick(&m, t + i * TMS + 2u * US, 1));
	}
	CHECK(COUNTS(1, 0, 0));
	t += 99u * TMS + US;			/* the last movement */
	CHECK(!rep(&m, t + 30u * TMS, 0, 0));	/* no movement: does not prolong it */
	measure_tick(&m, t - 1u, 1);		/* a report newer than "now" */
	CHECK(m.moving);
	measure_tick(&m, t + 50u * TMS - 1u, 1);
	CHECK(m.moving && !measure_edge(&m, t + 50u * TMS - 1u, 0) && !m.pair.have_edge);
	/* at the limit it counts, although no tick has said that the movement is over */
	CHECK(!measure_edge(&m, t + 50u * TMS, 0) && m.pair.have_edge);
	CHECK(rep(&m, t + 52u * TMS, 0, 1) && m.pair.last == (int32_t)(2u * TMS) && COUNTS(2, 0, 0));

	/* movement without an edge is no orphan, an edge without movement is missed */
	t += 200u * TMS;
	measure_tick(&m, t, 1);
	CHECK(!rep(&m, t, 0, 1) && !m.pair.have_rep && !measure_tick(&m, t + 60u * TMS, 1));
	measure_edge(&m, t + 60u * TMS, 0);
	CHECK(measure_tick(&m, t + 561u * TMS, 1) && COUNTS(2, 1, 0));

	/* a new mouse is at rest */
	rep(&m, t + 600u * TMS, 0, 1);
	measure_device(&m, 1);
	CHECK(!measure_edge(&m, t + 601u * TMS, 0) && rep(&m, t + 602u * TMS, 0, 1) && COUNTS(3, 1, 0));
}

static void test_hidden(uint32_t t)
{
	struct measure m;

	start(&m, 0);
	CHECK(m.hidden == -1 && m.hidden_n == 0);
	measure_edge(&m, t, 100);
	CHECK(!measure_edge(&m, t + TMS, 7777));	/* ignored pulse: the first edge keeps its own */
	CHECK(rep(&m, t + 2u * TMS, 1, 0) && m.hidden == 100 && m.hidden_n == 1);
	CHECK(!measure_edge(&m, t + 3u * TMS, 7777) && m.hidden == 100);
	rep(&m, t + 4u * TMS, 0, 0);

	t += 100u * TMS;			/* report first, unknown */
	CHECK(!rep(&m, t, 1, 0) && measure_edge(&m, t + US, -1) && m.hidden == -1 && m.hidden_n == 1);
	rep(&m, t + TMS, 0, 0);
	t += 100u * TMS;			/* report first, known */
	CHECK(!rep(&m, t, 1, 0) && measure_edge(&m, t + US, 300) && m.hidden == 300 && m.hidden_n == 2);
	CHECK(fabs(m.hidden_mean - 200) < 1e-9);
	rep(&m, t + TMS, 0, 0);
	t += 100u * TMS;			/* 0 is known; the missed edge before it leaves nothing */
	measure_edge(&m, t, 5000);
	measure_edge(&m, t + 60u * TMS, 0);
	CHECK(rep(&m, t + 61u * TMS, 1, 0) && m.hidden == 0 && m.hidden_n == 3 && m.pair.missed == 1);
	CHECK(fabs(m.hidden_mean - 400 / 3.0) < 1e-9 && m.pair.n == 4);
	rep(&m, t + 62u * TMS, 0, 0);

	t += 200u * TMS;			/* clear with an edge pending */
	measure_edge(&m, t, 4000);
	measure_clear(&m);
	CHECK(m.hidden == -1 && m.hidden_n == 0 && m.hidden_mean == 0.0 && COUNTS(0, 0, 0));
	CHECK(!rep(&m, t + US, 1, 0) && m.hidden_n == 0);
	CHECK(measure_edge(&m, t + 2u * US, 50) && m.hidden == 50 && m.hidden_mean == 50.0);
	rep(&m, t + TMS, 0, 0);

	t += 200u * TMS;			/* replug with an edge pending */
	measure_edge(&m, t, 4000);
	measure_device(&m, 0);
	measure_edge(&m, t + US, 4000);
	measure_device(&m, 1);
	CHECK(!rep(&m, t + 2u * US, 1, 0) && m.hidden_n == 1);
	CHECK(measure_edge(&m, t + 3u * US, -1) && m.hidden == -1 && m.hidden_n == 1 && m.hidden_mean == 50.0);

	measure_mode(&m, 1);			/* motion: never known */
	CHECK(m.hidden_n == 0);
	t += 200u * TMS;
	measure_edge(&m, t, 100);
	CHECK(rep(&m, t + US, 0, 1) && m.hidden == -1 && m.hidden_n == 0 && m.hidden_mean == 0.0);
	measure_mode(&m, 0);
	measure_device(&m, 1);
	t += 200u * TMS;
	measure_edge(&m, t, 60);
	CHECK(rep(&m, t + US, 1, 0) && m.hidden == 60 && m.hidden_n == 1);
}

/* The rules as they were in main.c before measure.c, on the slow HID reference. Hidden time is new: here the plain
 * sum. Queue handling is left out, the events come one by one. */
struct old {
	struct pair pr;
	uint8_t prev[HID_REPORT_MAX];
	uint8_t motion, moving, ready;
	uint32_t last_motion, last_edge;
	int32_t edge_hidden, hidden;
	uint32_t known;
	double sum;
};

static int old_sample(struct old *o, int hit)
{
	if (hit) {
		o->hidden = o->motion ? -1 : o->edge_hidden;
		if (o->hidden >= 0) {
			o->known++;
			o->sum += o->hidden;
		}
	}
	return hit;
}

static int old_report(struct old *o, uint32_t t, const uint8_t *r, uint16_t len)
{
	int hit;

	if (len == 0u || (mouse.report_id != 0u && r[0] != mouse.report_id))
		return 0;
	hit = !ref_held(o->prev);	/* changed on purpose: the old code let a second button wait for an edge */
	hit &= ref_press(mouse.btn, o->prev, r, len);
	if (ref_any(mouse.xy, r, len)) {
		o->moving = 1;
		o->last_motion = t;
		if (o->motion)
			hit = o->pr.have_edge;
	} else if (o->motion) {
		hit = 0;
	}
	return old_sample(o, hit && pair_report(&o->pr, t));
}

static int old_edge(struct old *o, uint32_t t, int32_t hidden)
{
	uint32_t gap = t - o->last_edge;
	int ignored;

	o->last_edge = t;
	if (!o->ready)
		ignored = 1;
	else if (o->motion)
		/* changed on purpose: judged by the edge's own time, not by when the main loop got round to it */
		ignored = o->moving && (int32_t)(t - o->last_motion) < (int32_t)(50u * TMS);
	else
		ignored = (ref_held(o->prev) && !o->pr.have_rep) || (o->pr.have_edge && gap < 50u * TMS);
	if (ignored)
		return 0;
	o->edge_hidden = hidden;
	return old_sample(o, pair_edge(&o->pr, t));
}

static int old_tick(struct old *o, uint32_t now, int all_read)
{
	int miss = all_read && pair_expire(&o->pr, now);

	if (o->moving && (int32_t)(now - o->last_motion) >= (int32_t)(1000u * TMS))
		o->moving = 0;
	return miss;
}

static void old_clear(struct old *o)
{
	pair_clear(&o->pr);
	o->hidden = -1;
	o->known = 0;
	o->sum = 0;
}

/* Same random events into both. Times cluster around the limits, in both orders; the clock wraps every 30 s. */
static void test_against_old(const uint8_t *desc, uint16_t dlen, int events)
{
	static const uint32_t limit[] = { 0, 5u * TMS, 50u * TMS, 500u * TMS };
	struct measure m;
	struct old o = { 0 };
	uint32_t now = 0xFFFF0000u, wraps = 0, total[2] = { 0 }, missed = 0, orphan = 0, known = 0, t;
	uint8_t r[8] = { 0 };
	int i, a, b;

	CHECK(hid_find_mouse(desc, dlen, &mouse) == 2);
	measure_init(&m, TMS);
	pair_init(&o.pr, 500u * TMS, 5u * TMS);
	old_clear(&o);
	for (i = 0; i < events; i++) {
		uint32_t what = rnd(1000), was = now;
		uint16_t len;
		int32_t hid;

		switch (rnd(8)) {
		case 0: case 1: now += limit[rnd(4)] + rnd(3) - 1u; break;
		case 2: now += rnd(600u * TMS); break;
		case 3: case 4: now += rnd(20u * TMS); break;
		default: now += rnd(TMS); break;
		}
		wraps += now < was && was - now > 0x80000000u;
		/* mostly now; sometimes fed late, or a little newer than the last "now" */
		t = rnd(3) ? now : rnd(4) ? now - rnd(6u * TMS) : rnd(2) ? now + rnd(TMS) : now - 5u * TMS + rnd(3) - 1u;
		a = b = 0;
		if (what < 300u) {
			hid = rnd(3) ? (int32_t)rnd(100000) : -1;
			a = measure_edge(&m, t, hid);
			b = old_edge(&o, t, hid);
		} else if (what < 650u) {
			r[0] = mouse.report_id != 0u && rnd(10) ? mouse.report_id : (uint8_t)rnd(4);
			if (rnd(2))
				r[mouse.report_id != 0u] = rnd(3) ? 0u : (uint8_t)(1u << rnd(8));
			memset(r + 2, 0, 6);
			if (rnd(4) == 0u)
				r[2 + rnd(4)] = (uint8_t)rand();
			len = (uint16_t)(rnd(10) ? 6u : rnd(9));
			a = measure_report(&m, &mouse, t, r, len);
			b = old_report(&o, t, r, len);
		} else if (what < 993u) {
			uint8_t all = rnd(4) != 0u;

			a = measure_tick(&m, now, all);
			b = old_tick(&o, now, all);
			CHECK(a == b);
			a = b = 0;		/* no sample */
		} else if (what < 996u) {
			o.ready = rnd(4) != 0u;		/* as main() did when usbh_service() reported a change */
			o.moving = o.pr.have_edge = o.pr.have_rep = 0;
			memset(o.prev, 0, sizeof(o.prev));
			measure_device(&m, o.ready);
		} else {
			missed += o.pr.missed;
			orphan += o.pr.orphan;
			old_clear(&o);
			if (what < 998u) {
				measure_clear(&m);
			} else {
				o.motion ^= 1u;
				measure_mode(&m, o.motion);
			}
		}
		total[o.motion] += (uint32_t)b;
		known += b && o.hidden >= 0;
		CHECK(a == b);
		if (m.pair.n != o.pr.n || m.pair.missed != o.pr.missed || m.pair.orphan != o.pr.orphan ||
		    m.pair.last != o.pr.last || m.pair.min != o.pr.min || m.pair.max != o.pr.max ||
		    m.hidden != o.hidden || m.hidden_n != o.known ||
		    fabs(m.hidden_mean - (o.known ? o.sum / o.known : 0.0)) > 1e-3) {
			CHECK(!"measure.c and the old main.c agree");
			printf("  event %d, %s\n", i, o.motion ? "motion" : "clicks");
			return;
		}
	}
	/* the streams must have had something to say */
	CHECK(total[0] > 10000 && total[1] > 5000 && missed > 5000 && orphan > 5000 && known > 5000 && wraps > 100);
}

int main(void)
{
	/* 0, just before the wrap (at several points of the tests), and where the sign flips */
	static const uint32_t t0[] = { 0, 0u - 1u, 0u - 50u * US, 0u - 1500u * TMS, 0u - 2500u * TMS, 0x7FFFFFF0u };
	uint32_t i;

	test_hid();
	test_hid_random();
	test_pair();
	hid_find_mouse(plain, sizeof(plain), &mouse);
	for (i = 0; i < sizeof(t0) / sizeof(t0[0]); i++) {
		test_clicks(t0[i]);
		test_motion(t0[i]);
		test_hidden(t0[i]);
	}
	srand(3);
	test_against_old(plain, sizeof(plain), 1000000);
	test_against_old(combo, sizeof(combo), 1000000);
	printf("core: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}
