/* Click input on PA0 (TIM2 input capture). */
#ifndef CAPTURE_H_
#define CAPTURE_H_

#include <stdint.h>

enum pull { PULL_NONE, PULL_UP, PULL_DOWN };

void capture_init(void);
/* rising: the event (press, motion) drives the line high. quiet: ticks it must have rested before an event counts. */
void capture_config(uint8_t rising, enum pull pull, uint32_t quiet);
void capture_service(void);				/* main loop */
int capture_pop(uint32_t *t);				/* event edges, oldest first */
uint8_t capture_level(void);

#endif
