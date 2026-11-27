#pragma once

/**
 * @file  game.h
 * @brief 小游戏（菜单 + 贪吃蛇）
 *
 * 由 radio 任务在检测到“按住 10 秒”后调用 game_run()。
 * 运行期间独占编码器事件和 OLED，无线电保持当前频率/音量出声，
 * 但不再轮询状态、不再处理主页 UI。
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 进入游戏菜单并阻塞运行，直到用户退出
 *
 * 退出条件：菜单选 Exit、菜单/游戏中长按、或任意位置按住 10 秒。
 */
void game_run(void);

#ifdef __cplusplus
}
#endif
