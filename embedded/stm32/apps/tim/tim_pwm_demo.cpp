#include <chrono>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static constexpr auto kPwmPeriod = 20ms;
static TimPwm g_pwm(TimPwm::Inst::Tim2, kPwmPeriod);

int main()
{
    System::init();

    // TIM2_CH1 默认映射到 PA0。
    Gpio pa0(Gpio::Group::A, 0);
    pa0.configure(Gpio::Mode::OUTPUT_AF_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    int duty = 50;
    g_pwm.setDuty(TimPwm::Channel::Ch1, duty);
    g_pwm.start();

    // OLED 使用 I2C2 默认引脚：PB10 为 SCL，PB11 为 SDA。
    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "TIM2_CH1 PA0");
    oled.show(1, 0, "Freq (Hz): ");
    oled.show(1, 11, static_cast<int32_t>(1s / kPwmPeriod));
    oled.show(2, 0, "Period(ms): ");
    oled.show(2, 12, static_cast<int32_t>(kPwmPeriod.count()));
    oled.show(3, 0, "Duty (%): ");
    oled.show(3, 10, duty);

    // PA10 内部上拉，按键另一端接 GND。每次按下增加 10 个百分点。
    Key key(Gpio::Group::A, 10);
    key.begin(System::now().count());
    while (true) {
        if (key.update(System::now().count()) == Key::Event::EV_PRESS) {
            duty = duty == 100 ? 0 : duty + 10;
            g_pwm.setDuty(TimPwm::Channel::Ch1, duty);
            if (duty == 0) {
                oled.show(3, 11, "  ");  // 清除 100 的末两位
            }
            oled.show(3, 10, duty);
        }
        System::delay(1ms);
    }

    return 0;
}
