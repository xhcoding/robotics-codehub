#include <cstdint>
#include <string_view>

#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

// ISR 与主循环共享：volatile 防止主循环把读数提到循环外
static volatile uint32_t g_num = 0;

// ISR 上下文：仅递增计数
static void onTick(uint16_t, void*)
{
    g_num = g_num + 1u;
}

// TIM2 默认（no remap）：TI1 与 ETR 同在 PA0
static Gpio g_pa0(Gpio::Group::A, 0);

static TimTrigger g_pulse(TimTrigger::Inst::Tim2,
                          TimTrigger::Config{
                                  .source = TimTrigger::Source::Etr,
                                  .edge = TimTrigger::Edge::Rising,
                                  .filter = 0,
                          });

/// 右对齐定宽显示（左侧补空格），避免数字变短时残留旧位
static void showNum(Oled& oled, uint8_t line, uint8_t col, uint32_t v, uint8_t width)
{
    char buf[8] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    uint8_t i = width;
    do {
        if (i == 0u) {
            break;  // 超出宽度只保留低位
        }
        buf[--i] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    oled.show(line, col, std::string_view(buf, width));
}

int main()
{
    System::init();

    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);

    oled.show(0, 0, "ETR PA0");
    oled.show(0, 8, "SMCR");

    // PA0 输入 + 上拉（定时器输入脚只需 GPIO 输入）
    g_pa0.configure(Gpio::Mode::INPUT, Gpio::Speed::MEDIUM, Gpio::Pull::UP);

    g_pulse.subscribe(TimTrigger::Evt::Update, onTick);  // 自动 init（写 CCMR1/CCER/SMCR）
    g_pulse.start();

    oled.showFixNumber(0, 12, static_cast<int32_t>(TIM2->SMCR), 16, 4);

    while (true) {
        System::delay(200ms);

        oled.show(1, 0, "in:");
        showNum(oled, 1, 4, g_pa0.test() ? 1u : 0u, 1);

        oled.show(2, 0, "num:");
        showNum(oled, 2, 5, g_num, 6);
    }

    return 0;
}
