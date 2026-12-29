#include "hid.h"

#include <string.h>

#define MAX_IDS    16u
#define MAX_USAGES 16u
#define MAX_PUSH   4u
#define MAX_BITS   (HID_REPORT_MAX * 8u)

struct globals {
	uint16_t page;
	uint32_t size;
	uint32_t count;
	uint8_t id;
};

struct locals {
	uint32_t usage[MAX_USAGES];	/* page << 16 | usage; page 0 = use the global page */
	uint8_t n;
	uint32_t min, max;
	uint8_t have_range;
};

static uint32_t field_usage(const struct globals *g, const struct locals *l, uint32_t i)
{
	uint32_t u;

	if (l->have_range) {
		u = l->min + i;
		if (u > l->max)
			u = l->max;
	} else if (l->n != 0u) {
		u = l->usage[i < l->n ? i : l->n - 1u];
	} else {
		return 0;
	}
	return (u >> 16) != 0u ? u : ((uint32_t)g->page << 16) | u;
}

/* One pass over the descriptor, collecting the fields of one report ID. want_id < 0 means "find it": the first
 * report with button bits (inside a Mouse collection if need_mouse). */
static int scan(const uint8_t *d, uint16_t len, int want_id, int need_mouse, struct hid_mouse *out)
{
	struct globals g = { 0 }, stack[MAX_PUSH];
	struct locals l = { 0 };
	uint32_t bits[MAX_IDS] = { 0 };
	uint8_t ids[MAX_IDS], nids = 0, sp = 0, depth = 0, in_mouse = 0;
	uint16_t p = 0;

	while (p < len) {
		uint8_t pre = d[p++];
		uint8_t n = pre & 3u, k, slot;
		uint32_t v = 0;

		if (pre == 0xFEu) {			/* long item: skip */
			if (p + 1u >= len)
				break;
			p = (uint16_t)(p + 2u + d[p]);
			continue;
		}
		n = n == 3u ? 4u : n;
		if (p + n > len)
			break;
		for (k = 0; k < n; k++)
			v |= (uint32_t)d[p + k] << (8u * k);
		p = (uint16_t)(p + n);

		switch (pre & 0xFCu) {
		case 0x04: g.page = (uint16_t)v; break;
		case 0x74: g.size = v; break;
		case 0x94: g.count = v; break;
		case 0x84: g.id = (uint8_t)v; break;
		case 0xA4:
			if (sp < MAX_PUSH)
				stack[sp++] = g;
			break;
		case 0xB4:
			if (sp > 0u)
				g = stack[--sp];
			break;
		case 0x08:
			if (l.n < MAX_USAGES)
				l.usage[l.n++] = v;
			break;
		case 0x18: l.min = v; l.have_range = 1; break;
		case 0x28: l.max = v; l.have_range = 1; break;
		case 0xA0:				/* Collection */
			if (depth == 0u)
				in_mouse = field_usage(&g, &l, 0) == 0x00010002u;
			depth++;
			memset(&l, 0, sizeof(l));
			break;
		case 0xC0:				/* End Collection */
			if (depth > 0u && --depth == 0u)
				in_mouse = 0;
			memset(&l, 0, sizeof(l));
			break;
		case 0x80: {				/* Input */
			uint32_t i, b, off;

			for (slot = 0; slot < nids && ids[slot] != g.id; slot++) {
			}
			if (slot == nids) {
				if (nids == MAX_IDS)
					return 0;
				ids[nids++] = g.id;
			}
			off = bits[slot] + (g.id != 0u ? 8u : 0u);
			if (g.size > 0xFFFFu || g.count > 0xFFFFu)
				return 0;
			bits[slot] += g.size * g.count;
			if (bits[slot] > 0x10000u)	/* far past what we look at; keeps the sums in range */
				bits[slot] = 0x10000u;
			if ((v & 3u) == 2u && g.size != 0u) {		/* Data, Variable */
				for (i = 0; i < g.count && off + (i + 1u) * g.size <= MAX_BITS; i++) {
					uint32_t u = field_usage(&g, &l, i);
					uint8_t is_btn = (u >> 16) == 9u && (u & 0xFFFFu) != 0u;
					uint8_t is_xy = u == 0x00010030u || u == 0x00010031u;

					if (is_btn && want_id < 0 && (in_mouse || !need_mouse))
						return g.id + 1;
					if (!(is_btn || is_xy) || want_id != (int)g.id)
						continue;
					if (is_btn)
						out->buttons = (uint8_t)(out->buttons + g.size);
					for (b = off + i * g.size; b < off + (i + 1u) * g.size; b++)
						(is_btn ? out->btn : out->xy)[b / 8u] |= (uint8_t)(1u << (b % 8u));
				}
			}
			memset(&l, 0, sizeof(l));
			break;
		}
		case 0x90:				/* Output, Feature: only end the local items */
		case 0xB0:
			memset(&l, 0, sizeof(l));
			break;
		default:
			break;
		}
	}
	return 0;
}

static void range(const uint8_t *mask, uint8_t *from, uint8_t *to)
{
	uint8_t k;

	*from = *to = 0;
	for (k = 0; k < HID_REPORT_MAX; k++) {
		if (mask[k] == 0u)
			continue;
		if (*to == 0u)
			*from = k;
		*to = (uint8_t)(k + 1u);
	}
}

int hid_find_mouse(const uint8_t *desc, uint16_t len, struct hid_mouse *out)
{
	int score, id;

	for (score = 2; score > 0; score--) {
		id = scan(desc, len, -1, score == 2, out) - 1;
		if (id < 0)
			continue;
		memset(out, 0, sizeof(*out));
		out->report_id = (uint8_t)id;
		scan(desc, len, id, 0, out);
		range(out->btn, &out->btn_from, &out->btn_to);
		range(out->xy, &out->xy_from, &out->xy_to);
		return score == 2 ? 2 : out->xy_to != 0u;
	}
	return 0;
}

int hid_is_mouse_report(const struct hid_mouse *m, const uint8_t *r, uint16_t len)
{
	return len != 0u && (m->report_id == 0u || r[0] == m->report_id);
}

int hid_new_press(const struct hid_mouse *m, uint8_t *prev, const uint8_t *r, uint16_t len)
{
	uint8_t hit = 0, held = 0, cur;
	uint16_t k;

	for (k = m->btn_from; k < m->btn_to; k++) {
		cur = k < len ? (uint8_t)(r[k] & m->btn[k]) : 0u;
		hit |= (uint8_t)(cur & ~prev[k]);
		held |= prev[k];
		prev[k] = cur;
	}
	return hit == 0u ? 0 : held == 0u ? 1 : 2;
}

int hid_held(const uint8_t *prev)
{
	uint8_t any = 0;
	uint32_t k;

	for (k = 0; k < HID_REPORT_MAX; k++)
		any |= prev[k];
	return any != 0u;
}

int hid_has_motion(const struct hid_mouse *m, const uint8_t *r, uint16_t len)
{
	uint8_t any = 0;
	uint16_t k;

	for (k = m->xy_from; k < len && k < m->xy_to; k++)
		any |= (uint8_t)(r[k] & m->xy[k]);
	return any != 0u;
}
