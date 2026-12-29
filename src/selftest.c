/* "make SELFTEST=1": times the interrupts and the main loop on the board alone, no mouse needed. The high-speed port is
 * silent with nothing plugged in, so its interrupt is raised by software, a start of frame and an answer in turn every 125 us,
 * and regs.h swaps the flags and answers read from the port for made-up ones. Edges on PA0 (leave it open) come from switching its pull
 * resistor. Results stay in g_self, for tools/selftest.py to read through the programmer. */
#include "system.h"

#if SELFTEST
#include "capture.h"
#include "usbh.h"

void capture_isr(void);
void usbh_isr(void);

#ifndef PHASE_MS
#define PHASE_MS 200		/* shorter in the emulator; EDGES takes 8 times as long */
#endif

enum { IDLE, POLL, MOVE, BUTTON, ALL, EDGES, PHASES };
enum { SOF, ANSWER, EDGE, LATENCY, KINDS };

struct stat {
	uint32_t n, sum, min, max;
};
struct self {
	uint32_t done;
	uint32_t loops[PHASES];			/* passes of the main loop in PHASE_MS */
	struct stat stat[PHASES][KINDS];	/* cycles */
};
struct self g_self __attribute__((used));
volatile uint8_t g_fake_st, g_fake_fg = HS_IF_XFER;

static uint8_t *rx;
static uint32_t phase, t0, t_edge, t_usb, level;

static inline void note(uint32_t kind, uint32_t d)
{
	struct stat *s = &g_self.stat[phase][kind];

	if (s->n == 0u || d < s->min)
		s->min = d;
	if (d > s->max)
		s->max = d;
	s->n++;
	s->sum += d;
}

ISR void selftest_usbh(void)
{
	uint32_t fg = g_fake_fg, t;

	if (fg & HS_IF_XFER) {
		if (phase == BUTTON)
			rx[0] ^= 1u;
		else
			rx[2]++;
	}
	DMA_BARRIER();
	t = ticks();
	usbh_isr();
	t = ticks() - t;
	if ((fg & 0x0Bu) == HS_IF_XFER)
		note(ANSWER, t);
	else if ((fg & 0x0Bu) == HS_IF_SOF)
		note(SOF, t);
}

ISR void selftest_edge(void)
{
	uint16_t cnt = TIM2_CNT;
	uint32_t t = ticks();

	capture_isr();
	t = ticks() - t;
	note(EDGE, t);
	note(LATENCY, (uint16_t)(cnt - (level ? TIM2_CH2CVR : TIM2_CH1CVR)));
}

static void enter(uint32_t p)
{
	irq_off(IRQ_USBHS);
	irq_off(IRQ_TIM2);
	phase = p;
	g_fake_st = p == MOVE || p == BUTTON || p == ALL ? 0x43 : 0x4A;	/* DATA0 in sequence, or NAK */
	usbh_want_all(p == ALL);
	irq_on(IRQ_TIM2);
	if (p != IDLE)
		irq_on(IRQ_USBHS);
	t0 = ticks();
}

void selftest_init(void)
{
	rx = usbh_selftest();
	capture_config(0, PULL_UP, MS(5));
	level = 1;
	enter(IDLE);
}

void selftest_service(void)
{
	uint32_t now = ticks();

	if (g_self.done)
		return;
	g_self.loops[phase]++;
	if (phase != IDLE && now - t_usb > US(62)) {
		t_usb = now;
		g_fake_fg ^= HS_IF_XFER | HS_IF_SOF;
		PFIC_IPSR(IRQ_USBHS) = 1u << (IRQ_USBHS % 32u);
	}
	if (phase == EDGES && now - t_edge > MS(8)) {
		level ^= 1u;
		if (level)
			GPIOA_BSHR = 1;
		else
			GPIOA_BCR = 1;
		t_edge = now;
	}
	if (now - t0 < MS(phase == EDGES ? 8 * PHASE_MS : PHASE_MS))
		return;
	if (phase + 1u == PHASES)
		g_self.done = 0x600D600Du;
	else
		enter(phase + 1u);
}
#endif
