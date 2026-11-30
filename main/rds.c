#include "rds.h"

#include <string.h>

#include "esp_err.h"

#include "si4732.h"

static char s_ps[9] = "        ";
static char s_rt[65];
static uint16_t s_pi;
static uint8_t s_pty;
static uint8_t s_ps_mask;
static uint8_t s_text_ab = 0xFF;
static uint8_t s_sync = 0;
static uint8_t s_fifo = 0;
static uint32_t s_gen = 1;

static char rds_char(uint16_t c)
{
    const uint8_t v = (uint8_t)(c & 0xFF);
    return (v >= 0x20 && v <= 0x7E) ? (char)v : ' ';
}

void rds_reset(void)
{
    memset(s_ps, ' ', 8);
    s_ps[8] = '\0';
    memset(s_rt, 0, sizeof(s_rt));
    s_pi = 0;
    s_pty = 0;
    s_ps_mask = 0;
    s_text_ab = 0xFF;
    s_gen++;
}

static void rds_handle(const uint16_t b[4])
{
    const uint16_t A = b[0];
    const uint16_t B = b[1];
    const uint16_t C = b[2];
    const uint16_t D = b[3];

    const int gt = (B >> 12) & 0x0F;
    const int ver = (B >> 11) & 0x01;
    const int pty = (B >> 5) & 0x1F;

    bool changed = false;

    if (A != 0 && A != s_pi) {
        s_pi = A;
        memset(s_ps, ' ', 8);
        s_ps[8] = '\0';
        s_ps_mask = 0;
        memset(s_rt, 0, sizeof(s_rt));
        s_text_ab = 0xFF;
        changed = true;
    }

    if ((uint8_t)pty != s_pty) {
        s_pty = (uint8_t)pty;
        changed = true;
    }

    if (gt == 0) {
        /* 0A/0B：PS，8 字符，D 高/低字节为 2 个字符 */
        const int addr = B & 0x03;
        const int pos = addr * 2;
        const char c0 = rds_char(D >> 8);
        const char c1 = rds_char(D);

        if (s_ps[pos] != c0 || s_ps[pos + 1] != c1) {
            s_ps[pos] = c0;
            s_ps[pos + 1] = c1;
            changed = true;
        }
        s_ps_mask |= (uint8_t)(1u << addr);
    } else if (gt == 2) {
        /* 2A/2B：RadioText */
        const int ab = (B >> 4) & 0x01;
        if ((uint8_t)ab != s_text_ab) {
            s_text_ab = (uint8_t)ab;
            memset(s_rt, 0, sizeof(s_rt));
            changed = true;
        }

        const int addr = B & 0x0F;
        char chars[4];
        int count = 0;

        if (ver == 0) {
            /* 2A：C、D 共 4 个字符 */
            chars[0] = rds_char(C >> 8);
            chars[1] = rds_char(C);
            chars[2] = rds_char(D >> 8);
            chars[3] = rds_char(D);
            count = 4;
        } else {
            /* 2B：只有 D，共 2 个字符 */
            chars[0] = rds_char(D >> 8);
            chars[1] = rds_char(D);
            count = 2;
        }

        const int pos = addr * (ver == 0 ? 4 : 2);
        for (int i = 0; i < count && pos + i < (int)sizeof(s_rt) - 1; i++) {
            if (s_rt[pos + i] != chars[i]) {
                s_rt[pos + i] = chars[i];
                changed = true;
            }
        }
    }

    if (changed) {
        s_gen++;
    }
}

void rds_poll(void)
{
    /* 一次最多读 5 组，避免长时间占用 I2C */
    for (int n = 0; n < 5; n++) {
        uint16_t b[4] = {0};
        uint8_t ble = 0;
        uint8_t fifo = 0;
        uint8_t flags = 0;

        const esp_err_t err = si4732_rds_read(b, &ble, &fifo, &flags);
        s_fifo = fifo;
        s_sync = (uint8_t)(flags & 0x01);

        if (err != ESP_OK) {
            break;
        }
        rds_handle(b);
    }
}

bool rds_has_ps(void)
{
    return (s_ps_mask == 0x0F) && (s_pi != 0);
}

bool rds_is_synced(void)
{
    return s_sync != 0;
}

uint8_t rds_get_fifo(void)
{
    return s_fifo;
}

const char *rds_get_ps(void)
{
    return s_ps;
}

const char *rds_get_rt(void)
{
    return s_rt;
}

uint16_t rds_get_pi(void)
{
    return s_pi;
}

uint8_t rds_get_pty(void)
{
    return s_pty;
}

uint32_t rds_get_generation(void)
{
    return s_gen;
}
