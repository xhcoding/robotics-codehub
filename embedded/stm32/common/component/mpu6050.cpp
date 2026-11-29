#include "component/mpu6050.hpp"

#include <chrono>
#include <cstddef>
#include <span>

#include "system/system.hpp"

namespace stm32
{
namespace
{

/// MPU-6050 寄存器（InvenSense 数据手册）
constexpr uint8_t kRegSmplrtDiv = 0x19;    ///< 输出数据率分频
constexpr uint8_t kRegConfig = 0x1A;       ///< DLPF 滤波配置
constexpr uint8_t kRegGyroConfig = 0x1B;   ///< 陀螺仪满量程
constexpr uint8_t kRegAccelConfig = 0x1C;  ///< 加速度计满量程
constexpr uint8_t kRegAccelXoutH = 0x3B;   ///< 14 字节样本块起点（0x3B~0x48，自增）
constexpr uint8_t kRegPwrMgmt1 = 0x6B;     ///< 休眠/待机、时钟源
constexpr uint8_t kRegPwrMgmt2 = 0x6C;     ///< 各轴待机位
constexpr uint8_t kRegWhoAmI = 0x75;       ///< 器件 ID

constexpr size_t kSampleBytes = 14;  ///< 0x3B..0x48

/// 大端 16-bit 拼装（寄存器 MSB 在前）
constexpr int16_t pack16(uint8_t hi, uint8_t lo) noexcept
{
    return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint16_t>(hi) << 8) | lo);
}

}  // namespace

Mpu6050::Mpu6050(I2c& i2c, uint8_t addr) : i2c_(i2c), addr_(addr)
{
    (void) writeReg8(kRegPwrMgmt1, 0x01);     // 唤醒，时钟源 = X 轴陀螺仪
    (void) writeReg8(kRegPwrMgmt2, 0x00);     // 所有轴均不待机
    (void) writeReg8(kRegSmplrtDiv, 0x09);    // 输出率 1kHz/(1+9) = 100Hz
    (void) writeReg8(kRegConfig, 0x06);       // DLPF 带宽 44Hz
    (void) writeReg8(kRegGyroConfig, 0x18);   // ±2000°/s（16.4 LSB/(°/s)）
    (void) writeReg8(kRegAccelConfig, 0x18);  // ±16g（4096 LSB/g）

    System::delay(std::chrono::milliseconds(10));  // 等唤醒后陀螺仪/加速度计稳定
}

I2c::Status Mpu6050::writeReg8(uint8_t reg, uint8_t data) const noexcept
{
    return i2c_.writeReg(addr_, reg, I2c::RegSize::Bits8, std::span<const uint8_t>(&data, 1));
}

I2c::Status Mpu6050::readReg8(uint8_t reg, uint8_t& data) const noexcept
{
    return i2c_.readReg(addr_, reg, I2c::RegSize::Bits8, std::span<uint8_t>(&data, 1));
}

Mpu6050::Sample Mpu6050::readSample() const noexcept
{
    // 一条事务读完 14 字节（地址自增）：ACC XYZH/L + TEMP H/L + GYRO XYZH/L
    uint8_t raw[kSampleBytes];
    (void) i2c_.readReg(addr_, kRegAccelXoutH, I2c::RegSize::Bits8,
                        std::span<uint8_t>(raw, kSampleBytes));

    Sample s;
    s.ax = pack16(raw[0], raw[1]);
    s.ay = pack16(raw[2], raw[3]);
    s.az = pack16(raw[4], raw[5]);
    s.temp = pack16(raw[6], raw[7]);
    s.gx = pack16(raw[8], raw[9]);
    s.gy = pack16(raw[10], raw[11]);
    s.gz = pack16(raw[12], raw[13]);
    return s;
}

bool Mpu6050::isPresent() const noexcept
{
    return readWhoAmI() == kId;
}

uint8_t Mpu6050::readWhoAmI() const noexcept
{
    uint8_t id = 0;
    if (readReg8(kRegWhoAmI, id) != I2c::Status::Ok) {
        return 0;
    }
    return id;
}

}  // namespace stm32
