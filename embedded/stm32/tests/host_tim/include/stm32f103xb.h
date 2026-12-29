#pragma once
// 主机端最小 CMSIS 替身：只保留 common/peripheral/tim.hpp、tim.cpp 用到的
// TIMx/RCC/NVIC 定义，位值与 stm32f103xb.h 一致。
//
// 与真实硅片的两处分歧（有意为之，用来暴露"寄存器被截断/标志清不掉"这类 bug）：
// - TIMx_SR 建模成 rc_w0 语义：写 0 清位、写 1 保持不变（真实 F1 定义）；
// - PSC/ARR/CNT/CCR 建模成 16 位，超宽写入按硬件截断（写 0x10000 只会得到 0）。
#include <cstdint>

#define __NVIC_PRIO_BITS 4u
inline uint32_t g_primask = 0;
inline uint32_t __get_PRIMASK() { return g_primask; }
inline void __disable_irq() { g_primask = 1; }
inline void __set_PRIMASK(uint32_t mask) { g_primask = mask; }

// ── 寄存器块 ──

/// TIMx_SR：rc_w0（写 0 清标志，写 1 不变）
struct MockTimSr {
    uint32_t bits = 0;

    void operator=(uint32_t v) noexcept
    {
        bits &= v;  // rc_w0
    }
    operator uint32_t() const noexcept
    {
        return bits;
    }
    /// 模拟硬件置位（ISR 触发源）
    void setFlags(uint32_t f) noexcept
    {
        bits |= f;
    }
};

/// 16 位寄存器（PSC/ARR/CNT/CCR）：写入按硬件宽度截断
struct MockReg16 {
    uint16_t v = 0;
    MockTimSr* sr = nullptr;
    uint32_t capture_flag = 0;

    void operator=(uint32_t x) noexcept
    {
        v = static_cast<uint16_t>(x);
    }
    operator uint32_t() const noexcept
    {
        if (sr != nullptr) {
            sr->bits &= ~capture_flag;
        }
        return v;
    }
};

struct TIM_TypeDef {
    uint32_t CR1;
    uint32_t CR2;
    uint32_t SMCR;
    uint32_t DIER;
    MockTimSr SR;
    uint32_t EGR;
    uint32_t CCMR1;
    uint32_t CCMR2;
    uint32_t CCER;
    MockReg16 CNT;
    MockReg16 PSC;
    MockReg16 ARR;
    MockReg16 CCR1{0, &SR, 1u << 1};
    MockReg16 CCR2{0, &SR, 1u << 2};
    MockReg16 CCR3;
    MockReg16 CCR4;
    uint32_t BDTR;
};

struct RCC_TypeDef {
    uint32_t CR;
    uint32_t CFGR;
    uint32_t APB2ENR;
    uint32_t APB1ENR;
};

extern TIM_TypeDef g_mock_tim1;
extern TIM_TypeDef g_mock_tim2;
extern TIM_TypeDef g_mock_tim3;
extern TIM_TypeDef g_mock_tim4;
extern RCC_TypeDef g_mock_rcc;

#define TIM1 (&g_mock_tim1)
#define TIM2 (&g_mock_tim2)
#define TIM3 (&g_mock_tim3)
#define TIM4 (&g_mock_tim4)
#define RCC (&g_mock_rcc)

// ── 位定义（与 stm32f103xb.h 一致）──

#define TIM_CR1_CEN (0x1u << 0)
#define TIM_CR1_URS (0x1u << 2)
#define TIM_CR1_OPM (0x1u << 3)
#define TIM_CR1_DIR (0x1u << 4)
#define TIM_CR1_ARPE (0x1u << 7)

#define TIM_SMCR_SMS_Pos (0U)
#define TIM_SMCR_SMS_2 (0x4u << TIM_SMCR_SMS_Pos)
#define TIM_SMCR_TS_Pos (4U)
#define TIM_SMCR_ETF_Pos (8U)
#define TIM_SMCR_ETPS_Pos (12U)
#define TIM_SMCR_ECE_Pos (14U)
#define TIM_SMCR_ECE (0x1u << TIM_SMCR_ECE_Pos)
#define TIM_SMCR_ETP_Pos (15U)

#define TIM_CCMR1_CC1S_Pos (0U)
#define TIM_CCMR1_CC1S_0 (0x1u << TIM_CCMR1_CC1S_Pos)
#define TIM_CCMR1_CC1S_1 (0x2u << TIM_CCMR1_CC1S_Pos)
#define TIM_CCMR1_CC2S_0 (0x1u << 8)
#define TIM_CCMR1_CC2S_1 (0x2u << 8)
#define TIM_CCMR1_IC2F_Pos (12U)
#define TIM_CCMR1_IC1F_Pos (4U)
#define TIM_CCMR1_OC1PE (0x1u << 3)
#define TIM_CCMR1_OC1M_1 (0x2u << 4)
#define TIM_CCMR1_OC1M_2 (0x4u << 4)
#define TIM_CCER_CC1E (0x1u << 0)
#define TIM_CCER_CC1P (0x1u << 1)
#define TIM_CCER_CC2E (0x1u << 4)
#define TIM_CCER_CC2P (0x1u << 5)

#define TIM_BDTR_MOE (0x1u << 15)

#define TIM_EGR_UG (0x1u << 0)

#define TIM_SR_UIF (0x1u << 0)
#define TIM_SR_CC1IF (0x1u << 1)
#define TIM_SR_CC2IF (0x1u << 2)
#define TIM_SR_CC3IF (0x1u << 3)
#define TIM_SR_CC4IF (0x1u << 4)
#define TIM_SR_CC1OF (0x1u << 9)
#define TIM_SR_CC2OF (0x1u << 10)

#define RCC_APB2ENR_TIM1EN (0x1u << 11)
#define RCC_APB1ENR_TIM2EN (0x1u << 0)
#define RCC_APB1ENR_TIM3EN (0x1u << 1)
#define RCC_APB1ENR_TIM4EN (0x1u << 2)

// ── NVIC（真实 F1 的中断号）──

typedef enum {
    TIM1_BRK_IRQn = 24,
    TIM1_UP_IRQn = 25,
    TIM1_TRG_COM_IRQn = 26,
    TIM1_CC_IRQn = 27,
    TIM2_IRQn = 28,
    TIM3_IRQn = 29,
    TIM4_IRQn = 30,
} IRQn_Type;

/// 记录调用次数/优先级，供测试断言
extern int g_nvic_enabled[64];
extern int g_nvic_disabled[64];
extern uint32_t g_nvic_prio[64];

void NVIC_SetPriority(IRQn_Type irq, uint32_t prio) noexcept;
void NVIC_EnableIRQ(IRQn_Type irq) noexcept;
void NVIC_DisableIRQ(IRQn_Type irq) noexcept;
