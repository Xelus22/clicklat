#include "system.h"

struct fault_rec g_fault __attribute__((section(".noinit")));

/* 8 MHz crystal x18 = 144 MHz for the core and every bus, so TIM2 and TIM3 also count at 144 MHz and their registers
 * are read without a clock crossing. The USB PHY PLL makes 480 MHz from
 * the crystal and the 48 MHz for the full-speed port, the same CFGR2 setup the X2N dongle runs on hardware.
 * There is no fallback: without the crystal neither USB port can work, so wait for it. */
void system_init(void)
{
	RCC_CTLR |= RCC_HSION;
	while (!(RCC_CTLR & RCC_HSIRDY)) {
	}
	RCC_CFGR0 &= ~3u;
	while (RCC_CFGR0 & 0xCu) {
	}
	RCC_CTLR &= ~(RCC_PLLON | RCC_CSSON | RCC_HSEON);
	RCC_CFGR2 = 0;
	RCC_CTLR |= RCC_HSEON;
	while (!(RCC_CTLR & RCC_HSERDY)) {
	}
	/* PLLSRC = HSE, PLLMUL field 0 = x18 on the CH32V305/307, no bus divided (144 MHz allowed on all, datasheet) */
	RCC_CFGR0 = 1u << 16;
	RCC_CTLR |= RCC_PLLON;
	while (!(RCC_CTLR & RCC_PLLRDY)) {
	}
	RCC_CFGR0 |= 2u;
	while ((RCC_CFGR0 & 0xCu) != 0x8u) {
	}

	/* USBHS PLL: HSE / 2 = 4 MHz reference, PHY PLL on, USBFS 48 MHz taken from the PHY */
	RCC_CFGR2 = (1u << 24) | (1u << 28);
	RCC_CFGR2 |= 1u << 30;
	RCC_CFGR2 |= 1u << 31;
	RCC_AHBPCENR |= (1u << 0) | (1u << 11) | (1u << 12);	/* DMA1, USBHS, USBFS */
	RCC_APB2PCENR |= (1u << 0) | (1u << 2) | (1u << 3);	/* AFIO, GPIOA, GPIOB */
	RCC_APB1PCENR |= (1u << 0) | (1u << 1);		/* TIM2, TIM3 */

	STK_CTLR = 0;
	STK_SR = 0;
	STK_CMPLR = 0xFFFFFFFFu;
	STK_CMPHR = 0xFFFFFFFFu;
	STK_CNTL = 0;
	STK_CNTH = 0;
	STK_CTLR = 0x5u;	/* enable, clock = HCLK, count up, no reload, no interrupt */
	delay_ms(1);		/* the PHY PLL has no ready flag; give it time to lock before the USB ports start */
}

void delay_us(uint32_t us)
{
	uint32_t t0 = ticks();

	while (ticks() - t0 < US(us)) {
	}
}

void delay_ms(uint32_t ms)
{
	while (ms--)
		delay_us(1000);
}

void system_reset(void)
{
	PFIC_CFGR = PFIC_RESET_KEY;
	for (;;) {
	}
}

/* Reached from Trap_Handler with a fresh stack. main() reports it on the serial port after the reset. */
void fault_save(uint32_t mcause, uint32_t mepc) __attribute__((noreturn, used));
void fault_save(uint32_t mcause, uint32_t mepc)
{
	g_fault.mcause = mcause;
	g_fault.mepc = mepc;
	g_fault.magic = FAULT_MAGIC;
	system_reset();
}
