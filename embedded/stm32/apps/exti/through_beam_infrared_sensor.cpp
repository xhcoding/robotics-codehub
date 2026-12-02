// 对射式红外传感器触发外部中断

#include "component/oled.hpp"
#include "peripheral/exti.hpp"
#include "peripheral/i2c.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static uint32_t g_num = 0;

void onExti(void*)
{
    g_num++;
}

int main()
{
    System::init();

    // I2C2 默认：SCL=PB10, SDA=PB11
    static I2c i2c(I2c::Inst::I2c2,
                   I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    static Oled oled(i2c);  // 构造自动完成 SSD1306 初始化（上电延时 + 清屏）

    static Exti exti(Gpio::Group::B, 14, Exti::Edge::FALLING); // 下降沿触发，挡光片移开时触发

    exti.subscribe(onExti);

    oled.show(0, 0, "ir sensor");

    while (1) {
        System::delay(10ms);
        oled.show(1, 0, "num:");
        oled.show(1, 4, g_num, 16);
    }

    return 0;
}
