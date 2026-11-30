#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RDS 解析状态：PS（8 字符）、RadioText（最多 64 字符）、PI、PTY */
void rds_reset(void);

/* 读取并解析 RDS FIFO 中的组（FM 模式，建议每 100ms 调用一次） */
void rds_poll(void);

bool rds_has_ps(void);
bool rds_is_synced(void);
uint8_t rds_get_fifo(void);
const char *rds_get_ps(void);
const char *rds_get_rt(void);
uint16_t rds_get_pi(void);
uint8_t rds_get_pty(void);

/* 内容变化计数：只有 PS/RT/PI/PTY 真正变化时才增加，供 UI 判断是否重绘 */
uint32_t rds_get_generation(void);

#ifdef __cplusplus
}
#endif
