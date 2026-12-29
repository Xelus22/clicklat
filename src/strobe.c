/* TIM3 captures both directions of PB0 (CH3 = lamp on, CH4 = lamp off) and DMA stores them, without interrupts: an 8 kHz
 * lamp would otherwise make 16,000 of them a second, each able to delay the timestamp of a USB report. The main loop
 * turns the 16-bit captures (1 us steps, wrap 65 ms) into ticks() times. */
#include "strobe.h"

#include "system.h"

#define DMA_N  64u		/* 8 ms of an 8 kHz lamp; the main loop comes by every few us */
#define KEEP   32u		/* powers of two */

#define SLACK      US(3)	/* capture steps, and PA0 is latched by another timer */
#define LIT_LONG   US(50)	/* receivers answer within 12..40 us; later than this the press was seen as it happened */
#define DARK_LONG  US(40)	/* a line that moves this long after the lamp went off was not moved by the light */
#define SERVICE_MAX MS(60)	/* beyond this the 16-bit captures are ambiguous */
#define STALE      MS(10000)	/* long before ticks() wraps */

struct edges {
	uint32_t t[KEEP];
	uint32_t n;		/* ever stored */
	uint8_t seen;		/* position in the DMA buffer */
};

static volatile uint16_t dma_on[DMA_N], dma_off[DMA_N];
static struct edges on, off;
static enum lamp mode;
static uint32_t last_service;

static uint8_t dma_pos(uint32_t left)
{
	return (uint8_t)((DMA_N - left) % DMA_N);
}

static void forget(void)
{
	on.n = off.n = 0;
	on.seen = dma_pos(DMA1_CNTR2);
	off.seen = dma_pos(DMA1_CNTR3);
}

void strobe_config(enum lamp lamp)
{
	mode = lamp;
	TIM3_CTLR1 = 0;
	TIM3_CCER = 0;
	TIM3_DMAINTENR = 0;
	DMA1_CFGR2 = DMA1_CFGR3 = 0;
	/* PB0: pulled towards "dark", so an open wire does not look like a lamp */
	GPIOB_CFGLR = (GPIOB_CFGLR & ~0xFu) | (lamp == LAMP_UNUSED ? 0x4u : 0x8u);
	if (lamp == LAMP_LOW)
		GPIOB_BSHR = 1;
	else
		GPIOB_BCR = 1;
	if (lamp == LAMP_UNUSED)
		return;

	TIM3_PSC = TICKS_PER_US - 1u;
	TIM3_ATRLR = 0xFFFFu;
	TIM3_SWEVGR = 1;
	/* CH3 <- TI3, CH4 <- TI3, both filtered by 8 samples at 144 MHz like PA0 */
	TIM3_CHCTLR2 = (1u << 0) | (3u << 4) | (2u << 8) | (3u << 12);
	TIM3_INTFR = 0;
	DMA1_PADDR2 = TIM3_CH3CVR_ADDR;
	DMA1_MADDR2 = (uint32_t)(uintptr_t)dma_on;
	DMA1_CNTR2 = DMA_N;
	DMA1_PADDR3 = TIM3_CH4CVR_ADDR;
	DMA1_MADDR3 = (uint32_t)(uintptr_t)dma_off;
	DMA1_CNTR3 = DMA_N;
	DMA1_CFGR2 = DMA1_CFGR3 = DMA_EN | DMA_CIRC | DMA_MINC | DMA_P16 | DMA_M16 | DMA_PRIO_HIGH;
	TIM3_DMAINTENR = TIM_CC3DE | TIM_CC4DE;
	/* CC3E | CC4E, one of them inverted */
	TIM3_CCER = (uint16_t)(0x1100u | (lamp == LAMP_LOW ? 0x0200u : 0x2000u));
	TIM3_CTLR1 = 1;
	forget();
	last_service = ticks();
}

static void take(struct edges *e, const volatile uint16_t *buf, uint8_t pos, uint16_t cnt, uint32_t now)
{
	while (e->seen != pos) {
		e->t[e->n++ % KEEP] = now - US((uint16_t)(cnt - buf[e->seen]));
		e->seen = (uint8_t)((e->seen + 1u) % DMA_N);
	}
}

static HOT __attribute__((noinline)) void collect(void)
{
	uint8_t pos_on, pos_off;
	uint16_t cnt;
	uint32_t now;

	pos_on = dma_pos(DMA1_CNTR2);		/* before the clock: nothing taken below is newer than "now" */
	pos_off = dma_pos(DMA1_CNTR3);
	do {					/* the pair must not be torn by an interrupt */
		cnt = TIM3_CNT;
		now = ticks();
	} while (cnt != TIM3_CNT);
	if (now - last_service > SERVICE_MAX) {
		forget();
	} else {
		take(&on, dma_on, pos_on, cnt, now);
		take(&off, dma_off, pos_off, cnt, now);
	}
	last_service = now;
	if (on.n != 0u && now - on.t[(on.n - 1u) % KEEP] > STALE)
		on.n = 0;
	if (off.n != 0u && now - off.t[(off.n - 1u) % KEEP] > STALE)
		off.n = 0;
}

void strobe_service(void)
{
	if (UNLIKELY(mode != LAMP_UNUSED))
		collect();
}

/* The newest edge at or before t. */
static int latest(const struct edges *e, uint32_t t, uint32_t *out)
{
	uint32_t k;

	for (k = 1; k <= e->n && k <= KEEP; k++) {
		uint32_t x = e->t[(e->n - k) % KEEP];

		if ((int32_t)(t - x) >= 0) {
			*out = x;
			return 1;
		}
	}
	return 0;
}

COLD int32_t strobe_hidden(uint32_t t)
{
	uint32_t lit, dark, delay;

	strobe_service();
	if (mode == LAMP_UNUSED)
		return -1;
	if (!latest(&on, t + SLACK, &lit))	/* no pulses: a lamp that is simply on hides nothing */
		return off.n == 0u && ((GPIOB_INDR & 1u) != 0u) == (mode == LAMP_HIGH) ? 0 : -1;
	if (latest(&off, t, &dark) && (int32_t)(dark - lit) > 0 && t - dark > DARK_LONG)
		return -1;
	delay = (int32_t)(t - lit) > 0 ? t - lit : 0;
	if (delay > LIT_LONG)
		return 0;
	if (!latest(&off, lit, &dark))
		return -1;
	/* A press in the last moments of the previous pulse came too late for the receiver, which needs "delay". */
	return (int32_t)(t - dark + delay);
}

uint32_t strobe_period(void)
{
	return mode == LAMP_UNUSED || on.n < 2u ? 0 : on.t[(on.n - 1u) % KEEP] - on.t[(on.n - 2u) % KEEP];
}
