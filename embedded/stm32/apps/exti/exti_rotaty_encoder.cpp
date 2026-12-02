// 旋转编码器 —— 正交格雷码状态机

#include "component/oled.hpp"
#include "peripheral/exti.hpp"
#include "peripheral/i2c.hpp"
#include "system/system.hpp"

using namespace stm32;
using namespace std::chrono_literals;

static uint32_t g_num_a = 0;  // A 线原始边沿数（诊断用，含弹跳）
static uint32_t g_num_b = 0;  // B 线原始边沿数（诊断用，含弹跳）
static uint32_t g_count = 0;  // 状态机净计数

static Exti* g_exti_a;
static Exti* g_exti_b;

// ── 正交格雷码状态机 ─────────────────────────────────────────────
// A/B 两相正交，一个电周期（一档）经历 4 个状态：
//   A 领先（正向）: 11 → 10 → 00 → 01 → 11
//   B 领先（反向）: 11 → 01 → 00 → 10 → 11
// 状态值 = A<<1 | B，恰为 2-bit 格雷码序：00 → 01 → 11 → 10
//
// kStep[last][cur]：每次边沿读出新状态，查表得方向：
//   +1 正向步进（进入 00 的那一步才计数，每电周期净 +1）
//   -1 反向步进
//    0 合法过渡但不计数
//   -2 非法（两线同时变：弹跳瞬态/过快），丢弃且保持旧状态
//
// 无需时间消抖：重复同状态边沿 → 不计数；非法双变沿 → 丢弃。
static constexpr int8_t kStep[4][4] = {
    { 0,  0,  0, -2},  // last = 00
    {-1,  0, -2,  0},  // last = 01
    {+1, -2,  0,  0},  // last = 10
    {-2,  0,  0,  0},  // last = 11
};

static uint8_t g_phase = 0xFFu;  // 哨兵：尚未初始化

void onEdge()
{
    const uint8_t cur = (g_exti_a->test() ? 1u : 0u) << 1 | (g_exti_b->test() ? 1u : 0u);
    if (cur == g_phase) {
        return;  // 同一状态的重复边沿（弹跳），无位移
    }
    const int8_t d = kStep[g_phase & 0x3u][cur];
    if (d == -2) {
        return;  // 非法跳变：不更新状态，等下个边沿重新解码
    }
    g_phase = cur;
    if (d > 0) {
        g_count++;
    } else if (d < 0) {
        g_count--;
    }
}

void onExtiA(void*)
{
    g_num_a++;
    onEdge();
}

void onExtiB(void*)
{
    g_num_b++;
    onEdge();
}

int main()
{
    System::init();

    // I2C2 默认：SCL=PB10, SDA=PB11
    static I2c i2c(I2c::Inst::I2c2,
                   I2c::Config{.speed = I2c::Speed::Fast400k, .pins = I2c::Pins::Default});
    static Oled oled(i2c);  // 构造自动完成 SSD1306 初始化（上电延时 + 清屏）

    // 状态机需要完整跟踪相位 → 两通道都监听双边沿
    static Exti exti_a(Gpio::Group::B, 0, Exti::Edge::BOTH);
    static Exti exti_b(Gpio::Group::B, 1, Exti::Edge::BOTH);

    g_exti_a = &exti_a;
    g_exti_b = &exti_b;

    exti_a.subscribe(onExtiA);
    exti_b.subscribe(onExtiB);

    oled.show(0, 0, "rotaty encoder");

    while (1) {
        System::delay(10ms);
        oled.show(1, 0, "num_a:");
        oled.show(1, 6, g_num_a);
        oled.show(2, 0, "num_b:");
        oled.show(2, 6, g_num_b);
        oled.show(3, 0, "count:");
        oled.show(3, 6, g_count);
    }

    return 0;
}
