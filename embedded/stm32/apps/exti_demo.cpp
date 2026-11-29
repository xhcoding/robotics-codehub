#include "component/led.hpp"
#include "peripheral/exti.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

/// EXTI 回调（ISR 上下文）：仅置标志，不做阻塞操作
static inline volatile bool s_pressed = false;

int main()
{
    System::init();

    Led led(Gpio::Group::C, 13, Led::ActiveMode::LOW);

    // PA10 按键按下（下降沿，上拉输入）
    Exti key(Gpio::Group::A, 10, Exti::Edge::FALLING);
    key.subscribe([](void*) { s_pressed = true; });

    while (true) {
        if (s_pressed) {
            s_pressed = false;
            led.toggle();
        }
        System::delay(1ms);
    }

    return 0;
}
