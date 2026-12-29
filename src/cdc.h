/* USB serial port to the PC on the full-speed port (P7). */
#ifndef CDC_H_
#define CDC_H_

#include <stdint.h>

void cdc_init(void);
void cdc_service(void);		/* main loop: moves buffered text to the endpoint */
int cdc_waiting(void);		/* is there anything for the next two? */
int cdc_getc(void);		/* -1 = nothing */
int cdc_opened(void);		/* 1 once each time a terminal opens the port */

/* Main loop. Queues all n bytes or, if they do not fit, none (returns 0). */
int cdc_write(const char *s, uint32_t n);
uint32_t cdc_room(void);

#endif
