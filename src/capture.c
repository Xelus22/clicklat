/* TIM2 captures both directions of PA0 (CH1 = press edge, CH2 = the opposite one), so the time of an edge is latched by
 * hardware and interrupt delay cancels out: t = SysTick now - (CNT now - captured CNT). That holds while the interrupt
 * is served within one TIM2 wrap (455 us); it has the highest priority.
 *
 * Bounce: an edge counts if it leaves the released level after the line has not moved for "quiet" ticks. Everything else
 * (bounce, the whole release) is ignored. This adds no delay, and the interrupt decides it from the captured times alone,
 * so a busy main loop cannot lose an edge. */
#include "capture.h"

#include "prof.h"
#include "system.h"

#define RING      16u
#define PIN_IN    (1u << 0)


static volatile uint32_t ring[RING];
static volatile uint32_t head, tail;
static volatile uint32_t last_move;
static volatile uint32_t rest;		/* what the main loop has done since the last edge, see capture_service() */
#define REST_LEVEL 1u			/* "down" checked against the pin */
#define REST_LONG  2u			/* quiet for so long that last_move may soon look recent again: ticks() wraps */
static volatile uint32_t down;		/* the last edge was in the press direction */
static uint8_t press_level;		/* PA0 while the button is pressed */
static uint32_t quiet;

ISR void capture_isr(void)
{
	uint32_t f = TIM2_INTFR, c1 = 0, c2 = 0, cnt, now, first, newest;

	/* c1 comes first and without delay: a contact that bounces again before this read overwrites the time of its first
	 * touch, and the result is late by as much. The captures come before CNT, or an edge in between would look 455 us
	 * old. Reading CHxCVR clears its flag. */
	if (LIKELY(f & 2u))
		c1 = TIM2_CH1CVR;
	if (f & 4u)
		c2 = TIM2_CH2CVR;
	cnt = TIM2_CNT;
	now = ticks();
	if (UNLIKELY(f & 0x0600u))
		TIM2_INTFR = (uint16_t)~0x0600u;	/* overcapture flags */

	/* From here on ages. Bounce faster than this interrupt sets both flags: the older edge is the closest to the first
	 * contact, the newer one tells where the line is now. */
	c1 = (cnt - c1) & 0xFFFFu;
	c2 = (cnt - c2) & 0xFFFFu;
	if (LIKELY(f & 2u)) {
		uint32_t was_down = down;

		first = newest = c1;
		down = 1;
		if (f & 4u) {
			if (c2 > c1) {
				first = c2;
			} else {
				newest = c2;
				down = 0;
			}
		}
		if (!was_down && (rest == REST_LONG || now - first - last_move >= quiet)) {
			uint32_t h = head;

			if (h - tail < RING) {
				ring[h % RING] = now - first;
				head = h + 1u;
			}
		}
	} else if (f & 4u) {
		newest = c2;
		down = 0;
	} else {
		return;
	}
	rest = 0;
	last_move = now - newest;
	PROF_END(PROF_EDGE, now);
}

void capture_config(uint8_t rising, enum pull pull, uint32_t quiet_ticks)
{
	irq_off(IRQ_TIM2);
	quiet = quiet_ticks;
	TIM2_CCER = 0;
	GPIOA_CFGLR = (GPIOA_CFGLR & ~0xFu) | (pull == PULL_NONE ? 0x4u : 0x8u);
	if (pull == PULL_UP)
		GPIOA_BSHR = PIN_IN;
	else
		GPIOA_BCR = PIN_IN;
	/* CC1E | CC2E, CCxP = falling */
	TIM2_CCER = (uint16_t)(0x0011u | (rising ? 0x0020u : 0x0002u));
	delay_us(10);
	(void)TIM2_CH1CVR;
	(void)TIM2_CH2CVR;
	TIM2_INTFR = 0;
	head = tail = 0;
	press_level = rising;
	down = capture_level() == rising;
	last_move = ticks();
	rest = 0;
	irq_on(IRQ_TIM2);
}

void capture_init(void)
{
	TIM2_PSC = 0;
	TIM2_ATRLR = 0xFFFFu;
	TIM2_SWEVGR = 1;
	/* CH1 <- TI1, CH2 <- TI1, both filtered by 8 samples at 144 MHz (55 ns) */
	TIM2_CHCTLR1 = (1u << 0) | (3u << 4) | (2u << 8) | (3u << 12);
	TIM2_DMAINTENR = 2u | 4u;
	TIM2_CTLR1 = 1;
	PFIC_IPRIOR(IRQ_TIM2) = 0x00;
}

/* An edge that falls between the register reads of the interrupt can leave "down" wrong. The quiet time is several ms, so
 * there is plenty of it left to put that right before the next press can count. */
static COLD void check_rest(int32_t need)
{
	uint8_t level;

	irq_off(IRQ_TIM2);
	level = capture_level() == press_level;
	delay_us(1);				/* longer than the input filter: an edge under way shows its flag */
	if ((TIM2_INTFR & 6u) == 0u && (int32_t)(ticks() - last_move) >= need) {
		down = level;
		rest++;
	}
	irq_on(IRQ_TIM2);
}

void capture_service(void)
{
	uint32_t r = rest;
	int32_t need = r == 0u ? (int32_t)MS(1) : (int32_t)MS(1000);

	if (r != REST_LONG && UNLIKELY((int32_t)(ticks() - last_move) >= need))
		check_rest(need);
}

int capture_pop(uint32_t *t)
{
	uint32_t i = tail;

	if (i == head)
		return 0;
	*t = ring[i % RING];
	tail = i + 1u;
	return 1;
}

uint8_t capture_level(void)
{
	return (GPIOA_INDR & PIN_IN) != 0u;
}
