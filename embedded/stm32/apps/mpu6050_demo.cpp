/*!
 * \file mpu6050_demo.cpp
 * \brief stm32::Mpu6050 读取示例：I2C2 / PB10-SCL PB11-SDA，控制台 USART1 PA9-TX。
 *
 * 烧录后终端接 USART1（115200-8N1）：
 *   先在 0x68 / 0x69（AD0 决定）两个地址上找器件并验证 WHO_AM_I，
 *   找到后每 500ms 打印一行样本：加速度三轴（LSB + g）、
 *   陀螺仪三轴（LSB + °/s）、温度（°C）。
 *   静置时 AZ ≈ +16384 LSB（+1g），陀螺仪 ≈ 0。
 */
#include <chrono>

#include "component/mpu6050.hpp"
#include "dbg/dbg.hpp"
#include "peripheral/i2c.hpp"
#include "peripheral/uart.hpp"
#include "system/system.hpp"

using namespace std::chrono_literals;

using stm32::I2c;
using stm32::Mpu6050;
using stm32::System;
using stm32::Uart;
using stm32::dbg::bind;
using stm32::dbg::print;

int main()
{
    if (!System::init()) {
        System::panic(0x5000);
    }

    static Uart uart(Uart::Inst::Usart1);
    bind(&uart);

    // I2C2 默认引脚 PB10(SCL)/PB11(SDA)
    I2c i2c(I2c::Inst::I2c2, I2c::Config{.speed = I2c::Speed::Standard100k,
                                          .pins = I2c::Pins::Default});

    // 默认地址 0x68；找不到再试 0x69（AD0 拉高的模块）
    Mpu6050 mpu68(i2c);
    uint8_t const id68 = mpu68.readWhoAmI();
    Mpu6050* active = (id68 == Mpu6050::kId) ? &mpu68 : nullptr;
    uint8_t id69 = 0;
    if (active == nullptr) {
        Mpu6050 mpu69(i2c, 0x69u);
        id69 = mpu69.readWhoAmI();
        if (id69 == Mpu6050::kId) {
            active = &mpu69;
        }
    }

    if (active == nullptr) {
        LOG_E("MPU6050 not found: WHO_AM_I @0x68 = 0x%02X, @0x69 = 0x%02X (expect 0x68)\n"
              "  0x00 = no ACK on that address -> check power / common GND / wiring\n"
              "  other value = a different chip or a clone\n",
              id68, id69);
        while (true) {
            System::delay(1000ms);
        }
    }

    LOG_I("MPU6050 ready @ 0x%02X: 100Hz out, DLPF 44Hz, gyro +/-2000 dps, accel +/-16g\n",
          (active == &mpu68) ? 0x68u : 0x69u);

    constexpr auto kPrintPeriod = 500ms;  // 打印间隔（按串口可读性调整）
    auto last = System::now();
    while (true) {
        if (System::now() - last < kPrintPeriod) {
            continue;
        }
        last = System::now();

        auto const s = active->readSample();
        // 周期数据用 print（不受 DBG_LEVEL 限制，Release 也打印）
        print("A %6d %6d %6d (%6.2f %6.2f %6.2f g)  G %6d %6d %6d (%8.1f %8.1f %8.1f dps)  T %5.1f C\n",
              s.ax, s.ay, s.az,
              Mpu6050::accelToG(s.ax), Mpu6050::accelToG(s.ay), Mpu6050::accelToG(s.az),
              s.gx, s.gy, s.gz,
              Mpu6050::gyroToDps(s.gx), Mpu6050::gyroToDps(s.gy), Mpu6050::gyroToDps(s.gz),
              Mpu6050::tempToCelsius(s.temp));
    }
    return 0;
}
