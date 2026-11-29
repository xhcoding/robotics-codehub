/*!
 * \file i2c.cpp
 * \brief stm32::I2c：HAL I2C 初始化 + per-instance 中断 trampoline。
 *
 * 只用阻塞（polling）API：EV/ER 中断线仍按 HAL 要求使能，trampoline 在实例
 * 存活期间兜底转发给 HAL_I2C_EV/ER_IRQHandler（阻塞模式下标志未使能，实际
 * 不会触发；IT/DMA 扩展可直接复用该入口）。
 *
 * 失败处理：F1 HAL 阻塞模式在地址 NACK / 数据相位超时时可能留下“传输挂起
 * 未发 STOP”的状态（handle 却已复位为 READY），直接重试会撞上残留传输。
 * 因此每次失败后一律 DeInit+Init 软复位外设（SWRST 清状态机），再重试；
 * 最后一次失败后也复位，保证返回时外设干净。
 */
#include "peripheral/i2c.hpp"

#include "peripheral/gpio.hpp"

namespace stm32
{

namespace
{

// System::panic 的错误码：0x61xx 段留给 I2c
constexpr uint32_t kPanicBadConfig = 0x6101u;  ///< 实例/配置非法
constexpr uint32_t kPanicDuplicate = 0x6102u;  ///< 同一 I2C 实例重复构造
constexpr uint32_t kPanicHalInit = 0x6103u;    ///< HAL_I2C_Init 失败

///< 实例索引 → I2C 外设
constexpr I2C_TypeDef* const kI2c[2] = {I2C1, I2C2};
///< 实例索引 → 事件/错误中断线
constexpr IRQn_Type kEvIrqn[2] = {I2C1_EV_IRQn, I2C2_EV_IRQn};
constexpr IRQn_Type kErIrqn[2] = {I2C1_ER_IRQn, I2C2_ER_IRQn};

struct PinMap {
    Gpio::Group scl_port;
    uint8_t scl_pin;
    Gpio::Group sda_port;
    uint8_t sda_pin;
};

///< [实例][Pins] → SCL/SDA 引脚（RM0008 表48：I2C1 默认 PB6/PB7、重映射 PB8/PB9；
///< I2C2 默认 PB10/PB11、重映射 PB3/PB4）
constexpr PinMap kPinMap[2][2] = {
        /* I2C1 */ {{Gpio::Group::B, 6, Gpio::Group::B, 7}, {Gpio::Group::B, 8, Gpio::Group::B, 9}},
        /* I2C2 */
        {{Gpio::Group::B, 10, Gpio::Group::B, 11}, {Gpio::Group::B, 3, Gpio::Group::B, 4}},
};

///< 每实例至多一个 I2c（构造注册 / 析构摘除）；Msp 分发也依赖它
I2c* g_active[2] = {};

///< I2C2 重映射位（AFIO_MAPR bit12；本 CMSIS 头未提供该宏，直接用位定义）
constexpr uint32_t kAfioI2c2Remap = 1u << 12u;

///< I2C 外设指针 → 实例索引
uint8_t idxOf(I2C_TypeDef* r) noexcept
{
    if (r == I2C1) {
        return 0;
    }
    if (r == I2C2) {
        return 1;
    }
    return 0xFFu;
}

}  // namespace

// ── 构造 / 析构 ──

I2c::I2c(Inst inst, Config const& cfg) : cfg_(cfg), idx_(static_cast<uint8_t>(inst))
{
    if (idx_ > 1u) {
        System::panic(kPanicBadConfig);  // 实例越界
    }
    if (g_active[idx_] != nullptr) {
        System::panic(kPanicDuplicate);  // 同一实例重复构造
    }
    validate();

    g_active[idx_] = this;  // 先注册：HAL_I2C_Init 会在 mspInit 里查回本对象

    configureHal();
    if (HAL_I2C_Init(&hal_) != HAL_OK) {
        System::panic(kPanicHalInit);  // HAL 初始化失败（含 PCLK1 过低）
    }
}

I2c::~I2c()
{
    // 先屏蔽中断线，避免拆除过程中再进入本对象的 ISR
    NVIC_DisableIRQ(kEvIrqn[idx_]);
    NVIC_DisableIRQ(kErIrqn[idx_]);

    (void) HAL_I2C_DeInit(&hal_);

    if (g_active[idx_] == this) {
        g_active[idx_] = nullptr;
    }
}

void I2c::validate() const
{
    if (cfg_.timeout_ms == 0u) {
        System::panic(kPanicBadConfig);
    }
}

void I2c::configureHal()
{
    hal_.Instance = kI2c[idx_];
    hal_.Init.ClockSpeed = (cfg_.speed == Speed::Fast400k) ? 400000u : 100000u;
    hal_.Init.DutyCycle = I2C_DUTYCYCLE_2;  // FM+ 不用，保持默认 2:1
    hal_.Init.OwnAddress1 = 0;
    hal_.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    hal_.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    hal_.Init.OwnAddress2 = 0;
    hal_.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    hal_.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
    // CCR/TRISE/FREQ 由 HAL_I2C_Init 按 HAL_RCC_GetPCLK1Freq() 自动计算
}

void I2c::recover() noexcept
{
    // 外设级软复位：DeInit（关时钟/释放引脚）+ Init（SWRST 清状态机）
    (void) HAL_I2C_DeInit(&hal_);
    (void) HAL_I2C_Init(&hal_);
}

// ── Msp（HAL 弱符号入口）──

namespace
{

void enableClock(uint8_t idx) noexcept
{
    RCC->APB1ENR |= (idx == 0u) ? RCC_APB1ENR_I2C1EN : RCC_APB1ENR_I2C2EN;
}

void disableClock(uint8_t idx) noexcept
{
    RCC->APB1ENR &= (idx == 0u) ? ~RCC_APB1ENR_I2C1EN : ~RCC_APB1ENR_I2C2EN;
}

///< 应用 AFIO 引脚重映射（调用前 AFIO 时钟已开）
void applyRemap(uint8_t idx, I2c::Pins pins) noexcept
{
    __HAL_RCC_AFIO_CLK_ENABLE();
    if (idx == 0u) {
        if (pins == I2c::Pins::Remap) {
            __HAL_AFIO_REMAP_I2C1_ENABLE();
        } else {
            __HAL_AFIO_REMAP_I2C1_DISABLE();
        }
    } else {
        if (pins == I2c::Pins::Remap) {
            AFIO->MAPR |= kAfioI2c2Remap;
        } else {
            AFIO->MAPR &= ~kAfioI2c2Remap;
        }
    }
}

///< 配置引脚：SCL/SDA 均为开漏 AF 输出 + 内部上拉（外部仍需 4.7kΩ 上拉）
void initPins(uint8_t idx, I2c::Pins pins)
{
    PinMap const& m = kPinMap[idx][static_cast<uint8_t>(pins)];

    Gpio scl(m.scl_port, m.scl_pin);
    scl.configure(Gpio::Mode::OUTPUT_AF_OD, Gpio::Speed::HIGH, Gpio::Pull::UP);

    Gpio sda(m.sda_port, m.sda_pin);
    sda.configure(Gpio::Mode::OUTPUT_AF_OD, Gpio::Speed::HIGH, Gpio::Pull::UP);
}

///< 释放引脚：退回普通输入，避免残留复用功能
void releasePins(uint8_t idx, I2c::Pins pins)
{
    PinMap const& m = kPinMap[idx][static_cast<uint8_t>(pins)];

    Gpio scl(m.scl_port, m.scl_pin);
    scl.configure(Gpio::Mode::INPUT, Gpio::Speed::LOW, Gpio::Pull::NO);

    Gpio sda(m.sda_port, m.sda_pin);
    sda.configure(Gpio::Mode::INPUT, Gpio::Speed::LOW, Gpio::Pull::NO);
}

}  // namespace

void I2c::mspInit()
{
    enableClock(idx_);
    applyRemap(idx_, cfg_.pins);
    initPins(idx_, cfg_.pins);

    // 阻塞模式下不会触发，但 HAL 要求两线都接好（为 IT/DMA 扩展兜底）
    HAL_NVIC_SetPriority(kEvIrqn[idx_], cfg_.irq_pri, 0);
    HAL_NVIC_EnableIRQ(kEvIrqn[idx_]);
    HAL_NVIC_SetPriority(kErIrqn[idx_], cfg_.irq_pri, 0);
    HAL_NVIC_EnableIRQ(kErIrqn[idx_]);
}

void I2c::mspDeInit()
{
    releasePins(idx_, cfg_.pins);
    disableClock(idx_);
}

// ── 事务 ──

/// F1 特例：主机模式地址字节按 DR 原值上线（RM0008），HAL 的
/// I2C_7BIT_ADD_WRITE/READ 宏只清/置 bit0（R/W），并不左移。
/// 故传给 HAL 函数的必须是 8-bit 总线地址（addr<<1）；公共 API 仍收 7-bit 原值。
constexpr uint16_t toBusAddr(uint8_t dev7) noexcept
{
    return static_cast<uint16_t>(dev7) << 1u;
}

template <class F>
I2c::Status I2c::runTx(F&& fn) noexcept
{
    for (uint8_t attempt = 0; attempt <= kRetry; ++attempt) {
        if (hal_.State != HAL_I2C_STATE_READY) {
            recover();
        }
        HAL_StatusTypeDef const st = fn();
        Status const s = mapStatus(st);
        if (s == Status::Ok) {
            return s;
        }
        recover();  // 传输可能挂起未发 STOP：复位外设后再试/再返回
        if (attempt == kRetry) {
            return s;
        }
    }
    return Status::Error;  // 不可达
}

I2c::Status I2c::mapStatus(HAL_StatusTypeDef st) const noexcept
{
    if (st == HAL_OK) {
        return Status::Ok;
    }
    if (st == HAL_BUSY) {
        return Status::Error;
    }
    // HAL_ERROR：看 ErrorCode 细分（阻塞模式下只会出现 AF / TIMEOUT / WRONG_START）
    uint32_t const err = hal_.ErrorCode;
    if ((err & HAL_I2C_ERROR_AF) != 0u) {
        return Status::Nack;
    }
    if ((err & (HAL_I2C_ERROR_TIMEOUT | HAL_I2C_ERROR_BERR | HAL_I2C_ERROR_ARLO)) != 0u) {
        return Status::Timeout;
    }
    return Status::Error;
}

I2c::Status I2c::writeImpl(uint8_t dev, std::span<const uint8_t> data, uint32_t timeout_ms) noexcept
{
    if (dev > 0x7Fu) {
        System::panic(kPanicBadConfig);  // 7-bit 地址越界
    }
    return runTx([&] {
        return HAL_I2C_Master_Transmit(&hal_, toBusAddr(dev), const_cast<uint8_t*>(data.data()),
                                       static_cast<uint16_t>(data.size()), timeout_ms);
    });
}

I2c::Status I2c::readImpl(uint8_t dev, std::span<uint8_t> out, uint32_t timeout_ms) noexcept
{
    if (dev > 0x7Fu) {
        System::panic(kPanicBadConfig);  // 7-bit 地址越界
    }
    return runTx([&] {
        return HAL_I2C_Master_Receive(&hal_, toBusAddr(dev), out.data(),
                                      static_cast<uint16_t>(out.size()), timeout_ms);
    });
}

I2c::Status I2c::writeRegImpl(uint8_t dev, uint16_t reg, RegSize rsize,
                              std::span<const uint8_t> data, uint32_t timeout_ms) noexcept
{
    if (dev > 0x7Fu) {
        System::panic(kPanicBadConfig);  // 7-bit 地址越界
    }
    uint16_t const mem_size =
            (rsize == RegSize::Bits16) ? I2C_MEMADD_SIZE_16BIT : I2C_MEMADD_SIZE_8BIT;
    return runTx([&, mem_size] {
        return HAL_I2C_Mem_Write(&hal_, toBusAddr(dev), reg, mem_size,
                                 const_cast<uint8_t*>(data.data()),
                                 static_cast<uint16_t>(data.size()), timeout_ms);
    });
}

I2c::Status I2c::readRegImpl(uint8_t dev, uint16_t reg, RegSize rsize, std::span<uint8_t> out,
                             uint32_t timeout_ms) noexcept
{
    if (dev > 0x7Fu) {
        System::panic(kPanicBadConfig);  // 7-bit 地址越界
    }
    uint16_t const mem_size =
            (rsize == RegSize::Bits16) ? I2C_MEMADD_SIZE_16BIT : I2C_MEMADD_SIZE_8BIT;
    return runTx([&, mem_size] {
        return HAL_I2C_Mem_Read(&hal_, toBusAddr(dev), reg, mem_size, out.data(),
                                static_cast<uint16_t>(out.size()), timeout_ms);
    });
}

I2c::Status I2c::probeImpl(uint8_t dev, uint32_t timeout_ms) noexcept
{
    if (dev > 0x7Fu) {
        System::panic(kPanicBadConfig);  // 7-bit 地址越界
    }

    if (hal_.State != HAL_I2C_STATE_READY) {
        recover();
    }
    HAL_StatusTypeDef const st =
            HAL_I2C_IsDeviceReady(&hal_, toBusAddr(dev), kRetry + 1u, timeout_ms);
    Status const s = (st == HAL_OK)        ? Status::Ok
                     : (st == HAL_TIMEOUT) ? Status::Timeout
                     : (st == HAL_BUSY)    ? Status::Error
                                           : Status::Nack;  // HAL_ERROR：Trials 次均无 ACK
    if (s != Status::Ok) {
        recover();  // 失败路径可能留下挂起传输（如 START 等待超时未发 STOP）
    }
    return s;
}

// ── detail：per-instance trampoline 入口 ──

namespace detail
{

void i2cIrqDispatch(uint8_t idx, bool ev) noexcept
{
    if (idx <= 1u) {
        if (I2c* p = g_active[idx]) {
            if (ev) {
                HAL_I2C_EV_IRQHandler(&p->hal_);
            } else {
                HAL_I2C_ER_IRQHandler(&p->hal_);
            }
        }
    }
}

void i2cMspDispatch(uint8_t idx, bool init) noexcept
{
    if (idx <= 1u) {
        if (I2c* p = g_active[idx]) {
            if (init) {
                p->mspInit();
            } else {
                p->mspDeInit();
            }
        }
    }
}

}  // namespace detail

}  // namespace stm32

// ── HAL 弱符号：全局唯一实现，按 Instance 查表分发到实例 ──

void HAL_I2C_MspInit(I2C_HandleTypeDef* hi2c)
{
    stm32::detail::i2cMspDispatch(stm32::idxOf(hi2c->Instance), true);
}

void HAL_I2C_MspDeInit(I2C_HandleTypeDef* hi2c)
{
    stm32::detail::i2cMspDispatch(stm32::idxOf(hi2c->Instance), false);
}

// ── 向量表入口：startup 文件里的弱符号在此被强定义取代 ──

extern "C" void I2C1_EV_IRQHandler(void)
{
    stm32::detail::i2cIrqDispatch(0, true);
}

extern "C" void I2C1_ER_IRQHandler(void)
{
    stm32::detail::i2cIrqDispatch(0, false);
}

extern "C" void I2C2_EV_IRQHandler(void)
{
    stm32::detail::i2cIrqDispatch(1, true);
}

extern "C" void I2C2_ER_IRQHandler(void)
{
    stm32::detail::i2cIrqDispatch(1, false);
}
