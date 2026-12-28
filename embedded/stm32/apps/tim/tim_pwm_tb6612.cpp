#include <chrono>
#include <cstdlib>

#include "component/key.hpp"
#include "component/oled.hpp"
#include "peripheral/gpio.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static constexpr auto kChannel = TimPwm::Channel::Ch1;
static constexpr uint32_t kRampStepMs = 10;
static constexpr uint32_t kBrakeMs = 200;
static TimPwm g_pwm(TimPwm::Inst::Tim2, 50us);  // 20 kHz

static const char* resetSource(uint32_t flags)
{
    if (flags & RCC_CSR_PORRSTF) {
        return "Power";
    }
    if (flags & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF)) {
        return "Watchdog";
    }
    if (flags & RCC_CSR_SFTRSTF) {
        return "Software";
    }
    if (flags & RCC_CSR_LPWRRSTF) {
        return "LowPower";
    }
    return (flags & RCC_CSR_PINRSTF) ? "NRST" : "Unknown";
}

static void showDrive(Oled& oled, int drive)
{
    if (drive == 0) {
        oled.show(2, 0, "Brake     ");
    } else {
        oled.show(2, 0, drive > 0 ? "Forward  +" : "Reverse  -");
    }
    oled.showFixNumber(2, 10, std::abs(drive), 3);
    oled.showChar(2, 13, '%');
}

int main()
{
    const uint32_t resetFlags = RCC->CSR;
    RCC->CSR = resetFlags | RCC_CSR_RMVF;  // 清除本次标志，供下次启动判读
    System::init();

    // TB6612 A 通道：STBY 接逻辑高电平，电机电源与 STM32 共地。
    Gpio pwma(Gpio::Group::A, 0);
    Gpio ain1(Gpio::Group::A, 4);
    Gpio ain2(Gpio::Group::A, 5);
    pwma.configure(Gpio::Mode::OUTPUT_AF_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    g_pwm.setDuty(kChannel, 0);
    g_pwm.start();
    ain1.configure(Gpio::Mode::OUTPUT_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    ain2.configure(Gpio::Mode::OUTPUT_PP, Gpio::Speed::LOW, Gpio::Pull::NO);
    ain1.set();
    ain2.reset();

    I2c i2c(I2c::Inst::I2c2,
            I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    Oled oled(i2c);
    oled.show(0, 0, "TB6612 Motor A");
    oled.show(1, 0, "PA0 PWM 20 kHz");
    oled.show(3, 0, "Reset: ");
    oled.show(3, 7, resetSource(resetFlags));
    int target = 0;
    int drive = 0;
    showDrive(oled, drive);

    Key key(Gpio::Group::A, 10);
    key.begin(System::now().count());
    uint32_t lastStep = System::now().count();
    uint32_t waitMs = kRampStepMs;
    while (true) {
        const uint32_t now = System::now().count();
        if (key.update(now) == Key::Event::EV_PRESS) {
            target = target == 100 ? -100 : target + 20;
        }

        // 每 10 ms 变化一个百分点。换向先降到零并保持制动，再切换方向。
        if (target != drive && now - lastStep >= waitMs) {
            if (drive == 0) {
                if (target > 0) {
                    ain2.reset();
                    ain1.set();
                } else {
                    ain1.reset();
                    ain2.set();
                }
            }
            drive += target > drive ? 1 : -1;
            g_pwm.setDuty(kChannel, std::abs(drive));
            lastStep = now;
            waitMs = drive == 0 ? kBrakeMs : kRampStepMs;
            if (drive % 5 == 0) {
                showDrive(oled, drive);
            }
        }
        System::delay(1ms);
    }
}
