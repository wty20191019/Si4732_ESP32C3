#pragma once

/**
 * @file  cw.h
 * @brief CW 摩斯电码训练器（手键发报 + OLED 瀑布图）
 *
 * 硬件：EC11 按键作为手键，OLED 显示按键时序瀑布图和解码字符。
 *
 * 新的按键扫描方式：
 *   - 不复用编码器驱动的 20ms 轮询/长短按事件；
 *   - 单独 2ms 采样 GPIO9，连续 10 次一致（20ms）才确认状态变化；
 *   - 状态变化时用 esp_timer 取时间戳，解码在任务里完成，
 *     保证点/划计时精度，并避免触点抖动导致重复边沿。
 *
 * 解码参考：D:\Desktop\lakey 的 MorseParser（点/划按持续时间分类，
 * 字母间隔 >= 3 单位、单词间隔 >= 7 单位）。本实现把采样计数改成
 * 毫秒时间戳，并加入可调 WPM。
 *
 * 退出：用莫尔斯键拼出 E S C（. ... -.-.），或长按 5 秒兜底。
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 运行 CW 训练器，阻塞直到用户退出
 *
 * @return true  长按 5 秒兜底，调用方直接退回收音机
 * @return false 拼出 ESC，返回游戏菜单
 */
bool cw_run(void);

#ifdef __cplusplus
}
#endif
