#pragma once

/**
 * @file  calc.h
 * @brief 科学计算器（编码器 + 单按键，可滚动 5 列键盘）
 *
 * 参考开源方案：
 *   - RotaryCalbasic：旋钮计算器、tinyexpr 求值
 *   - TinyExpr（Zlib License）：中缀表达式解析与求值，源码在 main/tinyexpr.c
 *
 * 交互：
 *   - 键盘为 5 列 × 12 行，共 60 键；屏幕一次显示 3 行；
 *   - 旋转：逐键移动，走到可视区边缘时窗口上下滚动；
 *   - 短按：插入当前键 / 执行 =、DEL、C、DEG、M± 等操作；
 *   - 长按 1 秒：返回游戏菜单；
 *   - 按住 5 秒：直接退出到收音机。
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 运行计算器，阻塞直到用户退出
 *
 * @return true  按住 5 秒，调用方应直接退出游戏菜单回到收音机
 * @return false 长按 1 秒，返回游戏菜单
 */
bool calc_run(void);

#ifdef __cplusplus
}
#endif
