#pragma once

/**
 * @file  calc.h
 * @brief 科学计算器（编码器 + 单按键，三格轮盘输入）
 *
 * 参考开源方案：
 *   - RotaryCalbasic：旋钮计算器的三格轮盘交互、MODE 分页、tinyexpr 求值
 *   - TinyExpr（Zlib License）：中缀表达式解析与求值，源码在 main/tinyexpr.c
 *
 * 交互：
 *   - 旋转：在“上一项 / 当前项 / 下一项”轮盘里选择令牌
 *   - 短按：插入当前令牌 / 执行 =、DEL、C、MODE 等操作
 *   - 长按 1 秒：返回游戏菜单
 *   - 按住 5 秒：直接退出到收音机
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
