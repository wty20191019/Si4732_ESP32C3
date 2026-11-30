#include "settings.h"

#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

#include "si4732.h"

static const char *TAG = "SETTINGS";

#define KEY_BAND    "band"
#define KEY_FREQ    "freq"
#define KEY_VOLUME  "vol"
#define KEY_MUTE    "mute"
#define KEY_BW      "bw"
#define KEY_AGC     "agc"
#define KEY_AGCR    "agcr"
#define KEY_AMBW    "ambw"
#define KEY_ACAPMAN "acapman"
#define KEY_ACAP    "acap"

#define SETTINGS_DEFAULT_BAND       0           /* FM */
#define SETTINGS_DEFAULT_FREQ_KHZ   101100      /* 101.1 MHz */
#define SETTINGS_DEFAULT_VOLUME     30

/* 各波段默认频率（kHz） */
static const uint32_t k_default_freq[SETTINGS_BAND_COUNT] = {
    101100,  /* FM 101.1 MHz */
    1000,    /* MW 1000 kHz */
    9700,    /* SW 9.7 MHz */
    200,     /* LW 200 kHz */
};

static const uint8_t k_default_bw[SETTINGS_BAND_COUNT] = { 2, 2, 2, 2 };

void settings_defaults(radio_settings_t *s)
{
    s->band = SETTINGS_DEFAULT_BAND;
    s->volume = SETTINGS_DEFAULT_VOLUME;
    s->mute = false;

    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        s->band_freq[i] = k_default_freq[i];
        s->band_bw[i] = k_default_bw[i];
    }

    s->freq_khz = s->band_freq[s->band];
    s->bw = s->band_bw[s->band];

    s->agc_on = 1;
    s->agc_rate = 1;       /* 正常：4ms / 140ms */
    s->am_bw = 2;          /* 3 kHz */
    s->antcap_manual = 0;  /* 自动 */
    s->antcap_value = 0;
}

bool settings_load(radio_settings_t *s)
{
    nvs_handle_t handle;
    if (nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }

    uint8_t band = s->band;
    uint32_t legacy_freq = s->freq_khz;
    uint8_t volume = s->volume;
    uint8_t mute = s->mute ? 1 : 0;
    uint8_t legacy_bw = s->bw;
    uint8_t agc_on = s->agc_on;
    uint8_t agc_rate = s->agc_rate;
    uint8_t am_bw = s->am_bw;
    uint8_t acapman = s->antcap_manual;
    uint16_t acap = s->antcap_value;
    bool found = false;
    bool legacy_freq_found = false;
    bool legacy_bw_found = false;

    if (nvs_get_u8(handle, KEY_BAND, &band) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u32(handle, KEY_FREQ, &legacy_freq) == ESP_OK) {
        found = true;
        legacy_freq_found = true;
    }
    if (nvs_get_u8(handle, KEY_VOLUME, &volume) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u8(handle, KEY_MUTE, &mute) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u8(handle, KEY_BW, &legacy_bw) == ESP_OK) {
        found = true;
        legacy_bw_found = true;
    }
    if (nvs_get_u8(handle, KEY_AGC, &agc_on) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u8(handle, KEY_AGCR, &agc_rate) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u8(handle, KEY_AMBW, &am_bw) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u8(handle, KEY_ACAPMAN, &acapman) == ESP_OK) {
        found = true;
    }
    if (nvs_get_u16(handle, KEY_ACAP, &acap) == ESP_OK) {
        found = true;
    }

    uint32_t band_freq[SETTINGS_BAND_COUNT];
    uint8_t band_bw[SETTINGS_BAND_COUNT];
    bool freq_key_found[SETTINGS_BAND_COUNT];
    bool bw_key_found[SETTINGS_BAND_COUNT];

    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        char key[8];

        snprintf(key, sizeof(key), "f%d", i);
        band_freq[i] = k_default_freq[i];
        freq_key_found[i] = (nvs_get_u32(handle, key, &band_freq[i]) == ESP_OK);
        if (freq_key_found[i]) {
            found = true;
        }

        snprintf(key, sizeof(key), "b%d", i);
        band_bw[i] = k_default_bw[i];
        bw_key_found[i] = (nvs_get_u8(handle, key, &band_bw[i]) == ESP_OK);
        if (bw_key_found[i]) {
            found = true;
        }
    }

    nvs_close(handle);

    /* 简单合法性检查 */
    if (band >= SETTINGS_BAND_COUNT) {
        band = SETTINGS_DEFAULT_BAND;
    }
    if (volume > 63) {
        volume = SETTINGS_DEFAULT_VOLUME;
    }

    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        uint32_t min_khz = 0, max_khz = 0, default_khz = 0;
        si4732_band_info((si4732_band_t)i, &min_khz, &max_khz, NULL, &default_khz);

        if (band_freq[i] < min_khz || band_freq[i] > max_khz) {
            band_freq[i] = default_khz;
        }
        if (band_bw[i] > 5) {
            band_bw[i] = k_default_bw[i];
        }
    }

    /* 旧版本只存了一个 freq/bw：迁移到当前波段 */
    if (legacy_freq_found && !freq_key_found[band]) {
        uint32_t min_khz = 0, max_khz = 0;
        si4732_band_info((si4732_band_t)band, &min_khz, &max_khz, NULL, NULL);
        if (legacy_freq >= min_khz && legacy_freq <= max_khz) {
            band_freq[band] = legacy_freq;
        }
    }
    if (legacy_bw_found && !bw_key_found[band] && legacy_bw <= 5) {
        band_bw[band] = legacy_bw;
    }

    if (agc_on > 1) {
        agc_on = 1;
    }
    if (agc_rate > 2) {
        agc_rate = 1;
    }
    if (am_bw > 6) {
        am_bw = 2;
    }
    if (acapman > 1) {
        acapman = 0;
    }
    if (acap > 6143) {
        acap = 0;
    }

    s->band = band;
    s->volume = volume;
    s->mute = (mute != 0);
    for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
        s->band_freq[i] = band_freq[i];
        s->band_bw[i] = band_bw[i];
    }
    s->freq_khz = s->band_freq[band];
    s->bw = s->band_bw[band];
    s->agc_on = agc_on;
    s->agc_rate = agc_rate;
    s->am_bw = am_bw;
    s->antcap_manual = acapman;
    s->antcap_value = acap;

    if (found) {
        ESP_LOGI(TAG, "读取设置: band=%u vol=%u mute=%d", (unsigned)s->band,
                 (unsigned)s->volume, (int)s->mute);
        for (int i = 0; i < SETTINGS_BAND_COUNT; i++) {
            ESP_LOGI(TAG, "  波段 %d: %lukHz，BW=%u", i,
                     (unsigned long)s->band_freq[i], (unsigned)s->band_bw[i]);
        }
    }
    return found;
}

bool settings_save(const radio_settings_t *s)
{
    nvs_handle_t handle;
    if (nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }

    esp_err_t err = nvs_set_u8(handle, KEY_BAND, s->band);
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, KEY_FREQ, s->freq_khz);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_VOLUME, s->volume);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_MUTE, s->mute ? 1 : 0);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_BW, s->bw);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_AGC, s->agc_on);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_AGCR, s->agc_rate);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_AMBW, s->am_bw);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, KEY_ACAPMAN, s->antcap_manual);
    }
    if (err == ESP_OK) {
        err = nvs_set_u16(handle, KEY_ACAP, s->antcap_value);
    }

    for (int i = 0; i < SETTINGS_BAND_COUNT && err == ESP_OK; i++) {
        char key[8];

        snprintf(key, sizeof(key), "f%d", i);
        err = nvs_set_u32(handle, key, s->band_freq[i]);

        if (err == ESP_OK) {
            snprintf(key, sizeof(key), "b%d", i);
            err = nvs_set_u8(handle, key, s->band_bw[i]);
        }
    }

    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err == ESP_OK;
}
