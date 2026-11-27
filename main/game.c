#include "game.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "u8g2.h"

#include "encoder.h"
#include "oled_display.h"

/* ============================ 贪吃蛇参数 ============================ */
#define SNAKE_COLS      24
#define SNAKE_ROWS      11
#define CELL_PX         5
#define FIELD_X         4
#define FIELD_Y         9
#define SNAKE_MAX       (SNAKE_COLS * SNAKE_ROWS)

typedef enum {
    ST_MENU = 0,
    ST_SNAKE,
} game_state_t;

/* ============================ 贪吃蛇状态 ============================ */
static uint8_t s_bx[SNAKE_MAX];
static uint8_t s_by[SNAKE_MAX];
static int s_len;
static int s_dir;           /* 0=上 1=右 2=下 3=左 */
static bool s_turn_used;    /* 每个移动周期只允许转一次，防 180° 反向 */
static uint8_t s_fx, s_fy;
static bool s_over;
static bool s_paused;
static TickType_t s_last_step;
static uint32_t s_step_ms;

/* 简单 xorshift，避免依赖 esp_random */
static uint32_t s_rand = 0x12345678u;

static uint32_t game_rand(void)
{
    s_rand ^= s_rand << 13;
    s_rand ^= s_rand >> 17;
    s_rand ^= s_rand << 5;
    if (s_rand == 0) {
        s_rand = 0x12345678u;
    }
    return s_rand;
}

static bool snake_cell_used(int x, int y)
{
    for (int i = 0; i < s_len; i++) {
        if (s_bx[i] == x && s_by[i] == y) {
            return true;
        }
    }
    return false;
}

static void snake_spawn_food(void)
{
    if (s_len >= SNAKE_MAX) {
        s_over = true;
        return;
    }
    for (;;) {
        const int x = (int)(game_rand() % SNAKE_COLS);
        const int y = (int)(game_rand() % SNAKE_ROWS);
        if (!snake_cell_used(x, y)) {
            s_fx = (uint8_t)x;
            s_fy = (uint8_t)y;
            return;
        }
    }
}

static void snake_init(void)
{
    s_len = 3;
    s_bx[0] = 6; s_by[0] = 5;   /* 头 */
    s_bx[1] = 5; s_by[1] = 5;
    s_bx[2] = 4; s_by[2] = 5;   /* 尾 */
    s_dir = 1;                  /* 向右 */
    s_turn_used = false;
    s_over = false;
    s_paused = false;
    s_step_ms = 170;
    s_rand ^= (uint32_t)xTaskGetTickCount() * 2654435761u;
    s_last_step = xTaskGetTickCount();
    snake_spawn_food();
}

static void snake_turn(int d)
{
    if (s_over || s_paused || s_turn_used) {
        return;
    }
    const int nd = (s_dir + (d > 0 ? 1 : 3)) & 3;
    if (((nd + 2) & 3) == s_dir) {
        return;     /* 不能直接反向 */
    }
    s_dir = nd;
    s_turn_used = true;
}

static void snake_step(void)
{
    static const int8_t dx[4] = { 0, 1, 0, -1 };
    static const int8_t dy[4] = { -1, 0, 1, 0 };

    if (s_over || s_paused) {
        return;
    }

    const int nx = (int)s_bx[0] + dx[s_dir];
    const int ny = (int)s_by[0] + dy[s_dir];

    if (nx < 0 || nx >= SNAKE_COLS || ny < 0 || ny >= SNAKE_ROWS) {
        s_over = true;
        return;
    }

    const bool grow = (nx == s_fx && ny == s_fy);
    const int check_len = grow ? s_len : s_len - 1;

    for (int i = 0; i < check_len; i++) {
        if (s_bx[i] == nx && s_by[i] == ny) {
            s_over = true;
            return;
        }
    }

    if (grow && s_len >= SNAKE_MAX) {
        s_over = true;
        return;
    }

    const int move_to = grow ? s_len : s_len - 1;
    for (int i = move_to; i > 0; i--) {
        s_bx[i] = s_bx[i - 1];
        s_by[i] = s_by[i - 1];
    }
    s_bx[0] = (uint8_t)nx;
    s_by[0] = (uint8_t)ny;

    if (grow) {
        s_len++;
        if (s_step_ms > 80) {
            s_step_ms -= 2;
        }
        snake_spawn_food();
    }

    s_turn_used = false;
}

/* ============================ 绘制 ============================ */

static void draw_cell(u8g2_t *u, int x, int y)
{
    u8g2_DrawBox(u,
                 (u8g2_uint_t)(FIELD_X + x * CELL_PX),
                 (u8g2_uint_t)(FIELD_Y + y * CELL_PX),
                 4, 4);
}

static void render_menu(u8g2_t *u, int sel)
{
    static const char *items[] = { "Snake", "Exit" };

    u8g2_ClearBuffer(u);
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    u8g2_DrawStr(u, 0, 9, "GAMES");
    u8g2_DrawHLine(u, 0, 12, 128);

    for (int i = 0; i < 2; i++) {
        const uint8_t y = (uint8_t)(30 + i * 14);
        if (i == sel) {
            u8g2_DrawStr(u, 2, y, ">");
        }
        u8g2_DrawStr(u, 14, y, items[i]);
    }

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    u8g2_DrawStr(u, 0, 62, "ROTATE  SHORT:OK  LONG:EXIT");
    oled_refresh();
}

static void render_snake(u8g2_t *u)
{
    char buf[24];

    u8g2_ClearBuffer(u);

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    snprintf(buf, sizeof(buf), "SNAKE  LEN %d", s_len);
    u8g2_DrawStr(u, 0, 6, buf);

    u8g2_DrawFrame(u, FIELD_X - 1, FIELD_Y - 1,
                   SNAKE_COLS * CELL_PX + 2, SNAKE_ROWS * CELL_PX + 1);

    /* 食物 */
    u8g2_DrawBox(u,
                 (u8g2_uint_t)(FIELD_X + s_fx * CELL_PX + 1),
                 (u8g2_uint_t)(FIELD_Y + s_fy * CELL_PX + 1),
                 3, 3);

    /* 蛇身 */
    for (int i = 0; i < s_len; i++) {
        draw_cell(u, s_bx[i], s_by[i]);
    }

    if (s_over) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 8, 20, 112, 36);
        u8g2_SetDrawColor(u, 1);
        u8g2_SetFont(u, u8g2_font_6x10_tf);
        u8g2_DrawStr(u, 34, 30, "GAME OVER");
        u8g2_SetFont(u, u8g2_font_4x6_tf);
        u8g2_DrawStr(u, 22, 44, "SHORT: RETRY");
        u8g2_DrawStr(u, 28, 54, "LONG: MENU");
    } else if (s_paused) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 30, 26, 68, 14);
        u8g2_SetDrawColor(u, 1);
        u8g2_SetFont(u, u8g2_font_6x10_tf);
        u8g2_DrawStr(u, 42, 37, "PAUSED");
    }

    oled_refresh();
}

/* ============================ 主循环 ============================ */

void game_run(void)
{
    game_state_t st = ST_MENU;
    int sel = 0;
    int32_t last_count = encoder_get_count();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t count = encoder_get_count();
        const int32_t delta = count - last_count;
        last_count = count;

        /* 任意位置按住 10 秒：直接退出游戏，回到收音机 */
        if (ev & ENCODER_EVENT_SW_HOLD10) {
            return;
        }

        u8g2_t *u = oled_get_u8g2();
        if (u == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (st == ST_MENU) {
            if (delta != 0) {
                sel = (sel + 1) & 1;    /* 目前只有两项 */
            }
            if (ev & ENCODER_EVENT_SW_LONG) {
                return;
            }
            if (ev & ENCODER_EVENT_SW_SHORT) {
                if (sel == 0) {
                    snake_init();
                    st = ST_SNAKE;
                } else {
                    return;
                }
            }
            render_menu(u, sel);
        } else {
            if (ev & ENCODER_EVENT_SW_LONG) {
                st = ST_MENU;
            } else {
                if (ev & ENCODER_EVENT_SW_SHORT) {
                    if (s_over) {
                        snake_init();
                    } else {
                        s_paused = !s_paused;
                    }
                }

                if (delta > 0) {
                    snake_turn(1);
                } else if (delta < 0) {
                    snake_turn(-1);
                }

                if (!s_over && !s_paused &&
                    (xTaskGetTickCount() - s_last_step) >= pdMS_TO_TICKS(s_step_ms)) {
                    s_last_step = xTaskGetTickCount();
                    snake_step();
                }

                render_snake(u);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
