/* Builds one line of text at a time and hands it to the serial port. */
#ifndef TEXT_H_
#define TEXT_H_

#include <stdint.h>

/* A line that does not fit into the port's buffer is dropped whole and counted, never cut. */
void out_s(const char *s);
void out_u(uint32_t v);
void out_hex(uint32_t v, uint8_t digits);
void out_d1(int32_t tenths);	/* 1234 -> 123.4 */
void out_end(void);

#endif
