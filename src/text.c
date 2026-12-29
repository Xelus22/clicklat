#include "text.h"

#include "cdc.h"

static char line[256];
static uint32_t line_n, dropped;

static void put(char c)
{
	if (line_n < sizeof(line) - 2u)
		line[line_n++] = c;
}

void out_s(const char *s)
{
	while (*s != 0)
		put(*s++);
}

void out_u(uint32_t v)
{
	char b[10];
	uint32_t n = 0;

	do {
		b[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v != 0u);
	while (n != 0u)
		put(b[--n]);
}

void out_hex(uint32_t v, uint8_t digits)
{
	while (digits-- != 0u)
		put("0123456789ABCDEF"[(v >> (4u * digits)) & 15u]);
}

void out_d1(int32_t tenths)
{
	uint32_t v = tenths < 0 ? 0u - (uint32_t)tenths : (uint32_t)tenths;

	if (tenths < 0)
		put('-');
	out_u(v / 10u);
	put('.');
	put((char)('0' + v % 10u));
}

static int queue(void)
{
	int ok;

	line[line_n++] = '\r';
	line[line_n++] = '\n';
	ok = cdc_write(line, line_n);
	line_n = 0;
	return ok;
}

void out_end(void)
{
	if (!queue()) {
		dropped++;
	} else if (dropped != 0u && cdc_room() > 128u) {
		out_s("# buffer was full, lines lost here: ");
		out_u(dropped);
		if (queue())
			dropped = 0;
	}
}
