#include "calc.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "u8g2.h"

#include "encoder.h"
#include "oled_display.h"
#include "tinyexpr.h"

/* ============================ 键盘布局 ============================ */

#define CALC_EXPR_MAX    96
#define CALC_RESULT_MAX  32
#define CALC_PI          3.14159265358979323846

#define CALC_COLS        5
#define CALC_VIS_ROWS    3
#define CALC_CELL_H      12
#define CALC_KB_TOP      23
#define CALC_KB_W        128

typedef enum {
    ACT_INSERT = 0,
    ACT_EVAL,
    ACT_DEL,
    ACT_CLEAR,
    ACT_ANGLE,
    ACT_MPLUS,
    ACT_MMINUS,
    ACT_MC,
} calc_action_t;

typedef struct {
    const char *label;      /* 键帽文字 */
    const char *insert;     /* 插入表达式的文本；动作键为 NULL */
    uint8_t action;         /* calc_action_t */
} calc_key_t;

/* 5 列 × 11 行，共 55 键；屏幕一次显示 3 行，选中项走到边缘时上下滚动。
 * 顺序按“数字/四则 → 科学函数 → 内存”排，长标签控制在 4 个字符以内。 */
static const calc_key_t k_keys[] = {
    /* 0 */ { "7", "7", ACT_INSERT }, { "8", "8", ACT_INSERT }, { "9", "9", ACT_INSERT }, { "/", "/", ACT_INSERT }, { "C", NULL, ACT_CLEAR },
    /* 1 */ { "4", "4", ACT_INSERT }, { "5", "5", ACT_INSERT }, { "6", "6", ACT_INSERT }, { "*", "*", ACT_INSERT }, { "DEL", NULL, ACT_DEL },
    /* 2 */ { "1", "1", ACT_INSERT }, { "2", "2", ACT_INSERT }, { "3", "3", ACT_INSERT }, { "-", "-", ACT_INSERT }, { "(", "(", ACT_INSERT },
    /* 3 */ { "0", "0", ACT_INSERT }, { ".", ".", ACT_INSERT }, { "=", NULL, ACT_EVAL }, { "+", "+", ACT_INSERT }, { ")", ")", ACT_INSERT },
    /* 4 */ { "^", "^", ACT_INSERT }, { ",", ",", ACT_INSERT }, { "MOD", "%", ACT_INSERT }, { "SIN", "sin(", ACT_INSERT }, { "COS", "cos(", ACT_INSERT },
    /* 5 */ { "TAN", "tan(", ACT_INSERT }, { "ASIN", "asin(", ACT_INSERT }, { "ACOS", "acos(", ACT_INSERT }, { "ATAN", "atan(", ACT_INSERT }, { "SINH", "sinh(", ACT_INSERT },
    /* 6 */ { "COSH", "cosh(", ACT_INSERT }, { "TANH", "tanh(", ACT_INSERT }, { "ASNH", "asinh(", ACT_INSERT }, { "ACSH", "acosh(", ACT_INSERT }, { "ATNH", "atanh(", ACT_INSERT },
    /* 7 */ { "LOG", "log(", ACT_INSERT }, { "LN", "ln(", ACT_INSERT }, { "SQRT", "sqrt(", ACT_INSERT }, { "CBRT", "cbrt(", ACT_INSERT }, { "ABS", "abs(", ACT_INSERT },
    /* 8 */ { "EXP", "exp(", ACT_INSERT }, { "X^2", "^2", ACT_INSERT }, { "X^3", "^3", ACT_INSERT }, { "X^-1", "^-1", ACT_INSERT }, { "N!", "fac(", ACT_INSERT },
    /* 9 */ { "NPR", "npr(", ACT_INSERT }, { "NCR", "ncr(", ACT_INSERT }, { "PI", "pi", ACT_INSERT }, { "E", "e", ACT_INSERT }, { "DEG", NULL, ACT_ANGLE },
    /* 10 */ { "M+", NULL, ACT_MPLUS }, { "M-", NULL, ACT_MMINUS }, { "MR", "M", ACT_INSERT }, { "MC", NULL, ACT_MC }, { "ANS", "Ans", ACT_INSERT },
    /* 11 */ { "EE", "E", ACT_INSERT }, { "10^", "10^", ACT_INSERT }, { "FLR", "floor(", ACT_INSERT }, { "CEIL", "ceil(", ACT_INSERT }, { "RND", "round(", ACT_INSERT },
};

#define CALC_KEY_COUNT ((int)(sizeof(k_keys) / sizeof(k_keys[0])))
#define CALC_TOTAL_ROWS ((CALC_KEY_COUNT + CALC_COLS - 1) / CALC_COLS)

/* ============================ 状态 ============================ */

static char s_expr[CALC_EXPR_MAX];
static char s_result[CALC_RESULT_MAX];
static bool s_show_result;
static bool s_error;

static double s_ans;        /* 上一次 = 的结果 */
static double s_mem;        /* M 内存 */
static bool s_deg = true;   /* true = 角度制，false = 弧度制 */

static int s_sel;           /* 当前键索引 */
static int s_top;           /* 键盘滚动窗口的第一行 */

/* ============================ 角度 / 数学函数 ============================ */

static double to_rad(double x)
{
    return s_deg ? (x * CALC_PI / 180.0) : x;
}

static double from_rad(double x)
{
    return s_deg ? (x * 180.0 / CALC_PI) : x;
}

/* 自定义同名函数会覆盖 tinyexpr 内置函数（lookup 先查用户变量）。
 * 这样 sin(30) 在 DEG 模式下直接得到 0.5，符合 Casio 习惯。 */
static double f_sin(double x)  { return sin(to_rad(x)); }
static double f_cos(double x)  { return cos(to_rad(x)); }
static double f_tan(double x)  { return tan(to_rad(x)); }
static double f_asin(double x) { return from_rad(asin(x)); }
static double f_acos(double x) { return from_rad(acos(x)); }
static double f_atan(double x) { return from_rad(atan(x)); }

static double f_asinh(double x) { return asinh(x); }
static double f_acosh(double x) { return acosh(x); }
static double f_atanh(double x) { return atanh(x); }
static double f_cbrt(double x)  { return cbrt(x); }
static double f_round(double x) { return round(x); }

static const te_variable k_calc_vars[] = {
    { "sin", f_sin, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "cos", f_cos, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "tan", f_tan, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "asin", f_asin, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "acos", f_acos, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "atan", f_atan, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "asinh", f_asinh, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "acosh", f_acosh, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "atanh", f_atanh, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "cbrt", f_cbrt, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "round", f_round, TE_FUNCTION1 | TE_FLAG_PURE, 0 },
    { "Ans", &s_ans, TE_VARIABLE, 0 },
    { "M", &s_mem, TE_VARIABLE, 0 },
};

#define CALC_VAR_COUNT ((int)(sizeof(k_calc_vars) / sizeof(k_calc_vars[0])))

/* ============================ 表达式编辑 ============================ */

static void expr_append(const char *text)
{
    const size_t used = strlen(s_expr);
    const size_t add = strlen(text);

    if (used + add >= sizeof(s_expr)) {
        return;
    }
    memcpy(s_expr + used, text, add + 1);
}

static void expr_backspace(void)
{
    const size_t len = strlen(s_expr);
    if (len > 0) {
        s_expr[len - 1] = '\0';
    }
}

/* 判断插入后是否应该开始一条新表达式：
 * 数字、小数点、左括号、函数名、常量都算新表达式；
 * 运算符、右括号、逗号则继续当前结果。 */
static bool starts_new_expr(const char *text)
{
    const char c = text[0];

    if (isdigit((unsigned char)c) || c == '.' || c == '(') {
        return true;
    }
    return isalpha((unsigned char)c) != 0;
}

static void expr_insert(const char *text)
{
    if (s_show_result) {
        /* Casio 习惯：按完 = 再按数字 → 重新开始；
         * 按运算符 → 用 Ans 继续算。 */
        if (starts_new_expr(text)) {
            s_expr[0] = '\0';
        } else {
            strcpy(s_expr, "Ans");
        }
        s_show_result = false;
        s_result[0] = '\0';
    }
    s_error = false;
    expr_append(text);
}

/* ============================ 求值 / 内存 ============================ */

static void format_number(double v, char *out, size_t out_len)
{
    if (isinf(v)) {
        snprintf(out, out_len, "%sINF", v < 0 ? "-" : "");
        return;
    }
    if (isnan(v)) {
        snprintf(out, out_len, "MATH ERR");
        return;
    }

    if (v == 0.0) {
        v = 0.0;    /* 消除 -0 */
    }

    const double a = fabs(v);
    if (a != 0.0 && (a >= 1e10 || a < 1e-9)) {
        snprintf(out, out_len, "%.6E", v);
    } else {
        snprintf(out, out_len, "%.10g", v);
    }
}

static bool eval_text(const char *text, double *out)
{
    int err = 0;
    te_expr *n = te_compile(text, k_calc_vars, CALC_VAR_COUNT, &err);
    if (n == NULL) {
        return false;
    }

    const double v = te_eval(n);
    te_free(n);

    if (isnan(v)) {
        return false;
    }
    *out = v;
    return true;
}

static void calc_eval(void)
{
    if (s_expr[0] == '\0') {
        return;
    }

    /* 与 Casio 一样，按 = 时自动补齐未闭合的右括号 */
    int depth = 0;
    for (const char *p = s_expr; *p != '\0'; p++) {
        if (*p == '(') {
            depth++;
        } else if (*p == ')' && depth > 0) {
            depth--;
        }
    }
    while (depth-- > 0) {
        expr_append(")");
    }

    int err = 0;
    te_expr *n = te_compile(s_expr, k_calc_vars, CALC_VAR_COUNT, &err);
    if (n == NULL) {
        s_error = true;
        s_show_result = true;
        snprintf(s_result, sizeof(s_result), "ERR @%d", err);
        return;
    }

    const double v = te_eval(n);
    te_free(n);

    if (isnan(v)) {
        s_error = true;
        s_show_result = true;
        snprintf(s_result, sizeof(s_result), "MATH ERR");
        return;
    }

    s_ans = v;
    s_error = false;
    s_show_result = true;
    format_number(v, s_result, sizeof(s_result));
}

static void calc_memory(double sign)
{
    double v = s_ans;

    if (s_expr[0] != '\0') {
        double cur;
        if (eval_text(s_expr, &cur)) {
            v = cur;
        }
    }

    if (isfinite(v)) {
        s_mem += sign * v;
    }
}

static void calc_activate(const calc_key_t *key)
{
    switch (key->action) {
    case ACT_INSERT:
        expr_insert(key->insert);
        break;
    case ACT_EVAL:
        calc_eval();
        break;
    case ACT_DEL:
        s_show_result = false;
        s_error = false;
        expr_backspace();
        break;
    case ACT_CLEAR:
        s_expr[0] = '\0';
        s_result[0] = '\0';
        s_show_result = false;
        s_error = false;
        break;
    case ACT_ANGLE:
        s_deg = !s_deg;
        break;
    case ACT_MPLUS:
        calc_memory(1.0);
        break;
    case ACT_MMINUS:
        calc_memory(-1.0);
        break;
    case ACT_MC:
        s_mem = 0.0;
        break;
    default:
        break;
    }
}

/* ============================ 显示 ============================ */

static const char *key_label(const calc_key_t *key)
{
    if (key->action == ACT_ANGLE) {
        return s_deg ? "DEG" : "RAD";
    }
    return key->label;
}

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

static void calc_render(void)
{
    u8g2_t *u = oled_get_u8g2();
    if (u == NULL) {
        return;
    }

    /* 选中项越界时修正 */
    if (s_sel < 0 || s_sel >= CALC_KEY_COUNT) {
        s_sel = 0;
    }

    const int sel_row = s_sel / CALC_COLS;
    if (sel_row < s_top) {
        s_top = sel_row;
    } else if (sel_row >= s_top + CALC_VIS_ROWS) {
        s_top = sel_row - CALC_VIS_ROWS + 1;
    }
    if (s_top > CALC_TOTAL_ROWS - CALC_VIS_ROWS) {
        s_top = CALC_TOTAL_ROWS - CALC_VIS_ROWS;
    }
    if (s_top < 0) {
        s_top = 0;
    }

    u8g2_ClearBuffer(u);

    /* 表达式 */
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    draw_right(u, 10, (s_expr[0] != '\0') ? s_expr : "0");

    /* 结果 / 错误 */
    u8g2_SetFont(u, u8g2_font_4x6_tf);
    if (s_show_result) {
        char line[CALC_RESULT_MAX + 4];
        snprintf(line, sizeof(line), "= %s", s_result);
        draw_right(u, 19, line);
    }

    u8g2_DrawHLine(u, 0, 21, 128);

    /* 5 列 × 3 行可视键盘 */
    u8g2_SetFont(u, u8g2_font_6x10_tf);

    for (int vr = 0; vr < CALC_VIS_ROWS; vr++) {
        const int row = s_top + vr;
        const uint8_t y_top = (uint8_t)(CALC_KB_TOP + vr * CALC_CELL_H);

        for (int col = 0; col < CALC_COLS; col++) {
            const int idx = row * CALC_COLS + col;
            if (idx >= CALC_KEY_COUNT) {
                break;
            }

            const int x0 = col * CALC_KB_W / CALC_COLS;
            const int x1 = (col + 1) * CALC_KB_W / CALC_COLS;
            const int w = x1 - x0;
            const bool selected = (idx == s_sel);

            if (selected) {
                u8g2_DrawBox(u, (u8g2_uint_t)x0, y_top, (u8g2_uint_t)w, CALC_CELL_H);
                u8g2_SetDrawColor(u, 0);
            } else {
                u8g2_DrawFrame(u, (u8g2_uint_t)x0, y_top, (u8g2_uint_t)w, CALC_CELL_H);
                u8g2_SetDrawColor(u, 1);
            }

            const char *label = key_label(&k_keys[idx]);
            const int tw = (int)u8g2_GetStrWidth(u, label);
            int tx = x0 + (w - tw) / 2;
            if (tx < 0) {
                tx = 0;
            }
            u8g2_DrawStr(u, (u8g2_uint_t)tx, (uint8_t)(y_top + 9), label);

            u8g2_SetDrawColor(u, 1);
        }
    }

    /* 状态：滚动箭头 / 角度制 / 内存 */
    char status[32];
    snprintf(status, sizeof(status), "%c %s%s %c  HOLD:BACK",
             (s_top > 0) ? '^' : ' ',
             s_deg ? "DEG" : "RAD",
             (s_mem != 0.0) ? " M" : "",
             (s_top + CALC_VIS_ROWS < CALC_TOTAL_ROWS) ? 'v' : ' ');
    u8g2_SetFont(u, u8g2_font_4x6_tf);
    u8g2_DrawStr(u, 0, 63, status);

    oled_refresh();
}

/* ============================ 主循环 ============================ */

bool calc_run(void)
{
    int32_t last = encoder_get_count();
    (void)encoder_take_events();

    bool dirty = true;

    while (1) {
        const uint32_t ev = encoder_take_events();
        const int32_t count = encoder_get_count();
        int32_t delta = count - last;
        last = count;

        if (ev & ENCODER_EVENT_SW_HOLD5) {
            return true;
        }
        if (ev & ENCODER_EVENT_SW_LONG) {
            return false;
        }

        if (delta != 0) {
            const int32_t step = delta % CALC_KEY_COUNT;
            s_sel = (s_sel + (int)step + CALC_KEY_COUNT) % CALC_KEY_COUNT;
            dirty = true;
        }

        if (ev & ENCODER_EVENT_SW_SHORT) {
            calc_activate(&k_keys[s_sel]);
            dirty = true;
        }

        if (dirty) {
            calc_render();
            dirty = false;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
