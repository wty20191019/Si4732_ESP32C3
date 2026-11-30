#include "cw.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "u8g2.h"

#include "board.h"
#include "encoder.h"
#include "oled_display.h"

static const char *TAG = "CW";

/* ============================ 参数 ============================ */

#define CW_WPM_MIN       5
#define CW_WPM_MAX       30
#define CW_PATTERN_MAX   8      /* 最长摩斯码（数字 5，标点最多 6） */
#define CW_TEXT_MAX      32
#define CW_SEG_MAX       16
#define CW_DEBOUNCE_SAMPLES 10    /* 2ms × 10 = 20ms 稳定判定 */
#define CW_SCAN_PERIOD_MS   2
#define CW_FRAME_US         30000 /* OLED 约 33 FPS */

#define CW_WF_TOP        28
#define CW_WF_H          12

typedef struct {
    bool pressed;
    int64_t us;
} cw_edge_t;

typedef struct {
    bool pressed;
    uint32_t duration_ms;
} cw_seg_t;

/* ============================ 摩斯表 ============================ */

typedef struct {
    const char *code;
    char ch;
} morse_entry_t;

static const morse_entry_t k_morse[] = {
    { ".-", 'A' },     { "-...", 'B' },   { "-.-.", 'C' },   { "-..", 'D' },
    { ".", 'E' },      { "..-.", 'F' },   { "--.", 'G' },    { "....", 'H' },
    { "..", 'I' },     { ".---", 'J' },   { "-.-", 'K' },    { ".-..", 'L' },
    { "--", 'M' },     { "-.", 'N' },     { "---", 'O' },    { ".--.", 'P' },
    { "--.-", 'Q' },   { ".-.", 'R' },    { "...", 'S' },    { "-", 'T' },
    { "..-", 'U' },    { "...-", 'V' },   { ".--", 'W' },    { "-..-", 'X' },
    { "-.--", 'Y' },   { "--..", 'Z' },

    { "-----", '0' },  { ".----", '1' },  { "..---", '2' },  { "...--", '3' },
    { "....-", '4' },  { ".....", '5' },  { "-....", '6' },  { "--...", '7' },
    { "---..", '8' },  { "----.", '9' },

    { ".-.-.-", '.' }, { "--..--", ',' }, { "..--..", '?' }, { "-..-.", '/' },
    { "-...-", '=' },  { "-....-", '-' }, { ".-.-.", '+' },  { "---...", ':' },
    { "-.-.-.", ';' }, { ".----.", '\'' }, { "-.-.--", '!' }, { "..--.-", '_' },
    { "-.--.", '(' },  { "-.--.-", ')' }, { ".-..-.", '"' }, { "...-..-", '$' },
    { ".--.-.", '@' },
};

/* ============================ 状态 ============================ */

static QueueHandle_t s_key_queue;
static TaskHandle_t s_scan_task;

static int s_wpm = 18;

static bool s_key_down;
static int64_t s_mark_start_us;
static int64_t s_last_event_us;
static uint32_t s_last_mark_ms;
static uint32_t s_last_gap_ms;

static char s_pattern[CW_PATTERN_MAX + 1];
static int s_pattern_len;

static char s_text[CW_TEXT_MAX + 1];
static int s_text_len;
static char s_last_char;
static bool s_last_space;
static bool s_exit_requested;

static cw_seg_t s_segs[CW_SEG_MAX];
static int s_seg_count;

/* ============================ 手键扫描 ============================ */

/* 独立 2ms 采样任务：
 * 双边沿中断在触点抖动时会读到跳变中的电平，容易把一次按下记成
 * 多次按下/松开；这里改成“连续 10 次采样一致才确认”，用稳定后的
 * 电平产生一次状态变化，时间戳仍在变化确认的那一刻取得。
 * 该任务只在 CW 模式运行，不影响主页编码器驱动。 */
static void cw_scan_task(void *arg)
{
    (void)arg;

    bool stable = (gpio_get_level(BOARD_ENC_SW_GPIO) == 0);
    bool candidate = stable;
    int same_count = 0;

    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        const bool raw = (gpio_get_level(BOARD_ENC_SW_GPIO) == 0);

        if (raw != candidate) {
            candidate = raw;
            same_count = 0;
        } else if (candidate != stable) {
            if (++same_count >= CW_DEBOUNCE_SAMPLES) {
                stable = candidate;
                same_count = 0;

                const cw_edge_t edge = {
                    .pressed = stable,
                    .us = esp_timer_get_time(),
                };
                if (s_key_queue != NULL) {
                    (void)xQueueSend(s_key_queue, &edge, 0);
                }
            }
        } else {
            same_count = 0;
        }

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CW_SCAN_PERIOD_MS));
    }
}

static esp_err_t cw_key_init(void)
{
    s_key_queue = xQueueCreate(32, sizeof(cw_edge_t));
    if (s_key_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const BaseType_t ret = xTaskCreate(cw_scan_task, "cw_key", 2048, NULL, 6,
                                       &s_scan_task);
    if (ret != pdPASS) {
        vQueueDelete(s_key_queue);
        s_key_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void cw_key_deinit(void)
{
    if (s_scan_task != NULL) {
        vTaskDelete(s_scan_task);
        s_scan_task = NULL;
    }

    if (s_key_queue != NULL) {
        vQueueDelete(s_key_queue);
        s_key_queue = NULL;
    }
}

/* ============================ 解码 ============================ */

static char morse_decode(const char *pattern)
{
    for (size_t i = 0; i < sizeof(k_morse) / sizeof(k_morse[0]); i++) {
        if (strcmp(pattern, k_morse[i].code) == 0) {
            return k_morse[i].ch;
        }
    }
    return '?';
}

static void cw_text_push(char c)
{
    if (s_text_len >= CW_TEXT_MAX) {
        memmove(s_text, s_text + 1, CW_TEXT_MAX - 1);
        s_text_len = CW_TEXT_MAX - 1;
    }
    s_text[s_text_len++] = c;
    s_text[s_text_len] = '\0';
    s_last_space = (c == ' ');
}

static void cw_finish_letter(void)
{
    if (s_pattern_len == 0) {
        return;
    }

    s_pattern[s_pattern_len] = '\0';
    const char c = morse_decode(s_pattern);
    s_last_char = c;
    cw_text_push(c);

    ESP_LOGI(TAG, "解出 %c：%s（mark %lums gap %lums unit %dms）",
             c, s_pattern, (unsigned long)s_last_mark_ms,
             (unsigned long)s_last_gap_ms, 1200 / s_wpm);

    /* 退出：拼出 E S C（. ... -.-.），忽略单词空格 */
    char last[3];
    int n = 0;
    for (int i = s_text_len - 1; i >= 0 && n < 3; i--) {
        if (s_text[i] != ' ') {
            last[n++] = s_text[i];
        }
    }
    if (n == 3 && last[2] == 'E' && last[1] == 'S' && last[0] == 'C') {
        s_exit_requested = true;
    }

    s_pattern_len = 0;
    s_pattern[0] = '\0';
}

static void cw_add_space(void)
{
    if (s_text_len > 0 && !s_last_space) {
        cw_text_push(' ');
    }
}

static void cw_push_seg(bool pressed, uint32_t duration_ms)
{
    if (s_seg_count < CW_SEG_MAX) {
        s_seg_count++;
    }
    for (int i = s_seg_count - 1; i > 0; i--) {
        s_segs[i] = s_segs[i - 1];
    }
    s_segs[0].pressed = pressed;
    s_segs[0].duration_ms = duration_ms;
}

/* 参考 Lakey MorseParser：以“单位时长”为基准，
 * 点 < 2 单位，划 >= 2 单位；字母间隔 >= 3 单位，单词间隔 >= 7 单位。
 * 这里直接用毫秒时间戳，不需要按固定采样率累加计数。 */
static void cw_on_transition(bool pressed, uint32_t duration_ms, int64_t event_us)
{
    const uint32_t unit = (uint32_t)(1200 / s_wpm);
    const bool old_pressed = !pressed;

    /* 进入训练器前可能已经闲置很久：第一段间隔不要撑满瀑布图 */
    if (s_seg_count == 0 && !old_pressed && duration_ms > unit * 3) {
        duration_ms = 0;
    }

    cw_push_seg(old_pressed, duration_ms);

    if (old_pressed) {
        s_last_mark_ms = duration_ms;
        const char sym = (duration_ms < unit * 2) ? '.' : '-';
        if (s_pattern_len < CW_PATTERN_MAX) {
            s_pattern[s_pattern_len++] = sym;
            s_pattern[s_pattern_len] = '\0';
        }
    } else {
        s_last_gap_ms = duration_ms;
        if (duration_ms >= unit * 7) {
            cw_finish_letter();
            cw_add_space();
        } else if (duration_ms >= unit * 3) {
            cw_finish_letter();
        }
    }

    s_key_down = pressed;
    s_last_event_us = event_us;
    if (pressed) {
        s_mark_start_us = event_us;
    }
}

static bool cw_idle_check(void)
{
    if (s_key_down) {
        return false;
    }

    const int64_t unit = (int64_t)(1200 / s_wpm);
    const int64_t now = esp_timer_get_time();
    const int64_t idle_ms = (now - s_last_event_us) / 1000;
    bool changed = false;

    if (s_pattern_len > 0 && idle_ms >= unit * 3) {
        cw_finish_letter();
        changed = true;
    }
    if (s_text_len > 0 && !s_last_space && idle_ms >= unit * 7) {
        cw_add_space();
        changed = true;
    }
    return changed;
}

/* ============================ 显示 ============================ */

static void draw_right(u8g2_t *u, uint8_t y, const char *text)
{
    const char *p = text;
    while (*p != '\0' && (int)u8g2_GetStrWidth(u, p) > 128) {
        p++;
    }

    int x = 128 - (int)u8g2_GetStrWidth(u, p);
    if (x < 0) {
        x = 0;
    }
    u8g2_DrawStr(u, (u8g2_uint_t)x, y, p);
}

static int cw_seg_width(uint32_t duration_ms)
{
    const int unit = 1200 / s_wpm;
    int w = (int)((duration_ms * 3 + (uint32_t)unit / 2) / (uint32_t)unit);

    if (w < 1) {
        w = 1;
    }
    if (w > 80) {
        w = 80;
    }
    return w;
}

static void cw_render(void)
{
    u8g2_t *u = oled_get_u8g2();
    if (u == NULL) {
        return;
    }

    u8g2_ClearBuffer(u);

    /* 解码文字 */
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    if (s_text_len > 0) {
        draw_right(u, 10, s_text);
    } else {
        u8g2_DrawStr(u, 0, 10, "READY");
    }

    /* 当前点划 + 速度 */
    u8g2_SetFont(u, u8g2_font_4x6_tf);
    char line[24];
    snprintf(line, sizeof(line), "%s", (s_pattern_len > 0) ? s_pattern : "...");
    u8g2_DrawStr(u, 0, 20, line);
    snprintf(line, sizeof(line), "%d WPM", s_wpm);
    draw_right(u, 20, line);
    u8g2_DrawHLine(u, 0, 23, 128);

    /* 按键瀑布图：右侧是最新时间，键按下画实心条 */
    int x = 128;
    if (s_key_down) {
        int64_t elapsed = (esp_timer_get_time() - s_mark_start_us) / 1000;
        if (elapsed < 0) {
            elapsed = 0;
        }
        int w = cw_seg_width((uint32_t)elapsed);
        if (w > 128) {
            w = 128;
        }
        x = 128 - w;
        if (w > 0) {
            u8g2_DrawBox(u, (u8g2_uint_t)x, CW_WF_TOP, (u8g2_uint_t)w, CW_WF_H);
        }
    }

    for (int i = 0; i < s_seg_count; i++) {
        const int w = cw_seg_width(s_segs[i].duration_ms);
        x -= w;
        if (x + w <= 0) {
            break;
        }
        if (s_segs[i].pressed) {
            int x0 = (x < 0) ? 0 : x;
            int x1 = (x + w > 128) ? 128 : (x + w);
            u8g2_DrawBox(u, (u8g2_uint_t)x0, CW_WF_TOP,
                         (u8g2_uint_t)(x1 - x0), CW_WF_H);
        }
    }
    u8g2_DrawHLine(u, 0, CW_WF_TOP + CW_WF_H + 2, 128);

    /* 最近解出的字符 */
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    snprintf(line, sizeof(line), "LAST %c", (s_last_char != '\0') ? s_last_char : '-');
    u8g2_DrawStr(u, 0, 55, line);

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    draw_right(u, 55, s_key_down ? "KEY" : "IDLE");

    /* 底部：最近一次按下/间隔 + 退出提示 */
    snprintf(line, sizeof(line), "M%lu G%lu ESC:EXIT",
             (unsigned long)s_last_mark_ms, (unsigned long)s_last_gap_ms);
    u8g2_DrawStr(u, 0, 63, line);
    oled_refresh();
}

/* ============================ 主循环 ============================ */

bool cw_run(void)
{
    /* 每次进入重新开始，WPM 保留上次设置 */
    s_pattern_len = 0;
    s_pattern[0] = '\0';
    s_text_len = 0;
    s_text[0] = '\0';
    s_last_char = '\0';
    s_last_space = false;
    s_last_mark_ms = 0;
    s_last_gap_ms = 0;
    s_exit_requested = false;
    s_seg_count = 0;

    if (cw_key_init() != ESP_OK) {
        ESP_LOGE(TAG, "手键中断初始化失败");
        cw_key_deinit();
        return false;
    }

    /* 清掉初始化期间可能产生的边沿 */
    cw_edge_t edge;
    while (xQueueReceive(s_key_queue, &edge, 0) == pdTRUE) {
    }

    s_key_down = (gpio_get_level(BOARD_ENC_SW_GPIO) == 0);
    s_mark_start_us = esp_timer_get_time();
    s_last_event_us = s_mark_start_us;

    bool first_edge = true;
    (void)encoder_take_events();
    int32_t last_count = encoder_get_count();
    int64_t last_render_us = 0;
    bool dirty = true;

    while (1) {
        const uint32_t ev = encoder_take_events();

        /* 兜底退出：一直按住 5 秒 */
        if (ev & ENCODER_EVENT_SW_HOLD5) {
            cw_key_deinit();
            return true;
        }

        /* 旋转：调整 WPM */
        const int32_t count = encoder_get_count();
        const int32_t delta = count - last_count;
        last_count = count;
        if (delta != 0) {
            int wpm = s_wpm + (int)delta;
            if (wpm < CW_WPM_MIN) {
                wpm = CW_WPM_MIN;
            } else if (wpm > CW_WPM_MAX) {
                wpm = CW_WPM_MAX;
            }
            if (wpm != s_wpm) {
                s_wpm = wpm;
                dirty = true;
            }
        }

        /* 处理手键边沿 */
        while (xQueueReceive(s_key_queue, &edge, 0) == pdTRUE) {
            if (first_edge) {
                first_edge = false;
                s_key_down = edge.pressed;
                s_last_event_us = edge.us;
                if (edge.pressed) {
                    s_mark_start_us = edge.us;
                }
                continue;
            }

            if (edge.pressed == s_key_down) {
                continue;
            }

            const uint32_t duration_ms =
                (uint32_t)((edge.us - s_last_event_us) / 1000);
            cw_on_transition(edge.pressed, duration_ms, edge.us);
            dirty = true;
        }

        if (cw_idle_check()) {
            dirty = true;
        }
        if (s_exit_requested) {
            cw_key_deinit();
            return false;
        }

        const int64_t now = esp_timer_get_time();

        /* 按下时让当前条实时变长 */
        if (s_key_down) {
            dirty = true;
        }

        if (dirty && (now - last_render_us) >= CW_FRAME_US) {
            cw_render();
            last_render_us = now;
            dirty = false;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
