#include <cstdint>
#include <string_view>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

// 6 列可容纳 CNT (0..65535) 和有符号增量 (-32768..32767)。
static void showValue(Oled& oled, uint8_t line, int32_t value)
{
    char field[6] = {' ', ' ', ' ', ' ', ' ', ' '};
    unsigned pos = sizeof(field);
    uint32_t magnitude = value < 0 ? -value : value;
    do {
        field[--pos] = static_cast<char>('0' + magnitude % 10u);
        magnitude /= 10u;
    } while (magnitude);
    if (value < 0) {
        field[--pos] = '-';
    }
    oled.show(line, 10, std::string_view(field, sizeof(field)));
}

int main()
{
    System::init();

    // TIM2 默认映射：A 相接 PA0 (CH1)，B 相接 PA1 (CH2)，编码器与开发板共地。
    Gpio phaseA(Gpio::Group::A, 0);
    Gpio phaseB(Gpio::Group::A, 1);
    phaseA.configure(Gpio::Mode::INPUT, Gpio::Speed::MEDIUM, Gpio::Pull::UP);
    phaseB.configure(Gpio::Mode::INPUT, Gpio::Speed::MEDIUM, Gpio::Pull::UP);
    TimEncoder encoder(TimEncoder::Inst::Tim2, {.filter = 10, .reverse = false});

    // OLED：PB10 (SCL)、PB11 (SDA)。PA10 按键接地清零。
    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "TIM2 Encoder x4");
    oled.show(1, 0, "CNT:");
    oled.show(2, 0, "Delta:");
    oled.show(3, 0, "Dir:");

    Key key(Gpio::Group::A, 10);
    key.begin(System::now().count());
    encoder.start();
    uint32_t lastRefresh = System::now().count();
    while (true) {
        const uint32_t now = System::now().count();
        const bool clear = key.update(now) == Key::Event::EV_PRESS;
        if (clear) {
            encoder.reset();
        }
        if (clear || now - lastRefresh >= 100u) {
            lastRefresh = now;
            const int16_t delta = encoder.readDelta();
            showValue(oled, 1, encoder.cnt());
            showValue(oled, 2, delta);
            // 显示采样窗口内的净方向，静止时硬件 DIR 会保留上次方向。
            oled.show(3, 12, delta > 0 ? "  UP" : delta < 0 ? "DOWN" : "STOP");
        }
        System::delay(1ms);
    }
}
