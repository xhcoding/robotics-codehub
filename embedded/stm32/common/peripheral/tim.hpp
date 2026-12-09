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
    void subscribeCore(Evt evts, Cb* cb, void* ctx, uint8_t irq_pri) noexcept
    {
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
    uint16_t evts_ = 0;    ///< 已订阅事件掩码

    struct Slot {
        Cb* cb = nullptr;
        void* ctx = nullptr;
    };
    Slot slots_[5] = {};  // 每事件位一个回调槽（Update/Ch1~4）
};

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
    explicit TimBase(Inst inst, Duration period) noexcept : Tim<TimBase>(inst)
    {
        calcPscArr(toMicroseconds(period));
    }

private:
    template <class D>
    friend class Tim;

    /// 阶段 2 模式配置：写 PSC/ARR/ARPE，并产生更新事件使其生效（同时把 CNT 归零）
    void modeConfig() noexcept
    {
        TIM_TypeDef* r = base();
        r->PSC = psc_;
        r->ARR = arr_;
        r->CR1 |= TIM_CR1_ARPE;
        applyUpdate();
    }

    uint16_t psc_ = 0;  ///< PSC 寄存器值（= PSC+1 - 1）
    uint16_t arr_ = 0;  ///< ARR 寄存器值（= ARR+1 - 1）

    /**
     * 周期(μs) → 预分频/重载寄存器值。
     *
     * 取最小的 PSC+1，使 ARR+1 = ticks/(PSC+1) 能装进 17 位上限 65536，
     * 再四舍五入降低误差（最大周期 ≈ 59.65 s）。
     *
     * @param us 周期（微秒）
     * @note 越界时 panic（0x5001）
     */
    void calcPscArr(uint32_t us) noexcept
    {
        if (us == 0u || us > static_cast<uint32_t>(UINT32_MAX / System::ticksPerUs())) {
            System::panic(0x5001);
        }
        const uint32_t ticks = System::ticksPerUs() * us;

        // PSC+1 = ceil(ticks/65536)，1..65536；不用 ticks+65535 避免 32 位溢出
        const uint32_t d = ticks / 65536u + ((ticks % 65536u) != 0u ? 1u : 0u);
        if (d == 0u || d > 65536u) {
            System::panic(0x5001);  // 周期越界
        }

        // ARR+1 = 四舍五入(ticks/d)，必须落在 2..65536；用 q + 进位避免 32 位溢出
        const uint32_t q = ticks / d;
        const uint32_t r = ticks % d;
        const uint32_t arr = q + ((r * 2u >= d) ? 1u : 0u);
        if (arr < 2u || arr > 65536u) {
            System::panic(0x5001);  // 周期越界
        }
        psc_ = static_cast<uint16_t>(d - 1u);    // PSC
        arr_ = static_cast<uint16_t>(arr - 1u);  // ARR
    }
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
