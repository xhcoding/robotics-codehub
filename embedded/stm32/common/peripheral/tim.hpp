#pragma once

#include <chrono>
#include <concepts>
#include <cstdint>

#include "stm32f103xb.h"  // TIM_TypeDef / RCC_TypeDef / 位定义
#include "system/system.hpp"
#include "util.hpp"

namespace stm32
{

namespace detail
{

///< TIM1~TIM4 外设寄存器基址（宏在此展开为外设指针）
static TIM_TypeDef* kTimAddr[4] = {TIM1, TIM2, TIM3, TIM4};

/**
 * per-instance IRQ trampoline（tim.cpp）入口。
 *
 * @param idx 实例索引（0..3，对应 TIM1~TIM4）
 */
void timIrqDispatch(uint8_t idx) noexcept;

/**
 * 非模板的 TIM 机制层：实例注册、事件回调槽与 IRQ 派发、NVIC 中断线账目、
 * CEN 生命周期、外设时钟使能与模式寄存器复位。不含任何"模式策略"
 * （PSC/ARR/SMCR 等由派生类的 modeConfig() 写入）。
 *
 * 两段式构造：
 * - 阶段 1（构造）：仅 g_active 注册，零硬件访问，static 对象可安全早于 System::init() 构造；
 * - 阶段 2（initCore()）：开外设时钟 + 寄存器复位，必须在 System::init() 之后调用；
 *   对外经 Tim<Derived>::init()/start()/subscribe() 自动触发。
 *
 * 为什么必须是非模板基类：g_active/handleIrq 要被所有 Tim<Derived> 实例化共享，
 * 类模板的静态成员每个实例化一份，无法互通，故拆出本层。
 */
class TimCore
{
public:
    ///< 事件回调类型（使用处为 Cb*）：(事件位, 用户上下文)
    using Cb = void(uint16_t, void*);
    ///< TIM 实例
    enum class Inst : uint8_t { Tim1, Tim2, Tim3, Tim4 };
    /// 事件位掩码（与 TIMx_SR / TIMx_DIER 位一一对应）
    enum class Evt : uint16_t {
        Update = 1u << 0,
        Ch1 = 1u << 1,
        Ch2 = 1u << 2,
        Ch3 = 1u << 3,
        Ch4 = 1u << 4,
    };
    /// 事件掩码组合
    friend constexpr Evt operator|(Evt a, Evt b) noexcept
    {
        return static_cast<Evt>(static_cast<uint16_t>(a) | static_cast<uint16_t>(b));
    }
    /// 事件掩码求交
    friend constexpr Evt operator&(Evt a, Evt b) noexcept
    {
        return static_cast<Evt>(static_cast<uint16_t>(a) & static_cast<uint16_t>(b));
    }

protected:
    /**
     * 阶段 1：注册实例（同一实例重复构造 panic 0x5002），零硬件访问。
     * 可用于文件作用域 static（早于 System::init()）。
     */
    explicit TimCore(Inst inst) noexcept : idx_(static_cast<uint8_t>(inst))
    {
        if (g_active[idx_] != nullptr) {
            System::panic(0x5002);  // 同一实例重复构造
        }
        g_active[idx_] = this;
    }

    /// 收尾：停止计数、清事件状态、禁用中断线、摘除实例注册（无条件执行）。
    /// 未 init 时对未开时钟外设的写会被无害丢弃。
    ~TimCore()
    {
        stop();
        TIM_TypeDef* r = base();
        r->DIER = 0;
        r->SR = 0x1Fu;
        NVIC_DisableIRQ(static_cast<IRQn_Type>(kIrqn[idx_]));
        if (idx_ == 0u) {
            NVIC_DisableIRQ(TIM1_CC_IRQn);
        }
        g_active[idx_] = nullptr;
    }

    TimCore(TimCore const&) = delete;
    TimCore& operator=(TimCore const&) = delete;

    /**
     * 阶段 2 的机制部分：使能外设时钟 + 复位模式相关寄存器
     * （SMCR/CCMR1/CCMR2/CCER/DIER = 0）。不含模式配置。
     *
     * 幂等；返回本次是否实际执行（true = 首次）。必须在 System::init() 之后调用。
     * 模式寄存器必须在复位之后写入，否则会被清零覆盖——该次序由
     * Tim<Derived>::init() 保证：initCore() 成功后才调 Derived::modeConfig()。
     */
    bool initCore() noexcept
    {
        if (inited_) {
            return false;
        }
        inited_ = true;
        enableClock(static_cast<Inst>(idx_));
        TIM_TypeDef* r = base();
        r->SMCR = 0;
        r->CCMR1 = 0;
        r->CCMR2 = 0;
        r->CCER = 0;
        r->DIER = 0;
        return true;
    }

    /// 启动计数（置 CR1.CEN；调用前应已完成 init）
    void startCore() noexcept
    {
        base()->CR1 |= TIM_CR1_CEN;
    }

    /// 停止计数（清 CR1.CEN）
    void stop() noexcept
    {
        base()->CR1 &= ~TIM_CR1_CEN;
    }

    /**
     * 订阅事件（运行中可动态订阅/退订；每个事件位一个回调槽）。
     * 调用前应已完成 init。
     *
     * F1 中断线：Tim1 Update→TIM1_UP、Ch1~4→TIM1_CC；Tim2~4 共用一线。
     * 只使能本次订阅事件真正需要的那条线（Tim1 只订 Ch1~4 时不占 UP 线）。
     * 同一 Tim 上可共存多组回调（如 Update 心跳 + 通道捕获）。
     *
     * @param evts 要订阅的事件掩码
     * @param cb 事件回调
     * @param ctx 用户上下文，原样传给 cb
     * @param irq_pri 中断优先级（0 最高）
     */
    void subscribeCore(Evt evts, Cb* cb, void* ctx, uint8_t irq_pri,
                       bool capture_irq = false) noexcept
    {
        capture_irq_ = capture_irq;
        const uint16_t m = static_cast<uint16_t>(evts);
        evts_ |= m;
        for (uint8_t b = 0; b < 5u; ++b) {
            if (m & (1u << b)) {
                slots_[b] = {cb, ctx};
                base()->DIER |= static_cast<uint16_t>(1u << b);
            }
        }
        // Tim2~4：一条线承载全部事件，直接使能；Tim1：UP 线只服务 Update
        if (idx_ != 0u || (m & kUpdateMask) != 0u) {
            NVIC_SetPriority(static_cast<IRQn_Type>(kIrqn[idx_]), irq_pri);
            NVIC_EnableIRQ(static_cast<IRQn_Type>(kIrqn[idx_]));
        }
        if (idx_ == 0u && (m & kCcMask) != 0u) {
            NVIC_SetPriority(TIM1_CC_IRQn, irq_pri);
            NVIC_EnableIRQ(TIM1_CC_IRQn);
        }
    }

    /**
     * 退订事件：清对应事件位的回调槽并禁用中断线。
     *
     * @param evts 要退订的事件掩码
     */
    void unsubscribeCore(Evt evts) noexcept
    {
        const uint16_t m = static_cast<uint16_t>(evts);
        evts_ &= ~m;
        for (uint8_t b = 0; b < 5u; ++b) {
            if (m & (1u << b)) {
                slots_[b] = {};
                base()->DIER &= ~static_cast<uint16_t>(1u << b);
            }
        }

        // 账目：Tim1 的 UP 线只服务 Update，CC 线只服务 Ch1~4；Tim2~4 共线
        const bool main_used = (idx_ != 0u) ? (evts_ != 0u) : ((evts_ & kUpdateMask) != 0u);
        if (!main_used) {
            NVIC_DisableIRQ(static_cast<IRQn_Type>(kIrqn[idx_]));
        }
        if (idx_ == 0u && (evts_ & kCcMask) == 0u) {
            NVIC_DisableIRQ(TIM1_CC_IRQn);
        }
    }

    uint32_t cnt() noexcept
    {
        return base()->CNT;
    }

    [[nodiscard]] TIM_TypeDef* base() const noexcept
    {
        return detail::kTimAddr[idx_];
    }

    /// 产生更新事件并清 SR（派生类写完 PSC/ARR/SMCR 后调用）
    void applyUpdate() noexcept
    {
        TIM_TypeDef* r = base();
        r->EGR = TIM_EGR_UG;  // 产生更新：PSC/ARR 生效
        r->SR = ~TIM_SR_UIF;  // W0C
    }

    /// 唯一外部入口：per-instance IRQ trampoline（tim.cpp）
    friend void detail::timIrqDispatch(uint8_t idx) noexcept;

private:
    /// 清已触发事件的状态位并按已订阅事件位逐个回调（仅由 detail::timIrqDispatch 调用）
    void handleIrq() noexcept
    {
        TIM_TypeDef* r = base();
        const uint16_t sr = static_cast<uint16_t>(r->SR);
        // 输入捕获独占 Update 和捕获通道。先交付同一份 SR，读 CCR 清 CCxIF，
        // 避免提前清标志掩盖过捕获，或将同批到达的两个边沿按通道号排序。
        if (capture_irq_) {
            const Slot& slot = slots_[0];
            if (slot.cb != nullptr) {
                slot.cb(sr, slot.ctx);
            }
            return;
        }
        uint16_t ev = 0;
        if (sr & TIM_SR_UIF) {
            r->SR = ~TIM_SR_UIF;
            ev |= 1u << 0;
        }
        if (sr & TIM_SR_CC1IF) {
            r->SR = ~TIM_SR_CC1IF;
            ev |= 1u << 1;
        }
        if (sr & TIM_SR_CC2IF) {
            r->SR = ~TIM_SR_CC2IF;
            ev |= 1u << 2;
        }
        if (sr & TIM_SR_CC3IF) {
            r->SR = ~TIM_SR_CC3IF;
            ev |= 1u << 3;
        }
        if (sr & TIM_SR_CC4IF) {
            r->SR = ~TIM_SR_CC4IF;
            ev |= 1u << 4;
        }
        ev &= evts_;
        for (uint8_t b = 0; b < 5u; ++b) {  // 逐事件回调
            if (ev & (1u << b)) {
                const Slot& s = slots_[b];
                if (s.cb != nullptr) {
                    s.cb(static_cast<uint16_t>(1u << b), s.ctx);
                }
            }
        }
    }

    /// 使能对应定时器的外设时钟（TIM1→APB2，Tim2~4→APB1）
    static void enableClock(Inst inst) noexcept
    {
        if (inst == Inst::Tim1) {
            RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
        } else {
            // Tim2→APB1ENR bit0, Tim3→bit1, Tim4→bit2
            RCC->APB1ENR |= 1u << (static_cast<unsigned>(inst) - 1u);
        }
    }

    /// 每实例的主中断线：Tim2~4 全部事件共用；Tim1 仅 Update 用它
    static constexpr uint8_t kIrqn[4] = {TIM1_UP_IRQn, TIM2_IRQn, TIM3_IRQn, TIM4_IRQn};
    /// Update 事件位（Tim1 上唯一的 UP 线事件源）
    static constexpr uint16_t kUpdateMask = 0x01u;
    /// Ch1~4 事件位掩码（Tim1 上由 TIM1_CC 中断线单独处理）
    static constexpr uint16_t kCcMask = 0x1Eu;
    /// 每实例至多一个 TimCore（构造注册/析构摘除）
    inline static TimCore* g_active[4] = {};

    uint8_t idx_ = 0;      ///< 实例索引 0..3
    bool inited_ = false;  ///< 阶段 2 机制部分完成标志
    bool capture_irq_ = false;
    uint16_t evts_ = 0;    ///< 已订阅事件掩码

    struct Slot {
        Cb* cb = nullptr;
        void* ctx = nullptr;
    };
    Slot slots_[5] = {};  // 每事件位一个回调槽（Update/Ch1~4）
};

struct TimPeriod {
    uint16_t psc;
    uint16_t arr;
};

/// 周期(μs) → PSC/ARR。取最小预分频，再四舍五入计数长度。
inline TimPeriod calcTimPeriod(uint32_t us, uint32_t max_counts = 65536u) noexcept
{
    if (us == 0u || us > UINT32_MAX / System::ticksPerUs()) {
        System::panic(0x5001);
    }
    const uint32_t ticks = System::ticksPerUs() * us;
    const uint32_t divisor = ticks / max_counts + (ticks % max_counts != 0u ? 1u : 0u);
    const uint32_t counts = ticks / divisor + ((ticks % divisor) * 2u >= divisor ? 1u : 0u);
    if (divisor > 65536u || counts < 2u || counts > max_counts) {
        System::panic(0x5001);
    }
    return {static_cast<uint16_t>(divisor - 1u), static_cast<uint16_t>(counts - 1u)};
}

}  // namespace detail

/**
 * CRTP 层：把两段式 init() 的"机制部分"（TimCore::initCore：时钟 + 复位）
 * 与"策略部分"（Derived::modeConfig：PSC/ARR/SMCR 等模式寄存器）串起来，
 * 并提供 start()/subscribe() 的自动 init 包装（只写一份）。
 *
 * 用 CRTP 静态多态取代虚函数/函数指针钩子：无 vtable、无每实例钩子指针，
 * 调用在编译期解析。派生类须于私有段提供 `void modeConfig() noexcept`
 * 并声明 `template <class D> friend class Tim;`。
 */
template <class Derived>
class Tim : detail::TimCore
{
public:
    using Cb = typename detail::TimCore::Cb;
    using Inst = typename detail::TimCore::Inst;
    using Evt = typename detail::TimCore::Evt;

    /// 阶段 1：占用实例（重复构造 panic 0x5002），零硬件访问。
    explicit Tim(Inst inst) noexcept : detail::TimCore(inst) {}

    /**
     * 阶段 2：时钟使能 + 寄存器复位，随后调用 Derived::modeConfig()
     * 写入模式寄存器（须在复位之后，否则被清零覆盖）。
     *
     * 幂等；返回本次是否实际执行。必须在 System::init() 之后调用。
     */
    bool init() noexcept
    {
        if (!detail::TimCore::initCore()) {
            return false;
        }
        static_cast<Derived*>(this)->modeConfig();
        return true;
    }

    /// 启动计数（未 init 则自动 init；置 CR1.CEN）
    void start() noexcept
    {
        init();
        detail::TimCore::startCore();
    }

    /// 停止计数（清 CR1.CEN）
    void stop() noexcept
    {
        detail::TimCore::stop();
    }

    /// 订阅事件（未 init 则自动 init；参数含义见 TimCore::subscribeCore）
    void subscribe(Evt evts, Cb* cb, void* ctx = nullptr, uint8_t irq_pri = 2) noexcept
    {
        init();
        detail::TimCore::subscribeCore(evts, cb, ctx, irq_pri);
    }

    /// 退订事件（参数含义见 TimCore::unsubscribeCore）
    void unsubscribe(Evt evts) noexcept
    {
        detail::TimCore::unsubscribeCore(evts);
    }

    /// 当前计数值
    uint32_t cnt() noexcept
    {
        return detail::TimCore::cnt();
    }

    [[nodiscard]] TIM_TypeDef* base() const noexcept
    {
        return detail::TimCore::base();
    }

    /// 产生更新事件并清 SR（派生类写完模式寄存器后调用）
    void applyUpdate() noexcept
    {
        detail::TimCore::applyUpdate();
    }

protected:
    void subscribeCapture(Evt channels, Cb* cb, void* ctx, uint8_t irq_pri) noexcept
    {
        detail::TimCore::subscribeCore(Evt::Update | channels, cb, ctx, irq_pri, true);
    }
};

/**
 * 内部时钟定时器：TIMCLK/(PSC+1) 计数，0→ARR，溢出产生 Update。只支持向上计数
 */
class TimBase final : public Tim<TimBase>
{
public:
    /**
     * 构造定时器实例
     *
     * @param inst 定时器实例
     * @param period 周期（可转换为微秒且必须为正）
     * @note 同一实例重复构造（0x5002）或周期越界（0x5001）时 panic；
     *       static 对象可安全早于 System::init() 构造，start()/subscribe() 自动 init。
     */
    template <class Duration>
        requires std::convertible_to<Duration, std::chrono::microseconds>
    explicit TimBase(Inst inst, Duration period) noexcept
        : Tim<TimBase>(inst), period_(detail::calcTimPeriod(toMicroseconds(period)))
    {}

private:
    template <class D>
    friend class Tim;

    /// 阶段 2 模式配置：写 PSC/ARR/ARPE，并产生更新事件使其生效（同时把 CNT 归零）
    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        r->PSC = period_.psc;
        r->ARR = period_.arr;
        r->CR1 |= TIM_CR1_ARPE;
        applyUpdate();
    }

    detail::TimPeriod period_;
};

/**
 * 边沿对齐、向上计数的 PWM 模式 1（高电平有效）。
 * 同一个 TIM 的四个通道共用周期，通过 setDuty() 或 setPulseWidth() 选择输出通道。
 * 调用方负责将所用引脚配置为复用推挽输出，并按需配置 AFIO 重映射。
 */
class TimPwm final : public Tim<TimPwm>
{
public:
    enum class Channel : uint8_t { Ch1, Ch2, Ch3, Ch4 };

    /// 构造时不访问硬件。周期必须可表示为正的微秒数，否则 panic 0x5001。
    explicit TimPwm(Inst inst, std::chrono::microseconds period) noexcept
        : Tim<TimPwm>(inst)
    {
        if (period.count() <= 0 || period.count() > UINT32_MAX) {
            System::panic(0x5001);
        }
        // 留出 CCR = ARR + 1，以便 16 位 CCR 能表示 100%。
        period_us_ = static_cast<uint32_t>(period.count());
        period_ = detail::calcTimPeriod(period_us_, 65535u);
        // 周期能装进 16 位微秒计数时，选取可精确表示整微秒的最小分频。
        if (period_us_ <= 65535u) {
            uint32_t divisor = period_.psc + 1u;
            while (System::ticksPerUs() % divisor != 0u) {
                ++divisor;
            }
            period_.psc = static_cast<uint16_t>(divisor - 1u);
            period_.arr = static_cast<uint16_t>(period_us_ * (System::ticksPerUs() / divisor) - 1u);
        }
    }

    ~TimPwm()
    {
        stop();
    }

    /// 设置通道的整数百分比（0..100），运行中在下一次更新事件生效。
    /// 必须在 System::init() 之后调用。通道或占空比越界时 panic 0x5005。
    void setDuty(Channel channel, unsigned percent) noexcept
    {
        if (percent > 100u) {
            System::panic(0x5005);
        }
        const uint32_t counts = static_cast<uint32_t>(period_.arr) + 1u;
        setCompare(channel, (counts * percent + 50u) / 100u);
    }

    /// 高电平宽度须在 0 到周期之间（含端点），运行中在下一周期生效。
    void setPulseWidth(Channel channel, std::chrono::microseconds width) noexcept
    {
        if (width.count() < 0 || width.count() > period_us_) {
            System::panic(0x5005);
        }
        const uint64_t ticks = static_cast<uint64_t>(width.count()) * System::ticksPerUs();
        const uint32_t divisor = period_.psc + 1u;
        setCompare(channel, static_cast<uint32_t>((ticks + divisor / 2u) / divisor));
    }

    /// 装载预装值并从周期起点启动已配置的通道。运行中重复调用无效果。
    void start() noexcept
    {
        init();
        TIM_TypeDef* r = base();
        if ((r->CR1 & TIM_CR1_CEN) == 0u) {
            applyUpdate();
            r->CCER |= enabled_channels_;
            Tim<TimPwm>::start();
        }
    }

    /// 禁用通道输出并停止计数，保留占空比设置。
    void stop() noexcept
    {
        if (enabled_channels_ != 0u) {
            base()->CCER &= ~enabled_channels_;
        }
        Tim<TimPwm>::stop();
    }

private:
    template <class D>
    friend class Tim;

    void setCompare(Channel channel, uint32_t compare) noexcept
    {
        const auto index = static_cast<uint8_t>(channel);
        if (index >= 4u) {
            System::panic(0x5005);
        }
        init();
        TIM_TypeDef* r = base();
        r->*kCompareRegisters[index] = compare;
        const uint32_t enable = TIM_CCER_CC1E << (4u * index);
        enabled_channels_ |= enable;
        if ((r->CR1 & TIM_CR1_CEN) != 0u) {
            r->CCER |= enable;
        }
    }

    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        r->CR1 = TIM_CR1_ARPE;  // 连续向上计数，启用 ARR 预装载
        r->PSC = period_.psc;
        r->ARR = period_.arr;

        // 每个通道占 CCMR 的一个字节：CCxS=00，OCxM=110，OCxPE=1。
        constexpr uint32_t pwm_mode = TIM_CCMR1_OC1M_2 | TIM_CCMR1_OC1M_1 |
                                      TIM_CCMR1_OC1PE;
        r->CCMR1 = pwm_mode | (pwm_mode << 8u);
        r->CCMR2 = r->CCMR1;
        for (auto compare : kCompareRegisters) {
            r->*compare = 0u;
        }

        if (r == TIM1) {
            r->CR2 = 0u;
            r->BDTR = TIM_BDTR_MOE;
        }
        applyUpdate();
    }

    static constexpr decltype(&TIM_TypeDef::CCR1) kCompareRegisters[] = {
        &TIM_TypeDef::CCR1, &TIM_TypeDef::CCR2, &TIM_TypeDef::CCR3, &TIM_TypeDef::CCR4,
    };

    detail::TimPeriod period_;
    uint32_t period_us_;
    uint32_t enabled_channels_ = 0;
};

/**
 * 输入捕获测周。每个上升沿锁存周期并复位 CNT，PWMI 额外锁存下降沿。
 * 调用方配置一个 TI1 或 TI2 输入引脚。类内部独占更新及捕获中断。
 */
class TimIc final : public Tim<TimIc>
{
public:
    enum class Mode : uint8_t { Frequency, Pwmi };
    enum class Channel : uint8_t { Ch1, Ch2 };
    enum class Status : uint8_t { Waiting, Valid, Overflow, Overcapture };

    struct Config {
        Mode mode = Mode::Frequency;
        Channel channel = Channel::Ch1;
        uint32_t tick_hz = 1'000'000;  ///< 必须整除 TIMCLK，分频系数 1..65536
        uint8_t filter = 0;           ///< ICxF 数字滤波 0..15
        uint8_t irq_pri = 2;
    };

    struct Result {
        Status status = Status::Waiting;
        uint32_t period_ticks = 0;
        uint32_t high_ticks = 0;
        uint32_t frequency_hz = 0;
        std::chrono::microseconds period{0};
        std::chrono::microseconds high_time{0};
        uint16_t duty_permille = 0;  ///< PWMI 占空比千分值，Frequency 模式为 0
    };

    /// 配置越界时 panic 0x5006。构造阶段不访问硬件。
    explicit TimIc(Inst inst, Config cfg) noexcept : Tim<TimIc>(inst), cfg_(cfg)
    {
        if (cfg.tick_hz == 0 || kClockHz % cfg.tick_hz != 0 ||
            kClockHz / cfg.tick_hz > 65536u || cfg.filter > 15u ||
            cfg.irq_pri >= (1u << __NVIC_PRIO_BITS) ||
            cfg.mode > Mode::Pwmi || cfg.channel > Channel::Ch2) {
            System::panic(0x5006);
        }
    }

    ~TimIc()
    {
        stop();
    }

    void start() noexcept
    {
        if (running_) {
            return;
        }
        init();
        TIM_TypeDef* r = base();
        applyUpdate();
        r->SR = 0;
        subscribeCapture(channels(), onCapture, this, cfg_.irq_pri);
        Tim<TimIc>::start();
        // 计数器就绪后再打开捕获，首个上升沿仅用于同步。
        r->CCER = capture_enable_;
        running_ = true;
    }

    void stop() noexcept
    {
        if (!running_) {
            return;
        }
        base()->CCER = 0;
        Tim<TimIc>::stop();
        unsubscribe(Evt::Update | channels());
        base()->SR = 0;
        invalidate(Status::Waiting);
        running_ = false;
    }

    /// 读取最近一次结果。整 Hz 和整微秒四舍五入，更高精度可直接使用 ticks。
    [[nodiscard]] Result read() const noexcept
    {
        const uint32_t mask = __get_PRIMASK();
        __disable_irq();
        const Sample sample = sample_;
        __set_PRIMASK(mask);

        Result result;
        result.status = sample.status;
        if (sample.status != Status::Valid) {
            return result;
        }
        result.period_ticks = sample.period;
        result.high_ticks = sample.high;
        result.frequency_hz = (cfg_.tick_hz + sample.period / 2u) / sample.period;
        result.period = duration(sample.period);
        result.high_time = duration(sample.high);
        result.duty_permille = (sample.high * 1000u + sample.period / 2u) / sample.period;
        return result;
    }

private:
    template <class D>
    friend class Tim;
    using Tim<TimIc>::subscribe;
    using Tim<TimIc>::unsubscribe;

    static constexpr uint32_t kClockHz = System::ticksPerUs() * 1'000'000u;
    struct Sample {
        Status status = Status::Waiting;
        uint32_t period = 0;
        uint32_t high = 0;
    };

    std::chrono::microseconds duration(uint32_t ticks) const noexcept
    {
        return std::chrono::microseconds((ticks * 1'000'000ULL + cfg_.tick_hz / 2u) /
                                         cfg_.tick_hz);
    }

    Evt channels() const noexcept
    {
        if (cfg_.mode == Mode::Pwmi) {
            return Evt::Ch1 | Evt::Ch2;
        }
        return cfg_.channel == Channel::Ch1 ? Evt::Ch1 : Evt::Ch2;
    }

    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        r->CR1 = TIM_CR1_URS;  // 仅计数溢出触发更新中断，排除从模式复位
        r->PSC = kClockHz / cfg_.tick_hz - 1u;
        r->ARR = 0xffffu;

        // 直接通道捕获上升沿，间接通道捕获同一输入的下降沿，滤波相同。
        const bool ti1 = cfg_.channel == Channel::Ch1;
        const uint32_t filter = cfg_.filter;
        uint32_t mode = ti1 ? TIM_CCMR1_CC1S_0 | (filter << TIM_CCMR1_IC1F_Pos)
                            : TIM_CCMR1_CC2S_0 | (filter << TIM_CCMR1_IC2F_Pos);
        capture_enable_ = ti1 ? TIM_CCER_CC1E : TIM_CCER_CC2E;
        if (cfg_.mode == Mode::Pwmi) {
            mode |= ti1 ? TIM_CCMR1_CC2S_1 | (filter << TIM_CCMR1_IC2F_Pos)
                        : TIM_CCMR1_CC1S_1 | (filter << TIM_CCMR1_IC1F_Pos);
            capture_enable_ |= ti1 ? TIM_CCER_CC2E | TIM_CCER_CC2P
                                   : TIM_CCER_CC1E | TIM_CCER_CC1P;
        }
        r->CCMR1 = mode;
        const uint32_t trigger = ti1 ? 0b101u : 0b110u;  // TI1FP1 / TI2FP2
        r->SMCR = (trigger << TIM_SMCR_TS_Pos) | TIM_SMCR_SMS_2;
    }

    void invalidate(Status status) noexcept
    {
        sample_ = {status, 0, 0};
        synced_ = false;
        pending_high_ = 0;
    }

    static void onCapture(uint16_t sr, void* ctx) noexcept
    {
        static_cast<TimIc*>(ctx)->capture(sr);
    }

    void capture(uint16_t sr) noexcept
    {
        TIM_TypeDef* r = base();
        const uint32_t edges = sr & static_cast<uint16_t>(channels());
        // 只读本次已置位的 CCR，保留稍后到达的另一通道事件。
        const uint32_t ch1 = (edges & TIM_SR_CC1IF) ? r->CCR1 : 0u;
        const uint32_t ch2 = (edges & TIM_SR_CC2IF) ? r->CCR2 : 0u;
        const uint32_t errors = (sr | r->SR) & (TIM_SR_UIF | TIM_SR_CC1OF | TIM_SR_CC2OF);
        if (errors != 0u) {
            r->SR = ~errors;
            invalidate((errors & TIM_SR_UIF) ? Status::Overflow : Status::Overcapture);
            return;
        }
        if (edges == 0u) {
            return;
        }
        if (edges == (TIM_SR_CC1IF | TIM_SR_CC2IF)) {
            // 两个标志同时挂起，无法确定边沿顺序。
            invalidate(Status::Overcapture);
            return;
        }

        const bool ti1 = cfg_.channel == Channel::Ch1;
        const bool rising = edges == (ti1 ? TIM_SR_CC1IF : TIM_SR_CC2IF);
        if (!rising) {
            if (pending_high_ != 0u) {
                invalidate(Status::Overcapture);
            } else if (synced_) {
                pending_high_ = ti1 ? ch2 : ch1;
            }
            return;
        }

        const uint32_t period = ti1 ? ch1 : ch2;
        const bool width_ok = cfg_.mode == Mode::Frequency ||
                              (pending_high_ > 0u && pending_high_ < period);
        if (synced_ && period > 0u && width_ok) {
            sample_ = {Status::Valid, period, pending_high_};
        } else {
            sample_ = {};
        }
        pending_high_ = 0;
        synced_ = true;
    }

    Config cfg_;
    Sample sample_;
    uint32_t capture_enable_ = 0;
    uint32_t pending_high_ = 0;
    bool synced_ = false;
    bool running_ = false;
};

/**
 * 正交编码器模式 3：TI1、TI2 的每个有效跳变都计数（四倍频）。
 * 调用者将 A/B 相对应的 TIMx_CH1、CH2 引脚配置为输入。
 */
class TimEncoder final : public Tim<TimEncoder>
{
public:
    struct Config {
        uint8_t filter = 0;  ///< 两路共用的 ICxF 数字滤波值 0..15
        bool reverse = false;  ///< 反相 TI1，翻转计数方向
    };

    explicit TimEncoder(Inst inst) noexcept : TimEncoder(inst, Config{}) {}

    explicit TimEncoder(Inst inst, Config cfg) noexcept : Tim<TimEncoder>(inst), cfg_(cfg)
    {
        if (cfg.filter > 15u) {
            System::panic(0x5007);
        }
    }

    /// 清零硬件计数器和增量基准。
    void reset() noexcept
    {
        init();
        base()->CNT = 0;
        previous_ = 0;
    }

    /// 自上次读取或清零以来的净增量。单处调用，两次采样间净位移绝对值须小于 32768。
    [[nodiscard]] int16_t readDelta() noexcept
    {
        const auto current = static_cast<uint16_t>(cnt());
        // 按 16 位模运算处理双向回绕，读取时不清 CNT，避免丢失边沿。
        const auto delta = static_cast<int16_t>(current - previous_);
        previous_ = current;
        return delta;
    }

    /// 最近一次计数方向，停转后仍保留。
    [[nodiscard]] bool countingDown() const noexcept
    {
        return (base()->CR1 & TIM_CR1_DIR) != 0;
    }

private:
    template <class D>
    friend class Tim;

    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        r->CR1 = 0;
        r->PSC = 0;
        r->ARR = 0xffffu;
        const uint32_t filter = cfg_.filter;
        r->CCMR1 = TIM_CCMR1_CC1S_0 | TIM_CCMR1_CC2S_0 |
                   (filter << TIM_CCMR1_IC1F_Pos) | (filter << TIM_CCMR1_IC2F_Pos);
        r->CCER = TIM_CCER_CC1E | TIM_CCER_CC2E | (cfg_.reverse ? TIM_CCER_CC1P : 0u);
        r->SMCR = 0b011u << TIM_SMCR_SMS_Pos;  // 编码器模式 3
        applyUpdate();
        r->CNT = 0;
    }

    Config cfg_;
    uint16_t previous_ = 0;
};

/**
 * ETR 脚作时钟源的定时器
 *
 */
class TimEtr final : public Tim<TimEtr>
{
public:
    /// ETR 边沿极性（ETP：0=上升沿有效）
    enum class Edge : uint8_t { Rising, Falling };
    /// ETR 分频（ETPS：/1 /2 /4 /8）
    enum class Prescale : uint8_t { Div1, Div2, Div4, Div8 };

    /// ETR 配置
    struct Config {
        Edge edge = Edge::Rising;
        Prescale prescale = Prescale::Div1;
        uint8_t filter = 0;           ///< 数字滤波 F[3:0]，0..15
        uint16_t edges_per_update = 2;  ///< 每多少个沿一个 Update，2..65535（=1 即 ARR=0，见下）
    };

    /**
     * 构造外部时钟定时器
     *
     */
    explicit TimEtr(Inst inst, Config cfg) noexcept : Tim<TimEtr>(inst), cfg_(cfg)
    {
        if (cfg_.edges_per_update < 2u || cfg_.filter > 15u) {
            System::panic(0x5003);  // 配置越界（edges_per_update=1 → ARR=0 → 不出更新事件）
        }
    }

private:
    template <class D>
    friend class Tim;

    /// 阶段 2 模式配置：写 SMCR/PSC/ARR 并产生更新事件使其生效
    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();

        // 外部触发的极性
        r->SMCR |= (static_cast<uint8_t>(cfg_.edge) << TIM_SMCR_ETP_Pos);
        // 外部时钟始能
        r->SMCR |= TIM_SMCR_ECE;
        // 外部触发预分频
        r->SMCR |= (static_cast<uint8_t>(cfg_.prescale) << TIM_SMCR_ETPS_Pos);
        // 外部触发滤波
        r->SMCR |= (cfg_.filter << TIM_SMCR_ETF_Pos);

        r->PSC = 0;  // ETR 模式下 PSC 不参与计数
        r->ARR = cfg_.edges_per_update - 1u;
        applyUpdate();
    }

    Config cfg_;
};

/**
 * 输入触发定时器：输入上的每个选定极性沿 → 计数器重新初始化 + 产生一次 Update 事件
 *
 */
class TimTrigger final : public Tim<TimTrigger>
{
public:
    /// 触发沿（Ti1 → CC1P；Etr → ETP。均为 0=上升沿有效）
    enum class Edge : uint8_t { Rising, Falling };
    /// 触发源
    enum class Source : uint8_t {
        Ti1,  ///< TIMx_CH1 脚（TIM2 → PA0），经 IC1 滤波
        Etr,  ///< TIMx_ETR 脚（TIM2 → PA0），经 ETR 滤波/预分频（ECE=0）
    };

    /// 触发配置
    struct Config {
        Source source = Source::Ti1;
        Edge edge = Edge::Rising;
        uint8_t filter = 0;  ///< 输入数字滤波（Ti1 → IC1F，Etr → ETF），0..15
    };

    /**
     * 构造输入触发定时器
     *
     * @param inst 定时器实例
     * @param cfg 触发配置（默认上升沿、无滤波）
     * @note 同一实例重复构造（0x5002）或配置越界（0x5004）时 panic；
     *       static 对象可安全早于 System::init() 构造，start()/subscribe() 自动 init。
     */
    explicit TimTrigger(Inst inst, Config cfg) noexcept : Tim<TimTrigger>(inst), cfg_(cfg)
    {
        if (cfg_.filter > 15u) {
            System::panic(0x5004);  // 配置越界
        }
    }

private:
    template <class D>
    friend class Tim;

    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        const bool falling = (cfg_.edge == Edge::Falling);

        if (cfg_.source == Source::Ti1) {
            // CH1 作为输入：CC1S=01（IC1 映射到 TI1），并设数字滤波 IC1F
            r->CCMR1 |= static_cast<uint32_t>(TIM_CCMR1_CC1S_0) |
                        (static_cast<uint32_t>(cfg_.filter) << TIM_CCMR1_IC1F_Pos);
            // 输入使能 + 极性
            r->CCER |= static_cast<uint32_t>(TIM_CCER_CC1E) | (falling ? TIM_CCER_CC1P : 0u);
            // 触发源 TI1FP1（TS=101）
            r->SMCR |= (kTsTi1Fp1 << TIM_SMCR_TS_Pos);
        } else {
            // ETR 当触发源：极性/滤波/预分频走 ETP/ETPS/ETF，ECE 必须保持 0
            r->SMCR |= (falling ? (1u << TIM_SMCR_ETP_Pos) : 0u) |
                       (static_cast<uint32_t>(cfg_.filter) << TIM_SMCR_ETF_Pos) |
                       (kTsEtrf << TIM_SMCR_TS_Pos);
        }

        // 触发模式（SMS=110）: ETR 作为触发源，ETR 上升沿时计时器 CNT 开始计数
        r->SMCR |= (kSmsTrigger << TIM_SMCR_SMS_Pos);

        // 单脉冲：发生 Update 事件后硬件自动清空 CEN ，停掉 CNT 的技术
        r->CR1 |= TIM_CR1_OPM;

        r->PSC = 0;
        r->ARR = 1;  // 触发模式下每个沿都重装，ARR 只需 ≥1（ARR=0 会锁住计数器）
        applyUpdate();
    }

    /// SMCR.TS：TI1FP1（滤波后的 TI1，极性由 CC1P 选）
    static constexpr uint32_t kTsTi1Fp1 = 0x5u;
    /// SMCR.TS：ETRF（ETR 经极性/滤波/预分频后作触发源）
    static constexpr uint32_t kTsEtrf = 0x7u;
    /// SMCR.SMS：触发模式
    static constexpr uint32_t kSmsTrigger = 0x6u;

    Config cfg_;
};

namespace detail
{
inline void timIrqDispatch(uint8_t idx) noexcept
{
    if (TimCore* p = TimCore::g_active[idx]) {
        p->handleIrq();
    }
}
}  // namespace detail

}  // namespace stm32
