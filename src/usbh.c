/* USBHS in host mode. There is one transaction engine. The main loop owns it (interrupt off, polled) while it
 * enumerates; after that the interrupt owns it and does nothing but interrupt-IN polling, so nothing competes with
 * the reports being timed. No hubs. */
#include "usbh.h"

#include <string.h>

#include "prof.h"
#include "system.h"

enum {
	PID_OUT = 0x1, PID_ACK = 0x2, PID_DATA0 = 0x3, PID_NYET = 0x6, PID_IN = 0x9, PID_NAK = 0xA, PID_DATA1 = 0xB,
	PID_SETUP = 0xD, PID_STALL = 0xE,
};

#define RING     64u		/* 8 ms at 8 kHz */
#define MAX_ITF  6u
#define CFG_MAX  1024u
/* A transaction that has not ended by then never will. Looked at with every SOF: a bit less than 2 ms, or one that began
 * shortly after a SOF would get a frame more. */
#define HUNG_TIME US(1890)
#define HUNG_MAX 3u

struct usbh_dev g_dev;

static enum usbh_state state;
static uint8_t tries;
static uint32_t force;

typedef uint32_t __attribute__((may_alias)) word;

static struct usbh_report ring[RING];

static uint8_t rxbuf[1024] __attribute__((aligned(4)));	/* largest interrupt packet a device may declare */
static uint8_t cfg[CFG_MAX] __attribute__((aligned(4)));
static uint8_t setup[8] __attribute__((aligned(4)));
static uint16_t ep0_mps;

/* Polling state, owned by the interrupt while READY. All in one place, so that one base register reaches it, and in
 * whole words, which have the shortest instructions. */
struct pipe {
	uint32_t due, interval;		/* microframes */
	uint32_t token, ctrl;		/* ready for HS_EP_PID and HS_RX_CTRL; ctrl holds the data toggle */
	uint32_t mps, stalled, hung;
};
static struct {
	struct pipe *end, *cur;		/* cur: polled last, HS_RX_MAX_LEN is set for it */
	uint32_t busy, start;		/* a transaction runs, since */
	uint32_t mf, mf_step;		/* microframes, counted by SOF interrupts */
	const word *btn_at;		/* the word of rxbuf with the buttons, */
	uint32_t btn_mask, btn_last;	/* their bits, and the last ones queued */
	uint32_t btn_end;		/* a shorter report does not have all buttons */
	uint32_t report_id;
	volatile uint32_t all;		/* queue every report */
	volatile uint32_t stop;		/* the mouse left or stalled: polling is over */
	volatile uint32_t head, tail;
	struct usbh_count count;
	/* The interrupt-IN endpoint of every HID interface, the mouse first. The reports of the others are thrown away, but
	 * a PC takes them too, and some receivers reset themselves when nobody does. */
	struct pipe pipes[MAX_ITF];
} hot;

/* ---- polling, interrupt side ---- */

static inline __attribute__((always_inline)) void push(uint32_t t, uint32_t n)
{
	uint32_t h = hot.head;
	struct usbh_report *r = &ring[h % RING];
	word *d = (word *)r->data;
	const word *s = (const word *)rxbuf, *e;

	if (h - hot.tail >= RING) {
		hot.count.overruns++;
		return;
	}
	if (n > HID_REPORT_MAX)
		n = HID_REPORT_MAX;
	r->t = t;
	r->len = (uint8_t)n;
	for (e = s + (n + 3u) / 4u; s < e;)
		*d++ = *s++;
	/* Must stay what measure.c remembers: other report IDs change nothing, bytes a short report lacks count as 0. */
	if (n != 0u && (hot.report_id == 0u || rxbuf[0] == hot.report_id)) {
		uint32_t at = (uint32_t)((const uint8_t *)hot.btn_at - rxbuf), v = *hot.btn_at;

		if (n < at + 4u)
			v = n > at ? v & ((1u << (8u * (n - at))) - 1u) : 0u;
		hot.btn_last = v;
	}
	__asm__ volatile("" ::: "memory");
	hot.head = h + 1u;
}

/* A moving mouse sends 8,000 reports a second, and all but a few say nothing new about its buttons. While clicks are
 * timed those end here. */
static inline __attribute__((always_inline)) void got_report(uint32_t t, uint32_t n)
{
	hot.count.reports++;
	if (LIKELY(!hot.all) && ((hot.report_id != 0u && rxbuf[0] != hot.report_id) ||
				 (n >= hot.btn_end && ((*hot.btn_at ^ hot.btn_last) & hot.btn_mask) == 0u)))
		return;
	push(t, n);
}

/* The transaction of hot.cur has ended. */
static inline __attribute__((always_inline)) void got_answer(uint32_t t, uint32_t st, uint32_t n)
{
	struct pipe *p = hot.cur;
	uint32_t pid = st & 0x0Fu, mouse = p == hot.pipes;

	if (UNLIKELY(!hot.busy))
		return;
	hot.busy = 0;
	if (UNLIKELY(!mouse))
		p->hung = 0;
	if (pid == PID_NAK) {
		if (LIKELY(mouse))
			hot.count.naks++;
	} else if (pid == PID_DATA0 || pid == PID_DATA1) {
		if (LIKELY(st & HS_IS_TOG_OK)) {
			p->ctrl ^= HS_TOG_DATA1;
			if (LIKELY(mouse))
				got_report(t, n);
		} else if (mouse) {
			hot.count.dups++;	/* our ACK was lost, the device repeated itself */
		}
	} else if (pid == PID_STALL) {
		p->stalled = 1;
		hot.stop |= mouse;
	} else if (mouse) {
		hot.count.errors++;
	}
}

/* The running transaction will not end by itself any more. */
static COLD void give_up(void)
{
	HS_EP_PID = 0;
	hot.busy = 0;
	/* Each time costs the mouse 16 polls, so the others get three chances. */
	if (hot.cur == hot.pipes)
		hot.count.errors++;
	else if (++hot.cur->hung == HUNG_MAX)
		hot.cur->stalled = 1;
}

static inline __attribute__((always_inline)) void poll(uint32_t t)
{
	uint32_t fg = HS_INT_FG_READ;
	struct pipe *p;

	if (fg & HS_IF_XFER) {
		uint32_t st = HS_INT_ST, n = HS_RX_LEN;

		HS_EP_PID = 0;
		HS_INT_FG = HS_IF_XFER;
		DMA_BARRIER();
		got_answer(t, st, n);
	}
	if (fg & HS_IF_SOF) {
		HS_INT_FG = HS_IF_SOF;
		hot.mf += hot.mf_step;
	}
	if (UNLIKELY(fg & HS_IF_DETECT)) {
		HS_INT_FG = HS_IF_DETECT;
		if (!(HS_MIS_ST & HS_MS_ATTACH)) {
			HS_EP_PID = 0;
			hot.busy = 0;
			hot.stop = 1;
		}
	}
	if (UNLIKELY(hot.stop))
		return;
	if (UNLIKELY(hot.busy)) {
		if (t - hot.start >= HUNG_TIME)
			give_up();	/* and the port gets until the next SOF to come to rest */
		return;
	}
	/* The mouse is polled right after SOF, the other endpoints one by one after it, so they never delay it. */
	for (p = hot.pipes; (int32_t)(hot.mf - p->due) < 0 || p->stalled;)
		if (++p == hot.end)
			return;
	/* If the next SOF is about to go out, its interrupt will come back here. */
	if (!(fg & HS_IF_SOF) && (HS_MIS_ST & HS_MS_SOF_PRES))
		return;
	p->due = hot.mf + p->interval;
	if (UNLIKELY(hot.cur != p)) {
		hot.cur = p;
		HS_RX_MAX_LEN = (uint16_t)p->mps;
	}
	hot.start = t;
	hot.busy = 1;
	HS_RX_CTRL = (uint8_t)p->ctrl;
	DMA_BARRIER();
	HS_EP_PID = (uint8_t)p->token;
}

const struct usbh_report *usbh_report_peek(void)
{
	if (hot.tail == hot.head)
		return 0;
	__asm__ volatile("" ::: "memory");
	return &ring[hot.tail % RING];
}

void usbh_report_done(void)
{
	__asm__ volatile("" ::: "memory");
	hot.tail++;
}

/* ---- control transfers, main side ---- */

static int attached(void)
{
	return (HS_MIS_ST & HS_MS_ATTACH) != 0u;
}

/* One transaction. Returns the PID the device answered with, 0 for no answer. */
static uint8_t transact(uint8_t pid, uint8_t toggle, uint8_t *tog_ok)
{
	uint32_t t0 = ticks();
	uint8_t st;

	while ((HS_MIS_ST & HS_MS_SOF_PRES) && ticks() - t0 < US(50)) {
	}
	HS_RX_CTRL = HS_TX_CTRL = toggle ? HS_TOG_DATA1 : 0u;
	HS_INT_FG = HS_IF_XFER;
	DMA_BARRIER();
	HS_EP_PID = (uint8_t)(pid << 4);
	t0 = ticks();
	while (!(HS_INT_FG & HS_IF_XFER)) {
		if (ticks() - t0 > MS(2)) {
			HS_EP_PID = 0;
			return 0;
		}
	}
	HS_EP_PID = 0;
	DMA_BARRIER();
	st = HS_INT_ST;
	*tog_ok = (st & HS_IS_TOG_OK) != 0u;
	return st & 0x0Fu;
}

/* Repeats one packet until it gets through. 0 = ok, -1 = failed, -2 = stalled. */
static int packet(uint8_t pid, uint8_t toggle, uint32_t t0)
{
	uint8_t silent = 0, tog_ok, r;

	for (;;) {
		if (!attached() || ticks() - t0 > MS(1000))
			return -1;
		r = transact(pid, toggle, &tog_ok);
		if (pid == PID_IN ? (r == PID_DATA0 || r == PID_DATA1) && tog_ok : r == PID_ACK || r == PID_NYET)
			return 0;
		if (r == PID_STALL)
			return -2;
		if (r == 0u && ++silent == 3u)
			return -1;
		delay_us(20);
	}
}

/* Control transfer without an OUT data stage (nothing here needs one). Returns the byte count or < 0. */
static int control(uint8_t type, uint8_t req, uint16_t val, uint16_t idx, uint8_t *buf, uint16_t len)
{
	uint32_t t0 = ticks();
	uint16_t done = 0, want, got;
	uint8_t toggle = 1;
	int e;

	setup[0] = type;
	setup[1] = req;
	setup[2] = (uint8_t)val;
	setup[3] = (uint8_t)(val >> 8);
	setup[4] = (uint8_t)idx;
	setup[5] = (uint8_t)(idx >> 8);
	setup[6] = (uint8_t)len;
	setup[7] = (uint8_t)(len >> 8);
	HS_TX_DMA = (uint32_t)(uintptr_t)setup;
	HS_TX_LEN = 8;
	e = packet(PID_SETUP, 0, t0);
	HS_TX_LEN = 0;
	if (e < 0)
		return e;

	while (done < len) {
		want = (uint16_t)(len - done);
		if (want > ep0_mps)
			want = ep0_mps;
		HS_RX_DMA = (uint32_t)(uintptr_t)(buf + done);
		HS_RX_MAX_LEN = want;
		e = packet(PID_IN, toggle, t0);
		if (e < 0)
			return e;
		got = HS_RX_LEN;
		if (got > want)
			return -1;
		done = (uint16_t)(done + got);
		toggle ^= 1u;
		if (got < ep0_mps)
			break;
	}
	/* status stage, always DATA1: the other direction, or IN when there was no data */
	HS_RX_DMA = (uint32_t)(uintptr_t)rxbuf;
	HS_RX_MAX_LEN = 64;
	e = packet(len != 0u ? PID_OUT : PID_IN, 1, t0);
	return e < 0 ? e : done;
}

static int get_desc(uint8_t recipient, uint8_t type, uint8_t index, uint16_t idx, uint8_t *buf, uint16_t len)
{
	return control((uint8_t)(0x80u | recipient), 6, (uint16_t)((type << 8) | index), idx, buf, len);
}

/* ---- enumeration ---- */

struct itf {
	uint8_t num, ep, binterval;
	uint16_t mps, rlen;
};

/* HID interfaces (alternate setting 0) that have a report descriptor and an interrupt IN endpoint */
static uint8_t find_hid(const uint8_t *d, uint16_t len, struct itf *out)
{
	uint8_t n = 0, open = 0;
	uint16_t p = 0;

	while (p + 2u <= len && d[p] >= 2u && p + d[p] <= len) {
		const uint8_t *x = &d[p];

		p = (uint16_t)(p + x[0]);
		if (x[1] == 4u && x[0] >= 9u) {
			if (open && out[n].ep != 0u && out[n].rlen != 0u)
				n++;
			open = x[5] == 3u && x[3] == 0u && n < MAX_ITF;
			if (open) {
				memset(&out[n], 0, sizeof(out[n]));
				out[n].num = x[2];
			}
		} else if (open && x[1] == 0x21u && x[0] >= 9u && x[6] == 0x22u) {
			out[n].rlen = (uint16_t)(x[7] | (x[8] << 8));
		} else if (open && x[1] == 5u && x[0] >= 7u && (x[2] & 0x80u) && (x[3] & 3u) == 3u &&
			   out[n].ep == 0u) {
			out[n].ep = x[2] & 0x0Fu;
			out[n].mps = (uint16_t)((x[4] | (x[5] << 8)) & 0x7FFu);
			out[n].binterval = x[6];
		}
	}
	if (open && out[n].ep != 0u && out[n].rlen != 0u)
		n++;
	return n;
}

static void read_name(uint8_t index)
{
	int n, k, o = 0;

	n = index != 0u ? get_desc(0, 3, index, 0x0409, rxbuf, 255) : 0;
	for (k = 2; k + 1 < n && o < (int)sizeof(g_dev.name) - 1; k += 2)
		g_dev.name[o++] = rxbuf[k + 1] == 0u && rxbuf[k] >= 0x20u && rxbuf[k] < 0x7Fu ? (char)rxbuf[k] : '?';
	g_dev.name[o] = 0;
}

static uint16_t interval_mf(uint8_t speed, uint8_t b)
{
	uint32_t mf;

	if (b == 0u)
		b = 1;
	if (speed == USBH_HIGH)
		mf = 1u << ((b > 13u ? 13u : b) - 1u);
	else
		mf = 8u * b;
	return (uint16_t)mf;
}

static void add_pipe(const struct itf *i)
{
	if (i->mps != 0u && i->mps <= sizeof(rxbuf))
		*hot.end++ = (struct pipe){ .token = (uint8_t)((PID_IN << 4) | i->ep), .mps = i->mps,
					     .interval = interval_mf(g_dev.speed, i->binterval) };
}

/* Returns 0 or the name of the step that failed. */
static const char *enumerate(void)
{
	struct itf itf[MAX_ITF];
	struct hid_mouse m;
	uint8_t n, k, cfg_value, mouse = 0;
	int score, best = 0, len;

	memset(&g_dev, 0, sizeof(g_dev));
	HS_DEV_AD = 0;
	HS_HOST_CTRL = HS_UH_PHY_ON | HS_UH_BUS_RESET;
	delay_ms(50);
	HS_HOST_CTRL = HS_UH_PHY_ON;
	delay_ms(1);
	if (!attached())
		return "device left during reset";
	g_dev.speed = HS_SPEED_TYPE & 3u;	/* after the reset: includes the high-speed chirp */
	HS_HOST_CTRL = HS_UH_PHY_ON | HS_UH_SOF_EN;
	delay_ms(20);

	ep0_mps = g_dev.speed == USBH_LOW ? 8 : 64;
	/* A wireless receiver may still be starting up: another reset would only make it start again. */
	for (k = 0; get_desc(0, 1, 0, 0, rxbuf, 8) != 8; delay_ms(100))
		if (++k == 5u || !attached())
			return "no answer to the first descriptor request";
	ep0_mps = rxbuf[7];
	if (ep0_mps != 8u && ep0_mps != 16u && ep0_mps != 32u && ep0_mps != 64u)
		return "bad endpoint 0 size";
	if (control(0x00, 5, 1, 0, 0, 0) < 0)
		return "SET_ADDRESS";
	delay_ms(5);
	HS_DEV_AD = 1;
	if (get_desc(0, 1, 0, 0, rxbuf, 18) != 18)
		return "device descriptor";
	g_dev.vid = (uint16_t)(rxbuf[8] | (rxbuf[9] << 8));
	g_dev.pid = (uint16_t)(rxbuf[10] | (rxbuf[11] << 8));
	read_name(rxbuf[15]);

	if (get_desc(0, 2, 0, 0, cfg, 9) != 9)
		return "configuration descriptor";
	len = cfg[2] | (cfg[3] << 8);
	if (len > (int)CFG_MAX)
		len = CFG_MAX;
	len = get_desc(0, 2, 0, 0, cfg, (uint16_t)len);
	if (len < 9)
		return "configuration descriptor";
	cfg_value = cfg[5];
	n = find_hid(cfg, (uint16_t)len, itf);
	if (n == 0u)
		return "no HID interface (hubs are not supported)";
	if (control(0x00, 9, cfg_value, 0, 0, 0) < 0)
		return "SET_CONFIGURATION";

	/* No SET_IDLE: XLAT found that Logitech's high-speed receiver (046d:c54d) resets itself every 2 s after one. No
	 * SET_PROTOCOL either: after a reset a device uses the report protocol (HID 1.11, 7.2.6). */
	for (k = 0; k < n; k++) {
		if (itf[k].rlen > CFG_MAX)
			continue;
		len = get_desc(1, 0x22, 0, itf[k].num, cfg, itf[k].rlen);
		score = len > 0 ? hid_find_mouse(cfg, (uint16_t)len, &m) : 0;
		if (score > best && itf[k].mps != 0u && itf[k].mps <= sizeof(rxbuf)) {
			best = score;
			mouse = k;
			g_dev.mouse = m;
			g_dev.itf = itf[k].num;
			g_dev.interval = interval_mf(g_dev.speed, itf[k].binterval);
		}
	}
	if (best == 0)
		return "no mouse buttons in any report descriptor";
	hot.end = hot.pipes;
	add_pipe(&itf[mouse]);
	for (k = 0; k < n; k++)
		if (k != mouse)
			add_pipe(&itf[k]);
	return 0;
}

/* ---- main-loop side ---- */

static void engine_stop(void)
{
	uint32_t t0 = ticks();

	irq_off(IRQ_USBHS);
	HS_INT_EN = 0;
	HS_EP_PID = 0;
	while (!(HS_MIS_ST & HS_MS_SIE_FREE) && ticks() - t0 < MS(1)) {
	}
	HS_INT_FG = 0xFF;
	hot.head = hot.tail = 0;
}

ISR void usbh_isr(void)
{
	uint32_t t = ticks();		/* first: this is the report's timestamp */

	poll(t);
	PROF_END(PROF_USBH, t);
}

/* Tells the interrupt which bits of a report are buttons. */
static void set_filter(const struct hid_mouse *m)
{
	uint8_t k, w = m->btn_from / 4u;

	hot.btn_at = (const word *)rxbuf + w;
	hot.btn_end = m->btn_to;
	hot.btn_mask = hot.btn_last = 0;
	for (k = 0; k < 4u; k++)
		hot.btn_mask |= (uint32_t)m->btn[4u * w + k] << (8u * k);
	if (m->btn_to > 4u * w + 4u)			/* buttons in more than one word: queue every report */
		hot.btn_end = 0xFFFFFFFFu;
	hot.report_id = m->report_id;
}

static void polling_start(void)
{
	struct pipe *p;

	hot.count = (struct usbh_count){ 0 };
	set_filter(&g_dev.mouse);
	hot.busy = hot.stop = 0;
	hot.mf = 0;
	hot.mf_step = g_dev.speed == USBH_HIGH ? 1u : 8u;	/* SOF: every microframe, or every ms */
	hot.cur = hot.pipes;
	HS_RX_MAX_LEN = (uint16_t)hot.pipes[0].mps;
	HS_RX_DMA = (uint32_t)(uintptr_t)rxbuf;
	HS_TX_LEN = 0;
	for (p = hot.pipes; p != hot.end; p++)
		p->due = 0;
	HS_INT_FG = 0xFF;
	HS_INT_EN = HS_IF_DETECT | HS_IF_XFER | HS_IF_SOF;
	if (!attached())			/* left before the flags were cleared: no interrupt would tell */
		hot.stop = 1;
	irq_on(IRQ_USBHS);
}

void usbh_init(void)
{
	PFIC_IPRIOR(IRQ_USBHS) = 0x40;
	HS_CONTROL = HS_UC_CLR_ALL | HS_UC_RESET_SIE;
	delay_ms(1);
	HS_CONTROL = HS_UC_HOST_MODE | HS_UC_SPEED_HIGH | HS_UC_INT_BUSY | HS_UC_DMA_EN;
	HS_DEV_AD = 0;
	HS_EP_PID = 0;
	HS_EP_CONFIG = HS_EP_TX_EN | HS_EP_RX_EN;
	HS_EP_TYPE = 0;
	HS_RX_CTRL = HS_TX_CTRL = 0;
	HS_HOST_CTRL = HS_UH_PHY_ON;
	HS_INT_EN = 0;
	HS_INT_FG = 0xFF;
	state = USBH_EMPTY;
}

enum usbh_state usbh_state(void)
{
	return state;
}

const volatile struct usbh_count *usbh_counts(void)
{
	return &hot.count;
}

void usbh_want_all(uint8_t all)
{
	hot.all = all;
}

void usbh_restart(void)
{
	force = 1;
}

static COLD int service(void)
{
	enum usbh_state old = state;

	if (state != USBH_EMPTY && (force || hot.stop || (state == USBH_FAILED && !attached()))) {
		engine_stop();
		hot.stop = 0;
		HS_HOST_CTRL = HS_UH_PHY_ON;
		state = USBH_EMPTY;
		tries = 0;
		force = 0;
		return old != USBH_FAILED || attached();
	}
	force = 0;
	if (state == USBH_EMPTY && attached()) {
		delay_ms(100);			/* contacts settle, device powers up */
		if (!attached())
			return 0;
		engine_stop();
		g_dev.error = enumerate();
		if (g_dev.error == 0) {
			polling_start();
			state = USBH_READY;
			tries = 0;
		} else if (++tries == 3u) {
			state = USBH_FAILED;	/* until it is unplugged or 'r' */
			tries = 0;
		}
	}
	return state != old;
}

int usbh_service(void)
{
	return LIKELY(state == USBH_READY && !force && !hot.stop) ? 0 : service();
}

#if SELFTEST
uint8_t *usbh_selftest(void)
{
	const struct itf itf = { .ep = 1, .binterval = 1, .mps = 8 };
	struct hid_mouse *m = &g_dev.mouse;

	g_dev.speed = USBH_HIGH;
	m->buttons = 5;
	m->btn[0] = 0x1F;
	m->btn_to = 1;
	m->xy[1] = m->xy[2] = m->xy[3] = m->xy[4] = 0xFF;
	m->xy_from = 1;
	m->xy_to = 5;
	hot.end = hot.pipes;
	add_pipe(&itf);
	HS_HOST_CTRL = HS_UH_PHY_ON | HS_UH_SOF_EN;
	polling_start();
	HS_INT_EN = 0;
	state = USBH_READY;
	return rxbuf;
}
#endif
