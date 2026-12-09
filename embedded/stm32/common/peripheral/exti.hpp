#pragma once

#include <cstdint>

#include "peripheral/gpio.hpp"
#include "stm32f103xb.h"  // EXTI / AFIO / IRQn
#include "system/system.hpp"

namespace stm32
{

namespace detail
{
/**
 * per-line EXTI 中断 trampoline（exti.cpp）入口。
 *
 * @param line 线索引（0..6，对应 kIrqn 顺序）
 */
void extiIrqDispatch(uint8_t line) noexcept;
}  // namespace detail

/**
 * GPIO 外部中断（EXTI）封装。
 *
 * 构造时经 HAL 一次性完成：输入配置、AFIO 映射、触发边沿、NVIC 使能。
 *
 * F1 的 16 个 pin 由 7 条中断线共享：EXTI0~EXTI4（pin0~4）、EXTI9_5（pin5~9）、
 * EXTI15_10（pin10~15）；同一条线同一时刻只能映射到一个端口的 pin（AFIO 限制）。
 * 回调运行在 ISR 上下文：保持简短，禁止阻塞。
 */
class Exti final
{
public:
    ///< 触发边沿
    enum class Edge : uint8_t { RISING, FALLING, BOTH };
    ///< 事件回调类型（ISR 上下文，ctx 原样传入）
    using Cb = void(void*);

    /**
     * 构造外部中断实例（时钟、AFIO、触发边沿、NVIC 全部自动完成）。
     *
     * @param group 端口
     * @param pin pin 号（0~15）
     * @param edge 触发边沿
     * @param pull 输入上下拉
     * @param irq_pri 中断优先级（0 最高）
     * @note pin 越界（0x5101）、同一 (端口, pin) 重复构造（0x5102）或
     *       同一 EXTI 线已被其他端口的同编号 pin 占用（0x5103）时 panic
     */
    Exti(Gpio::Group group, uint8_t pin, Edge edge, Gpio::Pull pull = Gpio::Pull::UP,
         uint8_t irq_pri = 2) noexcept;

    /**
     * 析构：清本 pin 中断使能位与挂起位、摘除登记；
     * 若该中断线已无其他实例使用则禁用 NVIC 线。
     */
    ~Exti();

    Exti(const Exti&) = delete;
    Exti& operator=(const Exti&) = delete;

    // ── 事件 ──
    ///< 订阅回调（重新使能中断线，幂等）
    void subscribe(Cb* cb, void* ctx = nullptr) noexcept;
    ///< 退订回调（事件挂起仍会清除，仅不再回调）
    void unsubscribe() noexcept;

    // ── 挂起状态 ──
    ///< 本 pin 是否有未清除的挂起事件（PR 位）
    [[nodiscard]] bool pending() const noexcept
    {
        return (EXTI->PR & (1u << pin_)) != 0u;
    }

    ///< 清除本 pin 的挂起位
    void clearPending() noexcept
    {
        EXTI->PR = 1u << pin_;
    }

    bool test()
    {
        return gpio_.test();
    }

private:
    /// 唯一外部入口：per-line IRQ trampoline（exti.cpp）
    friend void detail::extiIrqDispatch(uint8_t line) noexcept;

    /// 回调入口（仅由 detail::extiIrqDispatch 调用；未订阅时忽略）
    void fire() noexcept
    {
        if (cb_ != nullptr) {
            cb_(ctx_);
        }
    }

    /// pin → 线索引（0..6，对应 kIrqn 顺序）
    [[nodiscard]] static uint8_t lineOf(uint8_t pin) noexcept
    {
        if (pin < 5u) {
            return pin;
        }
        return pin < 10u ? 5u : 6u;
    }

    /// 触发边沿 → Gpio IT 模式
    [[nodiscard]] static Gpio::Mode itMode(Edge edge) noexcept
    {
        switch (edge) {
        case Edge::RISING:
            return Gpio::Mode::IT_RISING;
        case Edge::FALLING:
            return Gpio::Mode::IT_FALLING;
        default:
            return Gpio::Mode::IT_RISING_FALLING;
        }
    }

    /// AFIO 是否把该 pin 所在 EXTI 线映射到端口 group（0=A, 1=B, 2=C）
    [[nodiscard]] static bool afioMapped(uint8_t pin, uint8_t group) noexcept
    {
        return ((AFIO->EXTICR[pin >> 2u] >> ((pin & 3u) * 4u)) & 0xFu) ==
               static_cast<uint32_t>(group);
    }

    /// 线索引对应的主中断线：EXTI0~EXTI4、EXTI9_5、EXTI15_10
    static constexpr IRQn_Type kIrqn[7] = {EXTI0_IRQn, EXTI1_IRQn,   EXTI2_IRQn,    EXTI3_IRQn,
                                           EXTI4_IRQn, EXTI9_5_IRQn, EXTI15_10_IRQn};

    Gpio gpio_;
    uint8_t group_;  ///< 端口索引 0..2
    uint8_t pin_;    ///< pin 号 0..15
    Cb* cb_ = nullptr;
    void* ctx_ = nullptr;

    ///< 每 (端口, pin) 至多一个 Exti（构造登记/析构摘除）
    inline static Exti* g_active[3][16] = {};
};

namespace detail
{
inline void extiIrqDispatch(uint8_t line) noexcept
{
    const uint8_t lo = (line < 5u) ? line : (line == 5u ? 5u : 10u);
    const uint8_t hi = (line < 5u) ? line : (line == 5u ? 9u : 15u);
    for (uint8_t p = lo; p <= hi; ++p) {
        const uint32_t bit = 1u << p;
        if ((EXTI->PR & bit) == 0u) {
            continue;
        }
        EXTI->PR = bit;  // W1C
        for (uint8_t g = 0; g < 3u; ++g) {
            if (Exti::g_active[g][p] != nullptr && Exti::afioMapped(p, g)) {
                Exti::g_active[g][p]->fire();
                break;
            }
        }
    }
}
}  // namespace detail

}  // namespace stm32
