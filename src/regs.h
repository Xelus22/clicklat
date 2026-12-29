/* CH32V307 registers used by clicklat (offsets checked against WCH ch32v30x.h by tests/check_regs.sh). */
#ifndef REGS_H_
#define REGS_H_

#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG8(a)  (*(volatile uint8_t *)(uintptr_t)(a))

/* ---- RCC ---- */
#define RCC_CTLR      REG32(0x40021000u)
#define RCC_CFGR0     REG32(0x40021004u)
#define RCC_AHBPCENR  REG32(0x40021014u)
#define RCC_APB2PCENR REG32(0x40021018u)
#define RCC_APB1PCENR REG32(0x4002101Cu)
#define RCC_CFGR2     REG32(0x4002102Cu)

#define RCC_HSION  (1u << 0)
#define RCC_HSIRDY (1u << 1)
#define RCC_HSEON  (1u << 16)
#define RCC_HSERDY (1u << 17)
#define RCC_CSSON  (1u << 19)
#define RCC_PLLON  (1u << 24)
#define RCC_PLLRDY (1u << 25)

/* ---- GPIOA ---- */
#define GPIOA_CFGLR REG32(0x40010800u)
#define GPIOA_INDR  REG32(0x40010808u)
#define GPIOA_BSHR  REG32(0x40010810u)
#define GPIOA_BCR   REG32(0x40010814u)

/* ---- GPIOB ---- */
#define GPIOB_CFGLR REG32(0x40010C00u)
#define GPIOB_INDR  REG32(0x40010C08u)
#define GPIOB_BSHR  REG32(0x40010C10u)
#define GPIOB_BCR   REG32(0x40010C14u)

/* ---- TIM2 ---- */
#define TIM2_CTLR1     REG16(0x40000000u)
#define TIM2_DMAINTENR REG16(0x4000000Cu)
#define TIM2_INTFR     REG16(0x40000010u)
#define TIM2_SWEVGR    REG16(0x40000014u)
#define TIM2_CHCTLR1   REG16(0x40000018u)
#define TIM2_CCER      REG16(0x40000020u)
#define TIM2_CNT       REG16(0x40000024u)
#define TIM2_PSC       REG16(0x40000028u)
#define TIM2_ATRLR     REG16(0x4000002Cu)
#define TIM2_CH1CVR    REG16(0x40000034u)
#define TIM2_CH2CVR    REG16(0x40000038u)

/* ---- TIM3 and its DMA channels (reference manual table 11-2: CH3 = channel 2, CH4 = channel 3) ---- */
#define TIM3_CTLR1     REG16(0x40000400u)
#define TIM3_DMAINTENR REG16(0x4000040Cu)
#define TIM3_INTFR     REG16(0x40000410u)
#define TIM3_SWEVGR    REG16(0x40000414u)
#define TIM3_CHCTLR2   REG16(0x4000041Cu)
#define TIM3_CCER      REG16(0x40000420u)
#define TIM3_CNT       REG16(0x40000424u)
#define TIM3_PSC       REG16(0x40000428u)
#define TIM3_ATRLR     REG16(0x4000042Cu)
#define TIM3_CH3CVR_ADDR 0x4000043Cu
#define TIM3_CH4CVR_ADDR 0x40000440u
#define TIM_CC3DE      0x0800u
#define TIM_CC4DE      0x1000u

#define DMA1_CFGR2  REG32(0x4002001Cu)
#define DMA1_CNTR2  REG32(0x40020020u)
#define DMA1_PADDR2 REG32(0x40020024u)
#define DMA1_MADDR2 REG32(0x40020028u)
#define DMA1_CFGR3  REG32(0x40020030u)
#define DMA1_CNTR3  REG32(0x40020034u)
#define DMA1_PADDR3 REG32(0x40020038u)
#define DMA1_MADDR3 REG32(0x4002003Cu)
#define DMA_EN        0x0001u
#define DMA_CIRC      0x0020u
#define DMA_MINC      0x0080u
#define DMA_P16       0x0100u
#define DMA_M16       0x0400u
#define DMA_PRIO_HIGH 0x2000u

/* ---- SysTick: 64-bit up-counter on HCLK ---- */
#define STK_CTLR  REG32(0xE000F000u)
#define STK_SR    REG32(0xE000F004u)
#define STK_CNTL  REG32(0xE000F008u)
#define STK_CNTH  REG32(0xE000F00Cu)
#define STK_CMPLR REG32(0xE000F010u)
#define STK_CMPHR REG32(0xE000F014u)

/* ---- PFIC ---- */
#define PFIC_CFGR       REG32(0xE000E048u)
#define PFIC_IENR(irq)  REG32(0xE000E100u + 4u * ((irq) / 32u))
#define PFIC_IPSR(irq)  REG32(0xE000E200u + 4u * ((irq) / 32u))
#define PFIC_IRER(irq)  REG32(0xE000E180u + 4u * ((irq) / 32u))
#define PFIC_IPRIOR(irq) REG8(0xE000E400u + (irq))
#define PFIC_RESET_KEY  0xBEEF0080u

#define IRQ_TIM2  44u
#define IRQ_USBFS 83u
#define IRQ_USBHS 85u

static inline void irq_on(uint32_t irq)
{
	__asm__ volatile("" ::: "memory");
	PFIC_IENR(irq) = 1u << (irq % 32u);
}

static inline void irq_off(uint32_t irq)
{
	PFIC_IRER(irq) = 1u << (irq % 32u);
	__asm__ volatile("fence.i" ::: "memory");	/* RM: needed after masking, before relying on it */
}

/* ---- USBHS, host view ---- */
#define HS_CONTROL     REG8(0x40023400u)
#define HS_HOST_CTRL   REG8(0x40023401u)
#define HS_INT_EN      REG8(0x40023402u)
#define HS_DEV_AD      REG8(0x40023403u)
#define HS_FRAME_NO    REG16(0x40023404u)
#define HS_SPEED_TYPE  REG8(0x40023408u)
#define HS_MIS_ST      REG8(0x40023409u)
#define HS_INT_FG      REG8(0x4002340Au)
#define HS_INT_ST      REG8(0x4002340Bu)
#define HS_RX_LEN      REG16(0x4002340Cu)
#define HS_EP_CONFIG   REG32(0x40023410u)
#define HS_EP_TYPE     REG32(0x40023414u)
#define HS_RX_DMA      REG32(0x40023424u)
#define HS_TX_DMA      REG32(0x40023464u)
#define HS_RX_MAX_LEN  REG16(0x400234A0u)
#define HS_EP_PID      REG8(0x400234E0u)
#define HS_RX_CTRL     REG8(0x400234E3u)
#define HS_TX_LEN      REG16(0x400234E4u)
#define HS_TX_CTRL     REG8(0x400234E6u)

#if SELFTEST			/* selftest.c: the registers are read as always, then answers are made up */
extern volatile uint8_t g_fake_st, g_fake_fg;
#undef HS_MIS_ST
#undef HS_INT_ST
#undef HS_RX_LEN
#define HS_INT_FG_READ ((void)REG8(0x4002340Au), g_fake_fg)
#define HS_MIS_ST (REG8(0x40023409u) | HS_MS_ATTACH)
#define HS_INT_ST ((void)REG8(0x4002340Bu), g_fake_st)
#define HS_RX_LEN ((void)REG16(0x4002340Cu), (uint16_t)8u)
#endif

#ifndef HS_INT_FG_READ
#define HS_INT_FG_READ HS_INT_FG
#endif

#define HS_UC_DMA_EN     0x01u
#define HS_UC_CLR_ALL    0x02u
#define HS_UC_RESET_SIE  0x04u
#define HS_UC_INT_BUSY   0x08u
#define HS_UC_SPEED_HIGH 0x20u
#define HS_UC_HOST_MODE  0x80u
#define HS_UH_BUS_RESET  0x01u
#define HS_UH_PHY_ON     0x10u
#define HS_UH_SOF_EN     0x80u
#define HS_MS_ATTACH     0x02u
#define HS_MS_SIE_FREE   0x20u
#define HS_MS_SOF_PRES   0x80u
#define HS_IF_DETECT     0x01u
#define HS_IF_XFER       0x02u
#define HS_IF_SOF        0x08u
#define HS_IS_TOG_OK     0x40u
#define HS_TOG_DATA1     0x08u
#define HS_EP_TX_EN      0x00000008u
#define HS_EP_RX_EN      0x00040000u

/* ---- USBFS, device view ---- */
#define FS_BASE_CTRL   REG8(0x50000000u)
#define FS_UDEV_CTRL   REG8(0x50000001u)
#define FS_INT_EN      REG8(0x50000002u)
#define FS_DEV_ADDR    REG8(0x50000003u)
#define FS_INT_FG      REG8(0x50000006u)
#define FS_INT_ST      REG8(0x50000007u)
#define FS_RX_LEN      REG16(0x50000008u)
#define FS_UEP4_1_MOD  REG8(0x5000000Cu)
#define FS_UEP2_3_MOD  REG8(0x5000000Du)
#define FS_EP_DMA(n)   REG32(0x50000010u + 4u * (n))
#define FS_EP_TLEN(n)  REG16(0x50000030u + 4u * (n))
#define FS_EP_TX(n)    REG8(0x50000032u + 4u * (n))
#define FS_EP_RX(n)    REG8(0x50000033u + 4u * (n))

#define FS_UC_DMA_EN    0x01u
#define FS_UC_CLR_ALL   0x02u
#define FS_UC_RESET_SIE 0x04u
#define FS_UC_INT_BUSY  0x08u
#define FS_UC_DEV_PU    0x20u
#define FS_UD_PORT_EN   0x01u
#define FS_UD_PD_DIS    0x80u
#define FS_IF_BUS_RST   0x01u
#define FS_IF_XFER      0x02u
#define FS_IF_SUSPEND   0x04u
#define FS_IS_TOG_OK    0x40u
#define FS_RES_ACK      0x00u
#define FS_RES_NAK      0x02u
#define FS_RES_STALL    0x03u
#define FS_RES_MASK     0x03u
#define FS_TOG          0x04u

#endif
