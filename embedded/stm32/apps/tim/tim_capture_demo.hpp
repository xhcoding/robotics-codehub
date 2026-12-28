#pragma once

#include <string_view>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

// PA0 (TIM2_CH1) 用跳线连接 PA6 (TIM3_CH1)，PA10 按键接地。
// OLED 使用 I2C2，SCL 接 PB10，SDA 接 PB11。
inline void runCaptureDemo(stm32::TimIc::Mode mode)
{
    using namespace stm32;
    using namespace std::chrono_literals;
    System::init();

    Gpio output(Gpio::Group::A, 0);
    Gpio input(Gpio::Group::A, 6);
    output.configure(Gpio::Mode::OUTPUT_AF_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    input.configure(Gpio::Mode::INPUT, Gpio::Speed::MEDIUM, Gpio::Pull::DOWN);
    TimPwm pwm(TimPwm::Inst::Tim2, 1ms);
    TimIc ic(TimIc::Inst::Tim3, {.mode = mode});
    int duty = 50;
    pwm.setDuty(TimPwm::Channel::Ch1, duty);
    ic.start();
    pwm.start();

    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "Freq:         Hz");
    oled.show(1, 0, "Period:       us");
    if (mode == TimIc::Mode::Pwmi) {
        oled.show(2, 0, "High:         us");
        oled.show(3, 0, "Duty:      . %");
    } else {
        oled.show(2, 0, "PA0 -> PA6");
        oled.show(3, 0, "TX duty:   %");
    }

    // 数值右对齐至指定列，空格覆盖上次读数多出的位数。
    auto showNumber = [&oled](uint8_t line, uint8_t col, uint8_t width, uint32_t value) {
        char digits[7];
        for (int i = width - 1; i >= 0; --i) {
            digits[i] = value || i == width - 1 ? static_cast<char>('0' + value % 10) : ' ';
            value /= 10;
        }
        oled.show(line, col, std::string_view(digits, width));
    };

    Key key(Gpio::Group::A, 10);
    uint32_t lastRefresh = System::now().count();
    key.begin(lastRefresh);
    while (true) {
        const uint32_t now = System::now().count();
        if (key.update(now) == Key::Event::EV_PRESS) {
            // 保留上升沿和下降沿，避免 0% 和 100% 时失去周期信号。
            duty = duty == 90 ? 10 : duty + 10;
            pwm.setDuty(TimPwm::Channel::Ch1, duty);
        }
        if (now - lastRefresh >= 100u) {
            lastRefresh = now;
            const auto result = ic.read();
            if (result.status == TimIc::Status::Valid) {
                showNumber(0, 6, 7, result.frequency_hz);
                showNumber(1, 8, 5, result.period.count());
                if (mode == TimIc::Mode::Pwmi) {
                    showNumber(2, 8, 5, result.high_time.count());
                    showNumber(3, 8, 3, result.duty_permille / 10);
                    showNumber(3, 12, 1, result.duty_permille % 10);
                }
            } else {
                oled.show(0, 6, "-------");
                oled.show(1, 8, "-----");
                if (mode == TimIc::Mode::Pwmi) {
                    oled.show(2, 8, "-----");
                    oled.show(3, 8, "---.-");
                }
            }
            if (mode == TimIc::Mode::Frequency) {
                showNumber(3, 9, 2, duty);
            }
        }
        System::delay(1ms);
    }
}
