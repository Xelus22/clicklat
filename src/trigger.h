/* Open-drain auto-trigger on PA1: presses the button by itself, at random moments. */
#ifndef TRIGGER_H_
#define TRIGGER_H_

#include <stdint.h>

void trigger_init(void);
void trigger_set(uint8_t on);
uint8_t trigger_on(void);
void trigger_service(uint8_t device_ready);	/* main loop */

#endif
