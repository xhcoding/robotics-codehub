#pragma once

#include <stdint.h>

namespace stm32
{

class Gpio
{
public:
    enum class Group { A, B, C };
    enum class Mode {
        INPUT,
        OUTPUT_PP,
        OUTPUT_OD,
        OUTPUT_AF_PP,
        OUTPUT_AF_OD,
        IT_RISING,          ///< 输入 + 上升沿中断（AFIO/EXTI 由 HAL 配置）
        IT_FALLING,         ///< 输入 + 下降沿中断
        IT_RISING_FALLING,  ///< 输入 + 双边沿中断
    };
    enum class Speed { LOW, MEDIUM, HIGH };

    enum class Pull { NO, UP, DOWN };

public:
    Gpio(Group group, uint8_t pin);

    void configure(Mode mode, Speed speed, Pull pull);

    void set();

    void reset();

    bool test();

    void toggle();

private:
    void enableClock();

private:
    void* port_;
    uint16_t pin_;
};

}  // namespace stm32
