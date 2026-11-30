#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "u8g2.h"

#include "board.h"
#include "board_i2c.h"
#include "encoder.h"
#include "game.h"
#include "led.h"
#include "oled_display.h"
#include "rclk.h"
#include "rds.h"
#include "settings.h"
#include "si4732.h"

static const char *TAG = "app";

/* ============================ 可调参数 ============================ */
#define UI_TASK_PERIOD_MS       20      /* UI 任务轮询周期 */
#define RADIO_POLL_MS           1000    /* 状态轮询周期：RSSI/SNR 每秒刷新 */
#define SETTINGS_SAVE_DELAY_MS  2000
#define LED_BLINK_PERIOD_MS     1000   // 每 1 秒闪一次
#define LED_ON_MS               100    // 每次亮 0.1 秒
#define RADIO_RETRY_MS          2000
#define OLED_RETRY_MS           2000
#define OLED_SLEEP_MS           30000   /* 30 秒无操作后关屏省电 */
#define OLED_SLEEP_POLL_MS      200     /* 关屏后低频检查唤醒 */

#define RADIO_TASK_PRIO         6 // 无线电任务优先级
#define UI_TASK_PRIO            3 // UI 任务优先级
#define CONSOLE_TASK_PRIO       2 // 控制台任务优先级
#define LED_TASK_PRIO           1 // LED 任务优先级

#define RADIO_TASK_STACK        4096
#define UI_TASK_STACK           4096
#define CONSOLE_TASK_STACK      4096
#define LED_TASK_STACK          2048 // LED 任务堆栈大小

#define VOLUME_DEFAULT          30

/* 开机恢复上次的波段/频率/带宽/音量/静音；
 * SSB 始终默认关闭（补丁不保留，需要重新进入）。 */
#define BOOT_ALWAYS_FM          0

/* ============================ 主页字段 ============================ */
/* 枚举顺序 = 旋转选择顺序：先左列从上到下（BAND/BW/BFO），
 * 再右列从上到下（VOL/SSB/MUTE），与下区 3x2 布局的“列优先”一致。 */
typedef enum {
    FIELD_FREQ = 0,
    FIELD_BAND,
    FIELD_BW,
    FIELD_BFO,
    FIELD_VOLUME,
    FIELD_SSB,
    FIELD_MUTE,
    FIELD_RDS,
    FIELD_SET,
    FIELD_COUNT
} field_t;

static SemaphoreHandle_t s_status_lock = NULL;
static si4732_status_t s_status = {
    .band = SI4732_BAND_FM,
    .freq_khz = 101100,
    .volume = VOLUME_DEFAULT,
};
static volatile bool s_status_dirty = true;
static volatile bool s_radio_ready = false;
static volatile bool s_i2c_si4732 = false;
static volatile bool s_i2c_oled = false;

static volatile field_t s_field = FIELD_FREQ;
static volatile bool s_editing = false;
static volatile uint8_t s_step_idx = 0;

static volatile bool s_muted = false;
static volatile bool s_game_mode = false;
static volatile bool s_oled_sleep = false;
static volatile TickType_t s_last_activity = 0;

static volatile bool s_settings_dirty = false;
static TickType_t s_settings_last_change = 0;
static radio_settings_t s_boot_settings;

/* 每波段独立记忆：当前运行值 */
static uint32_t s_band_freq[SETTINGS_BAND_COUNT];
static uint8_t s_band_bw[SETTINGS_BAND_COUNT];

/* SET 页 / AGC / 天线电容 */
#define SET_ITEMS 5
enum {
    SET_AGC = 0,
    SET_AGCR,
    SET_AMBW,
    SET_ANTCAP,
    SET_SCAN,
};

static const uint16_t k_agc_attack[3] = { 2, 4, 8 };
static const uint16_t k_agc_release[3] = { 96, 140, 200 };
static const char *const k_agc_rate_name[3] = { "FAST", "NORMAL", "SLOW" };
static const char *const k_am_bw_name[7] = { "6k", "4k", "3k", "2k", "1k", "1.8k", "2.5k" };

static uint8_t s_agc_on;
static uint8_t s_agc_rate;
static uint8_t s_am_bw;
static uint8_t s_antcap_manual;
static uint16_t s_antcap_value;
static int s_set_idx;

/* 天线电容扫描进度（UI 任务读取） */
static volatile bool s_scan_active;
static volatile bool s_scan_request;
static volatile int s_scan_cap;
static volatile int s_scan_lo;
static volatile int s_scan_hi;
static volatile int s_scan_best_cap;

/* ============================ 工具函数 ============================ */

static const char *band_name(si4732_band_t band)
{
    switch (band) {
    case SI4732_BAND_FM: return "FM";
    case SI4732_BAND_AM: return "AM";
    case SI4732_BAND_SW: return "SW";
    case SI4732_BAND_LW: return "LW";
    default:             return "??";
    }
}

static const char *field_name(field_t f)
{
    switch (f) {
    case FIELD_FREQ:   return "FREQ";
    case FIELD_BAND:   return "BAND";
    case FIELD_VOLUME: return "VOL";
    case FIELD_BW:     return "BW";
    case FIELD_SSB:    return "SSB";
    case FIELD_BFO:    return "BFO";
    case FIELD_MUTE:   return "MUTE";
    case FIELD_RDS:    return "RDS";
    case FIELD_SET:    return "SET";
    default:           return "?";
    }
}

static const char *ssb_name(void)
{
    if (!si4732_ssb_is_active()) {
        return "OFF";
    }
    return si4732_ssb_is_usb() ? "USB" : "LSB";
}

static const char *bw_text(uint8_t idx)
{
    static const char *names[6] = { "1.2k", "2.2k", "3k", "4k", "500", "1k" };
    return (idx < 6) ? names[idx] : "?";
}

/* 当前波段/模式可用步进表（Hz） */
static const uint32_t *step_table_current(uint8_t *count)
{
    static const uint32_t fm[] = { 10000000, 1000000, 100000, 10000 };
    static const uint32_t lw[] = { 100000, 10000, 1000 };
    static const uint32_t am[] = { 100000, 10000, 1000 };
    static const uint32_t sw_am[] = { 10000000, 1000000, 100000, 10000, 1000 };
    static const uint32_t sw_ssb[] = { 10000000, 1000000, 100000, 10000,
                                       1000, 100, 10, 1 };

    switch (si4732_get_band()) {
    case SI4732_BAND_FM:
        *count = sizeof(fm) / sizeof(fm[0]);
        return fm;
    case SI4732_BAND_LW:
        *count = sizeof(lw) / sizeof(lw[0]);
        return lw;
    case SI4732_BAND_SW:
        if (si4732_ssb_is_active()) {
            *count = sizeof(sw_ssb) / sizeof(sw_ssb[0]);
            return sw_ssb;
        }
        *count = sizeof(sw_am) / sizeof(sw_am[0]);
        return sw_am;
    default:
        *count = sizeof(am) / sizeof(am[0]);
        return am;
    }
}

static uint8_t step_count_current(void)
{
    uint8_t count = 0;
    (void)step_table_current(&count);
    return count;
}

/* 各波段的默认步进索引（对应 step_table_current 的数组下标）：
 *   FM：100kHz = 0.1MHz（fm[] 下标 2）
 *   SW：10kHz  = 0.01MHz（sw_am / sw_ssb 下标都是 3）
 * 其它波段保持 0。 */
static uint8_t default_step_index(void)
{
    switch (si4732_get_band()) {
    case SI4732_BAND_FM: return 2;
    case SI4732_BAND_SW: return 3;
    default:             return 0;
    }
}

static uint32_t step_hz_current(void)
{
    uint8_t count = 0;
    const uint32_t *table = step_table_current(&count);

    uint8_t idx = s_step_idx;
    if (idx >= count) {
        idx = count - 1;
    }
    return table[idx];
}

static const char *step_text(uint32_t hz)
{
    switch (hz) {
    case 10000000: return "10M";
    case 1000000:  return "1M";
    case 100000:   return "100k";
    case 10000:    return "10k";
    case 1000:     return "1k";
    case 100:      return "100";
    case 10:       return "10";
    default:       return "1";
    }
}

/* 频率数值（不含波段前缀，供大字显示）：FM/SW 用 MHz，AM/LW 用 kHz */
static void format_freq_value(char *buf, size_t len, const si4732_status_t *st)
{
    if (st->band == SI4732_BAND_FM) {
        snprintf(buf, len, "%lu.%03luMHz",
                 (unsigned long)(st->freq_khz / 1000),
                 (unsigned long)(st->freq_khz % 1000));
    } else if (st->band == SI4732_BAND_SW) {
        int64_t hz = (int64_t)st->freq_khz * 1000;
        if (st->ssb_active) {
            hz += st->bfo_hz;
        }
        if (hz < 0) {
            hz = 0;
        }
        snprintf(buf, len, "%lu.%06luMHz",
                 (unsigned long)(hz / 1000000),
                 (unsigned long)(hz % 1000000));
    } else {
        snprintf(buf, len, "%lukHz", (unsigned long)st->freq_khz);
    }
}

/* 当前步进对应频率字符串中的第几个字符（用于大字频率选位） */
static int freq_digit_index(const si4732_status_t *st, uint32_t step)
{
    char buf[20];
    format_freq_value(buf, sizeof(buf), st);
    const char *dot = strchr(buf, '.');

    if (dot != NULL) {
        /* 10M / 1M 是整数位，位于小数点左侧 */
        if (step >= 1000000) {
            return (int)(dot - buf) - ((step == 10000000) ? 2 : 1);
        }

        int frac = 5;
        switch (step) {
        case 100000: frac = 0; break;
        case 10000:  frac = 1; break;
        case 1000:   frac = 2; break;
        case 100:    frac = 3; break;
        case 10:     frac = 4; break;
        default:     frac = 5; break;
        }
        return (int)(dot - buf) + 1 + frac;
    }

    const int len = (int)strlen(buf);
    int back = 1;
    switch (step) {
    case 100000: back = 3; break;
    case 10000:  back = 2; break;
    default:     back = 1; break;
    }
    return len - 3 - back;   /* "kHz" 占 3 个字符 */
}

static const char *i2c_device_name(uint8_t addr)
{
    switch (addr) {
    case 0x11:          return "Si4732";
    case 0x63:          return "Si4732(SEN=1)";
    case 0x3C:
    case 0x3D:          return "OLED";
    default:            return "未知";
    }
}

static void i2c_scan_report(void)
{
    if (si4732_is_patching()) {
        ESP_LOGW(TAG, "补丁下载中，跳过 I2C 扫描");
        return;
    }

    if (!board_i2c_lines_idle()) {
        ESP_LOGE(TAG, "I2C 空闲电平异常（SDA=%d SCL=%d），总线被拉低或与 GND 短路",
                 gpio_get_level(BOARD_I2C_SDA_GPIO),
                 gpio_get_level(BOARD_I2C_SCL_GPIO));
        s_i2c_si4732 = false;
        s_i2c_oled = false;
        return;
    }

    uint8_t si_addr = 0;
    if (board_i2c_probe_addr(0x11)) {
        si_addr = 0x11;
    } else if (board_i2c_probe_addr(0x63)) {
        si_addr = 0x63;
    }

    uint8_t oled_addr = 0;
    if (board_i2c_probe_addr(0x3C)) {
        oled_addr = 0x3C;
    } else if (board_i2c_probe_addr(0x3D)) {
        oled_addr = 0x3D;
    }

    s_i2c_si4732 = (si_addr != 0);
    s_i2c_oled = (oled_addr != 0);

    if (si_addr != 0) {
        ESP_LOGI(TAG, "I2C 发现 %s: 0x%02X", i2c_device_name(si_addr), si_addr);
    } else {
        ESP_LOGW(TAG, "I2C 未发现 Si4732（0x11/0x63）");
    }

    if (oled_addr != 0) {
        ESP_LOGI(TAG, "I2C 发现 %s: 0x%02X", i2c_device_name(oled_addr), oled_addr);
    } else {
        ESP_LOGW(TAG, "I2C 未发现 OLED（0x3C/0x3D）");
    }
}

static const char *short_error(esp_err_t err)
{
    switch (err) {
    case ESP_OK:                   return "OK";
    case ESP_ERR_TIMEOUT:          return "TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE: return "BAD_RESP";
    case ESP_ERR_INVALID_STATE:    return "BAD_STATE";
    case ESP_ERR_INVALID_ARG:      return "BAD_ARG";
    case ESP_ERR_NOT_FOUND:        return "NOT_FOUND";
    case ESP_FAIL:                 return "FAIL";
    default:                       return "ERR";
    }
}

static void settings_mark_dirty(void)
{
    s_settings_last_change = xTaskGetTickCount();
    s_settings_dirty = true;
}

/* 记录一次用户操作，用于 OLED 自动关屏 */
static void note_activity(void)
{
    s_last_activity = xTaskGetTickCount();
}

/* 把当前波段/频率/带宽写进对应波段的记忆 */
static void band_remember_current(void)
{
    const int b = (int)si4732_get_band();
    if (b < 0 || b >= SETTINGS_BAND_COUNT) {
        return;
    }

    const uint32_t f = si4732_get_frequency();
    if (f != 0) {
        s_band_freq[b] = f;
    }
    s_band_bw[b] = (uint8_t)si4732_ssb_get_bandwidth();
}

/* 切到新波段后，恢复该波段上次的频率和 SSB 带宽 */
static void band_restore_freq(si4732_band_t band)
{
    uint32_t min_khz = 0, max_khz = 0, default_khz = 0;
    si4732_band_info(band, &min_khz, &max_khz, NULL, &default_khz);

    uint32_t f = s_band_freq[band];
    if (f < min_khz || f > max_khz) {
        f = default_khz;
    }

    if (s_band_bw[band] <= 5) {
        (void)si4732_ssb_set_bandwidth((si4732_ssb_bandwidth_t)s_band_bw[band]);
    }

    if (si4732_tune(f) != ESP_OK) {
        (void)si4732_tune(default_khz);
    }
}

/* 把 AGC / AM 信道滤波 / 天线电容设置写进芯片。
 * AGC 与 AM 滤波器只在 AM 系列生效，FM 下跳过。 */
static void radio_apply_dsp_settings(void)
{
    if (!s_radio_ready) {
        return;
    }

    (void)si4732_set_antcap(s_antcap_manual != 0, s_antcap_value);

    if (si4732_get_band() == SI4732_BAND_FM) {
        return;
    }
    (void)si4732_set_agc_rates(k_agc_attack[s_agc_rate], k_agc_release[s_agc_rate]);
    (void)si4732_set_agc(s_agc_on != 0, s_agc_on ? 0 : 12);
    (void)si4732_set_am_channel_filter(s_am_bw);
}

/* 天线调谐电容扫描：粗扫 + 峰值附近细扫，按 RSSI/SNR 打分。
 * SW 的 ANTCAP 由手册固定为 1，直接拒绝。 */
static void antcap_scan(void)
{
    if (!s_radio_ready) {
        return;
    }

    const si4732_band_t band = si4732_get_band();
    if (band == SI4732_BAND_SW) {
        ESP_LOGW(TAG, "SW 波段的 ANTCAP 固定为 1，无法扫描");
        return;
    }

    const bool fm = (band == SI4732_BAND_FM);
    const uint32_t freq = si4732_get_frequency();
    const int lo = 1;
    const int hi = fm ? 191 : 143;

    ESP_LOGI(TAG, "开始扫描天线电容：%s %lukHz，范围 %d~%d",
             band_name(band), (unsigned long)freq, lo, hi);

    s_scan_active = true;
    s_scan_lo = lo;
    s_scan_hi = hi;
    s_scan_best_cap = 0;

    int best_cap = 0;
    int best_score = -1;
    int coarse_step = fm ? 4 : 8;

    for (int pass = 0; pass < 2; pass++) {
        const int a = (pass == 0) ? lo : ((best_cap - 4 > lo) ? best_cap - 4 : lo);
        const int b = (pass == 0) ? hi : ((best_cap + 4 < hi) ? best_cap + 4 : hi);
        const int step = (pass == 0) ? coarse_step : 1;

        for (int cap = a; cap <= b; cap += step) {
            s_scan_cap = cap;

            if (si4732_tune_ex(freq, cap) != ESP_OK) {
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(15));

            si4732_status_t st;
            if (si4732_get_status(&st) != ESP_OK) {
                continue;
            }

            const int score = (int)st.rssi * 2 + (int)st.snr * 3;
            if (score > best_score) {
                best_score = score;
                best_cap = cap;
                s_scan_best_cap = cap;
            }
        }
    }

    s_scan_active = false;

    if (best_score < 0) {
        ESP_LOGW(TAG, "扫描失败，恢复自动电容");
        s_antcap_manual = 0;
        s_antcap_value = 0;
        (void)si4732_set_antcap(false, 0);
        (void)si4732_tune(freq);
        return;
    }

    s_antcap_manual = 1;
    s_antcap_value = (uint16_t)best_cap;
    (void)si4732_set_antcap(true, (uint16_t)best_cap);
    (void)si4732_tune(freq);
    settings_mark_dirty();

    ESP_LOGI(TAG, "扫描完成：最佳 ANTCAP=%d，得分 %d（RSSI×2+SNR×3）",
             best_cap, best_score);
}

static int s_status_fail = 0;

static bool status_refresh(void)
{
    if (!s_radio_ready) {
        return false;
    }

    si4732_status_t st;
    if (si4732_get_status(&st) != ESP_OK) {
        if (++s_status_fail >= 3) {
            ESP_LOGE(TAG, "连续 %d 次读取状态失败，重新初始化 Si4732", s_status_fail);
            s_status_fail = 0;
            s_radio_ready = false;
        }
        return false;
    }
    s_status_fail = 0;

    if (s_status_lock != NULL &&
        xSemaphoreTake(s_status_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_status = st;
        s_status_dirty = true;
        xSemaphoreGive(s_status_lock);
    }
    return true;
}

static bool status_snapshot(si4732_status_t *out)
{
    bool dirty = false;

    if (s_status_lock != NULL &&
        xSemaphoreTake(s_status_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
        *out = s_status;
        dirty = s_status_dirty;
        s_status_dirty = false;
        xSemaphoreGive(s_status_lock);
    }
    return dirty;
}

/* ============================ 收音机操作 ============================ */

static void radio_set_mute(bool mute)
{
    s_muted = mute;
    (void)si4732_set_mute(mute);
    settings_mark_dirty();
}

static void adjust_frequency(int delta)
{
    const uint32_t step = step_hz_current();

    if (step >= 1000) {
        uint32_t min_khz = 0, max_khz = 0;
        si4732_band_info(si4732_get_band(), &min_khz, &max_khz, NULL, NULL);

        int64_t freq = (int64_t)si4732_get_frequency() +
                       (int64_t)delta * (int64_t)(step / 1000);
        if (freq < (int64_t)min_khz) {
            freq = min_khz;
        } else if (freq > (int64_t)max_khz) {
            freq = max_khz;
        }

        if (si4732_tune((uint32_t)freq) == ESP_OK) {
            s_band_freq[si4732_get_band()] = (uint32_t)freq;
            settings_mark_dirty();
        }
    } else if (si4732_ssb_is_active()) {
        /* 1kHz 以下用 BFO 做细调 */
        int bfo = (int)si4732_ssb_get_bfo() + delta * (int)step;
        if (bfo < -16383) {
            bfo = -16383;
        } else if (bfo > 16383) {
            bfo = 16383;
        }
        (void)si4732_ssb_set_bfo((int16_t)bfo);
    }
}

static void adjust_volume(int delta)
{
    int volume = (int)si4732_get_volume() + delta;
    if (volume < SI4732_VOLUME_MIN) {
        volume = SI4732_VOLUME_MIN;
    } else if (volume > SI4732_VOLUME_MAX) {
        volume = SI4732_VOLUME_MAX;
    }
    if (si4732_set_volume((uint8_t)volume) == ESP_OK) {
        settings_mark_dirty();
    }
}

static void adjust_band(int delta)
{
    static const si4732_band_t order[] = {
        SI4732_BAND_FM, SI4732_BAND_AM, SI4732_BAND_SW, SI4732_BAND_LW,
    };
    const int count = (int)(sizeof(order) / sizeof(order[0]));

    int idx = 0;
    for (int i = 0; i < count; i++) {
        if (order[i] == si4732_get_band()) {
            idx = i;
            break;
        }
    }

    idx = (idx + ((delta > 0) ? 1 : count - 1)) % count;

    /* 切波段前记住当前波段的频率/带宽；SSB 不记忆，切波段后强制关闭 */
    band_remember_current();

    if (si4732_set_band(order[idx]) == ESP_OK) {
        band_restore_freq(order[idx]);
        radio_apply_dsp_settings();
        settings_mark_dirty();
    }
    s_step_idx = default_step_index();
}

static void adjust_bw(int delta)
{
    int bw = (int)si4732_ssb_get_bandwidth() + ((delta > 0) ? 1 : -1);
    if (bw < 0) {
        bw = 5;
    } else if (bw > 5) {
        bw = 0;
    }
    (void)si4732_ssb_set_bandwidth((si4732_ssb_bandwidth_t)bw);
    s_band_bw[si4732_get_band()] = (uint8_t)bw;
    settings_mark_dirty();
}

/* SET 页：旋转改当前选项的值 */
static void adjust_set_value(int delta)
{
    const bool fm = (si4732_get_band() == SI4732_BAND_FM);

    switch (s_set_idx) {
    case SET_AGC:
        s_agc_on = (delta > 0) ? 1 : 0;
        break;
    case SET_AGCR:
        s_agc_rate = (uint8_t)((s_agc_rate + ((delta > 0) ? 1 : 2)) % 3);
        break;
    case SET_AMBW:
        s_am_bw = (uint8_t)((s_am_bw + ((delta > 0) ? 1 : 6)) % 7);
        break;
    case SET_ANTCAP: {
        int v = s_antcap_manual ? (int)s_antcap_value : 0;
        const int max = fm ? 191 : 143;

        v += (delta > 0) ? 1 : -1;
        if (v <= 0) {
            s_antcap_manual = 0;
            s_antcap_value = 0;
        } else {
            if (v > max) {
                v = max;
            }
            s_antcap_manual = 1;
            s_antcap_value = (uint16_t)v;
        }
        break;
    }
    default:
        return;
    }

    radio_apply_dsp_settings();
    settings_mark_dirty();
}

static void adjust_ssb(int delta)
{
    const bool forward = (delta > 0);

    if (!si4732_ssb_is_active()) {
        if (si4732_get_band() == SI4732_BAND_FM) {
            band_remember_current();
            if (si4732_set_band(SI4732_BAND_SW) != ESP_OK) {
                return;
            }
            band_restore_freq(SI4732_BAND_SW);
            settings_mark_dirty();
            s_step_idx = default_step_index();
        }
        if (si4732_ssb_enable(forward) != ESP_OK) {
            ESP_LOGE(TAG, "进入 SSB 失败");
        }
    } else if (si4732_ssb_is_usb()) {
        if (forward) {
            (void)si4732_ssb_disable();
        } else if (si4732_ssb_enable(false) != ESP_OK) {
            ESP_LOGE(TAG, "切换到 LSB 失败");
        }
    } else {
        if (forward) {
            if (si4732_ssb_enable(true) != ESP_OK) {
                ESP_LOGE(TAG, "切换到 USB 失败");
            }
        } else {
            (void)si4732_ssb_disable();
        }
    }

    const uint8_t n = step_count_current();
    if (s_step_idx >= n) {
        s_step_idx = default_step_index();
    }
}

/* 自动搜台：向上/向下，交给芯片内部完成，找到有效台自动停。
 * SSB 模式不支持芯片 seek，直接忽略。 */
static void do_seek(bool up)
{
    if (!s_radio_ready) {
        return;
    }
    if (si4732_ssb_is_active()) {
        ESP_LOGI(TAG, "SSB 模式不支持自动搜台");
        return;
    }

    ESP_LOGI(TAG, "自动搜台 %s ...", up ? "向上" : "向下");
    if (si4732_seek(up) == ESP_OK) {
        s_band_freq[si4732_get_band()] = si4732_get_frequency();
        settings_mark_dirty();
        s_status_dirty = true;
        status_refresh();
        ESP_LOGI(TAG, "搜台停止: %lukHz", (unsigned long)si4732_get_frequency());
    } else {
        ESP_LOGW(TAG, "搜台未找到有效电台（已到边界或信号不足）");
    }
}

static void adjust_bfo(int delta)
{
    int bfo = (int)si4732_ssb_get_bfo() + delta * 10;
    if (bfo < -16383) {
        bfo = -16383;
    } else if (bfo > 16383) {
        bfo = 16383;
    }
    (void)si4732_ssb_set_bfo((int16_t)bfo);
}

static void radio_apply_boot_settings(void)
{
    if (s_boot_settings.volume > SI4732_VOLUME_MAX) {
        s_boot_settings.volume = VOLUME_DEFAULT;
    }
    (void)si4732_set_volume(s_boot_settings.volume);

    s_muted = s_boot_settings.mute;
    (void)si4732_set_mute(s_muted);

    /* 装载每波段记忆 */
    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        s_band_freq[i] = s_boot_settings.band_freq[i];
        s_band_bw[i] = s_boot_settings.band_bw[i];
    }

    /* SET 页设置 */
    s_agc_on = s_boot_settings.agc_on;
    s_agc_rate = s_boot_settings.agc_rate;
    s_am_bw = s_boot_settings.am_bw;
    s_antcap_manual = s_boot_settings.antcap_manual;
    s_antcap_value = s_boot_settings.antcap_value;

    si4732_band_t band = (si4732_band_t)s_boot_settings.band;
    if (band >= SI4732_BAND_COUNT) {
        band = SI4732_BAND_FM;
    }

#if BOOT_ALWAYS_FM
    band = SI4732_BAND_FM;
#endif

    uint32_t freq_khz = s_band_freq[band];

    /* 带宽是 SSB 设置，先写进驱动；**SSB 本身必须保持关闭** */
    uint8_t bw = s_band_bw[band];
    if (bw > 5) {
        bw = 0;
    }
    s_band_bw[band] = bw;
    (void)si4732_ssb_set_bandwidth((si4732_ssb_bandwidth_t)bw);

#if BOOT_ALWAYS_FM
    freq_khz = 101100;
#endif

    if (si4732_set_band(band) != ESP_OK) {
        ESP_LOGW(TAG, "恢复波段 %s 失败", band_name(band));
    }

    /* 天线电容 / AGC / AM 滤波需要在波段设置之后写入 */
    radio_apply_dsp_settings();

    if (si4732_tune(freq_khz) != ESP_OK) {
        uint32_t default_khz = 0;
        si4732_band_info(band, NULL, NULL, NULL, &default_khz);
        ESP_LOGW(TAG, "频率 %lukHz 不在 %s 范围，改用 %lukHz",
                 (unsigned long)freq_khz,
                 band_name(band), (unsigned long)default_khz);
        (void)si4732_tune(default_khz);
    }

    /* 记录实际频率，并强制 SSB 关闭（SSB 不持久化） */
    s_band_freq[band] = si4732_get_frequency();
    (void)si4732_ssb_disable();

    /* 开机后按当前波段套用默认步进：FM 0.1MHz / SW 0.01MHz */
    s_step_idx = default_step_index();

    ESP_LOGI(TAG, "开机默认: %s %lukHz VOL %u %s BW %s SSB OFF",
             band_name(si4732_get_band()),
             (unsigned long)si4732_get_frequency(),
             (unsigned)si4732_get_volume(),
             s_muted ? "MUTE" : "UNMUTE",
             bw_text((uint8_t)si4732_ssb_get_bandwidth()));
}

static void radio_save_settings(void)
{
    if (!s_radio_ready) {
        return;
    }

    band_remember_current();

    radio_settings_t s = {
        .band = (uint8_t)si4732_get_band(),
        .freq_khz = si4732_get_frequency(),
        .volume = si4732_get_volume(),
        .mute = s_muted,
        .bw = (uint8_t)si4732_ssb_get_bandwidth(),
        .agc_on = s_agc_on,
        .agc_rate = s_agc_rate,
        .am_bw = s_am_bw,
        .antcap_manual = s_antcap_manual,
        .antcap_value = s_antcap_value,
    };

    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        s.band_freq[i] = s_band_freq[i];
        s.band_bw[i] = s_band_bw[i];
    }

    if (s.freq_khz == 0) {
        ESP_LOGW(TAG, "当前频率为 0，跳过本次设置保存");
        s_settings_dirty = false;
        return;
    }

    if (settings_save(&s)) {
        ESP_LOGI(TAG, "设置已保存: %s %lukHz VOL %u %s BW %s",
                 band_name(si4732_get_band()),
                 (unsigned long)s.freq_khz,
                 (unsigned)s.volume,
                 s.mute ? "MUTE" : "UNMUTE",
                 bw_text(s.bw));
    } else {
        ESP_LOGW(TAG, "设置保存失败");
    }
    s_settings_dirty = false;
}

/* ============================ 收音机任务 ============================ */

/* 强制下一次 UI 轮询重新渲染整屏（关屏唤醒、游戏退出、OLED 初始化后） */
static void ui_force_redraw(void);

/* 进入游戏菜单：接管编码器与 OLED，收音机静音但保持频率/音量 */
static void enter_game_mode(void)
{
    ESP_LOGI(TAG, "按住 5 秒：进入游戏菜单（收音机静音）");
    note_activity();
    if (s_oled_sleep) {
        s_oled_sleep = false;
        (void)oled_power_save(false);
    }
    s_game_mode = true;
    encoder_set_fast_mode(true);
    (void)encoder_take_events();

    /* 临时静音，不改 s_muted，退出时恢复用户原来的静音状态 */
    if (s_radio_ready) {
        (void)si4732_set_mute(true);
    }

    game_run();

    encoder_set_fast_mode(false);
    s_game_mode = false;
    (void)encoder_take_events();

    if (s_radio_ready) {
        (void)si4732_set_mute(s_muted);
        s_status_dirty = true;
        status_refresh();
    }
    note_activity();
    ui_force_redraw();
    ESP_LOGI(TAG, "退出游戏，恢复收音机");
}

static void radio_task(void *arg)
{
    (void)arg;

    int fail_count = 0;

    while (!s_radio_ready) {
        /* 即使收音机没就绪也允许进游戏 */
        const uint32_t ev = encoder_take_events();
        if (ev != 0) {
            note_activity();
        }
        if (ev & ENCODER_EVENT_SW_HOLD5) {
            enter_game_mode();
            continue;
        }

        if (si4732_init() == ESP_OK) {
            s_radio_ready = true;
            ESP_LOGI(TAG, "Si4732 就绪");
            radio_apply_boot_settings();
            status_refresh();
        } else {
            fail_count++;
            if (fail_count == 3) {
                ESP_LOGE(TAG, "Si4732 连续初始化失败，请检查："
                              "1) SENB 是否接 GND 2) VDD 是否 3.3V "
                              "3) SDA/SCL 是否 4.7k 上拉 4) RST 接线");
            }
            if ((fail_count % 5) == 0) {
                i2c_scan_report();
            }
            ESP_LOGW(TAG, "Si4732 初始化失败，%dms 后重试", RADIO_RETRY_MS);
            vTaskDelay(pdMS_TO_TICKS(RADIO_RETRY_MS));
        }
    }

    int32_t last_count = encoder_get_count();
    TickType_t last_poll = xTaskGetTickCount();
    TickType_t last_rds_poll = 0;

    while (1) {
        /* 通信丢失后重新初始化，而不是一直刷 NACK 日志 */
        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 通信丢失，复位总线并重新初始化 ...");
            (void)board_i2c_bus_reset();
            vTaskDelay(pdMS_TO_TICKS(10));
            if (si4732_init() == ESP_OK) {
                s_radio_ready = true;
                s_status_fail = 0;
                radio_apply_boot_settings();
            } else {
                vTaskDelay(pdMS_TO_TICKS(RADIO_RETRY_MS));
            }
            continue;
        }

        /* ---------- 串口请求的天线电容扫描 ---------- */
        if (s_scan_request) {
            s_scan_request = false;
            antcap_scan();
            last_count = encoder_get_count();
            status_refresh();
            continue;
        }

        /* ---------- 旋转：选字段 / 改值 ---------- */
        const int32_t count = encoder_get_count();
        const int32_t delta = count - last_count;
        last_count = count;

        if (delta != 0) {
            note_activity();
            if (!s_editing) {
                if (s_field == FIELD_SET) {
                    /* SET 页内：旋转选择设置项；到首/尾后继续转就翻到相邻页，
                     * 与其它字段一起构成一个大的循环：
                     * RDS → AGC → … → SCAN → FREQ → BAND → … → RDS */
                    if (delta > 0) {
                        if (s_set_idx >= SET_ITEMS - 1) {
                            s_field = FIELD_FREQ;
                        } else {
                            s_set_idx++;
                        }
                    } else {
                        if (s_set_idx <= 0) {
                            s_field = FIELD_RDS;
                        } else {
                            s_set_idx--;
                        }
                    }
                } else {
                    int f = (int)s_field + ((delta > 0) ? 1 : -1);
                    if (f < 0) {
                        f = FIELD_COUNT - 1;
                    } else if (f >= FIELD_COUNT) {
                        f = 0;
                    }
                    s_field = (field_t)f;

                    /* 从相邻页进入 SET：正向从 AGC 开始，反向从 SCAN 开始 */
                    if (s_field == FIELD_SET) {
                        s_set_idx = (delta > 0) ? 0 : SET_ITEMS - 1;
                    }
                }
            } else {
                switch (s_field) {
                case FIELD_FREQ:   adjust_frequency((int)delta); break;
                case FIELD_BAND:   adjust_band((int)delta); break;
                case FIELD_VOLUME: adjust_volume((int)delta); break;
                case FIELD_BW:     adjust_bw((int)delta); break;
                case FIELD_SSB:    adjust_ssb((int)delta); break;
                case FIELD_BFO:    adjust_bfo((int)delta); break;
                case FIELD_MUTE:   radio_set_mute(delta > 0); break;
                case FIELD_SET:    adjust_set_value((int)delta); break;
                default: break;
                }
            }

            s_status_dirty = true;
            status_refresh();
        }

        /* ---------- 按键 ---------- */
        const uint32_t events = encoder_take_events();
        if (events != 0) {
            note_activity();
        }

        /* 按住 5 秒：进入游戏菜单（无线电保持出声，暂停调谐/UI） */
        if (events & ENCODER_EVENT_SW_HOLD5) {
            enter_game_mode();
            last_count = encoder_get_count();
            continue;
        }

        if (events & ENCODER_EVENT_SW_DOUBLE) {
            if (s_editing && s_field == FIELD_FREQ) {
                /* 频率编辑时双击循环步进 */
                const uint8_t n = step_count_current();
                s_step_idx = (uint8_t)((s_step_idx + 1) % (n ? n : 1));
            } else if (!s_editing && s_field != FIELD_SET) {
                /* 未编辑时双击：向上自动搜台（SET 页不搜台） */
                do_seek(true);
            }
            s_status_dirty = true;
            status_refresh();
        }

        if (events & ENCODER_EVENT_SW_SHORT) {
            if (!s_editing) {
                if (s_field == FIELD_SET) {
                    /* SET 页：SCAN 项直接执行，其它项进入编辑 */
                    if (s_set_idx == SET_SCAN) {
                        antcap_scan();
                    } else {
                        s_editing = true;
                    }
                } else if (s_field != FIELD_RDS) {
                    /* RDS 页只显示，不进入编辑 */
                    s_editing = true;
                    if (s_field == FIELD_FREQ) {
                        const uint8_t n = step_count_current();
                        if (s_step_idx >= n) {
                            s_step_idx = default_step_index();
                        }
                    }
                }
            } else {
                s_editing = false;
            }
            s_status_dirty = true;
            status_refresh();
        }

        if (events & ENCODER_EVENT_SW_LONG) {
            if (s_editing) {
                /* 编辑中长按：退出编辑并回到频率 */
                s_editing = false;
                s_field = FIELD_FREQ;
            } else if (s_field == FIELD_SET) {
                /* SET 页长按：退出设置页 */
                s_field = FIELD_FREQ;
            } else {
                /* 未编辑时长按：向下自动搜台 */
                do_seek(false);
            }
            s_status_dirty = true;
            status_refresh();
        }

        /* ---------- 周期刷新 ---------- */
        const TickType_t now = xTaskGetTickCount();
        if ((now - last_poll) >= pdMS_TO_TICKS(RADIO_POLL_MS)) {
            last_poll = now;
            status_refresh();
        }

        /* ---------- RDS 轮询（仅 FM，每 100ms） ---------- */
        if (si4732_get_band() == SI4732_BAND_FM &&
            (now - last_rds_poll) >= pdMS_TO_TICKS(100)) {
            last_rds_poll = now;
            rds_poll();
        }

        /* ---------- 设置延时保存 ---------- */
        if (s_settings_dirty &&
            (now - s_settings_last_change) >= pdMS_TO_TICKS(SETTINGS_SAVE_DELAY_MS)) {
            radio_save_settings();
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ============================ 显示 ============================ */

/* 画 2px 宽的竖直电平条：最小 1px，最高 64px（整屏高度），
 * bottom_row 是条最下面一个像素所在的行。 */
#define LEVEL_BAR_MAX_H  64

static void draw_level_bar(u8g2_t *u, uint8_t x, uint8_t bottom_row,
                           uint8_t value, uint8_t max_value)
{
    if (max_value == 0) {
        return;
    }
    if (value > max_value) {
        value = max_value;
    }
    const uint8_t h = (uint8_t)(1 + ((unsigned)value * (LEVEL_BAR_MAX_H - 1)) / max_value);
    u8g2_DrawBox(u, x, (u8g2_uint_t)(bottom_row + 1 - h), 2, h);
}

static void render_not_ready(u8g2_t *u)
{
    const char *stage = "?";
    esp_err_t err = ESP_OK;
    si4732_get_last_error(&stage, &err);

    char line[24];
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    u8g2_DrawStr(u, 0, 10, "Si4732 NOT READY");
    snprintf(line, sizeof(line), "SI47:%s RCLK:%s",
             s_i2c_si4732 ? "OK" : "NO",
             rclk_is_running() ? "ON" : "OFF");
    u8g2_DrawStr(u, 0, 24, line);
    snprintf(line, sizeof(line), "ERR %s %s", stage, short_error(err));
    u8g2_DrawStr(u, 0, 38, line);
    u8g2_DrawStr(u, 0, 52, "UART0: diag");
}

/* ============================ RDS 页面 ============================ */

static uint32_t s_rt_scroll = 0;

static void render_rds_page(u8g2_t *u)
{
    char line[44];

    u8g2_SetFont(u, u8g2_font_4x6_tf);

    if (si4732_get_band() != SI4732_BAND_FM) {
        u8g2_DrawStr(u, 0, 48, "RDS: FM ONLY");
        return;
    }

    snprintf(line, sizeof(line), "PI %04X  PTY %02d",
             (unsigned)rds_get_pi(), (unsigned)rds_get_pty());
    u8g2_DrawStr(u, 0, 42, line);

    if (rds_get_pi() == 0) {
        snprintf(line, sizeof(line), "SYNC %d  FIFO %u",
                 rds_is_synced() ? 1 : 0, (unsigned)rds_get_fifo());
        u8g2_DrawStr(u, 0, 50, line);
        u8g2_DrawStr(u, 0, 58, rds_is_synced() ? "WAIT RDS GROUPS" : "NO RDS SIGNAL");
        return;
    }

    snprintf(line, sizeof(line), "PS %s", rds_get_ps());
    u8g2_DrawStr(u, 0, 50, line);

    const char *rt = rds_get_rt();
    const int len = (int)strlen(rt);

    if (len > 30) {
        const int off = (int)(s_rt_scroll % (uint32_t)(len + 1));
        char win[32];
        int w = 0;
        for (int i = 0; i < 30 && off + i < len; i++) {
            win[w++] = rt[off + i];
        }
        win[w] = '\0';
        u8g2_DrawStr(u, 0, 58, win);
    } else {
        snprintf(line, sizeof(line), "RT %s", rt);
        u8g2_DrawStr(u, 0, 58, line);
    }
}

/* ============================ SET 设置页 ============================ */

static void render_set_page(u8g2_t *u)
{
    static const int left_items[3] = { SET_AGC, SET_AMBW, SET_SCAN };
    static const int right_items[3] = { SET_AGCR, SET_ANTCAP, -1 };
    static const char *const rate_short[3] = { "FAST", "NORM", "SLOW" };

    u8g2_SetFont(u, u8g2_font_6x10_tf);

    for (int row = 0; row < 3; row++) {
        const uint8_t y = (uint8_t)(42 + row * 10);

        for (int col = 0; col < 2; col++) {
            const int item = (col == 0) ? left_items[row] : right_items[row];
            const uint8_t x = (col == 0) ? 0 : 64;
            char cell[16];

            if (item < 0) {
                /* 第 3 行右侧显示 SSB 带宽（只读，BW 字段里改） */
                snprintf(cell, sizeof(cell), "SSB  %s",
                         bw_text((uint8_t)si4732_ssb_get_bandwidth()));
            } else {
                switch (item) {
                case SET_AGC:
                    snprintf(cell, sizeof(cell), "AGC  %s", s_agc_on ? "ON" : "OFF");
                    break;
                case SET_AGCR:
                    snprintf(cell, sizeof(cell), "RATE %s", rate_short[s_agc_rate]);
                    break;
                case SET_AMBW:
                    snprintf(cell, sizeof(cell), "AM   %s", k_am_bw_name[s_am_bw]);
                    break;
                case SET_ANTCAP:
                    if (s_antcap_manual) {
                        snprintf(cell, sizeof(cell), "CAP  %u", (unsigned)s_antcap_value);
                    } else {
                        snprintf(cell, sizeof(cell), "CAP  AUTO");
                    }
                    break;
                default:
                    if (s_scan_active) {
                        snprintf(cell, sizeof(cell), "SCAN %d", (int)s_scan_cap);
                    } else {
                        snprintf(cell, sizeof(cell), "SCAN >");
                    }
                    break;
                }
            }

            u8g2_DrawStr(u, x, y, cell);

            if (item >= 0 && s_field == FIELD_SET && s_set_idx == item) {
                u8g2_SetDrawColor(u, 2);
                if (s_editing) {
                    u8g2_DrawBox(u, x, (uint8_t)(y - 8), 64, 10);
                } else {
                    u8g2_DrawBox(u, x, (uint8_t)(y - 8), 6, 10);
                }
                u8g2_SetDrawColor(u, 1);
            }
        }
    }
}

static void render_ui(const si4732_status_t *st)
{
    u8g2_t *u = oled_get_u8g2();
    if (u == NULL) {
        return;
    }

    u8g2_ClearBuffer(u);

    if (!s_radio_ready) {
        render_not_ready(u);
        oled_refresh();
        return;
    }

    char value[20];
    char line[28];

    /* 数字保持两位，避免 3 位数把右侧电平条挤出屏幕 */
    const unsigned rssi_txt = (st->rssi > 99) ? 99 : st->rssi;
    const unsigned snr_txt = (st->snr > 99) ? 99 : st->snr;

    /* ---------- 上区：大字频率 ---------- */
    u8g2_SetFont(u, u8g2_font_10x20_tf);
    format_freq_value(value, sizeof(value), st);

    const int w = (int)u8g2_GetStrWidth(u, value);
    /* 右侧留 8px 给 R/S 电平条（两条 2px + 间隔），频率在剩余宽度内居中 */
    const int content_w = OLED_WIDTH - 8;
    int x = (content_w - w) / 2;
    if (x < 0) {
        x = 0;
    }
    u8g2_DrawStr(u, (u8g2_uint_t)x, 20, value);

    if (s_field == FIELD_FREQ) {
        u8g2_SetDrawColor(u, 2);
        if (s_editing) {
            /* 选中后：只反白当前要调的那一位 */
            const int idx = freq_digit_index(st, step_hz_current());
            int cx = x + idx * 10;
            if (cx < 0) {
                cx = 0;
            } else if (cx > content_w - 10) {
                cx = content_w - 10;
            }
            u8g2_DrawBox(u, (u8g2_uint_t)cx, 2, 10, 18);
        } else {
            /* 选中前：整条频率全部反色 */
            u8g2_DrawBox(u, (u8g2_uint_t)x, 2, (u8g2_uint_t)w, 18);
        }
        u8g2_SetDrawColor(u, 1);
    }

    /* ---------- 中区：状态行 ---------- */
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    if (s_scan_active) {
        snprintf(line, sizeof(line), "SCAN %d/%d B%d",
                 (int)s_scan_cap, (int)s_scan_hi, (int)s_scan_best_cap);
    } else if (s_field == FIELD_SET) {
        snprintf(line, sizeof(line), "%s %s  SET",
                 band_name(st->band), ssb_name());
    } else if (s_editing && s_field == FIELD_FREQ) {
        snprintf(line, sizeof(line), "%s %s  STEP %s",
                 band_name(st->band), ssb_name(),
                 step_text(step_hz_current()));
    } else if (s_editing) {
        snprintf(line, sizeof(line), "%s %s  EDIT %s",
                 band_name(st->band), ssb_name(), field_name(s_field));
    } else if (st->band == SI4732_BAND_FM) {
        if (rds_has_ps()) {
            snprintf(line, sizeof(line), "%s %s%s R%u S%u",
                     band_name(st->band), rds_get_ps(),
                     s_muted ? " M" : "",
                     rssi_txt, snr_txt);
        } else {
            snprintf(line, sizeof(line), "%s%s  R%u S%u",
                     band_name(st->band),
                     s_muted ? " M" : "",
                     rssi_txt, snr_txt);
        }
    } else {
        /* AM/SW/LW 显示补丁状态：P:OK = 补丁在跑，P:0 = 未加载/丢失 */
        snprintf(line, sizeof(line), "%s %s P:%s%s R%u S%u",
                 band_name(st->band), ssb_name(),
                 (si4732_get_patch_id() != 0) ? "OK" : "0",
                 s_muted ? " M" : "",
                 rssi_txt, snr_txt);
    }
    u8g2_DrawStr(u, 0, 31, line);

    /* 右侧整屏 R/S 电平条：宽 2px，高 1~64px，底边 y=63；
     * 量程 RSSI 48 / SNR 12，即 R24、S6 正好半屏（32px）。 */
    draw_level_bar(u, 122, 63, st->rssi, 48);
    draw_level_bar(u, 126, 63, st->snr, 12);

    u8g2_DrawHLine(u, 0, 34, OLED_WIDTH);

    /* ---------- 下区：RDS 页 / SET 页 / 3 行 × 2 列字段 ---------- */
    if (s_field == FIELD_RDS) {
        render_rds_page(u);
    } else if (s_field == FIELD_SET) {
        render_set_page(u);
    } else {
        static const field_t left_fields[3] = {
            FIELD_BAND, FIELD_BW, FIELD_BFO,
        };
        static const field_t right_fields[3] = {
            FIELD_VOLUME, FIELD_SSB, FIELD_MUTE,
        };

        for (int row = 0; row < 3; row++) {
        const uint8_t y = (uint8_t)(42 + row * 10);

        for (int col = 0; col < 2; col++) {
            const field_t f = (col == 0) ? left_fields[row] : right_fields[row];
            const uint8_t x = (col == 0) ? 0 : 64;
            const bool selected = (s_field == f);
            char cell[16];

            switch (f) {
            case FIELD_BAND:
                snprintf(cell, sizeof(cell), "BAND %s", band_name(st->band));
                break;
            case FIELD_BW:
                snprintf(cell, sizeof(cell), "BW   %s",
                         bw_text((uint8_t)si4732_ssb_get_bandwidth()));
                break;
            case FIELD_BFO:
                snprintf(cell, sizeof(cell), "BFO %+d", (int)st->bfo_hz);
                break;
            case FIELD_VOLUME:
                snprintf(cell, sizeof(cell), "VOL  %u", (unsigned)st->volume);
                break;
            case FIELD_SSB:
                snprintf(cell, sizeof(cell), "SSB  %s", ssb_name());
                break;
            default:
                snprintf(cell, sizeof(cell), "MUTE %s", s_muted ? "ON" : "OFF");
                break;
            }

            u8g2_DrawStr(u, x, y, cell);

            if (selected) {
                u8g2_SetDrawColor(u, 2);
                if (s_editing) {
                    /* 选中后：反白整个半屏单元格 */
                    u8g2_DrawBox(u, x, (uint8_t)(y - 8), 64, 10);
                } else {
                    /* 选中前：反白第一个字符 */
                    u8g2_DrawBox(u, x, (uint8_t)(y - 8), 6, 10);
                }
                u8g2_SetDrawColor(u, 1);
            }
        }
    }
    }   /* else: FIELD_RDS */

    oled_refresh();
}

/* ============================ UI 变化检测 ============================ */

/* 只把渲染真正用到的字段放进快照，避免 R/S 每秒抖动都整屏刷新 */
typedef struct {
    uint8_t band;
    uint8_t ssb;        /* 0=OFF 1=LSB 2=USB */
    uint8_t field;
    uint8_t step_idx;
    uint32_t freq_khz;
    uint8_t volume;
    uint8_t rssi;
    uint8_t snr;
    bool muted;
    bool editing;
    int16_t bfo;
    uint8_t bw;
    bool patch_ok;
    uint32_t rds_gen;
    bool rds_ps;
    int8_t set_idx;
    uint8_t agc_on;
    uint8_t agc_rate;
    uint8_t am_bw;
    uint8_t antcap_manual;
    uint16_t antcap_value;
    bool scan_active;
    int16_t scan_cap;
} ui_view_t;

static ui_view_t s_last_view;
static bool s_have_view = false;

static ui_view_t make_view(const si4732_status_t *st)
{
    const ui_view_t v = {
        .band = (uint8_t)st->band,
        .ssb = st->ssb_active ? (uint8_t)(st->ssb_usb ? 2 : 1) : 0,
        .field = (uint8_t)s_field,
        .step_idx = s_step_idx,
        .freq_khz = st->freq_khz,
        .volume = st->volume,
        .rssi = st->rssi,
        .snr = st->snr,
        .muted = s_muted,
        .editing = s_editing,
        .bfo = st->bfo_hz,
        .bw = (uint8_t)si4732_ssb_get_bandwidth(),
        .patch_ok = (si4732_get_patch_id() != 0),
        .rds_gen = rds_get_generation(),
        .rds_ps = rds_has_ps(),
        .set_idx = (int8_t)s_set_idx,
        .agc_on = s_agc_on,
        .agc_rate = s_agc_rate,
        .am_bw = s_am_bw,
        .antcap_manual = s_antcap_manual,
        .antcap_value = s_antcap_value,
        .scan_active = s_scan_active,
        .scan_cap = (int16_t)s_scan_cap,
    };
    return v;
}

static bool view_changed(const ui_view_t *a, const ui_view_t *b)
{
    if (a->band != b->band || a->ssb != b->ssb || a->field != b->field ||
        a->step_idx != b->step_idx || a->freq_khz != b->freq_khz ||
        a->volume != b->volume || a->muted != b->muted ||
        a->editing != b->editing || a->bfo != b->bfo ||
        a->bw != b->bw || a->patch_ok != b->patch_ok ||
        a->rds_gen != b->rds_gen || a->rds_ps != b->rds_ps ||
        a->set_idx != b->set_idx || a->agc_on != b->agc_on ||
        a->agc_rate != b->agc_rate || a->am_bw != b->am_bw ||
        a->antcap_manual != b->antcap_manual ||
        a->antcap_value != b->antcap_value ||
        a->scan_active != b->scan_active || a->scan_cap != b->scan_cap) {
        return true;
    }

    /* RSSI/SNR 抖动 1 不刷新，变化 >= 2 才重绘 */
    int dr = (int)a->rssi - (int)b->rssi;
    int ds = (int)a->snr - (int)b->snr;
    if (dr < 0) {
        dr = -dr;
    }
    if (ds < 0) {
        ds = -ds;
    }
    return (dr >= 2 || ds >= 2);
}

static void ui_force_redraw(void)
{
    s_have_view = false;
}

static void ui_task(void *arg)
{
    (void)arg;

    TickType_t last_oled_try = 0;
    uint32_t last_rds_gen = 0;
    TickType_t last_rds_scroll = 0;

    while (1) {
        if (s_game_mode) {
            /* 游戏期间由 game_run() 独占 OLED */
            vTaskDelay(pdMS_TO_TICKS(UI_TASK_PERIOD_MS));
            continue;
        }

        /* 无操作 30 秒：关屏省电；任何操作立即唤醒 */
        const TickType_t now_act = xTaskGetTickCount();
        if ((now_act - s_last_activity) >= pdMS_TO_TICKS(OLED_SLEEP_MS)) {
            if (!s_oled_sleep && oled_get_u8g2() != NULL) {
                s_oled_sleep = true;
                (void)oled_power_save(true);
                ESP_LOGI(TAG, "OLED 自动关屏省电");
            }
            vTaskDelay(pdMS_TO_TICKS(OLED_SLEEP_POLL_MS));
            continue;
        }
        if (s_oled_sleep) {
            s_oled_sleep = false;
            (void)oled_power_save(false);
            ui_force_redraw();
        }

        if (oled_get_u8g2() == NULL) {
            const TickType_t now = xTaskGetTickCount();
            if ((now - last_oled_try) >= pdMS_TO_TICKS(OLED_RETRY_MS)) {
                last_oled_try = now;
                if (oled_init(OLED_I2C_ADDR_DEFAULT) != ESP_OK) {
                    ESP_LOGW(TAG, "OLED 初始化失败，%dms 后重试", OLED_RETRY_MS);
                } else {
                    ui_force_redraw();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(UI_TASK_PERIOD_MS));
            continue;
        }

        si4732_status_t st;
        (void)status_snapshot(&st);

        /* RDS 内容变化时重置 RT 滚动；RDS 页每 500ms 滚动一次 */
        const uint32_t rds_gen = rds_get_generation();
        if (rds_gen != last_rds_gen) {
            last_rds_gen = rds_gen;
            s_rt_scroll = 0;
        }
        if (s_field == FIELD_RDS) {
            const TickType_t now_r = xTaskGetTickCount();
            if ((now_r - last_rds_scroll) >= pdMS_TO_TICKS(500)) {
                last_rds_scroll = now_r;
                s_rt_scroll++;
                s_have_view = false;
            }
        }

        const ui_view_t view = make_view(&st);
        if (!s_have_view || view_changed(&s_last_view, &view)) {
            s_last_view = view;
            s_have_view = true;
            render_ui(&st);
        }

        vTaskDelay(pdMS_TO_TICKS(UI_TASK_PERIOD_MS));
    }
}

/* ============================ 串口调试命令 ============================ */

static void console_print_status(void)
{
    if (!s_radio_ready) {
        ESP_LOGW(TAG, "Si4732 尚未就绪");
        return;
    }

    si4732_status_t st;
    if (si4732_get_status(&st) != ESP_OK) {
        ESP_LOGE(TAG, "读取状态失败");
        return;
    }

    if (st.ssb_active) {
        ESP_LOGI(TAG, "%s %lukHz %s  RSSI %u  SNR %u  VOL %u  BFO %+dHz  BW %s  %s",
                 band_name(st.band), (unsigned long)st.freq_khz,
                 st.ssb_usb ? "USB" : "LSB",
                 (unsigned)st.rssi, (unsigned)st.snr, (unsigned)st.volume,
                 (int)st.bfo_hz,
                 bw_text((uint8_t)si4732_ssb_get_bandwidth()),
                 !st.tuned ? "TUNING" : (st.valid ? "LOCK" : "NO SIGNAL"));
    } else {
        ESP_LOGI(TAG, "%s %lu.%03lu MHz  RSSI %u  SNR %u  VOL %u  %s",
                 band_name(st.band),
                 (unsigned long)(st.freq_khz / 1000),
                 (unsigned long)(st.freq_khz % 1000),
                 (unsigned)st.rssi, (unsigned)st.snr, (unsigned)st.volume,
                 !st.tuned ? "TUNING" : (st.valid ? "LOCK" : "NO SIGNAL"));
    }
}

static void console_set_band(si4732_band_t band)
{
    if (!s_radio_ready) {
        ESP_LOGW(TAG, "Si4732 尚未就绪");
        return;
    }
    band_remember_current();
    if (si4732_set_band(band) != ESP_OK) {
        ESP_LOGE(TAG, "切换波段失败");
        return;
    }
    band_restore_freq(band);
    radio_apply_dsp_settings();
    settings_mark_dirty();
    status_refresh();
    console_print_status();
}

static void console_set_ssb(bool usb)
{
    if (!s_radio_ready) {
        ESP_LOGW(TAG, "Si4732 尚未就绪");
        return;
    }

    if (si4732_get_band() == SI4732_BAND_FM) {
        ESP_LOGI(TAG, "SSB 需要 AM 波段，切换到 SW");
        band_remember_current();
        if (si4732_set_band(SI4732_BAND_SW) != ESP_OK) {
            ESP_LOGE(TAG, "切换到 SW 失败");
            return;
        }
        band_restore_freq(SI4732_BAND_SW);
        radio_apply_dsp_settings();
        settings_mark_dirty();
    }

    if (si4732_ssb_enable(usb) != ESP_OK) {
        ESP_LOGE(TAG, "进入 SSB 失败");
        return;
    }

    s_status_dirty = true;
    status_refresh();
    console_print_status();
}

static void console_help(void)
{
    ESP_LOGI(TAG, "命令: f101100(FM kHz) a1000(MW) s9700(SW) l200(LW)");
    ESP_LOGI(TAG, "      fm/am/sw/lw 切换波段 | v 状态 | vol40 音量 | mute/mute0/mute1");
    ESP_LOGI(TAG, "      usb/lsb 进入 SSB | ssb0 退出 SSB | bfo150 设置BFO(Hz) | bw0..5 带宽");
    ESP_LOGI(TAG, "      agc0/agc1 AGC开关 | agcr0..2 速度 | ambw0..6 AM带宽");
    ESP_LOGI(TAG, "      cap0=自动 capN=手动天线电容 | scan 扫描天线电容");
    ESP_LOGI(TAG, "      i2c/diag 扫描总线 | save 立即保存设置 | fw 读取芯片/补丁版本 | mem 内存");
}

static void console_handle_line(char *line)
{
    while (*line == ' ') {
        line++;
    }
    if (*line == '\0') {
        return;
    }

    if (!strcmp(line, "h") || !strcmp(line, "help")) {
        console_help();
        return;
    }

    if (!strcmp(line, "v")) {
        console_print_status();
        return;
    }

    if (!strcmp(line, "mem")) {
        ESP_LOGI(TAG, "内存: free=%lu B, min_free=%lu B, largest=%lu B, internal=%lu B",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long)esp_get_minimum_free_heap_size(),
                 (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                 (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return;
    }

    if (!strcmp(line, "i2c") || !strcmp(line, "diag")) {
        i2c_scan_report();
        ESP_LOGI(TAG, "Si4732: %s，时钟模式: %s",
                 s_radio_ready ? "已就绪" : "未就绪",
                 si4732_using_crystal() ? "板载晶振" : "外部 RCLK");
        if (s_radio_ready) {
            console_print_status();
        }
        return;
    }

    if (!strcmp(line, "save")) {
        if (s_radio_ready) {
            radio_save_settings();
        }
        return;
    }

    if (!strcmp(line, "fw") || !strcmp(line, "rev")) {
        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 尚未就绪");
            return;
        }
        si4732_firmware_t fw;
        if (si4732_get_firmware(&fw) == ESP_OK) {
            ESP_LOGI(TAG, "PN=0x%02X FW=%u.%u PATCH=0x%04X COMP=0x%04X REV=0x%02X",
                     (unsigned)fw.part_number, (unsigned)fw.fw_major,
                     (unsigned)fw.fw_minor, (unsigned)fw.patch_id,
                     (unsigned)fw.component_id, (unsigned)fw.chip_rev);
        } else {
            ESP_LOGE(TAG, "读取芯片版本失败");
        }
        return;
    }

    if (!strncmp(line, "mute", 4)) {
        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 尚未就绪");
            return;
        }
        bool mute = !s_muted;
        if (line[4] == '0') {
            mute = false;
        } else if (line[4] == '1') {
            mute = true;
        }
        radio_set_mute(mute);
        ESP_LOGI(TAG, "静音 = %s", mute ? "ON" : "OFF");
        status_refresh();
        return;
    }

    if (!strcmp(line, "fm")) { console_set_band(SI4732_BAND_FM); return; }
    if (!strcmp(line, "am")) { console_set_band(SI4732_BAND_AM); return; }
    if (!strcmp(line, "sw")) { console_set_band(SI4732_BAND_SW); return; }
    if (!strcmp(line, "lw")) { console_set_band(SI4732_BAND_LW); return; }

    if (!strcmp(line, "usb")) { console_set_ssb(true); return; }
    if (!strcmp(line, "lsb")) { console_set_ssb(false); return; }

    if (!strcmp(line, "ssb0") || !strcmp(line, "am0")) {
        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 尚未就绪");
            return;
        }
        if (si4732_ssb_disable() == ESP_OK) {
            s_status_dirty = true;
            status_refresh();
            console_print_status();
        }
        return;
    }

    if (!strncmp(line, "bfo", 3)) {
        const int hz = atoi(line + 3);
        if (hz < -16383 || hz > 16383) {
            ESP_LOGW(TAG, "BFO 范围 -16383 ~ 16383 Hz");
            return;
        }
        if (s_radio_ready && si4732_ssb_set_bfo((int16_t)hz) == ESP_OK) {
            ESP_LOGI(TAG, "BFO = %+d Hz", hz);
            status_refresh();
        }
        return;
    }

    if (!strncmp(line, "bw", 2)) {
        const int bw = atoi(line + 2);
        if (bw < 0 || bw > (int)SI4732_SSB_BW_1K0) {
            ESP_LOGW(TAG, "SSB 带宽 0~5");
            return;
        }
        if (si4732_ssb_set_bandwidth((si4732_ssb_bandwidth_t)bw) == ESP_OK) {
            s_band_bw[si4732_get_band()] = (uint8_t)bw;
            ESP_LOGI(TAG, "SSB 音频带宽索引 = %d", bw);
            settings_mark_dirty();
            status_refresh();
        }
        return;
    }

    if (!strncmp(line, "vol", 3)) {
        const int volume = atoi(line + 3);
        if (volume < SI4732_VOLUME_MIN || volume > SI4732_VOLUME_MAX) {
            ESP_LOGW(TAG, "音量范围 0~63");
            return;
        }
        if (s_radio_ready &&
            si4732_set_volume((uint8_t)volume) == ESP_OK) {
            ESP_LOGI(TAG, "音量 = %d", volume);
            settings_mark_dirty();
            status_refresh();
        }
        return;
    }

    if (!strncmp(line, "agcr", 4)) {
        const int rate = atoi(line + 4);
        if (rate < 0 || rate > 2) {
            ESP_LOGW(TAG, "AGC 速度 0=快 1=正常 2=慢");
            return;
        }
        s_agc_rate = (uint8_t)rate;
        radio_apply_dsp_settings();
        settings_mark_dirty();
        ESP_LOGI(TAG, "AGC 速度 = %s（启动 %ums / 释放 %ums）",
                 k_agc_rate_name[rate], k_agc_attack[rate], k_agc_release[rate]);
        return;
    }

    if (!strncmp(line, "agc", 3)) {
        if (line[3] == '0' || line[3] == '1') {
            s_agc_on = (uint8_t)(line[3] - '0');
            radio_apply_dsp_settings();
            settings_mark_dirty();
            ESP_LOGI(TAG, "AGC = %s", s_agc_on ? "ON" : "OFF");
        } else {
            ESP_LOGI(TAG, "AGC = %s，速度 %s（agc0/agc1 切换）",
                     s_agc_on ? "ON" : "OFF", k_agc_rate_name[s_agc_rate]);
        }
        return;
    }

    if (!strncmp(line, "ambw", 4)) {
        const int bw = atoi(line + 4);
        if (bw < 0 || bw > 6) {
            ESP_LOGW(TAG, "AM 带宽 0=6k 1=4k 2=3k 3=2k 4=1k 5=1.8k 6=2.5k");
            return;
        }
        s_am_bw = (uint8_t)bw;
        radio_apply_dsp_settings();
        settings_mark_dirty();
        ESP_LOGI(TAG, "AM 信道滤波 = %s", k_am_bw_name[bw]);
        return;
    }

    if (!strncmp(line, "cap", 3)) {
        const int v = atoi(line + 3);
        const int max = (si4732_get_band() == SI4732_BAND_FM) ? 191 : 143;

        if (v <= 0) {
            s_antcap_manual = 0;
            s_antcap_value = 0;
            ESP_LOGI(TAG, "天线电容 = AUTO");
        } else if (v > max) {
            ESP_LOGW(TAG, "天线电容范围 0~%d（0=AUTO）", max);
            return;
        } else {
            s_antcap_manual = 1;
            s_antcap_value = (uint16_t)v;
            ESP_LOGI(TAG, "天线电容 = %d", v);
        }
        radio_apply_dsp_settings();
        settings_mark_dirty();
        return;
    }

    if (!strcmp(line, "scan")) {
        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 尚未就绪");
            return;
        }
        s_scan_request = true;
        ESP_LOGI(TAG, "已请求天线电容扫描，稍候 ...");
        return;
    }

    if (!strcmp(line, "+") || !strcmp(line, "seek+")) {
        if (s_radio_ready) {
            (void)si4732_seek(true);
            s_band_freq[si4732_get_band()] = si4732_get_frequency();
            settings_mark_dirty();
            status_refresh();
            console_print_status();
        }
        return;
    }
    if (!strcmp(line, "-") || !strcmp(line, "seek-")) {
        if (s_radio_ready) {
            (void)si4732_seek(false);
            s_band_freq[si4732_get_band()] = si4732_get_frequency();
            settings_mark_dirty();
            status_refresh();
            console_print_status();
        }
        return;
    }

    const char band_char = (char)tolower((unsigned char)line[0]);
    if ((band_char == 'f' || band_char == 'a' ||
         band_char == 's' || band_char == 'l') && isdigit((unsigned char)line[1])) {
        uint32_t freq = (uint32_t)strtoul(line + 1, NULL, 10);
        si4732_band_t band = SI4732_BAND_FM;

        switch (band_char) {
        case 'f': band = SI4732_BAND_FM; break;
        case 'a': band = SI4732_BAND_AM; break;
        case 's': band = SI4732_BAND_SW; break;
        default:  band = SI4732_BAND_LW; break;
        }

        if (band == SI4732_BAND_FM && freq < 1000) {
            freq *= 1000;
        }

        if (!s_radio_ready) {
            ESP_LOGW(TAG, "Si4732 尚未就绪");
            return;
        }
        band_remember_current();
        if (si4732_set_band(band) != ESP_OK) {
            ESP_LOGE(TAG, "调谐失败");
            return;
        }
        radio_apply_dsp_settings();
        if (si4732_tune(freq) != ESP_OK) {
            ESP_LOGE(TAG, "调谐失败");
            return;
        }
        s_band_freq[band] = freq;
        settings_mark_dirty();
        s_status_dirty = true;
        status_refresh();
        console_print_status();
        return;
    }

    ESP_LOGW(TAG, "未知命令，输入 h 查看帮助");
}

static void console_task(void *arg)
{
    (void)arg;

    const uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    const esp_err_t err = uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    if (err == ESP_OK) {
        (void)uart_param_config(UART_NUM_0, &cfg);
    } else {
        ESP_LOGW(TAG, "UART0 驱动安装失败(%s)，串口命令不可用", esp_err_to_name(err));
    }

    char line[32];
    size_t len = 0;

    while (1) {
        uint8_t ch = 0;
        const int n = uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY);

        if (n <= 0) {
            /* 驱动未安装或出错时避免忙等 */
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (len > 0) {
                line[len] = '\0';
                console_handle_line(line);
                len = 0;
            }
            continue;
        }
        if (ch == '\b' || ch == 127) {
            if (len > 0) {
                len--;
            }
            continue;
        }
        if (len < sizeof(line) - 1) {
            line[len++] = (char)ch;
        }
    }
}

/* ============================ LED ============================ */

static void led_task(void *arg)
{
    (void)arg;

    led_init();

    while (1) {
        led_set(true);
        vTaskDelay(pdMS_TO_TICKS(LED_ON_MS));
        led_set(false);
        vTaskDelay(pdMS_TO_TICKS(LED_BLINK_PERIOD_MS - LED_ON_MS));
    }
}

/* ============================ 入口 ============================ */

void app_main(void)
{
    ESP_LOGI(TAG, "Si4732 收音机启动（ESP32-C3）");
    ESP_LOGI(TAG, "WiFi/BT 已从固件排除（最小构建），射频保持关闭");

    s_status_lock = xSemaphoreCreateMutex();
    if (s_status_lock == NULL) {
        ESP_LOGE(TAG, "创建状态互斥锁失败");
        return;
    }

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 初始化失败，设置不会保存");
    }

    settings_defaults(&s_boot_settings);
    if (!settings_load(&s_boot_settings)) {
        ESP_LOGI(TAG, "使用默认设置");
    }

    if (rclk_start() != ESP_OK) {
        ESP_LOGE(TAG, "32.768kHz 参考时钟启动失败");
    }

    if (board_i2c_init() != ESP_OK) {
        ESP_LOGE(TAG, "I2C 总线初始化失败");
    }

    /* 清除上一次运行可能留下的总线锁死 */
    (void)board_i2c_bus_reset();
    (void)si4732_reset();
    vTaskDelay(pdMS_TO_TICKS(10));

    i2c_scan_report();

    if (oled_init(OLED_I2C_ADDR_DEFAULT) != ESP_OK) {
        ESP_LOGW(TAG, "OLED 初始化失败");
    }
    if (encoder_init() != ESP_OK) {
        ESP_LOGE(TAG, "编码器初始化失败");
    }

    xTaskCreate(radio_task, "radio", RADIO_TASK_STACK, NULL, RADIO_TASK_PRIO, NULL);
    xTaskCreate(ui_task, "ui", UI_TASK_STACK, NULL, UI_TASK_PRIO, NULL);
    xTaskCreate(console_task, "console", CONSOLE_TASK_STACK, NULL, CONSOLE_TASK_PRIO, NULL);
    xTaskCreate(led_task, "led", LED_TASK_STACK, NULL, LED_TASK_PRIO, NULL);

    note_activity();
    ESP_LOGI(TAG, "任务已创建: radio/ui/console/led");
}
