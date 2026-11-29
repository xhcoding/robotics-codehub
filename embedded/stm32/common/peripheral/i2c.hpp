#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

#include "stm32f1xx_hal.h"  // I2C_HandleTypeDef
#include "system/system.hpp"

namespace stm32
{

namespace detail
{

/// 时间量 → 毫秒数（整数截断）
template <class Duration>
    requires std::convertible_to<Duration, std::chrono::milliseconds>
constexpr uint32_t toMs(Duration d) noexcept
{
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

/**
 * per-instance I2C 中断 trampoline（i2c.cpp）入口。
 *
 * @param idx 实例索引（0..1，对应 I2C1~I2C2）
 * @param ev  true=事件线（EV），false=错误线（ER）
 */
void i2cIrqDispatch(uint8_t idx, bool ev) noexcept;

/**
 * per-instance Msp 分发（由 i2c.cpp 里的 HAL_I2C_MspInit/DeInit 调用）。
 *
 * @param idx  实例索引
 * @param init true=mspInit，false=mspDeInit
 */
void i2cMspDispatch(uint8_t idx, bool init) noexcept;
}  // namespace detail

/**
 * 通用 I2C 主机（I2C1~I2C2），基于 HAL，阻塞 + 超时。
 *
 * 设计要点：
 * - F1 的 I2C 典型用法是传感器/EEPROM 的寄存器事务，API 做成阻塞 + 超时即可，
 *   不需要 Uart 那样的异步环缓冲。
 * - F1 HAL 的已知坑：地址 NACK 或数据相位超时时，状态机可能停在“传输挂起
 *   未发 STOP”（handle 却已是 READY）。本类在每次失败后做 DeInit+Init 软复位
 *   并自动重试（kRetry 次），对调用方透明；因此所有 API 都保证返回后外设干净。
 * - 引脚均为开漏输出 + 内部上拉；硬件上 SCL/SDA 需外部 4.7kΩ 上拉（100k
 *   速率下外部上拉是 I2C 规范的硬要求，内部上拉只作辅助）。
 * - 设备地址传 7-bit 原值（如 0x3C、0x50），不要左移；类内部会先转成
 *   8-bit 总线地址（addr<<1）再调 HAL——F1 主机地址字节按 DR 原值上线，
 *   HAL 宏不左移（详见 i2c.cpp toBusAddr）。
 * - 受本 HAL 版本 IS_I2C_CLOCK_SPEED 限制，只支持 100k/400k。
 *
 * 引脚映射（RM0008 表48 / DS8628 表5，AFIO_MAPR 控制）：
 * - I2C1（I2C1_REMAP 位1）：0 → SCL=PB6/SDA=PB7（Default）；1 → SCL=PB8/SDA=PB9（Remap）
 * - I2C2（I2C2_REMAP 位12）：0 → SCL=PB10/SDA=PB11（Default）；1 → SCL=PB3/SDA=PB4（Remap）
 * - 注意：F103 的 PA8/PA9 不是 I2C1 复用脚（TIM1_CH1/MCO、TIM1_CH2）
 *
 * 必须在 System::init() 之后构造（CCR 计算依赖 HAL 缓存的 PCLK1 频率）。
 */
class I2c final
{
public:
    ///< 失败后的额外重试次数（总尝试 = 1 + kRetry）
    static constexpr uint8_t kRetry = 2u;

    ///< I2C 实例
    enum class Inst : uint8_t { I2c1 = 0, I2c2 = 1 };
    ///< 引脚组（AFIO 重映射）
    enum class Pins : uint8_t {
        Default,  ///< I2C1: SCL=PB6/SDA=PB7； I2C2: SCL=PB10/SDA=PB11
        Remap,    ///< I2C1: SCL=PB8/SDA=PB9； I2C2: SCL=PB3/SDA=PB4
    };
    ///< 总线速率
    enum class Speed : uint8_t { Standard100k, Fast400k };
    ///< 寄存器（内存）地址宽度
    enum class RegSize : uint8_t { Bits8, Bits16 };
    ///< 事务结果
    enum class Status : uint8_t {
        Ok,       ///< 成功
        Nack,     ///< 无设备 ACK（地址上没有器件或器件异常）
        Timeout,  ///< 等待标志超时
        Error,    ///< 其他（总线错误/仲裁丢失/句柄忙）
    };

    /// 构造配置
    struct Config {
        Speed speed = Speed::Fast400k;
        Pins pins = Pins::Default;
        uint32_t timeout_ms = 50;  ///< 默认事务超时
        uint8_t irq_pri = 3;       ///< EV/ER 中断优先级（0 最高）
    };

    /**
     * 构造并使能实例（时钟、GPIO、重映射、NVIC 全部自动完成）。
     *
     * @param inst I2C 实例
     * @note 同一实例重复构造（0x6102）/ 配置非法（0x6101）/ HAL 初始化失败
     *       （0x6103）时 panic
     */
    I2c(Inst inst) : I2c(inst, Config()) {}

    /**
     * 构造并使能实例（自定义配置）。
     *
     * @param inst I2C 实例
     * @param cfg  配置
     */
    explicit I2c(Inst inst, Config const& cfg);

    /**
     * 析构：屏蔽中断线、HAL DeInit、摘除实例注册。
     */
    ~I2c();

    I2c(I2c const&) = delete;
    I2c& operator=(I2c const&) = delete;

    // ── 原始主机事务：START + addr(R/W) + 数据 + STOP ──

    /// 主机写（默认超时取 Config::timeout_ms）
    Status write(uint8_t dev, std::span<const uint8_t> data) noexcept
    {
        return writeImpl(dev, data, cfg_.timeout_ms);
    }

    /// 主机写（自定义超时）
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::milliseconds>
    Status write(uint8_t dev, std::span<const uint8_t> data, Duration timeout) noexcept
    {
        return writeImpl(dev, data, detail::toMs(timeout));
    }

    /// 主机读（默认超时取 Config::timeout_ms）
    Status read(uint8_t dev, std::span<uint8_t> out) noexcept
    {
        return readImpl(dev, out, cfg_.timeout_ms);
    }

    /// 主机读（自定义超时）
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::milliseconds>
    Status read(uint8_t dev, std::span<uint8_t> out, Duration timeout) noexcept
    {
        return readImpl(dev, out, detail::toMs(timeout));
    }

    // ── 寄存器（内存）事务：addr(W)+寄存器地址 / 重启+addr(R)+数据 ──

    /// 写寄存器（默认超时取 Config::timeout_ms）
    Status writeReg(uint8_t dev, uint16_t reg, RegSize rsize,
                    std::span<const uint8_t> data) noexcept
    {
        return writeRegImpl(dev, reg, rsize, data, cfg_.timeout_ms);
    }

    /// 写寄存器（自定义超时）
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::milliseconds>
    Status writeReg(uint8_t dev, uint16_t reg, RegSize rsize, std::span<const uint8_t> data,
                    Duration timeout) noexcept
    {
        return writeRegImpl(dev, reg, rsize, data, detail::toMs(timeout));
    }

    /// 读寄存器（默认超时取 Config::timeout_ms）
    Status readReg(uint8_t dev, uint16_t reg, RegSize rsize, std::span<uint8_t> out) noexcept
    {
        return readRegImpl(dev, reg, rsize, out, cfg_.timeout_ms);
    }

    /// 读寄存器（自定义超时）
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::milliseconds>
    Status readReg(uint8_t dev, uint16_t reg, RegSize rsize, std::span<uint8_t> out,
                   Duration timeout) noexcept
    {
        return readRegImpl(dev, reg, rsize, out, detail::toMs(timeout));
    }

    // ── 探测 ──

    /**
     * 探测地址上是否有器件（发地址 W 等 ACK，不发数据）。
     *
     * @return Ok=有器件；Nack=无器件；Timeout=总线卡死
     */
    Status probe(uint8_t dev) noexcept
    {
        return probeImpl(dev, cfg_.timeout_ms);
    }

    /// 探测（自定义超时）
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::milliseconds>
    Status probe(uint8_t dev, Duration timeout) noexcept
    {
        return probeImpl(dev, detail::toMs(timeout));
    }

private:
    ///< 仅 i2c.cpp 的 trampoline / HAL 回调可进入内部处理
    friend void detail::i2cIrqDispatch(uint8_t, bool) noexcept;
    friend void detail::i2cMspDispatch(uint8_t, bool) noexcept;

    // ── 事务实现（含重试 + 失败后软复位，见 i2c.cpp）──
    /// 重试模板：每次尝试前保证句柄 READY，失败后软复位再试
    template <class F>
    Status runTx(F&& fn) noexcept;
    Status writeImpl(uint8_t dev, std::span<const uint8_t> data, uint32_t timeout_ms) noexcept;
    Status readImpl(uint8_t dev, std::span<uint8_t> out, uint32_t timeout_ms) noexcept;
    Status writeRegImpl(uint8_t dev, uint16_t reg, RegSize rsize, std::span<const uint8_t> data,
                        uint32_t timeout_ms) noexcept;
    Status readRegImpl(uint8_t dev, uint16_t reg, RegSize rsize, std::span<uint8_t> out,
                       uint32_t timeout_ms) noexcept;
    Status probeImpl(uint8_t dev, uint32_t timeout_ms) noexcept;

    // ── 构造/析构辅助（i2c.cpp）──
    void validate() const;
    void configureHal();
    void mspInit();           ///< HAL_I2C_MspInit 入口：时钟/重映射/引脚/NVIC
    void mspDeInit();         ///< HAL_I2C_MspDeInit 入口：引脚退回输入并关时钟
    void recover() noexcept;  ///< 失败后 DeInit+Init 软复位（清掉挂起的传输）

    /// HAL 结果 → Status
    [[nodiscard]] Status mapStatus(HAL_StatusTypeDef st) const noexcept;

    I2C_HandleTypeDef hal_{};
    Config cfg_;
    uint8_t idx_ = 0;  ///< 实例索引 0..1
};

}  // namespace stm32
