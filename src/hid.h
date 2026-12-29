/* Finds the mouse buttons and X/Y inside a HID report descriptor. Portable, host-tested. */
#ifndef HID_H_
#define HID_H_

#include <stdint.h>

#define HID_REPORT_MAX 64u	/* bytes of a report we look at */

struct hid_mouse {
	uint8_t report_id;			/* 0 = reports carry no ID byte */
	uint8_t buttons;			/* number of button bits */
	uint8_t btn[HID_REPORT_MAX];		/* bit masks over the raw report, ID byte included */
	uint8_t xy[HID_REPORT_MAX];
	uint8_t btn_from, btn_to;		/* the bytes that have any such bit, so 8,000 reports a second stay cheap */
	uint8_t xy_from, xy_to;
};

/* 2 = buttons inside a Mouse collection, 1 = buttons plus X/Y somewhere else, 0 = not a mouse */
int hid_find_mouse(const uint8_t *desc, uint16_t len, struct hid_mouse *out);

/* Is this report the one that carries the buttons? */
int hid_is_mouse_report(const struct hid_mouse *m, const uint8_t *r, uint16_t len);
/* Any button bit that went 0 -> 1 since prev (HID_REPORT_MAX bytes, updated by the call)? 1 = yes, 2 = yes, while another
 * one was down already */
int hid_new_press(const struct hid_mouse *m, uint8_t *prev, const uint8_t *r, uint16_t len);
/* Any button down in prev? */
int hid_held(const uint8_t *prev);
int hid_has_motion(const struct hid_mouse *m, const uint8_t *r, uint16_t len);

#endif
