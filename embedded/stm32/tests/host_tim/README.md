# 主机端逻辑测试（Tim / TimBase / TimEtr）

在 PC 上编译**真实的** `common/peripheral/tim.cpp` + `common/peripheral/tim.hpp`，
配一份最小 mock CMSIS（`include/stm32f103xb.h` + `mock_tim.cpp`），
不烧板子就能验证定时器的寄存器编程与中断派发。

## `tim_host_test`

- **自动 init（回归）**：`subscribe()` / `start()` 必须把 `PSC/ARR/CR1.ARPE` 真正写下去。
  这是历史 bug：早期实现只复位了 `SMCR/CCMR/CCER/DIER`，模式寄存器从未写入，
  `ARR` 停在复位值 `0xFFFF` → 更新事件 ≈ 1.1 kHz → LED 看起来"常亮不闪"。
- **二段式构造**：构造阶段零硬件访问（`RCC.APB1ENR`、`PSC/ARR/DIER` 全 0），
  `init()` 幂等（二次调用不重写 PSC）。
- **周期换算表**：1 μs / 2 μs / 10 μs / 1 ms / 1 s / 59.65 s（PSC·ARR 均为 16 位上限），
  由寄存器反算的周期误差 < 0.1%。
- **ETR 模式**：`SMCR` 的 `ECE/ETP/ETPS/ETF`、`PSC=0`、`ARR=edges_per_update-1`、
  `SMS/TS` 保持 0；`Config{}` 默认值 → `SMCR == ECE`、`ARR == 1`（默认 `edges_per_update=2`）。
- **输入触发（TimTrigger，一个沿一次 Update）**：
  - TI1 源：`CCMR1.CC1S=01`（IC1←TI1）、`IC1F` 滤波、`CCER.CC1E/CC1P`、
    `SMCR.TS=TI1FP1 | SMS=触发模式`（`SMCR == 0x0056`）、`CR1.OPM`、`PSC=0`、`ARR=1`；
  - ETR 源：`SMCR.TS=ETRF | SMS=触发模式`、`ETP/ETF` 极性滤波、**`ECE=0`**（ECE=1 就把 ETR
    当计数时钟了）、不碰 `CCMR1/CCER`；`CR1.OPM`（单脉冲，否则计数器在两次沿之间以
    72 MHz 自由跑）—— 这是"ETR 也想一沿一次 Update"的正解，见下。
- **中断派发**：置 `SR.UIF` → `detail::timIrqDispatch()` → 回调收到 Update 位、`UIF` 被清；
  未订阅的 `CC1IF` 清标志但不回调；`ctx` 透传；退订后与实例析构后均安全空转。
- **订阅账目**：`DIER` 位与回调槽同步；退订一个事件时**不**关掉仍有事件在用的中断线；
  TIM1 的 `Update → TIM1_UP` 与 `Ch1~4 → TIM1_CC` 两条线分别使能/关闭。
- **错误路径**：周期 0 / 60 s → `panic(0x5001)`，ETR `edges_per_update<2` / `filter>15` →
  `panic(0x5003)`，`TimTrigger` 滤波越界 → `panic(0x5004)`，同一实例重复构造 → `panic(0x5002)`。
- **`edges_per_update` 下限是 2**（不是 1）：它决定 `ARR = edges_per_update-1`，而 RM0008 的
  `TIMx_ARR` 写明 *"The counter is blocked while the auto-reload value is null."* ——
  **`ARR = 0` 计数器直接被锁住**（板上实测：CNT 恒 0、Update 回调一次都不进），所以
  ECE 模式（ETR 当计数时钟）最小只能 2 沿一次 Update，`edges_per_update=1` 直接 `panic(0x5003)`。
  真要"一沿一次 Update"得换模式：`TimTrigger`（触发模式 + OPM，触发源 TI1 或 ETR）。

## 运行

```sh
cmake -S embedded/stm32/tests/host_tim -B build/host_tim
cmake --build build/host_tim
ctest --test-dir build/host_tim --output-on-failure
```

约定与坑：

- mock 的 `TIMx_SR` 建模成 **rc_w0**（写 0 清标志、写 1 不变），`PSC/ARR/CNT` 建模成
  16 位（超宽写入按硅片截断）——这样"标志清不掉"和"寄存器被截断"的 bug 能被测出来。
- `System::panic` 在测试里实现为 `longjmp`，**不是** `throw`：`Tim/TimBase/TimEtr`
  的构造都是 `noexcept`，抛异常会撞 `std::terminate`（`host_uart` 里 `Uart` 构造不是
  `noexcept`，所以那边可以用 `throw`）。
- panic 之后实例仍占着 `g_active[]`（板上 panic 即死循环，无所谓），所以错误路径用例
  放到最后、一个用例吃一个实例。
- 位定义与 `stm32f103xb.h` 一致（`TIM_SMCR_ETPS_Pos=12`、`ETF=8`、`ECE=14`、`ETP=15` 等）。
