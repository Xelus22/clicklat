/* The text side: single-key commands, and every line the board prints. */
#ifndef CONSOLE_H_
#define CONSOLE_H_

#include <stdint.h>
#include "measure.h"

void console_init(struct measure *m);	/* also applies the input settings, which live here */
void console_service(void);		/* main loop */

void console_device(void);
void console_sample(void);		/* the last one of the measurement */
void console_missed(void);
void console_report(const uint8_t *data, uint8_t len);	/* printed after 'd' */

#endif
