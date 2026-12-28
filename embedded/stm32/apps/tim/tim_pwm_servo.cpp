#include <chrono>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static constexpr auto kPeriod = 20ms;
static constexpr auto kMinPulse = 500us;
static constexpr auto kMaxPulse = 2500us;
static TimPwm g_pwm(TimPwm::Inst::Tim2, kPeriod);

int main()
{
    System::init();

    // 舵机信号线接 PA0（TIM2_CH1），舵机电源与开发板共地。
    Gpio pa0(Gpio::Group::A, 0);
    pa0.configure(Gpio::Mode::OUTPUT_AF_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    auto pulse = 1500us;
    auto step = 100us;
    g_pwm.setPulseWidth(TimPwm::Channel::Ch1, pulse);
    g_pwm.start();

    // OLED 默认接 I2C2，SCL 为 PB10，SDA 为 PB11。
    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "SERVO PA0");
    oled.show(1, 0, "Period(ms): ");
    oled.show(1, 12, static_cast<int32_t>(kPeriod.count()));
    oled.show(2, 0, "Pulse(us): ");
    oled.showFixNumber(2, 11, static_cast<int32_t>(pulse.count()), 4);
    oled.show(3, 0, "Key PA10: 100us");

    // 按键接 PA10 和 GND。到达端点后反向，避免从一端直接跳到另一端。
    Key key(Gpio::Group::A, 10);
    key.begin(System::now().count());
    while (true) {
        if (key.update(System::now().count()) == Key::Event::EV_PRESS) {
            pulse += step;
            if (pulse == kMaxPulse || pulse == kMinPulse) {
                step = -step;
            }
            g_pwm.setPulseWidth(TimPwm::Channel::Ch1, pulse);
            oled.showFixNumber(2, 11, static_cast<int32_t>(pulse.count()), 4);
        }
        System::delay(1ms);
    }
}
