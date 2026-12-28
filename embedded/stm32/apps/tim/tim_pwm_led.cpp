#include <chrono>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static constexpr auto kPwmPeriod = 1ms;
static constexpr auto kBreathPeriod = 4000ms;
static TimPwm g_pwm(TimPwm::Inst::Tim2, kPwmPeriod);

// 每半周期走过 0..100 级亮度，平方映射让低亮度段变化更平缓。
static int breathingDuty(std::chrono::milliseconds phase, int peak)
{
    const auto ramp = phase < kBreathPeriod / 2 ? phase : kBreathPeriod - phase;
    const int level = static_cast<int>(ramp / (kBreathPeriod / 200));
    return (peak * level * level + 5000) / 10000;
}

int main()
{
    System::init();

    // TIM2_CH1 默认映射到 PA0，经限流电阻和 LED 接地。
    Gpio pa0(Gpio::Group::A, 0);
    pa0.configure(Gpio::Mode::OUTPUT_AF_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    int duty = 0;
    int peak = 50;
    g_pwm.setDuty(TimPwm::Channel::Ch1, duty);
    g_pwm.start();

    // OLED 使用 I2C2 默认引脚：PB10 为 SCL，PB11 为 SDA。
    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "TIM2_CH1 PA0");
    oled.show(1, 0, "Freq (Hz): ");
    oled.show(1, 11, static_cast<int32_t>(1s / kPwmPeriod));
    oled.show(2, 0, "Peak (%): ");
    oled.showFixNumber(2, 10, peak, 3);
    oled.show(3, 0, "Duty (%): ");
    oled.showFixNumber(3, 10, duty, 3);

    // PA10 内部上拉，按键另一端接 GND。每次按下调节峰值，0% 时熄灭。
    Key key(Gpio::Group::A, 10);
    uint32_t previous = System::now().count();
    uint32_t lastDisplay = previous;
    auto phase = 0ms;
    key.begin(previous);
    while (true) {
        const uint32_t now = System::now().count();
        phase = (phase + std::chrono::milliseconds(now - previous)) % kBreathPeriod;
        previous = now;
        if (key.update(now) == Key::Event::EV_PRESS) {
            peak = peak == 100 ? 0 : peak + 10;
            oled.showFixNumber(2, 10, peak, 3);
        }

        const int nextDuty = breathingDuty(phase, peak);
        if (nextDuty != duty) {
            duty = nextDuty;
            g_pwm.setDuty(TimPwm::Channel::Ch1, duty);
        }
        if (now - lastDisplay >= 100u) {
            oled.showFixNumber(3, 10, duty, 3);
            lastDisplay = now;
        }
        System::delay(1ms);
    }

    return 0;
}
