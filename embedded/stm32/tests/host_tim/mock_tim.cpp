// mock CMSIS：TIM1~4 寄存器块、RCC、NVIC 调用记录
#include <cstring>

#include "stm32f103xb.h"

TIM_TypeDef g_mock_tim1{};
TIM_TypeDef g_mock_tim2{};
TIM_TypeDef g_mock_tim3{};
TIM_TypeDef g_mock_tim4{};
RCC_TypeDef g_mock_rcc{};

int g_nvic_enabled[64]{};
int g_nvic_disabled[64]{};
uint32_t g_nvic_prio[64]{};

void NVIC_SetPriority(IRQn_Type irq, uint32_t prio) noexcept
{
    g_nvic_prio[static_cast<int>(irq)] = prio;
}

void NVIC_EnableIRQ(IRQn_Type irq) noexcept
{
    ++g_nvic_enabled[static_cast<int>(irq)];
}

void NVIC_DisableIRQ(IRQn_Type irq) noexcept
{
    ++g_nvic_disabled[static_cast<int>(irq)];
}
