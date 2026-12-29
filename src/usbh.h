/* USB host on the high-speed port (P6): enumerates one mouse or dongle and polls it. */
#ifndef USBH_H_
#define USBH_H_

#include <stdint.h>
#include "hid.h"

enum usbh_state { USBH_EMPTY, USBH_READY, USBH_FAILED };
enum usbh_speed { USBH_FULL = 0, USBH_HIGH = 1, USBH_LOW = 2 };	/* = SPEED_TYPE register */

struct usbh_dev {
	uint16_t vid, pid;
	uint8_t speed;
	uint8_t itf;		/* the interface with the mouse buttons */
	uint32_t interval;	/* of its endpoint, microframes (125 us) */
	char name[40];
	struct hid_mouse mouse;
	const char *error;	/* why the last enumeration failed */
};
extern struct usbh_dev g_dev;

struct usbh_report {
	uint32_t t;		/* ticks at the end of the USB transaction */
	uint8_t data[HID_REPORT_MAX] __attribute__((aligned(4)));
	uint8_t len;
};

struct usbh_count {		/* mouse endpoint only */
	uint32_t reports, naks, errors, dups, overruns;
};
const volatile struct usbh_count *usbh_counts(void);

void usbh_init(void);
/* Main loop. Blocks while it enumerates. Returns 1 when the state changed. */
int usbh_service(void);
enum usbh_state usbh_state(void);
void usbh_restart(void);
/* 0: only reports whose buttons changed are queued (all are counted). 1: every report of the mouse's endpoint. */
void usbh_want_all(uint8_t all);
/* Oldest unread report or 0; release it with usbh_report_done(). */
const struct usbh_report *usbh_report_peek(void);
void usbh_report_done(void);

#if SELFTEST
uint8_t *usbh_selftest(void);	/* starts polling without a device, returns the receive buffer */
void selftest_init(void);
void selftest_service(void);
#endif

#endif
