#include "cdc.h"

#include <string.h>

#include "system.h"

#define TXN 16384u	/* power of two; results wait here while no terminal is open */
#define RXN 64u

/* 1209:0001 is pid.codes' ID for private testing. Get a real one before giving devices to anybody else. */
static const uint8_t d_dev[18] = {
	18, 1, 0x00, 0x02, 2, 0, 0, 64, 0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 3, 1
};
static const uint8_t d_cfg[67] = {
	9, 2, 67, 0, 2, 1, 0, 0x80, 250,		/* bus powered, 500 mA: the mouse hangs on our supply */
	9, 4, 0, 0, 1, 2, 2, 1, 0,			/* interface 0: CDC control, ACM */
	5, 0x24, 0x00, 0x10, 0x01,
	5, 0x24, 0x01, 0x00, 1,
	4, 0x24, 0x02, 0x02,
	5, 0x24, 0x06, 0, 1,
	7, 5, 0x81, 3, 8, 0, 255,
	9, 4, 1, 0, 2, 0x0A, 0, 0, 0,			/* interface 1: CDC data */
	7, 5, 0x02, 2, 64, 0, 0,
	7, 5, 0x83, 2, 64, 0, 0,
};
static const char *const strings[] = { "clicklat", "clicklat mouse latency meter" };

static uint8_t ep0[64] __attribute__((aligned(4)));
static uint8_t ep1[8] __attribute__((aligned(4)));
static uint8_t ep2[64] __attribute__((aligned(4)));
static uint8_t ep3[64] __attribute__((aligned(4)));
static uint8_t sbuf[64];

static const uint8_t *tx0;
static uint16_t tx0_left;
static uint8_t tx0_zlp, new_addr, addr_pending, line_out;
static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };
static volatile uint8_t config, ep3_busy, dtr, dtr_rose;

static uint8_t txb[TXN];
static uint32_t tx_h, tx_t;		/* main loop only */
static volatile uint8_t rxb[RXN];
static volatile uint8_t rx_h, rx_t;

/* ---- endpoint 0 ---- */

static void ep0_load(void)
{
	uint16_t n = tx0_left > 64u ? 64u : tx0_left;

	memcpy(ep0, tx0, n);
	tx0 += n;
	tx0_left = (uint16_t)(tx0_left - n);
	if (n < 64u)
		tx0_zlp = 0;
	DMA_BARRIER();
	FS_EP_TLEN(0) = n;
}

static uint8_t hexc(uint32_t v)
{
	v &= 15u;
	return (uint8_t)(v < 10u ? '0' + v : 'A' + v - 10u);
}

static const uint8_t *string_desc(uint8_t i)
{
	uint8_t n = 2, k;

	if (i == 0u) {
		sbuf[2] = 0x09;
		sbuf[3] = 0x04;
		n = 4;
	} else if (i == 3u) {			/* chip unique ID, so Windows keeps the same COM number */
		for (k = 0; k < 24u; k++, n += 2u) {
			sbuf[n] = hexc(REG32(0x1FFFF7E8u + 4u * (k / 8u)) >> (28u - 4u * (k % 8u)));
			sbuf[n + 1u] = 0;
		}
	} else if (i <= 2u) {
		const char *s = strings[i - 1u];

		for (; *s != 0 && n < sizeof(sbuf); n += 2u) {
			sbuf[n] = (uint8_t)*s++;
			sbuf[n + 1u] = 0;
		}
	} else {
		return 0;
	}
	sbuf[0] = n;
	sbuf[1] = 3;
	return sbuf;
}

static void ep_data_reset(void)
{
	FS_EP_TX(1) = FS_RES_NAK;
	FS_EP_RX(2) = FS_RES_ACK;
	FS_EP_TX(3) = FS_RES_NAK;
	ep3_busy = 0;
}

/* Returns the reply length (tx0 set), or -1 to stall. */
static int request(uint8_t type, uint8_t req, uint16_t val, uint16_t idx, uint16_t len)
{
	static uint8_t small[2];

	tx0 = small;
	small[0] = small[1] = 0;
	if ((type & 0x60u) == 0x20u) {		/* CDC */
		switch (req) {
		case 0x20:			/* SET_LINE_CODING */
			line_out = len != 0u;
			return 0;
		case 0x21:
			tx0 = line_coding;
			return 7;
		case 0x22:			/* SET_CONTROL_LINE_STATE */
			if ((val & 1u) && !dtr)
				dtr_rose = 1;
			dtr = val & 1u;
			return 0;
		case 0x23:
			return 0;
		default:
			return -1;
		}
	}
	if ((type & 0x60u) != 0u)
		return -1;
	switch (req) {
	case 0:					/* GET_STATUS */
		if ((type & 0x1Fu) == 2u) {
			if (idx == 0x83u)
				small[0] = (FS_EP_TX(3) & FS_RES_MASK) == FS_RES_STALL;
			else if (idx == 0x02u)
				small[0] = (FS_EP_RX(2) & FS_RES_MASK) == FS_RES_STALL;
			else if (idx == 0x81u)
				small[0] = (FS_EP_TX(1) & FS_RES_MASK) == FS_RES_STALL;
		}
		return 2;
	case 1:					/* CLEAR_FEATURE */
		if ((type & 0x1Fu) == 2u && val == 0u) {
			if (idx == 0x81u) {
				FS_EP_TX(1) = FS_RES_NAK;
			} else if (idx == 0x02u) {
				FS_EP_RX(2) = FS_RES_ACK;
			} else if (idx == 0x83u) {
				FS_EP_TX(3) = FS_RES_NAK;
				ep3_busy = 0;
			}
		}
		return 0;
	case 3:					/* SET_FEATURE */
		if ((type & 0x1Fu) != 2u || val != 0u)
			return -1;
		if (idx == 0x81u)
			FS_EP_TX(1) = FS_RES_STALL;
		else if (idx == 0x02u)
			FS_EP_RX(2) = FS_RES_STALL;
		else if (idx == 0x83u)
			FS_EP_TX(3) = FS_RES_STALL;
		return 0;
	case 5:
		new_addr = val & 0x7Fu;
		addr_pending = 1;
		return 0;
	case 6:
		switch (val >> 8) {
		case 1:
			tx0 = d_dev;
			return sizeof(d_dev);
		case 2:
			tx0 = d_cfg;
			return sizeof(d_cfg);
		case 3:
			tx0 = string_desc((uint8_t)val);
			return tx0 != 0 ? tx0[0] : -1;
		default:
			return -1;		/* no qualifier: full speed only */
		}
	case 8:
		small[0] = config;
		return 1;
	case 9:
		config = (uint8_t)val;
		ep_data_reset();
		return 0;
	case 10:
		return 1;
	case 11:
		return 0;
	default:
		return -1;
	}
}

static COLD void on_setup(void)
{
	uint8_t type = ep0[0];
	uint16_t len = (uint16_t)(ep0[6] | (ep0[7] << 8));
	int n;

	addr_pending = line_out = tx0_zlp = 0;
	tx0_left = 0;
	n = request(type, ep0[1], (uint16_t)(ep0[2] | (ep0[3] << 8)), (uint16_t)(ep0[4] | (ep0[5] << 8)), len);
	if (n < 0) {
		FS_EP_TX(0) = FS_TOG | FS_RES_STALL;
		FS_EP_RX(0) = FS_TOG | FS_RES_STALL;
	} else if ((type & 0x80u) && len != 0u) {
		tx0_left = (uint16_t)(n < len ? n : len);
		tx0_zlp = n < len && n % 64 == 0;
		ep0_load();
		FS_EP_RX(0) = FS_TOG | FS_RES_NAK;
		FS_EP_TX(0) = FS_TOG | FS_RES_ACK;
	} else if (len != 0u) {			/* OUT data stage */
		FS_EP_TX(0) = FS_TOG | FS_RES_NAK;
		FS_EP_RX(0) = FS_TOG | FS_RES_ACK;
	} else {				/* status IN */
		FS_EP_TLEN(0) = 0;
		FS_EP_RX(0) = FS_TOG | FS_RES_NAK;
		FS_EP_TX(0) = FS_TOG | FS_RES_ACK;
	}
}

static COLD void on_ep0_in(void)
{
	if (addr_pending) {
		FS_DEV_ADDR = (uint8_t)((FS_DEV_ADDR & 0x80u) | new_addr);
		addr_pending = 0;
	}
	if (tx0_left != 0u || tx0_zlp) {
		ep0_load();
		FS_EP_TX(0) = (uint8_t)((FS_EP_TX(0) ^ FS_TOG) & ~FS_RES_MASK);	/* next toggle, ACK */
	} else {
		FS_EP_TX(0) = FS_TOG | FS_RES_NAK;
		FS_EP_RX(0) = FS_TOG | FS_RES_ACK;	/* status OUT */
	}
}

static COLD void on_ep0_out(uint16_t n)
{
	if (line_out) {
		if (n >= 7u)
			memcpy(line_coding, ep0, 7);
		line_out = 0;
		FS_EP_TLEN(0) = 0;
		FS_EP_TX(0) = FS_TOG | FS_RES_ACK;
	}
	FS_EP_RX(0) = FS_TOG | FS_RES_NAK;
}

/* ---- interrupt ---- */

ISR void cdc_isr(void)
{
	uint8_t fg = FS_INT_FG;

	if (fg & FS_IF_XFER) {
		uint8_t st = FS_INT_ST;
		uint16_t n = FS_RX_LEN, k;

		DMA_BARRIER();
		if ((st & 0x30u) == 0x30u)
			st = 0x30;		/* SETUP: the chip leaves junk in the endpoint bits (0xBB seen) */
		switch (st & 0x3Fu) {
		case 0x30:
			on_setup();
			break;
		case 0x20:
			on_ep0_in();
			break;
		case 0x00:
			if (st & FS_IS_TOG_OK)
				on_ep0_out(n);
			break;
		case 0x02:
			if (!(st & FS_IS_TOG_OK))
				break;		/* repeated packet */
			FS_EP_RX(2) ^= FS_TOG;
			for (k = 0; k < n && (uint8_t)(rx_h - rx_t) < RXN; k++) {
				rxb[rx_h % RXN] = ep2[k];
				rx_h++;
			}
			DMA_BARRIER();
			break;
		case 0x23:
			FS_EP_TX(3) = (uint8_t)(((FS_EP_TX(3) ^ FS_TOG) & ~FS_RES_MASK) | FS_RES_NAK);
			ep3_busy = 0;
			break;
		default:
			break;
		}
		FS_INT_FG = FS_IF_XFER;
	} else if (fg & FS_IF_BUS_RST) {
		FS_DEV_ADDR = 0;
		config = dtr = 0;
		FS_EP_TX(0) = FS_RES_NAK;
		FS_EP_RX(0) = FS_RES_ACK;
		ep_data_reset();
		FS_INT_FG = FS_IF_BUS_RST;
	} else {
		FS_INT_FG = fg;
	}
}

/* ---- main side ---- */

void cdc_init(void)
{
	FS_BASE_CTRL = FS_UC_RESET_SIE | FS_UC_CLR_ALL;
	delay_us(10);
	FS_BASE_CTRL = 0;
	FS_INT_EN = FS_IF_SUSPEND | FS_IF_BUS_RST | FS_IF_XFER;
	FS_BASE_CTRL = FS_UC_DEV_PU | FS_UC_INT_BUSY | FS_UC_DMA_EN;
	FS_UEP4_1_MOD = 0x40;			/* EP1 IN */
	FS_UEP2_3_MOD = 0x08 | 0x40;		/* EP2 OUT, EP3 IN */
	FS_EP_DMA(0) = (uint32_t)(uintptr_t)ep0;
	FS_EP_DMA(1) = (uint32_t)(uintptr_t)ep1;
	FS_EP_DMA(2) = (uint32_t)(uintptr_t)ep2;
	FS_EP_DMA(3) = (uint32_t)(uintptr_t)ep3;
	FS_EP_TX(0) = FS_RES_NAK;
	FS_EP_RX(0) = FS_RES_ACK;
	ep_data_reset();
	FS_UDEV_CTRL = FS_UD_PD_DIS | FS_UD_PORT_EN;
	PFIC_IPRIOR(IRQ_USBFS) = 0x80;
	irq_on(IRQ_USBFS);
}

/* noinline: tests/emu.py watches for the call */
HOT __attribute__((noinline)) void cdc_service(void)
{
	uint32_t n = 0, t = tx_t;

	if (ep3_busy || !config || tx_h == tx_t)
		return;
	/* 63 at most: every packet is short, so the PC hands it to the program at once and no ZLP is needed */
	while (n < 63u && t != tx_h)
		ep3[n++] = txb[t++ % TXN];
	irq_off(IRQ_USBFS);
	if (config && (FS_EP_TX(3) & FS_RES_MASK) == FS_RES_NAK) {	/* no bus reset or halt in the meantime */
		FS_EP_TLEN(3) = (uint16_t)n;
		ep3_busy = 1;
		FS_EP_TX(3) = (uint8_t)(FS_EP_TX(3) & ~FS_RES_MASK);
		tx_t = t;
	}
	irq_on(IRQ_USBFS);
}

int cdc_waiting(void)
{
	return rx_t != rx_h || dtr_rose;
}

int cdc_getc(void)
{
	int c;

	if (rx_t == rx_h)
		return -1;
	c = rxb[rx_t % RXN];
	rx_t++;
	return c;
}

int cdc_opened(void)
{
	if (!dtr_rose)
		return 0;
	dtr_rose = 0;
	return 1;
}

uint32_t cdc_room(void)
{
	return TXN - (tx_h - tx_t);
}

int cdc_write(const char *s, uint32_t n)
{
	if (cdc_room() < n)
		return 0;
	while (n-- != 0u)
		txb[tx_h++ % TXN] = (uint8_t)*s++;
	return 1;
}
