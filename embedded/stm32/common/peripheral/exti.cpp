/*!
 * \file exti.cpp
 * \brief per-line EXTI 中断 trampoline 与 Exti 成员函数定义。
 *
 * 注意 1：F1 共 7 条外部中断线（EXTI0~EXTI4、EXTI9_5、EXTI15_10），
 * 启动文件的向量槽引用这 7 个符号名（weak → Default_Handler），
 * 这里提供强定义覆盖。
 *
 */
#include "peripheral/exti.hpp"

#include "stm32f1xx_hal.h"  // HAL_NVIC_SetPriority（优先级打包）

namespace stm32
{

Exti::Exti(Gpio::Group group, uint8_t pin, Edge edge, Gpio::Pull pull, uint8_t irq_pri) noexcept
        : gpio_(group, pin), group_(static_cast<uint8_t>(group)), pin_(pin)
{
    if (pin > 15u) {
        System::panic(0x5101);
    }
    if (g_active[group_][pin] != nullptr) {
        System::panic(0x5102);  // 同一 (端口, pin) 重复构造
    }
    for (uint8_t g = 0; g < 3u; ++g) {
        if (g != group_ && g_active[g][pin] != nullptr) {
            System::panic(0x5103);  // 同一 EXTI 线已被其他端口占用
        }
    }

    // AFIO 映射 + RTSR/FTSR/IMR 由 Gpio::configure(IT 模式) 内的 HAL 完成
    gpio_.configure(itMode(edge), Gpio::Speed::MEDIUM, pull);

    HAL_NVIC_SetPriority(kIrqn[lineOf(pin)], irq_pri, 0);
    NVIC_EnableIRQ(kIrqn[lineOf(pin)]);
    g_active[group_][pin] = this;
}

Exti::~Exti()
{
    const uint32_t bit = 1u << pin_;
    EXTI->IMR &= ~bit;
    EXTI->PR = bit;  // W1C
    const uint8_t line = lineOf(pin_);
    g_active[group_][pin_] = nullptr;

    bool line_busy = false;
    for (uint8_t g = 0; g < 3u && !line_busy; ++g) {
        for (uint8_t p = 0; p < 16u; ++p) {
            if (g_active[g][p] != nullptr && lineOf(p) == line) {
                line_busy = true;
                break;
            }
        }
    }
    if (!line_busy) {
        NVIC_DisableIRQ(kIrqn[line]);
    }
}

void Exti::subscribe(Cb* cb, void* ctx) noexcept
{
    cb_ = cb;
    ctx_ = ctx;
    NVIC_EnableIRQ(kIrqn[lineOf(pin_)]);
}

void Exti::unsubscribe() noexcept
{
    cb_ = nullptr;
    ctx_ = nullptr;
}

}  // namespace stm32

extern "C" void EXTI0_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(0);
}

extern "C" void EXTI1_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(1);
}

extern "C" void EXTI2_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(2);
}

extern "C" void EXTI3_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(3);
}

extern "C" void EXTI4_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(4);
}

extern "C" void EXTI9_5_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(5);
}

extern "C" void EXTI15_10_IRQHandler(void)
{
    stm32::detail::extiIrqDispatch(6);
}
