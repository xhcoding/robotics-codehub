#include "component/oled.hpp"
#include "peripheral/i2c.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

int main()
{
    System::init();

    // I2C2 默认：SCL=PB10, SDA=PB11（开漏 + 内部上拉，400kHz；板上需 4.7kΩ 外部上拉）
    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);  // 构造自动完成 SSD1306 初始化（上电延时 + 清屏）

    oled.show(0, 0, "STM32F103 + OLED");
    oled.show(1, 0, "SSD1306 I2C @ 0x3C");

    uint32_t tick = 0;
    while (true) {
        oled.showFixNumber(2, 0, tick, 10, 10);
        oled.showFixNumber(3, 0, tick, 16, 8);
        tick = tick + 1u;
        System::delay(100ms);
    }

    return 0;
}
