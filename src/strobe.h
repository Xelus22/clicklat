/* Watches the lamp (IR emitter) of an optical switch on PB0. A mouse that pulses the lamp cannot see a press while it is
 * dark, and neither can PA0: this tells how long before the edge the press may really have happened. */
#ifndef STROBE_H_
#define STROBE_H_

#include <stdint.h>

enum lamp { LAMP_UNUSED, LAMP_HIGH, LAMP_LOW };	/* PB0 not wired, or its level while the lamp is lit */

void strobe_config(enum lamp lamp);
void strobe_service(void);			/* main loop, at least every 60 ms */
/* t = an edge on PA0. The finger pressed at some moment in the "hidden" ticks before t. 0 = the lamp was lit all along,
 * -1 = unknown: not wired, no earlier pulse seen, or the line moved while the lamp was dark. */
int32_t strobe_hidden(uint32_t t);
uint32_t strobe_period(void);			/* ticks between the last two pulses, 0 = steady or unknown */

#endif
