#include "game.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "u8g2.h"

#include "encoder.h"
#include "oled_display.h"
#include "survivor.h"
#include "calc.h"
#include "cw.h"

/* ============================ 公共 ============================ */

typedef enum {
    GAME_TO_MENU = 0,
    GAME_EXIT,
} game_result_t;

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

static void game_seed(void)
{
    s_rand ^= (uint32_t)xTaskGetTickCount() * 2654435761u;
    if (s_rand == 0) {
        s_rand = 0x12345678u;
    }
}

/* ============================ 贪吃蛇 ============================ */

#define SNAKE_COLS      24
#define SNAKE_ROWS      11
#define CELL_PX         5
#define FIELD_X         4
#define FIELD_Y         9
#define SNAKE_MAX       (SNAKE_COLS * SNAKE_ROWS)

static uint8_t s_bx[SNAKE_MAX];
static uint8_t s_by[SNAKE_MAX];
static int s_len;
static int s_dir;           /* 0=上 1=右 2=下 3=左 */
static bool s_turn_used;
static uint8_t s_fx, s_fy;
static bool s_over;
static bool s_paused;
static TickType_t s_last_step;
static uint32_t s_step_ms;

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
    s_bx[0] = 6; s_by[0] = 5;
    s_bx[1] = 5; s_by[1] = 5;
    s_bx[2] = 4; s_by[2] = 5;
    s_dir = 1;
    s_turn_used = false;
    s_over = false;
    s_paused = false;
    s_step_ms = 170;
    game_seed();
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
        return;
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

static void snake_draw_cell(u8g2_t *u, int x, int y)
{
    u8g2_DrawBox(u,
                 (u8g2_uint_t)(FIELD_X + x * CELL_PX),
                 (u8g2_uint_t)(FIELD_Y + y * CELL_PX),
                 4, 4);
}

static void snake_render(u8g2_t *u)
{
    char buf[24];

    u8g2_ClearBuffer(u);

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    snprintf(buf, sizeof(buf), "SNAKE  LEN %d", s_len);
    u8g2_DrawStr(u, 0, 6, buf);

    u8g2_DrawFrame(u, FIELD_X - 1, FIELD_Y - 1,
                   SNAKE_COLS * CELL_PX + 2, SNAKE_ROWS * CELL_PX + 1);

    u8g2_DrawBox(u,
                 (u8g2_uint_t)(FIELD_X + s_fx * CELL_PX + 1),
                 (u8g2_uint_t)(FIELD_Y + s_fy * CELL_PX + 1),
                 3, 3);

    for (int i = 0; i < s_len; i++) {
        snake_draw_cell(u, s_bx[i], s_by[i]);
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

static game_result_t snake_run(void)
{
    int32_t last = encoder_get_count();
    snake_init();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t cnt = encoder_get_count();
        const int32_t delta = cnt - last;
        last = cnt;

        if (ev & ENCODER_EVENT_SW_HOLD5) {
            return GAME_EXIT;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            return GAME_TO_MENU;
        }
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

        u8g2_t *u = oled_get_u8g2();
        if (u != NULL) {
            snake_render(u);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* ============================ 俄罗斯方块 ============================ */

#define T_COLS      10
#define T_ROWS      20
#define T_CELL      3
#define T_X         2
#define T_Y         2

typedef struct {
    int8_t x[4];
    int8_t y[4];
} piece_t;

static const piece_t s_pieces[7] = {
    { { 0, 1, 2, 3 }, { 1, 1, 1, 1 } },   /* I */
    { { 1, 2, 1, 2 }, { 0, 0, 1, 1 } },   /* O */
    { { 1, 0, 1, 2 }, { 0, 1, 1, 1 } },   /* T */
    { { 1, 2, 0, 1 }, { 0, 0, 1, 1 } },   /* S */
    { { 0, 1, 1, 2 }, { 0, 0, 1, 1 } },   /* Z */
    { { 0, 0, 1, 2 }, { 0, 1, 1, 1 } },   /* J */
    { { 2, 0, 1, 2 }, { 0, 1, 1, 1 } },   /* L */
};

static uint8_t s_board[T_ROWS][T_COLS];
static int s_piece;
static int s_next_piece;
static int s_rot;
static int s_px, s_py;
static int s_score;
static int s_lines;
static bool s_t_over;
static TickType_t s_last_drop;
static uint32_t s_drop_ms;

static void piece_cells(int piece, int rot, int *cx, int *cy)
{
    for (int i = 0; i < 4; i++) {
        int x = s_pieces[piece].x[i];
        int y = s_pieces[piece].y[i];
        for (int r = 0; r < rot; r++) {
            const int nx = 3 - y;
            const int ny = x;
            x = nx;
            y = ny;
        }
        cx[i] = x;
        cy[i] = y;
    }
}

static bool tetris_fits(int piece, int rot, int px, int py)
{
    int cx[4], cy[4];
    piece_cells(piece, rot, cx, cy);

    for (int i = 0; i < 4; i++) {
        const int x = px + cx[i];
        const int y = py + cy[i];
        if (x < 0 || x >= T_COLS || y >= T_ROWS) {
            return false;
        }
        if (y >= 0 && s_board[y][x]) {
            return false;
        }
    }
    return true;
}

static void tetris_spawn(void)
{
    s_piece = s_next_piece;
    s_next_piece = (int)(game_rand() % 7);
    s_rot = 0;
    s_px = 3;
    s_py = 0;

    if (!tetris_fits(s_piece, s_rot, s_px, s_py)) {
        s_t_over = true;
    }
}

static void tetris_init(void)
{
    for (int y = 0; y < T_ROWS; y++) {
        for (int x = 0; x < T_COLS; x++) {
            s_board[y][x] = 0;
        }
    }
    s_score = 0;
    s_lines = 0;
    s_t_over = false;
    s_next_piece = (int)(game_rand() % 7);
    s_drop_ms = 500;
    game_seed();
    s_last_drop = xTaskGetTickCount();
    tetris_spawn();
}

static void tetris_lock(void)
{
    int cx[4], cy[4];
    piece_cells(s_piece, s_rot, cx, cy);

    for (int i = 0; i < 4; i++) {
        const int x = s_px + cx[i];
        const int y = s_py + cy[i];
        if (y >= 0 && y < T_ROWS && x >= 0 && x < T_COLS) {
            s_board[y][x] = 1;
        }
    }

    int cleared = 0;
    for (int y = T_ROWS - 1; y >= 0; y--) {
        bool full = true;
        for (int x = 0; x < T_COLS; x++) {
            if (!s_board[y][x]) {
                full = false;
                break;
            }
        }
        if (full) {
            for (int yy = y; yy > 0; yy--) {
                for (int x = 0; x < T_COLS; x++) {
                    s_board[yy][x] = s_board[yy - 1][x];
                }
            }
            for (int x = 0; x < T_COLS; x++) {
                s_board[0][x] = 0;
            }
            cleared++;
            y++;    /* 同一行再检查一次 */
        }
    }

    if (cleared > 0) {
        s_lines += cleared;
        s_score += cleared == 1 ? 100 :
                   cleared == 2 ? 300 :
                   cleared == 3 ? 500 : 800;
        const int level = 1 + s_lines / 10;
        s_drop_ms = (level >= 10) ? 100u : (uint32_t)(500 - (level - 1) * 40);
    }

    tetris_spawn();
}

static void tetris_step(void)
{
    if (s_t_over) {
        return;
    }
    if (tetris_fits(s_piece, s_rot, s_px, s_py + 1)) {
        s_py++;
    } else {
        tetris_lock();
    }
}

static void tetris_move(int d)
{
    if (s_t_over) {
        return;
    }
    if (tetris_fits(s_piece, s_rot, s_px + d, s_py)) {
        s_px += d;
    }
}

static void tetris_rotate(void)
{
    if (s_t_over || s_piece == 1) {     /* O 不旋转 */
        return;
    }
    const int nr = (s_rot + 1) & 3;
    static const int kicks[] = { 0, -1, 1, -2, 2 };
    for (size_t i = 0; i < sizeof(kicks) / sizeof(kicks[0]); i++) {
        if (tetris_fits(s_piece, nr, s_px + kicks[i], s_py)) {
            s_rot = nr;
            s_px += kicks[i];
            return;
        }
    }
}

static void tetris_hard_drop(void)
{
    if (s_t_over) {
        return;
    }
    while (tetris_fits(s_piece, s_rot, s_px, s_py + 1)) {
        s_py++;
    }
    tetris_lock();
    s_last_drop = xTaskGetTickCount();
}

static void tetris_draw_block(u8g2_t *u, int x, int y)
{
    u8g2_DrawBox(u,
                 (u8g2_uint_t)(T_X + x * T_CELL),
                 (u8g2_uint_t)(T_Y + y * T_CELL),
                 T_CELL, T_CELL);
}

static void tetris_render(u8g2_t *u)
{
    char buf[20];

    u8g2_ClearBuffer(u);

    /* 主场地 */
    u8g2_DrawFrame(u, T_X - 1, T_Y - 1,
                   T_COLS * T_CELL + 2, T_ROWS * T_CELL + 2);

    for (int y = 0; y < T_ROWS; y++) {
        for (int x = 0; x < T_COLS; x++) {
            if (s_board[y][x]) {
                tetris_draw_block(u, x, y);
            }
        }
    }

    if (!s_t_over) {
        int cx[4], cy[4];
        piece_cells(s_piece, s_rot, cx, cy);
        for (int i = 0; i < 4; i++) {
            tetris_draw_block(u, s_px + cx[i], s_py + cy[i]);
        }
    }

    /* 右侧信息 */
    u8g2_SetFont(u, u8g2_font_4x6_tf);
    u8g2_DrawStr(u, 38, 8, "NEXT");
    u8g2_DrawFrame(u, 38, 12, 22, 22);

    int cx[4], cy[4];
    piece_cells(s_next_piece, 0, cx, cy);
    for (int i = 0; i < 4; i++) {
        u8g2_DrawBox(u,
                     (u8g2_uint_t)(41 + cx[i] * 4),
                     (u8g2_uint_t)(15 + cy[i] * 4),
                     4, 4);
    }

    snprintf(buf, sizeof(buf), "S:%d", s_score);
    u8g2_DrawStr(u, 38, 42, buf);
    snprintf(buf, sizeof(buf), "L:%d", s_lines);
    u8g2_DrawStr(u, 38, 50, buf);
    snprintf(buf, sizeof(buf), "LV:%d", 1 + s_lines / 10);
    u8g2_DrawStr(u, 38, 58, buf);

    if (s_t_over) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 36, 20, 90, 26);
        u8g2_SetDrawColor(u, 1);
        u8g2_SetFont(u, u8g2_font_4x6_tf);
        u8g2_DrawStr(u, 40, 30, "GAME OVER");
        u8g2_DrawStr(u, 40, 40, "S:RETRY L:MENU");
    }

    oled_refresh();
}

static game_result_t tetris_run(void)
{
    int32_t last = encoder_get_count();
    tetris_init();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t cnt = encoder_get_count();
        const int32_t delta = cnt - last;
        last = cnt;

        if (ev & ENCODER_EVENT_SW_HOLD5) {
            return GAME_EXIT;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            if (s_t_over) {
                return GAME_TO_MENU;
            }
            tetris_hard_drop();
        } else {
            if (ev & ENCODER_EVENT_SW_SHORT) {
                if (s_t_over) {
                    tetris_init();
                } else {
                    tetris_rotate();
                }
            }
            if (delta != 0) {
                tetris_move(delta > 0 ? 1 : -1);
            }
            if (!s_t_over &&
                (xTaskGetTickCount() - s_last_drop) >= pdMS_TO_TICKS(s_drop_ms)) {
                s_last_drop = xTaskGetTickCount();
                tetris_step();
            }
        }

        u8g2_t *u = oled_get_u8g2();
        if (u != NULL) {
            tetris_render(u);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* ============================ 菜单 ============================ */

#define MENU_COUNT 6

static const char *const s_menu_items[MENU_COUNT] = {
    "Snake",
    "Tetris",
    "Survivor",
    "Calc",
    "CW Keyer",
    "Exit",
};

static void menu_render(u8g2_t *u, int sel)
{
    u8g2_ClearBuffer(u);
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    u8g2_DrawStr(u, 0, 9, "GAMES & TOOLS");
    u8g2_DrawHLine(u, 0, 12, 128);

    /* 两列 × 3 行，6 项全部放得下 */
    for (int i = 0; i < MENU_COUNT; i++) {
        const int col = i / 3;
        const int row = i % 3;
        const uint8_t x = (uint8_t)(col ? 66 : 2);
        const uint8_t y = (uint8_t)(26 + row * 12);

        if (i == sel) {
            u8g2_DrawStr(u, x, y, ">");
        }
        u8g2_DrawStr(u, (u8g2_uint_t)(x + 8), y, s_menu_items[i]);
    }

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    u8g2_DrawStr(u, 0, 63, "ROTATE  SHORT:OK  5s:EXIT");
    oled_refresh();
}

/* 返回 0..MENU_COUNT-1，-1 表示退出到收音机 */
static int menu_run(void)
{
    int sel = 0;
    int32_t last = encoder_get_count();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t cnt = encoder_get_count();
        const int32_t delta = cnt - last;
        last = cnt;

        if (ev & ENCODER_EVENT_SW_HOLD5) {
            return -1;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            return -1;
        }
        if (delta > 0) {
            sel = (sel + 1) % MENU_COUNT;
        } else if (delta < 0) {
            sel = (sel + MENU_COUNT - 1) % MENU_COUNT;
        }
        if (ev & ENCODER_EVENT_SW_SHORT) {
            return sel;
        }

        u8g2_t *u = oled_get_u8g2();
        if (u != NULL) {
            menu_render(u, sel);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void game_run(void)
{
    while (1) {
        const int sel = menu_run();
        if (sel < 0 || sel == MENU_COUNT - 1) {
            return;
        }

        bool exit = false;
        switch (sel) {
        case 0:  exit = (snake_run() == GAME_EXIT);  break;
        case 1:  exit = (tetris_run() == GAME_EXIT); break;
        case 2:  exit = survivor_run();              break;
        case 3:  exit = calc_run();                  break;
        case 4:  exit = cw_run();                    break;
        default: break;
        }

        if (exit) {
            return;
        }
    }
}
