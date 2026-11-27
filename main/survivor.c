#include "survivor.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "u8g2.h"

#include "encoder.h"
#include "oled_display.h"

/* ============================ 场地 ============================ */

#define FIELD_TOP       8
#define DANGER_Y        53
#define PLAYER_Y        56
#define PLAYER_W        7
#define PLAYER_CX       (s_px + 3)

#define MAX_EN          18
#define MAX_BUL         12
#define MAX_XP          24

#define PI_F            3.14159265f
#define DEG2RAD         (PI_F / 180.0f)

/* ============================ 状态 ============================ */

typedef struct {
    float x, y;
    float vx, vy;
    int hp;
    int type;
    TickType_t slow_until;
    bool alive;
} enemy_t;

typedef struct {
    float x, y;
    float vx, vy;
    int dmg;
    int pierce;
    bool alive;
} bullet_t;

typedef struct {
    float x, y;
    int value;
    TickType_t expire;
    bool alive;
} xp_t;

static enemy_t s_en[MAX_EN];
static bullet_t s_bul[MAX_BUL];
static xp_t s_xp[MAX_XP];

static uint32_t s_rng = 0x9E3779B9u;

static int s_px;                /* 飞船左边缘 0..121 */
static int s_dir;               /* 最近一次移动方向 +1 / -1 */
static int s_hp;
static int s_level;
static int s_exp;
static int s_exp_need;
static int s_kills;
static bool s_over;
static bool s_card_open;
static bool s_boss_pending;
static int s_boss_max;
static int s_cards[3];
static int s_card_sel;

static int s_shields;
static int s_lifesteal_acc;     /* 1/100 点 */

static TickType_t s_invuln_until;
static TickType_t s_dash_ready;
static TickType_t s_last_regen;
static TickType_t s_shield_tick;
static TickType_t s_start;
static TickType_t s_last_spawn;
static TickType_t s_last_fire;
static TickType_t s_last_tick;

static int u_dmg, u_rate, u_multi, u_hp, u_lifesteal, u_regen;
static int u_shieldmax, u_magnet, u_speed, u_pierce, u_crit, u_slow, u_explode;
static int u_homing;
static int u_xprange;

/* ============================ 工具 ============================ */

static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    if (s_rng == 0) {
        s_rng = 0x9E3779B9u;
    }
    return s_rng;
}

static int elapsed_sec(void)
{
    return (int)(((xTaskGetTickCount() - s_start) * portTICK_PERIOD_MS) / 1000);
}

static float dist2(float ax, float ay, float bx, float by)
{
    const float dx = ax - bx;
    const float dy = ay - by;
    return dx * dx + dy * dy;
}

/* 离指定点最近的敌人（用于子弹追踪），没有返回 -1 */
static int nearest_enemy_to(float x, float y)
{
    int best = -1;
    float bd = 1e18f;
    for (int i = 0; i < MAX_EN; i++) {
        if (!s_en[i].alive) {
            continue;
        }
        const float d = dist2(x, y, s_en[i].x, s_en[i].y);
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

/* ============================ 初始化 ============================ */

static void survivor_init(void)
{
    for (int i = 0; i < MAX_EN; i++) {
        s_en[i].alive = false;
    }
    for (int i = 0; i < MAX_BUL; i++) {
        s_bul[i].alive = false;
    }
    for (int i = 0; i < MAX_XP; i++) {
        s_xp[i].alive = false;
    }

    s_rng ^= (uint32_t)xTaskGetTickCount() * 2654435761u;
    if (s_rng == 0) {
        s_rng = 0x9E3779B9u;
    }

    s_px = 60;
    s_dir = 1;
    s_hp = 100;
    s_level = 1;
    s_exp = 0;
    s_exp_need = 5;
    s_kills = 0;
    s_over = false;
    s_card_open = false;
    s_boss_pending = false;
    s_boss_max = 0;
    s_shields = 0;
    s_lifesteal_acc = 0;

    u_dmg = u_rate = u_multi = u_hp = u_lifesteal = u_regen = 0;
    u_shieldmax = u_magnet = u_speed = u_pierce = u_crit = u_slow = u_explode = 0;
    u_homing = 0;
    u_xprange = 0;

    const TickType_t now = xTaskGetTickCount();
    s_start = now;
    s_last_spawn = now;
    s_last_fire = now;
    s_last_tick = now;
    s_last_regen = now;
    s_shield_tick = now + pdMS_TO_TICKS(15000);
    s_invuln_until = 0;
    s_dash_ready = 0;
}

/* ============================ 生成 ============================ */

static int free_enemy_slot(void)
{
    for (int i = 0; i < MAX_EN; i++) {
        if (!s_en[i].alive) {
            return i;
        }
    }
    return -1;
}

static void spawn_enemy(void)
{
    const int slot = free_enemy_slot();
    if (slot < 0) {
        return;
    }

    const int sec = elapsed_sec();
    int type = 0;
    if (sec > 60 && (rnd() % 100) < 18) {
        type = 3;
    } else if (sec > 40 && (rnd() % 100) < 28) {
        type = 2;
    } else if (sec > 20 && (rnd() % 100) < 40) {
        type = 1;
    }

    static const int base_hp[4] = { 5, 10, 15, 25 };
    static const float base_sp[4] = { 0.85f, 0.65f, 0.48f, 0.34f };

    float sp = base_sp[type] + (sec / 120) * 0.04f;
    if (sp > 1.15f) {
        sp = 1.15f;
    }

    s_en[slot].x = (float)(4 + (int)(rnd() % 120));
    s_en[slot].y = (float)FIELD_TOP;
    s_en[slot].vx = ((int)(rnd() % 100) - 50) / 320.0f;
    s_en[slot].vy = sp;
    s_en[slot].hp = base_hp[type] + (sec / 30) * 3;
    s_en[slot].type = type;
    s_en[slot].slow_until = 0;
    s_en[slot].alive = true;
}

/* 每 10 级一个 Boss：从顶部缓慢下降，血量 = 等级 × 10 */
static void spawn_boss(int level)
{
    for (int i = 0; i < MAX_EN; i++) {
        if (s_en[i].alive && s_en[i].type == 4) {
            return;     /* 场上已有一个 Boss */
        }
    }

    const int slot = free_enemy_slot();
    if (slot < 0) {
        return;
    }

    s_en[slot].x = 64.0f;
    s_en[slot].y = 20.0f;
    s_en[slot].vx = 0.0f;
    s_en[slot].vy = 0.12f;
    s_en[slot].hp = level * 10;
    s_en[slot].type = 4;
    s_en[slot].slow_until = 0;
    s_en[slot].alive = true;

    s_boss_max = level * 10;
}

static void spawn_bullet_angle(float ang)
{
    int slot = -1;
    for (int i = 0; i < MAX_BUL; i++) {
        if (!s_bul[i].alive) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return;
    }

    const float px = (float)PLAYER_CX;
    const float py = (float)(PLAYER_Y - 3);

    s_bul[slot].x = px;
    s_bul[slot].y = py;
    s_bul[slot].vx = cosf(ang) * 4.0f;
    s_bul[slot].vy = sinf(ang) * 4.0f;
    s_bul[slot].dmg = 5 + u_dmg * 2;
    s_bul[slot].pierce = 1 + u_pierce;
    s_bul[slot].alive = true;
}

static void fire(void)
{
    const float px = (float)PLAYER_CX;
    const float py = (float)(PLAYER_Y - 3);

    int count = 1 + u_multi;
    if (count > 3) {
        count = 3;
    }

    int used[3] = { -1, -1, -1 };
    int fired = 0;
    float first_ang = 0.0f;
    bool have_first = false;

    for (int s = 0; s < count; s++) {
        int best = -1;
        float bd = 1e18f;
        for (int i = 0; i < MAX_EN; i++) {
            if (!s_en[i].alive) {
                continue;
            }
            bool already = false;
            for (int k = 0; k < s; k++) {
                if (used[k] == i) {
                    already = true;
                    break;
                }
            }
            if (already) {
                continue;
            }
            const float d = dist2(px, py, s_en[i].x, s_en[i].y);
            if (d < bd) {
                bd = d;
                best = i;
            }
        }

        if (best < 0) {
            break;
        }

        used[s] = best;
        const float ang = atan2f(s_en[best].y - py, s_en[best].x - px);
        if (!have_first) {
            first_ang = ang;
            have_first = true;
        }
        spawn_bullet_angle(ang);
        fired++;
    }

    for (int s = fired; s < count; s++) {
        const float off = (s - fired + 1) * 0.22f * ((s & 1) ? -1.0f : 1.0f);
        spawn_bullet_angle(first_ang + off);
    }
}

static void spawn_xp(float x, float y, int value)
{
    for (int i = 0; i < MAX_XP; i++) {
        if (!s_xp[i].alive) {
            s_xp[i].x = x;
            s_xp[i].y = y;
            s_xp[i].value = value;
            s_xp[i].expire = xTaskGetTickCount() + pdMS_TO_TICKS(15000);
            s_xp[i].alive = true;
            return;
        }
    }
}

/* ============================ 伤害 ============================ */

static void open_cards(void);

static void hit_player(int dmg)
{
    const TickType_t now = xTaskGetTickCount();

    if (s_invuln_until > now) {
        return;
    }

    if (s_shields > 0) {
        s_shields--;
        s_invuln_until = now + pdMS_TO_TICKS(600);
        return;
    }

    s_hp -= dmg;
    s_invuln_until = now + pdMS_TO_TICKS(1200);

    if (s_hp <= 0) {
        s_hp = 0;
        s_over = true;
    }
}

static void damage_enemy(int idx, int dmg, bool allow_explode)
{
    if (!s_en[idx].alive) {
        return;
    }

    s_en[idx].hp -= dmg;
    if (s_en[idx].hp > 0) {
        return;
    }

    s_en[idx].alive = false;
    s_kills++;

    static const int xp_val[5] = { 1, 2, 3, 5, 20 };
    spawn_xp(s_en[idx].x, s_en[idx].y, xp_val[s_en[idx].type]);

    if (allow_explode && u_explode > 0 &&
        (int)(rnd() % 100) < 20 * u_explode) {
        const float ex = s_en[idx].x;
        const float ey = s_en[idx].y;
        const int edmg = 10 + 5 * u_explode;
        for (int j = 0; j < MAX_EN; j++) {
            if (j == idx || !s_en[j].alive) {
                continue;
            }
            if (dist2(ex, ey, s_en[j].x, s_en[j].y) < 14.0f * 14.0f) {
                damage_enemy(j, edmg, false);
            }
        }
    }
}

/* ============================ 卡牌 ============================ */

static bool card_available(int id)
{
    switch (id) {
    case 2:  return u_multi < 3;
    case 4:  return u_lifesteal < 10;
    case 8:  return u_speed < 5;
    case 9:  return u_pierce < 3;
    case 10: return u_crit < 5;
    case 13: return u_homing < 3;
    case 14: return u_xprange < 5;
    default: return true;
    }
}

static int card_stack(int id)
{
    switch (id) {
    case 0:  return u_dmg;
    case 1:  return u_rate;
    case 2:  return u_multi;
    case 3:  return u_hp;
    case 4:  return u_lifesteal;
    case 5:  return u_regen;
    case 6:  return u_shieldmax;
    case 7:  return u_magnet;
    case 8:  return u_speed;
    case 9:  return u_pierce;
    case 10: return u_crit;
    case 11: return u_slow;
    case 12: return u_explode;
    case 13: return u_homing;
    default: return u_xprange;
    }
}

static void open_cards(void)
{
    int avail[15];
    int n = 0;
    for (int id = 0; id < 15; id++) {
        if (card_available(id)) {
            avail[n++] = id;
        }
    }

    for (int i = 0; i < 3; i++) {
        s_cards[i] = -1;
        if (n > 0) {
            const int k = (int)(rnd() % (uint32_t)n);
            s_cards[i] = avail[k];
            avail[k] = avail[--n];
        }
    }

    s_card_sel = 0;
    s_card_open = true;
}

static void apply_card(int id)
{
    switch (id) {
    case 0:  u_dmg++; break;
    case 1:  u_rate++; break;
    case 2:  u_multi++; break;
    case 3:  u_hp++; s_hp += 20; break;
    case 4:  u_lifesteal++; break;
    case 5:  u_regen++; break;
    case 6:  u_shieldmax++; s_shields++; break;
    case 7:  u_magnet++; break;
    case 8:  u_speed++; break;
    case 9:  u_pierce++; break;
    case 10: u_crit++; break;
    case 11: u_slow++; break;
    case 12: u_explode++; break;
    case 13: u_homing++; break;
    default: u_xprange++; break;
    }

    if (s_boss_pending) {
        s_boss_pending = false;
        spawn_boss(s_level);
    }

    s_card_open = false;
    s_last_spawn = xTaskGetTickCount();
    s_last_fire = xTaskGetTickCount();
    s_last_tick = xTaskGetTickCount();
}

/* ============================ 更新 ============================ */

static void survivor_tick(void)
{
    const TickType_t now = xTaskGetTickCount();

    if (s_over || s_card_open) {
        return;
    }

    /* 生成 */
    const int sec = elapsed_sec();
    int spawn_ms = 900 - sec * 8;
    if (spawn_ms < 250) {
        spawn_ms = 250;
    }
    if ((now - s_last_spawn) >= pdMS_TO_TICKS(spawn_ms)) {
        s_last_spawn = now;
        spawn_enemy();
    }

    /* 自动射击 */
    int fire_ms = 450 - u_rate * 40;
    if (fire_ms < 120) {
        fire_ms = 120;
    }
    if ((now - s_last_fire) >= pdMS_TO_TICKS(fire_ms)) {
        s_last_fire = now;
        fire();
    }

    /* 玩家子弹 */
    for (int b = 0; b < MAX_BUL; b++) {
        if (!s_bul[b].alive) {
            continue;
        }

        /* 追踪：每帧朝最近敌人转一点角度 */
        const int bt = nearest_enemy_to(s_bul[b].x, s_bul[b].y);
        if (bt >= 0) {
            const float desired = atan2f(s_en[bt].y - s_bul[b].y,
                                         s_en[bt].x - s_bul[b].x);
            float cur = atan2f(s_bul[b].vy, s_bul[b].vx);
            float diff = desired - cur;
            while (diff > PI_F) {
                diff -= 2.0f * PI_F;
            }
            while (diff < -PI_F) {
                diff += 2.0f * PI_F;
            }

            const float max_turn = (10.0f + u_homing * 8.0f) * DEG2RAD;
            if (diff > max_turn) {
                diff = max_turn;
            } else if (diff < -max_turn) {
                diff = -max_turn;
            }

            cur += diff;
            s_bul[b].vx = cosf(cur) * 4.0f;
            s_bul[b].vy = sinf(cur) * 4.0f;
        }

        s_bul[b].x += s_bul[b].vx;
        s_bul[b].y += s_bul[b].vy;

        if (s_bul[b].y < FIELD_TOP - 2 || s_bul[b].y > 64.0f ||
            s_bul[b].x < 0 || s_bul[b].x > 127) {
            s_bul[b].alive = false;
            continue;
        }

        for (int i = 0; i < MAX_EN && s_bul[b].alive; i++) {
            if (!s_en[i].alive) {
                continue;
            }
            const float hit_r = (s_en[i].type == 4) ? 8.0f : 3.0f;
            if (dist2(s_bul[b].x, s_bul[b].y, s_en[i].x, s_en[i].y) > hit_r * hit_r) {
                continue;
            }

            int dmg = s_bul[b].dmg;
            if (u_crit > 0 && (int)(rnd() % 100) < u_crit * 10) {
                dmg *= 2;
            }

            if (u_lifesteal > 0) {
                s_lifesteal_acc += dmg * u_lifesteal * 5;
                while (s_lifesteal_acc >= 100) {
                    s_hp++;
                    s_lifesteal_acc -= 100;
                }
            }

            if (u_slow > 0) {
                s_en[i].slow_until = now + pdMS_TO_TICKS(1500);
            }

            damage_enemy(i, dmg, true);

            s_bul[b].pierce--;
            if (s_bul[b].pierce <= 0) {
                s_bul[b].alive = false;
            }
        }
    }

    /* 敌人移动 / 碰撞 */
    const float px = (float)PLAYER_CX;
    const float py = (float)PLAYER_Y;
    static const int contact_dmg[5] = { 10, 15, 20, 30, 50 };

    for (int i = 0; i < MAX_EN; i++) {
        if (!s_en[i].alive) {
            continue;
        }

        const float slow = (s_en[i].slow_until > now) ? 0.5f : 1.0f;
        s_en[i].x += s_en[i].vx * slow;
        s_en[i].y += s_en[i].vy * slow;

        if (s_en[i].x < 2.0f) {
            s_en[i].x = 2.0f;
            s_en[i].vx = -s_en[i].vx;
        } else if (s_en[i].x > 124.0f) {
            s_en[i].x = 124.0f;
            s_en[i].vx = -s_en[i].vx;
        }

        if (s_en[i].y >= (float)DANGER_Y &&
            fabsf(s_en[i].x - px) <= 5.0f) {
            hit_player(contact_dmg[s_en[i].type]);
            s_en[i].alive = false;
            continue;
        }

        /* Boss 突破危险线：重罚并消失 */
        if (s_en[i].type == 4 && s_en[i].y >= (float)(DANGER_Y + 2)) {
            hit_player(contact_dmg[4]);
            s_en[i].alive = false;
            continue;
        }

        if (s_en[i].y > 64.0f) {
            s_en[i].alive = false;
        }
    }

    /* 经验：向下掉，停在玩家线 */
    const float magnet = 6.0f + u_magnet * 6.0f + u_xprange * 10.0f;
    for (int i = 0; i < MAX_XP; i++) {
        if (!s_xp[i].alive) {
            continue;
        }
        if (s_xp[i].expire != 0 && now >= s_xp[i].expire) {
            s_xp[i].alive = false;
            continue;
        }

        if (s_xp[i].y < (float)(PLAYER_Y + 1)) {
            s_xp[i].y += 0.9f;
        }

        if (dist2(s_xp[i].x, s_xp[i].y, px, py + 2.0f) <= magnet * magnet) {
            s_exp += s_xp[i].value;
            s_xp[i].alive = false;
        }
    }

    if (s_exp >= s_exp_need && !s_card_open) {
        s_exp -= s_exp_need;
        s_level++;
        s_exp_need = 5 + s_level * 3;
        if ((s_level % 10) == 0) {
            s_boss_pending = true;
        }
        open_cards();
    }

    /* 回血 / 护盾 */
    if (u_regen > 0 && now >= s_last_regen) {
        s_hp += 5 * u_regen;
        s_last_regen = now + pdMS_TO_TICKS(10000);
    }

    if (u_shieldmax > 0 && s_shields < u_shieldmax && now >= s_shield_tick) {
        s_shields++;
        s_shield_tick = now + pdMS_TO_TICKS(15000);
    }
}

/* ============================ 绘制 ============================ */

static void draw_enemy(u8g2_t *u, const enemy_t *e)
{
    const int x = (int)e->x;
    const int y = (int)e->y;

    switch (e->type) {
    case 0:
        u8g2_DrawBox(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 2, 2);
        break;
    case 1:
        u8g2_DrawCircle(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 2, U8G2_DRAW_ALL);
        break;
    case 2:
        u8g2_DrawLine(u, x - 1, y - 1, x + 1, y + 1);
        u8g2_DrawLine(u, x - 1, y + 1, x + 1, y - 1);
        break;
    case 3:
        u8g2_DrawBox(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 3, 3);
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawPixel(u, (u8g2_uint_t)(x + 1), (u8g2_uint_t)(y + 1));
        u8g2_SetDrawColor(u, 1);
        break;
    default:    /* Boss */
        u8g2_DrawCircle(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 8, U8G2_DRAW_ALL);
        u8g2_DrawCircle(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 4, U8G2_DRAW_ALL);
        u8g2_DrawDisc(u, (u8g2_uint_t)x, (u8g2_uint_t)y, 2, U8G2_DRAW_ALL);
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawPixel(u, (u8g2_uint_t)(x - 3), (u8g2_uint_t)(y - 3));
        u8g2_DrawPixel(u, (u8g2_uint_t)(x + 3), (u8g2_uint_t)(y - 3));
        u8g2_SetDrawColor(u, 1);
        break;
    }
}

static void draw_player(u8g2_t *u)
{
    /* 朝上的小三角飞船 */
    u8g2_DrawTriangle(u,
                      (int16_t)(s_px + 3), (int16_t)(PLAYER_Y - 2),
                      (int16_t)s_px, (int16_t)(PLAYER_Y + 5),
                      (int16_t)(s_px + 6), (int16_t)(PLAYER_Y + 5));
    u8g2_DrawPixel(u, (u8g2_uint_t)(s_px + 3), (u8g2_uint_t)(PLAYER_Y + 1));
}

static void draw_icon(u8g2_t *u, int id, int cx, int cy)
{
    switch (id) {
    case 0:     /* 伤害 */
        u8g2_DrawLine(u, cx, cy - 7, cx, cy + 5);
        u8g2_DrawLine(u, cx, cy + 5, cx - 3, cy + 2);
        u8g2_DrawLine(u, cx, cy + 5, cx + 3, cy + 2);
        break;
    case 1:     /* 攻速 */
        u8g2_DrawLine(u, cx + 3, cy - 7, cx - 3, cy);
        u8g2_DrawLine(u, cx - 3, cy, cx + 2, cy);
        u8g2_DrawLine(u, cx + 2, cy, cx - 2, cy + 7);
        break;
    case 2:     /* 多重 */
        u8g2_DrawDisc(u, cx - 5, cy, 2, U8G2_DRAW_ALL);
        u8g2_DrawDisc(u, cx, cy - 4, 2, U8G2_DRAW_ALL);
        u8g2_DrawDisc(u, cx + 5, cy, 2, U8G2_DRAW_ALL);
        break;
    case 3:     /* 生命 */
        u8g2_DrawBox(u, cx - 1, cy - 6, 2, 12);
        u8g2_DrawBox(u, cx - 6, cy - 1, 12, 2);
        break;
    case 4:     /* 吸血 */
        u8g2_DrawDisc(u, cx, cy + 2, 3, U8G2_DRAW_ALL);
        u8g2_DrawTriangle(u, cx - 3, cy, cx + 3, cy, cx, cy - 7);
        break;
    case 5:     /* 生命恢复 */
        u8g2_DrawCircle(u, cx, cy, 6, U8G2_DRAW_ALL);
        u8g2_DrawLine(u, cx - 3, cy, cx + 3, cy);
        u8g2_DrawLine(u, cx, cy - 3, cx, cy + 3);
        break;
    case 6:     /* 护盾 */
        u8g2_DrawLine(u, cx - 5, cy - 4, cx + 5, cy - 4);
        u8g2_DrawLine(u, cx - 5, cy - 4, cx - 5, cy + 3);
        u8g2_DrawLine(u, cx + 5, cy - 4, cx + 5, cy + 3);
        u8g2_DrawLine(u, cx - 5, cy + 3, cx, cy + 7);
        u8g2_DrawLine(u, cx + 5, cy + 3, cx, cy + 7);
        break;
    case 7:     /* 磁力 */
        u8g2_DrawCircle(u, cx, cy, 3, U8G2_DRAW_ALL);
        u8g2_DrawCircle(u, cx, cy, 7, U8G2_DRAW_ALL);
        break;
    case 8:     /* 移动速度 */
        u8g2_DrawLine(u, cx - 6, cy - 4, cx - 2, cy);
        u8g2_DrawLine(u, cx - 2, cy, cx - 6, cy + 4);
        u8g2_DrawLine(u, cx + 1, cy - 4, cx + 5, cy);
        u8g2_DrawLine(u, cx + 5, cy, cx + 1, cy + 4);
        break;
    case 9:     /* 穿透 */
        u8g2_DrawCircle(u, cx, cy, 4, U8G2_DRAW_ALL);
        u8g2_DrawLine(u, cx - 8, cy, cx + 8, cy);
        break;
    case 10:    /* 暴击 */
        for (int i = 0; i < 6; i++) {
            const float a = i * 60.0f * DEG2RAD;
            u8g2_DrawLine(u, cx + (int)(3 * cosf(a)), cy + (int)(3 * sinf(a)),
                          cx + (int)(7 * cosf(a)), cy + (int)(7 * sinf(a)));
        }
        break;
    case 11:    /* 减速 */
        u8g2_DrawLine(u, cx, cy - 7, cx, cy + 7);
        u8g2_DrawLine(u, cx - 6, cy - 4, cx + 6, cy + 4);
        u8g2_DrawLine(u, cx - 6, cy + 4, cx + 6, cy - 4);
        break;
    case 12:    /* 爆炸 */
        for (int i = 0; i < 8; i++) {
            const float a = i * 45.0f * DEG2RAD;
            u8g2_DrawLine(u, cx + (int)(2 * cosf(a)), cy + (int)(2 * sinf(a)),
                          cx + (int)(7 * cosf(a)), cy + (int)(7 * sinf(a)));
        }
        break;
    case 13:    /* 追踪 */
        u8g2_DrawLine(u, cx - 7, cy + 5, cx - 2, cy + 7);
        u8g2_DrawLine(u, cx - 2, cy + 7, cx + 3, cy + 4);
        u8g2_DrawLine(u, cx + 3, cy + 4, cx + 6, cy - 2);
        u8g2_DrawLine(u, cx + 6, cy - 2, cx + 2, cy - 1);
        u8g2_DrawLine(u, cx + 6, cy - 2, cx + 4, cy + 2);
        break;
    default:    /* 经验拾取范围 */
        u8g2_DrawCircle(u, cx, cy, 7, U8G2_DRAW_ALL);
        u8g2_DrawCircle(u, cx, cy, 4, U8G2_DRAW_ALL);
        u8g2_DrawPixel(u, (u8g2_uint_t)(cx - 5), (u8g2_uint_t)cy);
        u8g2_DrawPixel(u, (u8g2_uint_t)(cx + 5), (u8g2_uint_t)cy);
        u8g2_DrawPixel(u, (u8g2_uint_t)cx, (u8g2_uint_t)(cy - 5));
        u8g2_DrawPixel(u, (u8g2_uint_t)cx, (u8g2_uint_t)(cy + 5));
        break;
    }
}

static void render_game(u8g2_t *u)
{
    char buf[24];
    const TickType_t now = xTaskGetTickCount();

    u8g2_ClearBuffer(u);
    u8g2_SetFont(u, u8g2_font_4x6_tf);

    snprintf(buf, sizeof(buf), "HP %d", s_hp);
    u8g2_DrawStr(u, 0, 6, buf);

    snprintf(buf, sizeof(buf), "L%d", s_level);
    u8g2_DrawStr(u, 112, 6, buf);

    if (u_shieldmax > 0) {
        snprintf(buf, sizeof(buf), "S%d", s_shields);
        u8g2_DrawStr(u, 112, 14, buf);
    }

    /* 经验条 */
    u8g2_DrawFrame(u, 36, 1, 68, 4);
    if (s_exp_need > 0) {
        int w = (s_exp * 64) / s_exp_need;
        if (w > 64) {
            w = 64;
        }
        if (w > 0) {
            u8g2_DrawBox(u, 38, 2, (u8g2_uint_t)w, 2);
        }
    }

    /* 冲刺冷却 */
    int dash_pct = 100;
    if (s_dash_ready > now) {
        const int left = (int)((s_dash_ready - now) * 100 /
                               pdMS_TO_TICKS(4000));
        dash_pct = 100 - left;
        if (dash_pct < 0) {
            dash_pct = 0;
        }
    }
    u8g2_DrawFrame(u, 0, 9, 20, 3);
    u8g2_DrawBox(u, 1, 10, (u8g2_uint_t)(18 * dash_pct / 100), 1);

    /* 场地边界与危险线 */
    u8g2_DrawHLine(u, 0, FIELD_TOP - 1, 128);
    u8g2_DrawHLine(u, 0, DANGER_Y, 128);

    /* 经验点（闪烁） */
    if ((now / pdMS_TO_TICKS(300)) & 1) {
        for (int i = 0; i < MAX_XP; i++) {
            if (s_xp[i].alive) {
                u8g2_DrawPixel(u, (u8g2_uint_t)s_xp[i].x,
                               (u8g2_uint_t)s_xp[i].y);
            }
        }
    }

    /* 敌人 */
    for (int i = 0; i < MAX_EN; i++) {
        if (s_en[i].alive) {
            draw_enemy(u, &s_en[i]);
        }
    }

    /* 子弹 */
    for (int i = 0; i < MAX_BUL; i++) {
        if (s_bul[i].alive) {
            u8g2_DrawPixel(u, (u8g2_uint_t)s_bul[i].x,
                           (u8g2_uint_t)s_bul[i].y);
        }
    }

    draw_player(u);

    /* Boss 血条 */
    for (int i = 0; i < MAX_EN; i++) {
        if (s_en[i].alive && s_en[i].type == 4 && s_boss_max > 0) {
            int w = s_en[i].hp * 96 / s_boss_max;
            if (w < 0) {
                w = 0;
            }
            u8g2_DrawFrame(u, 16, 8, 98, 5);
            if (w > 0) {
                u8g2_DrawBox(u, 17, 9, (u8g2_uint_t)w, 3);
            }
            break;
        }
    }

    if (s_over) {
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawBox(u, 30, 16, 68, 40);
        u8g2_SetDrawColor(u, 1);

        u8g2_DrawDisc(u, 64, 28, 8, U8G2_DRAW_ALL);
        u8g2_SetDrawColor(u, 0);
        u8g2_DrawDisc(u, 60, 26, 2, U8G2_DRAW_ALL);
        u8g2_DrawDisc(u, 68, 26, 2, U8G2_DRAW_ALL);
        u8g2_DrawBox(u, 59, 31, 11, 3);
        u8g2_SetDrawColor(u, 1);

        /* 重开 / 退出 */
        u8g2_DrawTriangle(u, 40, 44, 40, 54, 48, 49);
        u8g2_DrawFrame(u, 84, 44, 8, 10);
        u8g2_DrawLine(u, 80, 49, 92, 49);
    }

    oled_refresh();
}

static void render_cards(u8g2_t *u)
{
    u8g2_ClearBuffer(u);

    for (int i = 0; i < 3; i++) {
        const int x = 2 + i * 42;
        const int y = 12;

        if (i == s_card_sel) {
            u8g2_DrawFrame(u, x - 1, y - 1, 40, 46);
            u8g2_DrawFrame(u, x, y, 38, 44);
        } else {
            u8g2_DrawFrame(u, x, y, 38, 44);
        }

        const int id = s_cards[i];
        if (id >= 0) {
            draw_icon(u, id, x + 19, y + 17);

            const int st = card_stack(id);
            int pips = st;
            if (pips > 5) {
                pips = 5;
            }
            for (int k = 0; k < pips; k++) {
                u8g2_DrawDisc(u, (u8g2_uint_t)(x + 8 + k * 5),
                              (u8g2_uint_t)(y + 38), 1, U8G2_DRAW_ALL);
            }
        }
    }

    u8g2_DrawLine(u, 44, 60, 38, 57);
    u8g2_DrawLine(u, 44, 60, 38, 63);
    u8g2_DrawLine(u, 54, 60, 60, 57);
    u8g2_DrawLine(u, 54, 60, 60, 63);
    u8g2_DrawCircle(u, 78, 60, 3, U8G2_DRAW_ALL);

    oled_refresh();
}

/* ============================ 主循环 ============================ */

bool survivor_run(void)
{
    survivor_init();
    int32_t last = encoder_get_count();

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t cnt = encoder_get_count();
        const int32_t delta = cnt - last;
        last = cnt;

        if (ev & ENCODER_EVENT_SW_HOLD10) {
            return true;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            return false;
        }

        u8g2_t *u = oled_get_u8g2();

        if (s_card_open) {
            if (delta > 0) {
                s_card_sel = (s_card_sel + 1) % 3;
            } else if (delta < 0) {
                s_card_sel = (s_card_sel + 2) % 3;
            }
            if (ev & ENCODER_EVENT_SW_SHORT) {
                apply_card(s_cards[s_card_sel]);
            }
            if (u != NULL) {
                render_cards(u);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (s_over) {
            if (ev & ENCODER_EVENT_SW_SHORT) {
                survivor_init();
                last = encoder_get_count();
            }
            if (u != NULL) {
                render_game(u);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        const TickType_t now = xTaskGetTickCount();

        /* 短按：水平冲刺 */
        if ((ev & ENCODER_EVENT_SW_SHORT) && now >= s_dash_ready) {
            s_px += s_dir * 24;
            if (s_px < 0) {
                s_px = 0;
            } else if (s_px > 121) {
                s_px = 121;
            }
            s_invuln_until = now + pdMS_TO_TICKS(400);
            s_dash_ready = now + pdMS_TO_TICKS(4000);
        }

        if (delta != 0) {
            const int step = 4 + u_speed;
            s_px += delta * step;
            if (s_px < 0) {
                s_px = 0;
            } else if (s_px > 121) {
                s_px = 121;
            }
            s_dir = delta > 0 ? 1 : -1;
        }

        if ((now - s_last_tick) >= pdMS_TO_TICKS(30)) {
            s_last_tick = now;
            survivor_tick();
        }

        if (u != NULL) {
            render_game(u);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
