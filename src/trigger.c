#include "trigger.h"

#include "system.h"

#define PIN_TRIG     (1u << 1)
#define TRIG_HOLD    MS(60)
#define TRIG_PERIOD  MS(200)

static uint8_t trig_en, trig_down;
static uint32_t trig_t, trig_wait, rnd = 0x1234567u;

static void trig_release(void)
{
	GPIOA_BSHR = PIN_TRIG;
	trig_down = 0;
	trig_t = ticks();
	/* 0..32 ms of jitter, so clicks do not beat against the USB frame or the mouse's radio slots */
	rnd ^= rnd << 13;
	rnd ^= rnd >> 17;
	rnd ^= rnd << 5;
	trig_wait = TRIG_PERIOD - TRIG_HOLD + (rnd & 0x3FFFFFu) + (rnd >> 12) % US(3000);
}

void trigger_init(void)
{
	GPIOA_BSHR = PIN_TRIG;				/* released before it becomes an output */
	GPIOA_CFGLR = (GPIOA_CFGLR & ~0xF0u) | 0x60u;	/* PA1 open drain, 2 MHz */
	trigger_set(0);
}

void trigger_set(uint8_t on)
{
	rnd ^= ticks() | 1u;
	if (rnd == 0u)
		rnd = 1;
	trig_en = on;
	trig_release();
}

uint8_t trigger_on(void)
{
	return trig_en;
}

void trigger_service(uint8_t device_ready)
{
	uint32_t age;

	if (LIKELY(!trig_en && !trig_down))
		return;
	age = ticks() - trig_t;
	if (trig_down) {
		if (age >= TRIG_HOLD || !device_ready)	/* a mouse may treat a button held at power-up specially */
			trig_release();
	} else if (trig_en && device_ready && age >= trig_wait) {
		GPIOA_BCR = PIN_TRIG;
		trig_down = 1;
		trig_t = ticks();
	}
}
