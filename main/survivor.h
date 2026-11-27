#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 运行“星舰幸存者”（实时肉鸽弹幕）
 *
 * 返回 true  = 退出到收音机
 * 返回 false = 回到游戏菜单
 */
bool survivor_run(void);

#ifdef __cplusplus
}
#endif
