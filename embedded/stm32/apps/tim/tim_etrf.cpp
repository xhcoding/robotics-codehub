#include "component/oled.hpp"
#include "peripheral/i2c.hpp"
#include "system/system.hpp"
#include "peripheral/tim.hpp"
#include "peripheral/gpio.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static uint32_t g_num = 0;

static void onTick(uint16_t, void*)
{
    g_num++;
}


int main()
{
    System::init();

    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);

    oled.show(0, 0, "TIM ETRF");

    Gpio pa0(Gpio::Group::A, 0);
    pa0.configure(Gpio::Mode::INPUT, Gpio::Speed::MEDIUM, Gpio::Pull::UP);

    Tim tick(Tim::Inst::Tim2, 1us);
    tick.subscribe(Tim::Evt::Update, onTick);
    tick.start();

    oled.show(3, 0, "psc:");
    oled.showFixNumber(3, 4, tick.psc(), 4);
    oled.show(3, 8, "arr:");
    oled.showFixNumber(3, 12, tick.arr(), 4);
    

    while (true) {
        System::delay(1000ms);
        oled.show(1, 0, "num: ");
        oled.show(1, 5, g_num);

        oled.show(2, 0, "cnt: ");
        oled.show(2, 5, tick.cnt());
    }

    return 0;
}
