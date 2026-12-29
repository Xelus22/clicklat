/* Vector table. The three live handlers are naked: the core stacks the caller-saved registers in hardware (CSR 0x804
 * bit 0), so the C body is just called and mret unstacks. They
 * are next to the bodies, so a short jump reaches them. Everything else is a fault: record it and reset. */
#include <stdint.h>

#include "system.h"

extern void _start(void);
void capture_isr(void);
void usbh_isr(void);
void cdc_isr(void);

#define VECTOR(name, body)                                 \
	HOT void name(void) __attribute__((naked, used));  \
	void name(void)                                    \
	{                                                  \
		__asm__ volatile("call " #body "\n\tmret"); \
	}

#if SELFTEST
VECTOR(TIM2_IRQHandler, selftest_edge)
VECTOR(USBHS_IRQHandler, selftest_usbh)
#else
VECTOR(TIM2_IRQHandler, capture_isr)
VECTOR(USBHS_IRQHandler, usbh_isr)
#endif
VECTOR(USBFS_IRQHandler, cdc_isr)

void Trap_Handler(void) __attribute__((naked, used));
void Trap_Handler(void)
{
	__asm__ volatile(
		"la	sp, _estack\n"
		"csrr	a0, mcause\n"
		"csrr	a1, mepc\n"
		"j	fault_save\n");
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
__attribute__((section(".vector"), used))
void (*const vector_table[104])(void) = {
	[0 ... 103] = Trap_Handler,
	[0] = _start,
	[44] = TIM2_IRQHandler,
	[83] = USBFS_IRQHandler,
	[85] = USBHS_IRQHandler,
};
#pragma GCC diagnostic pop
