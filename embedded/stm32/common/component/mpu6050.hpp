#pragma once

#include <cstdint>

#include "peripheral/i2c.hpp"

namespace stm32
{

/**
 * MPU-6050 六轴 IMU 组件（I2C 主模式寄存器读写）。
 *
 * - 复用一条 stm32::I2c 总线（构造传引用，不拥有）；板子接法是
 *   I2C2 默认 SCL=PB10/SDA=PB11，即 `I2c::Pins::Default`。
 * - 构造函数自动完成寄存器初始化：唤醒（时钟源 = X 轴陀螺仪）、全轴活动、
 *   输出 100Hz、DLPF 44Hz、陀螺仪 ±2000°/s、加速度计 ±16g；
 *   总线上没接 MPU6050 时写入 NACK 被静默忽略（Oled 同款约定）。
 * - 地址默认 0x68；AD0 拉高的模块地址是 0x69，构造时传入即可。
 * - readSample() 一次读 14 字节（0x3B~0x48，寄存器地址自增），
 *   每个样本一条 I2C 事务——比教程的逐字节读（12 条事务）快一个量级。
 * - isPresent() 用 WHO_AM_I == 0x68 验证器件在线且为 MPU-6050。
 *
 * 必须在 System::init() 之后、总线构造之后创建。
 */
class Mpu6050 final
{
public:
    ///< MPU-6050 固定 7-bit 设备地址
    static constexpr uint8_t kAddr = 0x68;
    ///< WHO_AM_I 寄存器的期望值（验真用）
    static constexpr uint8_t kId = 0x68;
    ///< 陀螺仪满量程 ±2000°/s
    static constexpr int16_t kGyroFullScale = 2000;
    ///< 加速度计满量程 ±16g
    static constexpr int16_t kAccelFullScale = 16;
    ///< 灵敏度：加速度计 LSB/g
    static constexpr float kAccelSens = 1.0f / 4096.0f;
    ///< 灵敏度：陀螺仪 LSB/(°/s)
    static constexpr float kGyroSens = 1.0f / 16.4f;

    /// 一个样本：加速度计（LSB）、陀螺仪（LSB）、温度（原始值）
    struct Sample {
        int16_t ax = 0;
        int16_t ay = 0;
        int16_t az = 0;
        int16_t gx = 0;
        int16_t gy = 0;
        int16_t gz = 0;
        int16_t temp = 0;
    };

    /// 构造并初始化（addr = 7-bit 地址：默认 0x68，AD0 拉高的模块用 0x69）
    explicit Mpu6050(I2c& i2c, uint8_t addr = kAddr);

    Mpu6050(Mpu6050 const&) = delete;
    Mpu6050& operator=(Mpu6050 const&) = delete;

    /// 读一个完整样本（加速度计 + 陀螺仪 + 温度，一条 I2C 事务）
    Sample readSample() const noexcept;

    /// 器件在线且为 MPU-6050：WHO_AM_I == 0x68
    bool isPresent() const noexcept;

    /// 读 WHO_AM_I 原始值（事务失败返回 0）
    uint8_t readWhoAmI() const noexcept;

    /// 温度原始值 → 摄氏度（°C）
    static constexpr float tempToCelsius(int16_t raw) noexcept
    {
        return static_cast<float>(raw) / 340.0f + 36.61f;
    }

    /// 加速度 LSB → g
    static constexpr float accelToG(int16_t lsb) noexcept
    {
        return static_cast<float>(lsb) * kAccelSens;
    }

    /// 陀螺仪 LSB → °/s
    static constexpr float gyroToDps(int16_t lsb) noexcept
    {
        return static_cast<float>(lsb) * kGyroSens;
    }

private:
    /// 写一个 8-bit 寄存器
    I2c::Status writeReg8(uint8_t reg, uint8_t data) const noexcept;
    /// 读一个 8-bit 寄存器
    I2c::Status readReg8(uint8_t reg, uint8_t& data) const noexcept;

    I2c& i2c_;
    uint8_t addr_;
};

}  // namespace stm32
