/* Clock tree, the one free-running time base, delays, fault record. */
#ifndef SYSTEM_H_
#define SYSTEM_H_

#include <stdint.h>
#include "regs.h"

/* The interrupts and what the main loop does all the time. They run from flash, which
 * has no wait states here and a bus of its own. "make HOT_RAM=1" puts them into RAM (startup.S copies them with .data), but
 * that is about 13 % slower, measured with src/selftest.c. */
#if HOT_RAM
#define HOT __attribute__((section(".hot"), aligned(4)))
#else
#define HOT __attribute__((aligned(4)))
#endif
/* Called from vectors.c, which the link-time optimizer cannot see. */
#define ISR HOT __attribute__((used))

/* Rare work: stays in flash and is never inlined into HOT code. */
#define COLD __attribute__((noinline, cold))

/* The USB ports read and write buffers behind the compiler's back: between touching a buffer and the register access that
 * hands it over. No instruction. */
#define DMA_BARRIER() __asm__ volatile("" ::: "memory")

#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

#define CLK_HZ       144000000u
#define TICKS_PER_US 144u
#define US(n)        ((uint32_t)(n) * TICKS_PER_US)
#define MS(n)        US((uint32_t)(n) * 1000u)

struct fault_rec {
	uint32_t magic;
	uint32_t mcause;
	uint32_t mepc;
};
extern struct fault_rec g_fault;	/* survives reset, not power loss */
#define FAULT_MAGIC 0xFA017C1Cu

void system_init(void);
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);
void system_reset(void) __attribute__((noreturn));

/* 6.94 ns per tick, wraps every 29.8 s: only ever compare by subtraction. */
static inline uint32_t ticks(void)
{
	return STK_CNTL;
}

#endif
