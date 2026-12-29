/* clicklat: time from a mouse's switch closing (or its sensor signalling motion) to the USB report that says so.
 *
 *   PA0  switch, or the sensor's MOTION pin (ground too!)     P6 USBHS  mouse or dongle
 *   PA1  open-drain auto-trigger, optional, same switch node  P7 USBFS  serial port to the PC
 *   PB0  drive line of an optical switch's lamp, optional
 *
 * Interrupts and timers take the timestamps (capture.c, usbh.c, strobe.c); this loop only has to keep their queues from
 * filling up, so nothing here affects a result. measure.c decides what counts, console.c talks. */
#include "capture.h"
#include "cdc.h"
#include "console.h"
#include "measure.h"
#include "prof.h"
#include "strobe.h"
#include "system.h"
#include "trigger.h"
#include "usbh.h"

static struct measure meas;

static HOT __attribute__((noinline)) void take_report(const struct usbh_report *r)
{
	console_report(r->data, r->len);
	if (measure_report(&meas, &g_dev.mouse, r->t, r->data, r->len))
		console_sample();
	usbh_report_done();
}

static COLD void take_edge(uint32_t t)
{
	/* The auto-trigger holds the line down whether the lamp is lit or not. */
	if (measure_edge(&meas, t, meas.motion || trigger_on() ? -1 : strobe_hidden(t)))
		console_sample();
}

/* Feeds edges and reports in the order they happened. The first report is looked up before the edges: whatever is
 * older than it is then already in the edge queue. */
static void take_events(void)
{
	const struct usbh_report *first = usbh_report_peek(), *r;
	uint32_t t;

	while (capture_pop(&t)) {
		while ((r = usbh_report_peek()) != 0 && (int32_t)(r->t - t) < 0) {
			take_report(r);
			first = 0;
		}
		take_edge(t);
	}
	if (first != 0)
		take_report(first);
	if (measure_tick(&meas, ticks(), usbh_report_peek() == 0))
		console_missed();
}

static COLD void device_changed(void)
{
	uint32_t old;

	while (capture_pop(&old)) {		/* the mouse powering up moves the pin too */
	}
	measure_device(&meas, usbh_state() == USBH_READY);
	console_device();
}

/* With everything from the other files that is called all the time inlined into it. */
static HOT __attribute__((noinline, noreturn)) void loop(void)
{
	for (;;) {
#if PROFILE
		uint32_t t0 = ticks();
#endif
		if (UNLIKELY(usbh_service()))
			device_changed();
		capture_service();
		strobe_service();
		take_events();
		trigger_service(usbh_state() == USBH_READY);
		console_service();
		cdc_service();
		PROF_END(PROF_LOOP, t0);
#if SELFTEST
		selftest_service();
#endif
	}
}

int main(void)
{
	measure_init(&meas, MS(1));
	cdc_init();
	capture_init();
	trigger_init();
	console_init(&meas);
	usbh_init();
#if SELFTEST
	measure_device(&meas, 1);
	selftest_init();
#endif
	loop();
}
