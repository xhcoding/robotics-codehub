// 主机端仿真测试：验证 stm32::Tim / TimBase / TimEtr 的
//   寄存器编程（PSC/ARR/SMCR/DIER）、中断派发、订阅账目与边界处理。
//
// 覆盖的回归点：subscribe()/start() 的"自动 init"必须真正落到模式寄存器
// （早期实现只复位了 SMCR/CCMR/CCER/DIER，从来没有写 PSC/ARR，
// 结果 Arr 停在复位值 0xFFFF，更新事件 ~1.1 kHz，LED 看起来"常亮不闪"）。
#include <csetjmp>
#include <cstdint>
#include <cstdio>

#include "peripheral/tim.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

// ── System 实现（主机）──
//
// panic 在目标板上是死循环；这里用 longjmp 跳到 CHECK_PANIC。
// 注：Tim/TimBase/TimEtr 的构造都是 noexcept，抛异常会撞 std::terminate，
// 所以不能用 throw（host_uart 那边 Uart 构造不是 noexcept，才用 throw）。
static jmp_buf g_panic_jmp;
static uint32_t g_panic_code = 0;

void System::panic(uint32_t code)
{
    g_panic_code = code;
    std::longjmp(g_panic_jmp, 1);
}

// ── 断言 ──
static int g_fail = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

// 期望触发 panic（Tim* 构造是 noexcept，用 longjmp 落回这里）
#define CHECK_PANIC(expected, ...)             \
    do {                                       \
        g_panic_code = 0u;                     \
        if (setjmp(g_panic_jmp) == 0) {        \
            __VA_ARGS__;                       \
            CHECK(!"expected panic");          \
        } else {                               \
            CHECK(g_panic_code == (expected)); \
        }                                      \
    } while (0)

// ── 回调记录 ──
static int g_calls = 0;
static uint16_t g_last_evt = 0;
static void* g_last_ctx = nullptr;

static void onEvt(uint16_t evt, void* ctx)
{
    ++g_calls;
    g_last_evt = evt;
    g_last_ctx = ctx;
}

/// 整块复位 mock（只在没有 Tim 实例存活时调用）
static void reset()
{
    for (TIM_TypeDef* r : {TIM1, TIM2, TIM3, TIM4}) {
        r->CR1 = 0;
        r->CR2 = 0;
        r->SMCR = 0;
        r->DIER = 0;
        r->SR = 0u;  // rc_w0：写 0 清全部标志
        r->EGR = 0;
        r->CCMR1 = 0;
        r->CCMR2 = 0;
        r->CCER = 0;
        r->CNT = 0u;
        r->PSC = 0u;
        r->ARR = 0u;
        r->CCR1 = 0u;
        r->CCR2 = 0u;
        r->CCR3 = 0u;
        r->CCR4 = 0u;
        r->BDTR = 0u;
    }
    g_mock_rcc.CR = g_mock_rcc.CFGR = g_mock_rcc.APB2ENR = g_mock_rcc.APB1ENR = 0;
    for (int i = 0; i < 64; ++i) {
        g_nvic_enabled[i] = 0;
        g_nvic_disabled[i] = 0;
        g_nvic_prio[i] = 0;
    }
    g_calls = 0;
    g_last_evt = 0;
    g_last_ctx = nullptr;
}

/// 由 PSC/ARR 反推更新周期（μs），72 MHz 定时器时钟
/// @note 必须用浮点算：(65536)*(65536) 用 uint32_t 会溢出成 0
static double periodUs(TIM_TypeDef* r)
{
    return (static_cast<double>(r->PSC) + 1.0) * (static_cast<double>(r->ARR) + 1.0) / 72.0;
}

// ── 测试 1：TimBase 的配置必须由 subscribe()/start() 自动写入 ──
static void testTimBaseAutoInit()
{
    reset();
    {
        TimBase t(TimBase::Inst::Tim2, 500ms);

        // 阶段 1（构造）：零硬件访问，static 对象早于 System::init() 也安全
        CHECK(g_mock_rcc.APB1ENR == 0u);
        CHECK(g_mock_tim2.PSC == 0u && g_mock_tim2.ARR == 0u);
        CHECK(g_mock_tim2.DIER == 0u);

        t.subscribe(TimBase::Evt::Update, onEvt);  // 自动 init
        CHECK(g_mock_rcc.APB1ENR == RCC_APB1ENR_TIM2EN);
        CHECK(g_mock_tim2.PSC == 549u);    // PSC+1 = 550
        CHECK(g_mock_tim2.ARR == 65454u);  // ARR+1 = 65455
        CHECK((g_mock_tim2.CR1 & TIM_CR1_ARPE) != 0u);
        CHECK((g_mock_tim2.DIER & 0x1u) == 0x1u);  // UIE
        CHECK(g_mock_tim2.EGR == TIM_EGR_UG);      // 已产生更新使 PSC/ARR 生效
        CHECK(g_nvic_enabled[TIM2_IRQn] == 1);
        CHECK(g_nvic_disabled[TIM2_IRQn] == 0);
        CHECK(g_nvic_prio[TIM2_IRQn] == 2u);  // 默认优先级

        const double us = periodUs(TIM2);
        CHECK(us > 499000.0 && us < 501000.0);  // 500 ms ±1 ms

        t.start();
        CHECK((g_mock_tim2.CR1 & TIM_CR1_CEN) != 0u);

        // 幂等：init() 再调不重写 PSC
        g_mock_tim2.PSC = 7u;
        t.init();
        CHECK(g_mock_tim2.PSC == 7u);
    }
    CHECK((g_mock_tim2.CR1 & TIM_CR1_CEN) == 0u);  // 析构已停表
    CHECK(g_mock_tim2.DIER == 0u);
    CHECK(g_nvic_disabled[TIM2_IRQn] == 1);
}

// ── 测试 2：周期换算表与精度 ──
static void testPeriodTable()
{
    struct Case {
        std::chrono::microseconds us;
        uint32_t psc;
        uint32_t arr;
    };
    const Case cases[] = {
            {1us, 0, 71},
            {2us, 0, 143},
            {10us, 0, 719},
            {1ms, 1, 35999},
            {1s, 1098, 65513},
            {std::chrono::microseconds(59'652'323), 65535, 65535},  // 上限 ≈ 59.65 s
    };
    for (const Case& c : cases) {
        reset();
        {
            TimBase t(TimBase::Inst::Tim2, c.us);
            t.init();
            CHECK(g_mock_tim2.PSC == c.psc);
            CHECK(g_mock_tim2.ARR == c.arr);
            // 误差 ≤ 0.1%
            const double want = static_cast<double>(c.us.count());
            const double got = periodUs(TIM2);
            CHECK(got > want * 0.999 && got < want * 1.001);
        }
    }
}

// ── 测试 3：ETR 模式寄存器（SMCR/PSC/ARR）──
static void testEtrConfig()
{
    reset();
    {
        TimEtr e(TimEtr::Inst::Tim1, TimEtr::Config{
                                             .edge = TimEtr::Edge::Falling,
                                             .prescale = TimEtr::Prescale::Div4,
                                             .filter = 5,
                                             .edges_per_update = 100,
                                     });
        e.subscribe(TimEtr::Evt::Update, onEvt);  // 自动 init
        CHECK((g_mock_rcc.APB2ENR & RCC_APB2ENR_TIM1EN) != 0u);
        CHECK((g_mock_tim1.SMCR & TIM_SMCR_ECE) != 0u);                   // 外部时钟模式 2
        CHECK(((g_mock_tim1.SMCR >> TIM_SMCR_ETP_Pos) & 0x1u) == 0x1u);   // 下降沿
        CHECK(((g_mock_tim1.SMCR >> TIM_SMCR_ETPS_Pos) & 0x3u) == 0x2u);  // /4
        CHECK(((g_mock_tim1.SMCR >> TIM_SMCR_ETF_Pos) & 0xFu) == 0x5u);   // 滤波 5
        CHECK((g_mock_tim1.SMCR & ((0x7u << TIM_SMCR_SMS_Pos) | (0x7u << TIM_SMCR_TS_Pos))) == 0u);
        CHECK(g_mock_tim1.PSC == 0u);   // ETR 模式 PSC 不参与
        CHECK(g_mock_tim1.ARR == 99u);  // 100 个沿一个 Update
        CHECK((g_mock_tim1.CR1 & TIM_CR1_ARPE) == 0u);
        CHECK(g_nvic_enabled[TIM1_UP_IRQn] == 1);
    }

    // 默认 Config{}：仅 ECE；edges_per_update 默认 2 → ARR = 1
    // （ARR = 0 在 F1 上不出更新事件，所以不允许 edges_per_update = 1）
    reset();
    {
        TimEtr e(TimEtr::Inst::Tim4, TimEtr::Config{});
        e.init();
        CHECK(g_mock_tim4.SMCR == TIM_SMCR_ECE);
        CHECK(g_mock_tim4.PSC == 0u);
        CHECK(g_mock_tim4.ARR == 1u);
        CHECK(g_mock_tim4.EGR == TIM_EGR_UG);
    }
    CHECK(g_mock_rcc.APB1ENR == RCC_APB1ENR_TIM4EN);
}

// ── 测试 3b：触发模式（一个沿一次 Update）寄存器 ──
static void testTriggerConfig()
{
    // TI1 上升沿：CC1S=01、CC1E=1、CC1P=0、TS=101、SMS=110、ARR=1
    reset();
    {
        TimTrigger t(TimTrigger::Inst::Tim2, TimTrigger::Config{});
        t.subscribe(TimTrigger::Evt::Update, onEvt);                     // 自动 init
        CHECK((g_mock_tim2.CCMR1 & 0x3u) == 0x1u);                       // CC1S = 01（IC1 ← TI1）
        CHECK((g_mock_tim2.CCMR1 & 0xF0u) == 0x0u);                      // IC1F = 0
        CHECK((g_mock_tim2.CCER & TIM_CCER_CC1E) != 0u);                 // 输入使能
        CHECK((g_mock_tim2.CCER & TIM_CCER_CC1P) == 0u);                 // 上升沿
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_TS_Pos) & 0x7u) == 0x5u);   // TS = TI1FP1
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_SMS_Pos) & 0x7u) == 0x6u);  // SMS = 触发模式
        CHECK((g_mock_tim2.SMCR & TIM_SMCR_ECE) == 0u);                  // 不是 ETR 模式
        CHECK((g_mock_tim2.CR1 & TIM_CR1_OPM) != 0u);  // 单脉冲：一次触发一个 Update
        CHECK(g_mock_tim2.SMCR == 0x56u);              // TS=101 | SMS=110
        CHECK(g_mock_tim2.PSC == 0u);
        CHECK(g_mock_tim2.ARR == 1u);
        CHECK(g_mock_tim2.EGR == TIM_EGR_UG);
        CHECK((g_mock_tim2.DIER & 0x1u) == 0x1u);  // UIE
        CHECK(g_nvic_enabled[TIM2_IRQn] == 1);
    }

    // 下降沿 + 滤波 9（TI1 源）
    reset();
    {
        TimTrigger t(TimTrigger::Inst::Tim3,
                     TimTrigger::Config{.edge = TimTrigger::Edge::Falling, .filter = 9});
        t.init();
        CHECK((g_mock_tim3.CCER & TIM_CCER_CC1P) != 0u);
        CHECK(((g_mock_tim3.CCMR1 >> TIM_CCMR1_IC1F_Pos) & 0xFu) == 9u);
    }

    // ETR 当触发源：TS=ETRF(111) + SMS=110 + OPM，ECE 必须为 0，
    // 极性与滤波走 ETP/ETF，不碰 CCMR1/CCER（不走捕获通道）
    reset();
    {
        TimTrigger t(TimTrigger::Inst::Tim2, TimTrigger::Config{
                                                     .source = TimTrigger::Source::Etr,
                                                     .edge = TimTrigger::Edge::Falling,
                                                     .filter = 6,
                                             });
        t.init();
        CHECK((g_mock_tim2.SMCR & TIM_SMCR_ECE) == 0u);                  // 不是 ECE 计数时钟
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_TS_Pos) & 0x7u) == 0x7u);   // TS = ETRF
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_SMS_Pos) & 0x7u) == 0x6u);  // SMS = 触发模式
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_ETP_Pos) & 0x1u) == 0x1u);  // 下降沿
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_ETF_Pos) & 0xFu) == 6u);    // ETR 滤波
        CHECK(((g_mock_tim2.SMCR >> TIM_SMCR_ETPS_Pos) & 0x3u) == 0u);   // 不分频
        CHECK((g_mock_tim2.CR1 & TIM_CR1_OPM) != 0u);
        CHECK(g_mock_tim2.CCMR1 == 0u);  // 不走捕获通道
        CHECK(g_mock_tim2.CCER == 0u);
        CHECK(g_mock_tim2.ARR == 1u);
    }
}

// ── 测试 4：中断派发（UIF → 回调 → 清标志）──
static void testIrqDispatch()
{
    reset();
    {
        TimBase t(TimBase::Inst::Tim2, 1ms);
        t.subscribe(TimBase::Evt::Update, onEvt);
        CHECK(g_calls == 0);

        g_mock_tim2.SR.setFlags(TIM_SR_UIF);  // 硬件置位
        detail::timIrqDispatch(1);            // TIM2_IRQHandler 的入口
        CHECK(g_calls == 1);
        CHECK(g_last_evt == 0x0001u);  // Update 位
        CHECK((g_mock_tim2.SR & TIM_SR_UIF) == 0u);

        // 没有新标志：不回调
        detail::timIrqDispatch(1);
        CHECK(g_calls == 1);

        // 未订阅的 CC1：标志会被清，但不回调
        g_mock_tim2.SR.setFlags(TIM_SR_CC1IF);
        detail::timIrqDispatch(1);
        CHECK(g_calls == 1);
        CHECK((g_mock_tim2.SR & TIM_SR_CC1IF) == 0u);

        // ctx 透传 + 多事件各自派发
        int tag = 42;
        t.subscribe(TimBase::Evt::Update | TimBase::Evt::Ch2, onEvt, &tag);
        g_mock_tim2.SR.setFlags(TIM_SR_UIF | TIM_SR_CC2IF);
        detail::timIrqDispatch(1);
        CHECK(g_calls == 3);
        CHECK(g_last_evt == 0x0004u);  // Ch2
        CHECK(g_last_ctx == &tag);

        // 退订后不再回调
        t.unsubscribe(TimBase::Evt::Update | TimBase::Evt::Ch2);
        g_mock_tim2.SR.setFlags(TIM_SR_UIF);
        detail::timIrqDispatch(1);
        CHECK(g_calls == 3);
    }
    // 实例析构后 g_active 摘除：派发安全空转
    g_mock_tim2.SR.setFlags(TIM_SR_UIF);
    detail::timIrqDispatch(1);
    CHECK(g_calls == 3);
    CHECK(g_mock_tim2.DIER == 0u);
}

// ── 测试 5：订阅账目与 TIM1 双中断线 ──
static void testSubscriptions()
{
    reset();
    {
        TimBase t(TimBase::Inst::Tim3, 1ms);

        t.subscribe(TimBase::Evt::Update | TimBase::Evt::Ch1, onEvt);
        CHECK((g_mock_tim3.DIER & 0x3u) == 0x3u);
        CHECK(g_nvic_enabled[TIM3_IRQn] == 1);

        // 退订一个事件：DIER 位清掉，但中断线仍留（另一个事件还在用）
        t.unsubscribe(TimBase::Evt::Update);
        CHECK((g_mock_tim3.DIER & 0x3u) == 0x2u);
        CHECK(g_nvic_disabled[TIM3_IRQn] == 0);

        t.unsubscribe(TimBase::Evt::Ch1);
        CHECK(g_mock_tim3.DIER == 0u);
        CHECK(g_nvic_disabled[TIM3_IRQn] == 1);
    }

    // TIM1：Update → TIM1_UP 线；Ch1~4 → TIM1_CC 线
    reset();
    {
        TimBase t(TimBase::Inst::Tim1, 1ms);
        t.subscribe(TimBase::Evt::Ch2, onEvt);
        CHECK(g_nvic_enabled[TIM1_CC_IRQn] == 1);
        CHECK(g_nvic_enabled[TIM1_UP_IRQn] == 0);

        t.subscribe(TimBase::Evt::Update, onEvt);
        CHECK(g_nvic_enabled[TIM1_UP_IRQn] == 1);
        CHECK(g_mock_tim1.DIER == 0x5u);  // UIE | CC2IE
    }
    CHECK(g_nvic_disabled[TIM1_UP_IRQn] == 1);
    CHECK(g_nvic_disabled[TIM1_CC_IRQn] == 1);
    CHECK(g_mock_tim1.DIER == 0u);
}

static void testPwm()
{
    reset();
    using Channel = TimPwm::Channel;
    {
        // 8192 μs 在 TimBase 中会得到 ARR=0xffff，使 100% 的 CCR 溢出。
        TimPwm pwm(TimPwm::Inst::Tim1, 8192us);
        CHECK(g_mock_rcc.APB2ENR == 0u);
        CHECK_PANIC(0x5005u, pwm.setDuty(Channel::Ch1, 101u));
        CHECK_PANIC(0x5005u, pwm.setDuty(static_cast<Channel>(4u), 0u));

        pwm.setDuty(Channel::Ch1, 100u);
        pwm.setDuty(Channel::Ch2, 0u);
        pwm.setDuty(Channel::Ch3, 50u);
        CHECK(g_mock_tim1.CCMR1 == 0x6868u);
        CHECK(g_mock_tim1.CCMR2 == 0x6868u);
        CHECK(g_mock_tim1.BDTR == TIM_BDTR_MOE);
        CHECK(g_mock_tim1.CCER == 0u);
        CHECK(g_mock_tim1.CCR1 == g_mock_tim1.ARR + 1u);
        CHECK(g_mock_tim1.CCR2 == 0u);
        CHECK(g_mock_tim1.CCR3 == (g_mock_tim1.ARR + 2u) / 2u);
        CHECK(periodUs(TIM1) >= 8191.9 && periodUs(TIM1) <= 8192.1);

        pwm.start();
        CHECK((g_mock_tim1.CR1 & TIM_CR1_CEN) != 0u);
        CHECK(g_mock_tim1.CCER == 0x0111u);

        g_mock_tim1.EGR = 0u;
        pwm.setDuty(Channel::Ch4, 100u);
        pwm.start();
        CHECK(g_mock_tim1.CCR4 == g_mock_tim1.ARR + 1u);
        CHECK(g_mock_tim1.CCER == 0x1111u);
        CHECK(g_mock_tim1.EGR == 0u);  // 运行中更新占空比不重置计数器

        pwm.stop();
        CHECK((g_mock_tim1.CR1 & TIM_CR1_CEN) == 0u);
        CHECK(g_mock_tim1.CCER == 0u);
        pwm.start();
        CHECK(g_mock_tim1.CCER == 0x1111u);
        CHECK(g_mock_tim1.EGR == TIM_EGR_UG);
    }
    CHECK(g_mock_tim1.CCER == 0u);
    CHECK((g_mock_tim1.CR1 & TIM_CR1_CEN) == 0u);
}

static void testServoPulseWidth()
{
    reset();
    TimPwm pwm(TimPwm::Inst::Tim2, 20ms);
    constexpr auto channel = TimPwm::Channel::Ch1;
    pwm.setPulseWidth(channel, 1500us);
    pwm.start();
    CHECK(periodUs(TIM2) == 20000.0);
    CHECK(TIM2->CCER == TIM_CCER_CC1E);
    const uint32_t divisor = TIM2->PSC + 1u;
    CHECK(TIM2->CCR1 * divisor == 1500u * System::ticksPerUs());
    TIM2->EGR = 0u;
    for (auto width = 500us; width <= 2500us; width += 100us) {
        pwm.setPulseWidth(channel, width);
        CHECK(TIM2->CCR1 * divisor == width.count() * System::ticksPerUs());
    }
    CHECK(TIM2->EGR == 0u);
    CHECK_PANIC(0x5005u, pwm.setPulseWidth(channel, -1us));
    CHECK_PANIC(0x5005u, pwm.setPulseWidth(channel, 20001us));
}

extern "C" void TIM3_IRQHandler();
extern "C" void TIM1_CC_IRQHandler();
extern "C" void TIM1_UP_IRQHandler();

static void testEncoder()
{
    reset();
    auto& r = g_mock_tim3;
    {
        TimEncoder encoder(TimEncoder::Inst::Tim3);
        r.CNT = 42;
        encoder.start();
        CHECK(r.CR1 == TIM_CR1_CEN);
        CHECK(r.PSC == 0 && r.ARR == 0xffffu);
        CHECK(r.SMCR == 3u && r.CCMR1 == 0x0101u);
        CHECK(r.CCER == (TIM_CCER_CC1E | TIM_CCER_CC2E));
        CHECK(encoder.cnt() == 0 && !encoder.countingDown());
        r.CNT = 4;
        CHECK(encoder.readDelta() == 4);
        CHECK(encoder.readDelta() == 0 && encoder.cnt() == 4);
        r.CR1 |= TIM_CR1_DIR;
        r.CNT = 0xfffeu;
        CHECK(encoder.countingDown() && encoder.readDelta() == -6);
        encoder.stop();
        CHECK((r.CR1 & TIM_CR1_CEN) == 0);
        encoder.start();
        r.CNT = 1;
        CHECK(encoder.readDelta() == 3);
        encoder.reset();
        CHECK(encoder.cnt() == 0 && encoder.readDelta() == 0);
    }
    TimEncoder reversed(TimEncoder::Inst::Tim3, {.filter = 15, .reverse = true});
    reversed.init();
    CHECK(r.SMCR == 3u && r.CCMR1 == 0xf1f1u);
    CHECK(r.CCER == (TIM_CCER_CC1E | TIM_CCER_CC2E | TIM_CCER_CC1P));
}

static void testFrequency()
{
    reset();
    using Status = TimIc::Status;
    TimIc ic(TimIc::Inst::Tim3, {.tick_hz = 72'000'000, .filter = 3});
    CHECK(g_mock_rcc.APB1ENR == 0);
    CHECK(ic.read().status == Status::Waiting);
    ic.start();
    CHECK(TIM3->CR1 == (TIM_CR1_URS | TIM_CR1_CEN));
    CHECK(TIM3->PSC == 0u && TIM3->ARR == 65535u);
    CHECK(TIM3->CCMR1 == 0x31u && TIM3->CCER == 1u);
    CHECK(TIM3->SMCR == 0x54u && TIM3->DIER == 3u);

    auto rise = [](uint32_t ticks) {
        TIM3->CCR1 = ticks;
        TIM3->SR.setFlags(TIM_SR_CC1IF);
        TIM3_IRQHandler();
        CHECK((TIM3->SR & TIM_SR_CC1IF) == 0u);
    };
    rise(123);
    CHECK(ic.read().status == Status::Waiting);
    ic.start();  // 重复启动不丢同步
    rise(3600);
    __disable_irq();
    const auto result = ic.read();
    CHECK(__get_PRIMASK() == 1u);
    __set_PRIMASK(0);
    CHECK(result.status == Status::Valid && result.period_ticks == 3600);
    CHECK(result.frequency_hz == 20000 && result.period == 50us);
    CHECK(result.high_ticks == 0 && result.duty_permille == 0);
    rise(0);
    CHECK(ic.read().status == Status::Waiting);
    TIM3->SR.setFlags(TIM_SR_CC1OF);
    rise(3600);
    CHECK(ic.read().status == Status::Overcapture);
    CHECK(TIM3->SR == 0u);
    rise(3600);
    CHECK(ic.read().status == Status::Waiting);
    rise(3600);
    CHECK(ic.read().status == Status::Valid);
    ic.stop();
    CHECK(TIM3->CCER == 0 && TIM3->DIER == 0 && !(TIM3->CR1 & TIM_CR1_CEN));
    CHECK(ic.read().status == Status::Waiting);
    ic.start();
    rise(3600);
    CHECK(ic.read().status == Status::Waiting);
}

static void testPwmi(TimIc::Channel channel)
{
    reset();
    using Status = TimIc::Status;
    const bool ti1 = channel == TimIc::Channel::Ch1;
    TimIc ic(TimIc::Inst::Tim1, {.mode = TimIc::Mode::Pwmi, .channel = channel,
                                 .filter = 4, .irq_pri = 3});
    ic.start();
    CHECK(TIM1->PSC == 71u && TIM1->DIER == 7u);
    CHECK(TIM1->CCMR1 == (ti1 ? 0x4241u : 0x4142u));
    CHECK(TIM1->CCER == (ti1 ? 0x31u : 0x13u));
    CHECK(TIM1->SMCR == (ti1 ? 0x54u : 0x64u));
    CHECK(g_nvic_prio[TIM1_CC_IRQn] == 3 && g_nvic_prio[TIM1_UP_IRQn] == 3);

    auto edge = [ti1](bool rising, uint32_t ticks) {
        const bool ch1 = rising == ti1;
        (ch1 ? TIM1->CCR1 : TIM1->CCR2) = ticks;
        TIM1->SR.setFlags(ch1 ? TIM_SR_CC1IF : TIM_SR_CC2IF);
        TIM1_CC_IRQHandler();
        CHECK(TIM1->SR == 0u);
    };
    edge(false, 500);
    edge(true, 1234);
    edge(false, 1500);
    CHECK(ic.read().status == Status::Waiting);
    edge(true, 20000);
    const auto result = ic.read();
    CHECK(result.status == Status::Valid && result.frequency_hz == 50);
    CHECK(result.period == 20ms && result.high_time == 1500us);
    CHECK(result.high_ticks == 1500 && result.duty_permille == 75);
    edge(true, 20000);  // 缺少下降沿，不能沿用上周期的脉宽
    CHECK(ic.read().status == Status::Waiting);
    edge(false, 1200);
    edge(true, 1000);
    CHECK(ic.read().status == Status::Waiting);
    edge(false, 250);
    edge(true, 1000);
    CHECK(ic.read().duty_permille == 250);
    TIM1->SR.setFlags(TIM_SR_UIF);
    TIM1_UP_IRQHandler();
    CHECK(ic.read().status == Status::Overflow && ic.read().period_ticks == 0);
    edge(true, 100);
    CHECK(ic.read().status == Status::Waiting);
    TIM1->SR.setFlags(TIM_SR_CC1IF | TIM_SR_CC2IF);
    TIM1_CC_IRQHandler();
    CHECK(ic.read().status == Status::Overcapture && TIM1->SR == 0u);
    TIM1->SR.setFlags(TIM_SR_CC2OF | TIM_SR_CC2IF);
    TIM1_CC_IRQHandler();
    CHECK(ic.read().status == Status::Overcapture && TIM1->SR == 0u);
    ic.stop();
    CHECK(g_nvic_disabled[TIM1_CC_IRQn] && g_nvic_disabled[TIM1_UP_IRQn]);
}

// ── 测试 6：错误路径（panic 码）与重复实例 ──
// 注意：panic 会让刚注册的实例永远留在 g_active 里（目标板上 panic 即死循环，
// 无所谓；主机上则意味着每个 panic 用例都要吃掉一个实例），所以 4 个实例
// 一个用例一个，且放在最后。
static void testPanics()
{
    reset();
    // 0x5002：同一实例重复构造（panic 发生在注册之前，实例仍可用）
    {
        TimEtr a(TimEtr::Inst::Tim1, TimEtr::Config{});
        CHECK_PANIC(0x5002u, TimEtr b(TimEtr::Inst::Tim1, TimEtr::Config{}));
        CHECK(g_mock_tim1.DIER == 0u);  // 重复构造没有碰硬件
    }

    // 下面的 panic 都会把实例永久占住（板上 panic 即死循环，无所谓；
    // 主机上则每个用例吃一个实例），所以一个用例一个实例。

    // 0x5003：edges_per_update = 1 → ARR = 0，
    // 而 ARR = 0 在 F1 上计数器不推进、不产生更新事件（板上实测踩过）
    CHECK_PANIC(0x5003u, TimEtr e(TimEtr::Inst::Tim1, TimEtr::Config{.edges_per_update = 1}));

    // 0x5004：TimTrigger 滤波越界
    CHECK_PANIC(0x5004u, TimTrigger tr(TimTrigger::Inst::Tim2, TimTrigger::Config{.filter = 16}));

    // 0x5001：周期为 0 / 超上限（> UINT32_MAX/72 μs 或装不进 PSC·ARR）
    CHECK_PANIC(0x5001u, TimBase t(TimBase::Inst::Tim3, 0us));
    CHECK_PANIC(0x5001u, TimBase t(TimBase::Inst::Tim4, 60s));
}

int main()
{
    testTimBaseAutoInit();
    testPeriodTable();
    testEtrConfig();
    testTriggerConfig();
    testIrqDispatch();
    testSubscriptions();
    testPwm();
    testServoPulseWidth();
    testFrequency();
    testEncoder();
    testPwmi(TimIc::Channel::Ch1);
    testPwmi(TimIc::Channel::Ch2);
    testPanics();

    if (g_fail == 0) {
        std::printf("tim_host_test: all checks passed\n");
        return 0;
    }
    std::printf("tim_host_test: %d check(s) FAILED\n", g_fail);
    return 1;
}
