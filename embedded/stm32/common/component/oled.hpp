#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "peripheral/i2c.hpp"

namespace stm32
{

/**
 * SSD1306 128x64 OLED 显示组件（I2C CoG 接口）。
 *
 * - 复用一条 stm32::I2c 总线（构造传引用，不拥有）；板子上典型接法是
 *   I2C1 重映射 SCL=PB8/SDA=PB9，即 `I2c::Pins::Remap`。
 * - 构造函数自动完成 SSD1306 初始化（上电延时、显示参数、开显示、清屏）；
 *   总线上没接 OLED 时写入会 NACK，被静默忽略，不影响其他 I2C 器件。
 * - 字符网格用 8x16 ASCII 字库：4 行 x 16 列，行/列均从 0 开始；
 *   setCursor 是像素级光标（y=页 0..7，x=列 0..127），与 GDDRAM 排布一致。
 * - 所有显示操作都是阻塞 I2C 事务（超时常量取 I2c 配置），无返回值——
 *   组件层不传播总线错误（Key/Led 同款约定）。
 *
 * 对象体积极小（仅存 I2c 引用），但构造含约 100ms 上电延时，
 * 且必须在 System::init() 之后、总线构造之后创建。
 */
class Oled final
{
public:
    ///< SSD1306 默认 7-bit 设备地址（8-bit CoG 地址 0x78）
    static constexpr uint8_t kAddr = 0x3C;
    ///< 水平像素数
    static constexpr uint8_t kWidth = 128;
    ///< 垂直像素数
    static constexpr uint8_t kHeight = 64;
    ///< GDDRAM 页数（每页 8px 高）
    static constexpr uint8_t kPages = 8;
    ///< 字符网格行数（8x16 字库）
    static constexpr uint8_t kCharLines = 4;
    ///< 字符网格每行列数
    static constexpr uint8_t kCharCols = 16;

    /// 构造并初始化（含约 100ms 上电延时 + 清屏）
    explicit Oled(I2c& i2c);

    Oled(Oled const&) = delete;
    Oled& operator=(Oled const&) = delete;

    // ── 显示（字符坐标 0 起：line 0..3，col 0..15，越界静默忽略/截断）──

    /// 清屏
    void clear() noexcept;

    /// 显示一个 ASCII 字符（0x20~0x7F 之外的按空格处理）
    void showChar(uint8_t line, uint8_t col, char ch) noexcept;

    /// 显示字符串（超出 16 列自动截断）
    void show(uint8_t line, uint8_t col, std::string_view s) noexcept;

    /// 显示整数，不补零（十进制）
    void show(uint8_t line, uint8_t col, int32_t num) noexcept
    {
        show(line, col, num, 10);
    }

    /// 显示整数，不补零（base 2~16，越界按 10 处理；负数带 "-" 前缀；0 显示 "0"）
    void show(uint8_t line, uint8_t col, int32_t num, uint8_t base) noexcept;

    /// 显示整数，补零到固定宽度（十进制；fix_len 不含符号位，最大 16）
    void showFixNumber(uint8_t line, uint8_t col, int32_t num, uint8_t fix_len) noexcept
    {
        showFixNumber(line, col, num, 10, fix_len);
    }

    /// 显示整数，补零到固定宽度（base 2~16，越界按 10 处理；负数带 "-" 前缀，
    /// 实际位数超出 fix_len 时只保留最高 fix_len 位）
    void showFixNumber(uint8_t line, uint8_t col, int32_t num, uint8_t base,
                       uint8_t fix_len) noexcept;

    // ── 像素级光标 ──

    /// 设置光标：y = 页（0..7），x = 列（0..127）
    void setCursor(uint8_t y, uint8_t x) noexcept;

private:
    /// 连续写一段命令（单条 I2C 事务：0x3C + 控制字节 0x00 + 命令串）
    void writeCmd(std::span<const uint8_t> cmds) noexcept;
    /// 同上，命令字节直接以模板参数给出（构造期常量序列）
    template <uint8_t... bytes>
    void writeCmd() noexcept
    {
        static constexpr uint8_t arr[] = {bytes...};
        writeCmd(std::span<const uint8_t>(arr, sizeof(arr) / sizeof(arr[0])));
    }
    /// 连续写一段显示数据（单条 I2C 事务：0x3C + 控制字节 0x40 + 数据串）
    void writeData(std::span<const uint8_t> data) noexcept;

    I2c& i2c_;
};

}  // namespace stm32
