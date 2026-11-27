#include "game.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "u8g2.h"

#include "encoder.h"
#include "oled_display.h"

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

        if (ev & ENCODER_EVENT_SW_HOLD10) {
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

        if (ev & ENCODER_EVENT_SW_HOLD10) {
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

/* ============================ 太空入侵者 ============================ */

#define INV_ROWS        3
#define INV_MAX_COLS    5
#define INV_CELL_W      12
#define INV_CELL_H      9
#define INV_ALIEN_W     7
#define INV_ALIEN_H     5
#define INV_START_Y     14
#define INV_PLAYER_Y    58
#define INV_PLAYER_W    7
#define INV_MAX_AB      3

#define SHIELD_N        3
#define SHIELD_W        10
#define SHIELD_H        6
#define SHIELD_Y        46

static bool s_alive[INV_ROWS][INV_MAX_COLS];
static int s_cols;
static int s_ax, s_ay, s_adir;
static int s_px2;
static int s_lives;
static int s_score2;
static int s_wave;
static bool s_i_over;
static bool s_pbullet;
static int s_pbx, s_pby;
static bool s_abullet[INV_MAX_AB];
static int s_abx[INV_MAX_AB], s_aby[INV_MAX_AB];
static TickType_t s_last_alien, s_last_shot, s_last_tick;
static TickType_t s_invuln_until;
static TickType_t s_wave_clear_until;
static uint32_t s_alien_ms, s_shoot_ms;
static bool s_frame;
static uint16_t s_shield[SHIELD_N][SHIELD_H];
static const int s_shield_x[SHIELD_N] = { 14, 55, 96 };
static bool s_ufo_active;
static int s_ufo_x, s_ufo_dir;
static TickType_t s_ufo_next, s_ufo_last;

static int invaders_alive_count(void)
{
    int n = 0;
    for (int r = 0; r < INV_ROWS; r++) {
        for (int c = 0; c < INV_MAX_COLS; c++) {
            if (s_alive[r][c]) {
                n++;
            }
        }
    }
    return n;
}

static int invaders_bottom_alive(int c)
{
    for (int r = INV_ROWS - 1; r >= 0; r--) {
        if (s_alive[r][c]) {
            return r;
        }
    }
    return -1;
}

static int invaders_alien_x(int c)
{
    return s_ax + c * INV_CELL_W;
}

static int invaders_alien_y(int r)
{
    return s_ay + r * INV_CELL_H;
}

static void invaders_reset_shields(void)
{
    for (int s = 0; s < SHIELD_N; s++) {
        for (int r = 0; r < SHIELD_H; r++) {
            s_shield[s][r] = 0x03FFu;   /* 10 位全 1 */
        }
    }
}

static void invaders_update_speed(void)
{
    const int killed = INV_ROWS * s_cols - invaders_alive_count();

    int a = 350 - killed * 15 - (s_wave - 1) * 40;
    if (a < 120) {
        a = 120;
    }
    s_alien_ms = (uint32_t)a;

    int sh = 900 - (s_wave - 1) * 80 - killed * 5;
    if (sh < 300) {
        sh = 300;
    }
    s_shoot_ms = (uint32_t)sh;
}

static void invaders_start_wave(void)
{
    s_cols = (s_wave >= 3) ? 5 : 4;

    for (int r = 0; r < INV_ROWS; r++) {
        for (int c = 0; c < INV_MAX_COLS; c++) {
            s_alive[r][c] = (c < s_cols);
        }
    }

    const int group_w = (s_cols - 1) * INV_CELL_W + INV_ALIEN_W;
    s_ax = (128 - group_w) / 2;

    int dy = (s_wave - 1) * 2;
    if (dy > 8) {
        dy = 8;
    }
    s_ay = INV_START_Y + dy;
    s_adir = 1;
    s_frame = false;

    s_pbullet = false;
    for (int i = 0; i < INV_MAX_AB; i++) {
        s_abullet[i] = false;
    }

    s_i_over = false;
    s_wave_clear_until = 0;
    invaders_reset_shields();
    invaders_update_speed();

    const TickType_t now = xTaskGetTickCount();
    s_last_alien = now;
    s_last_shot = now;
    s_last_tick = now;
    s_invuln_until = 0;

    s_ufo_active = false;
    s_ufo_next = now + pdMS_TO_TICKS(20000) + pdMS_TO_TICKS(game_rand() % 10000);
}

static void invaders_init(void)
{
    s_wave = 1;
    s_score2 = 0;
    s_lives = 3;
    game_seed();
    invaders_start_wave();
}

/* 子弹打到护盾：命中返回 true，并擦掉 2x2 像素 */
static bool invaders_shield_hit(int x, int y)
{
    if (y < SHIELD_Y || y >= SHIELD_Y + SHIELD_H) {
        return false;
    }

    for (int s = 0; s < SHIELD_N; s++) {
        const int sx = s_shield_x[s];
        if (x < sx || x >= sx + SHIELD_W) {
            continue;
        }

        const int row = y - SHIELD_Y;
        const int col = x - sx;
        if ((s_shield[s][row] & (1u << col)) == 0) {
            return false;   /* 从已打穿的孔里穿过去 */
        }

        for (int dy = 0; dy < 2; dy++) {
            for (int dx = 0; dx < 2; dx++) {
                const int rr = row + dy;
                const int cc = col + dx;
                if (rr < SHIELD_H && cc < SHIELD_W) {
                    s_shield[s][rr] &= (uint16_t)~(1u << cc);
                }
            }
        }
        return true;
    }
    return false;
}

static bool invaders_player_hit(int x, int y)
{
    return x >= s_px2 && x <= s_px2 + INV_PLAYER_W - 1 && y >= INV_PLAYER_Y;
}

static void invaders_fire(void)
{
    if (!s_pbullet && !s_i_over && s_wave_clear_until == 0) {
        s_pbullet = true;
        s_pbx = s_px2 + 3;
        s_pby = INV_PLAYER_Y - 3;
    }
}

static void invaders_tick(void)
{
    const TickType_t now = xTaskGetTickCount();

    if (s_i_over || s_wave_clear_until != 0) {
        return;
    }

    /* ---------- 外星人整体移动 ---------- */
    if ((now - s_last_alien) >= pdMS_TO_TICKS(s_alien_ms)) {
        s_last_alien = now;
        s_frame = !s_frame;

        s_ax += s_adir * 2;
        const int group_w = (s_cols - 1) * INV_CELL_W + INV_ALIEN_W;
        if (s_ax < 2 || s_ax + group_w > 126) {
            s_adir = -s_adir;
            s_ay += 4;
        }

        invaders_update_speed();

        if (s_ay + (INV_ROWS - 1) * INV_CELL_H + INV_ALIEN_H >= 54) {
            s_i_over = true;
            return;
        }
    }

    /* ---------- 外星人射击：只允许每列最下面那只 ---------- */
    const int max_ab = (s_wave >= 3) ? 3 : 2;
    if ((now - s_last_shot) >= pdMS_TO_TICKS(s_shoot_ms)) {
        s_last_shot = now;

        int active = 0;
        for (int i = 0; i < INV_MAX_AB; i++) {
            if (s_abullet[i]) {
                active++;
            }
        }

        if (active < max_ab) {
            int cols[INV_MAX_COLS];
            int n = 0;
            for (int c = 0; c < s_cols; c++) {
                if (invaders_bottom_alive(c) >= 0) {
                    cols[n++] = c;
                }
            }
            if (n > 0) {
                const int c = cols[game_rand() % n];
                const int r = invaders_bottom_alive(c);
                for (int i = 0; i < INV_MAX_AB; i++) {
                    if (!s_abullet[i]) {
                        s_abullet[i] = true;
                        s_abx[i] = invaders_alien_x(c) + 3;
                        s_aby[i] = invaders_alien_y(r) + INV_ALIEN_H;
                        break;
                    }
                }
            }
        }
    }

    /* ---------- 玩家子弹 ---------- */
    if (s_pbullet) {
        s_pby -= 4;

        if (s_pby < 6) {
            s_pbullet = false;
        } else if (invaders_shield_hit(s_pbx, s_pby)) {
            s_pbullet = false;
        } else if (s_ufo_active &&
                   s_pbx >= s_ufo_x && s_pbx <= s_ufo_x + 10 &&
                   s_pby >= 8 && s_pby <= 12) {
            s_ufo_active = false;
            s_score2 += 100;
            s_pbullet = false;
        } else {
            for (int r = 0; r < INV_ROWS && s_pbullet; r++) {
                for (int c = 0; c < s_cols; c++) {
                    if (!s_alive[r][c]) {
                        continue;
                    }
                    const int ax = invaders_alien_x(c);
                    const int ay = invaders_alien_y(r);
                    if (s_pbx >= ax && s_pbx <= ax + INV_ALIEN_W - 1 &&
                        s_pby >= ay && s_pby <= ay + INV_ALIEN_H - 1) {
                        s_alive[r][c] = false;
                        s_pbullet = false;
                        s_score2 += (r == 0) ? 30 : (r == 1) ? 20 : 10;
                        invaders_update_speed();

                        if (invaders_alive_count() == 0) {
                            s_score2 += 100 * s_wave;
                            s_wave_clear_until = now + pdMS_TO_TICKS(1000);
                        }
                        break;
                    }
                }
            }
        }
    }

    /* ---------- 外星人子弹 ---------- */
    for (int i = 0; i < INV_MAX_AB; i++) {
        if (!s_abullet[i]) {
            continue;
        }

        s_aby[i] += 3;

        if (s_aby[i] > 63) {
            s_abullet[i] = false;
            continue;
        }
        if (invaders_shield_hit(s_abx[i], s_aby[i])) {
            s_abullet[i] = false;
            continue;
        }
        if (s_invuln_until == 0 && invaders_player_hit(s_abx[i], s_aby[i])) {
            s_abullet[i] = false;
            s_lives--;

            for (int j = 0; j < INV_MAX_AB; j++) {
                s_abullet[j] = false;
            }

            if (s_lives <= 0) {
                s_i_over = true;
            } else {
                s_invuln_until = now + pdMS_TO_TICKS(1500);
            }
        }
    }

    /* ---------- UFO ---------- */
    if (s_ufo_active) {
        if ((now - s_ufo_last) >= pdMS_TO_TICKS(100)) {
            s_ufo_last = now;
            s_ufo_x += s_ufo_dir * 2;
            if (s_ufo_x < -12 || s_ufo_x > 128) {
                s_ufo_active = false;
            }
        }
    } else if (now >= s_ufo_next) {
        s_ufo_active = true;
        if (game_rand() & 1) {
            s_ufo_x = -12;
            s_ufo_dir = 1;
        } else {
            s_ufo_x = 128;
            s_ufo_dir = -1;
        }
        s_ufo_last = now;
        s_ufo_next = now + pdMS_TO_TICKS(20000) + pdMS_TO_TICKS(game_rand() % 10000);
    }

    if (s_invuln_until != 0 && now >= s_invuln_until) {
        s_invuln_until = 0;
    }
}

/* ============================ 太空入侵者绘制 ============================ */

static void invaders_draw_alien(u8g2_t *u, int x, int y)
{
    u8g2_DrawBox(u, (u8g2_uint_t)x, (u8g2_uint_t)y, INV_ALIEN_W, 3);

    u8g2_SetDrawColor(u, 0);
    u8g2_DrawPixel(u, (u8g2_uint_t)(x + 1), (u8g2_uint_t)(y + 1));
    u8g2_DrawPixel(u, (u8g2_uint_t)(x + 5), (u8g2_uint_t)(y + 1));
    u8g2_SetDrawColor(u, 1);

    if (s_frame) {
        u8g2_DrawBox(u, (u8g2_uint_t)x, (u8g2_uint_t)(y + 3), 2, 2);
        u8g2_DrawBox(u, (u8g2_uint_t)(x + 5), (u8g2_uint_t)(y + 3), 2, 2);
    } else {
        u8g2_DrawBox(u, (u8g2_uint_t)(x + 1), (u8g2_uint_t)(y + 3), 2, 2);
        u8g2_DrawBox(u, (u8g2_uint_t)(x + 4), (u8g2_uint_t)(y + 3), 2, 2);
    }
}

static void invaders_draw_player(u8g2_t *u)
{
    const TickType_t now = xTaskGetTickCount();

    /* 受击后 1.5 秒无敌闪烁 */
    if (s_invuln_until != 0 && ((now / pdMS_TO_TICKS(120)) & 1)) {
        return;
    }

    u8g2_DrawBox(u, (u8g2_uint_t)(s_px2 + 2), INV_PLAYER_Y, 3, 2);
    u8g2_DrawBox(u, (u8g2_uint_t)s_px2, INV_PLAYER_Y + 2, 7, 2);
}

static void invaders_render(u8g2_t *u)
{
    char buf[28];

    u8g2_ClearBuffer(u);

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    snprintf(buf, sizeof(buf), "S:%d L:%d W:%d", s_score2, s_lives, s_wave);
    u8g2_DrawStr(u, 0, 6, buf);

    /* 外星人 */
    for (int r = 0; r < INV_ROWS; r++) {
        for (int c = 0; c < s_cols; c++) {
            if (s_alive[r][c]) {
                invaders_draw_alien(u, invaders_alien_x(c), invaders_alien_y(r));
            }
        }
    }

    /* UFO */
    if (s_ufo_active) {
        u8g2_DrawBox(u, (u8g2_uint_t)(s_ufo_x + 2), 8, 7, 2);
        u8g2_DrawBox(u, (u8g2_uint_t)s_ufo_x, 10, 11, 2);
        u8g2_DrawBox(u, (u8g2_uint_t)(s_ufo_x + 4), 12, 3, 1);
    }

    /* 护盾 */
    for (int s = 0; s < SHIELD_N; s++) {
        for (int r = 0; r < SHIELD_H; r++) {
            const uint16_t row = s_shield[s][r];
            for (int c = 0; c < SHIELD_W; c++) {
                if (row & (1u << c)) {
                    u8g2_DrawPixel(u, (u8g2_uint_t)(s_shield_x[s] + c),
                                   (u8g2_uint_t)(SHIELD_Y + r));
                }
            }
        }
    }

    /* 玩家与子弹 */
    invaders_draw_player(u);

    if (s_pbullet) {
        u8g2_DrawBox(u, (u8g2_uint_t)s_pbx, (u8g2_uint_t)s_pby, 1, 3);
    }
    for (int i = 0; i < INV_MAX_AB; i++) {
        if (s_abullet[i]) {
            u8g2_DrawBox(u, (u8g2_uint_t)s_abx[i], (u8g2_uint_t)s_aby[i], 1, 3);
        }
    }

    /* 波次清屏 */
    if (s_wave_clear_until != 0) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 14, 22, 100, 22);
        u8g2_SetDrawColor(u, 1);
        u8g2_SetFont(u, u8g2_font_6x10_tf);
        snprintf(buf, sizeof(buf), "WAVE %d CLEAR", s_wave);
        u8g2_DrawStr(u, 24, 34, buf);
        u8g2_SetFont(u, u8g2_font_4x6_tf);
        snprintf(buf, sizeof(buf), "BONUS +%d", 100 * s_wave);
        u8g2_DrawStr(u, 44, 43, buf);
    }

    /* 游戏结束 */
    if (s_i_over) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 18, 22, 92, 28);
        u8g2_SetDrawColor(u, 1);
        u8g2_SetFont(u, u8g2_font_6x10_tf);
        u8g2_DrawStr(u, 32, 32, "GAME OVER");
        u8g2_SetFont(u, u8g2_font_4x6_tf);
        u8g2_DrawStr(u, 24, 44, "SHORT: RETRY");
        u8g2_DrawStr(u, 28, 52, "LONG: MENU");
    }

    oled_refresh();
}

static game_result_t invaders_run(void)
{
    int32_t last = encoder_get_count();
    invaders_init();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t cnt = encoder_get_count();
        const int32_t delta = cnt - last;
        last = cnt;

        if (ev & ENCODER_EVENT_SW_HOLD10) {
            return GAME_EXIT;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            return GAME_TO_MENU;
        }
        if (ev & ENCODER_EVENT_SW_SHORT) {
            if (s_i_over) {
                invaders_init();
            } else {
                invaders_fire();
            }
        }

        if (!s_i_over && s_wave_clear_until == 0 && delta != 0) {
            s_px2 += delta > 0 ? 4 : -4;
            if (s_px2 < 0) {
                s_px2 = 0;
            } else if (s_px2 > 121) {
                s_px2 = 121;
            }
        }

        const TickType_t now = xTaskGetTickCount();

        if (s_wave_clear_until != 0) {
            if (now >= s_wave_clear_until) {
                s_wave++;
                invaders_start_wave();
            }
        } else if (!s_i_over) {
            if ((now - s_last_tick) >= pdMS_TO_TICKS(30)) {
                s_last_tick = now;
                invaders_tick();
            }
        }

        u8g2_t *u = oled_get_u8g2();
        if (u != NULL) {
            invaders_render(u);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ============================ 菜单 ============================ */

#define MENU_COUNT 4

static const char *const s_menu_items[MENU_COUNT] = {
    "Snake",
    "Tetris",
    "Invaders",
    "Exit",
};

static void menu_render(u8g2_t *u, int sel)
{
    u8g2_ClearBuffer(u);
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    u8g2_DrawStr(u, 0, 9, "GAMES");
    u8g2_DrawHLine(u, 0, 12, 128);

    for (int i = 0; i < MENU_COUNT; i++) {
        const uint8_t y = (uint8_t)(24 + i * 10);
        if (i == sel) {
            u8g2_DrawStr(u, 2, y, ">");
        }
        u8g2_DrawStr(u, 14, y, s_menu_items[i]);
    }

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    u8g2_DrawStr(u, 0, 63, "ROTATE  SHORT:OK  10s:EXIT");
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

        if (ev & ENCODER_EVENT_SW_HOLD10) {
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

        game_result_t result;
        switch (sel) {
        case 0:  result = snake_run();    break;
        case 1:  result = tetris_run();   break;
        default: result = invaders_run(); break;
        }

        if (result == GAME_EXIT) {
            return;
        }
    }
}
