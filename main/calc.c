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

/* ============================ 状态 ============================ */

#define CALC_EXPR_MAX   96
#define CALC_RESULT_MAX 32
#define CALC_PI         3.14159265358979323846

typedef enum {
    CALC_NUM = 0,
    CALC_OPS,
    CALC_FUNC,
    CALC_MEM,
    CALC_MODE_COUNT,
} calc_mode_t;

typedef enum {
    ACT_INSERT = 0,
    ACT_MODE,
    ACT_EVAL,
    ACT_DEL,
    ACT_CLEAR,
    ACT_ANGLE,
    ACT_MPLUS,
    ACT_MMINUS,
    ACT_MR,
    ACT_MC,
} calc_action_t;

typedef struct {
    const char *label;      /* 轮盘上显示的文字 */
    const char *insert;     /* 插入表达式的文本；动作令牌为 NULL */
    uint8_t action;         /* calc_action_t */
} calc_token_t;

/* ---------- NUM：数字 / 小数点 / 指数 / Ans / 负号 ---------- */
static const calc_token_t k_num_tokens[] = {
    { "0", "0", ACT_INSERT },
    { "1", "1", ACT_INSERT },
    { "2", "2", ACT_INSERT },
    { "3", "3", ACT_INSERT },
    { "4", "4", ACT_INSERT },
    { "5", "5", ACT_INSERT },
    { "6", "6", ACT_INSERT },
    { "7", "7", ACT_INSERT },
    { "8", "8", ACT_INSERT },
    { "9", "9", ACT_INSERT },
    { ".", ".", ACT_INSERT },
    { "E", "E", ACT_INSERT },
    { "Ans", "Ans", ACT_INSERT },
    { "(-)", "-", ACT_INSERT },
    { "MODE", NULL, ACT_MODE },
};

/* ---------- OPS：四则 / 幂 / 括号 / 逗号 / 求值 / 编辑 ---------- */
static const calc_token_t k_ops_tokens[] = {
    { "+", "+", ACT_INSERT },
    { "-", "-", ACT_INSERT },
    { "*", "*", ACT_INSERT },
    { "/", "/", ACT_INSERT },
    { "^", "^", ACT_INSERT },
    { "(", "(", ACT_INSERT },
    { ")", ")", ACT_INSERT },
    { ",", ",", ACT_INSERT },
    { "mod", "%", ACT_INSERT },
    { "=", NULL, ACT_EVAL },
    { "DEL", NULL, ACT_DEL },
    { "C", NULL, ACT_CLEAR },
    { "MODE", NULL, ACT_MODE },
};

/* ---------- FUNC：科学函数 / 常量 / 角度制 ---------- */
static const calc_token_t k_func_tokens[] = {
    { "sin", "sin(", ACT_INSERT },
    { "cos", "cos(", ACT_INSERT },
    { "tan", "tan(", ACT_INSERT },
    { "sin-1", "asin(", ACT_INSERT },
    { "cos-1", "acos(", ACT_INSERT },
    { "tan-1", "atan(", ACT_INSERT },
    { "sinh", "sinh(", ACT_INSERT },
    { "cosh", "cosh(", ACT_INSERT },
    { "tanh", "tanh(", ACT_INSERT },
    { "sinh-1", "asinh(", ACT_INSERT },
    { "cosh-1", "acosh(", ACT_INSERT },
    { "tanh-1", "atanh(", ACT_INSERT },
    { "log", "log(", ACT_INSERT },
    { "ln", "ln(", ACT_INSERT },
    { "sqrt", "sqrt(", ACT_INSERT },
    { "cbrt", "cbrt(", ACT_INSERT },
    { "abs", "abs(", ACT_INSERT },
    { "exp", "exp(", ACT_INSERT },
    { "x^2", "^2", ACT_INSERT },
    { "x^3", "^3", ACT_INSERT },
    { "x^-1", "^-1", ACT_INSERT },
    { "n!", "fac(", ACT_INSERT },
    { "nPr", "npr(", ACT_INSERT },
    { "nCr", "ncr(", ACT_INSERT },
    { "pi", "pi", ACT_INSERT },
    { "e", "e", ACT_INSERT },
    { "DEG", NULL, ACT_ANGLE },
    { "MODE", NULL, ACT_MODE },
};

/* ---------- MEM：内存 / 上一次答案 ---------- */
static const calc_token_t k_mem_tokens[] = {
    { "M+", NULL, ACT_MPLUS },
    { "M-", NULL, ACT_MMINUS },
    { "MR", "M", ACT_INSERT },
    { "MC", NULL, ACT_MC },
    { "Ans", "Ans", ACT_INSERT },
    { "MODE", NULL, ACT_MODE },
};

static const char *const k_mode_name[CALC_MODE_COUNT] = {
    "NUM", "OPS", "FUNC", "MEM",
};

static char s_expr[CALC_EXPR_MAX];
static char s_result[CALC_RESULT_MAX];
static bool s_show_result;
static bool s_error;

static double s_ans;        /* 上一次 = 的结果 */
static double s_mem;        /* M 内存 */
static bool s_deg = true;   /* true = 角度制，false = 弧度制 */

static calc_mode_t s_mode = CALC_NUM;
static int s_idx;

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
    { "Ans", &s_ans, TE_VARIABLE, 0 },
    { "M", &s_mem, TE_VARIABLE, 0 },
};

#define CALC_VAR_COUNT ((int)(sizeof(k_calc_vars) / sizeof(k_calc_vars[0])))

/* ============================ 令牌 / 模式 ============================ */

static const calc_token_t *tokens_for(calc_mode_t mode, int *count)
{
    switch (mode) {
    case CALC_OPS:
        *count = (int)(sizeof(k_ops_tokens) / sizeof(k_ops_tokens[0]));
        return k_ops_tokens;
    case CALC_FUNC:
        *count = (int)(sizeof(k_func_tokens) / sizeof(k_func_tokens[0]));
        return k_func_tokens;
    case CALC_MEM:
        *count = (int)(sizeof(k_mem_tokens) / sizeof(k_mem_tokens[0]));
        return k_mem_tokens;
    case CALC_NUM:
    default:
        *count = (int)(sizeof(k_num_tokens) / sizeof(k_num_tokens[0]));
        return k_num_tokens;
    }
}

static const char *token_label(const calc_token_t *tok)
{
    if (tok->action == ACT_ANGLE) {
        return s_deg ? "DEG" : "RAD";
    }
    return tok->label;
}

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

static void calc_activate(const calc_token_t *tok)
{
    switch (tok->action) {
    case ACT_INSERT:
        expr_insert(tok->insert);
        break;
    case ACT_MODE:
        s_mode = (calc_mode_t)((s_mode + 1) % CALC_MODE_COUNT);
        s_idx = 0;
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
    case ACT_MR:
        expr_insert("M");
        break;
    case ACT_MC:
        s_mem = 0.0;
        break;
    default:
        break;
    }
}

/* ============================ 显示 ============================ */

static void draw_centered(u8g2_t *u, uint8_t y, const char *text)
{
    const int w = (int)u8g2_GetStrWidth(u, text);
    int x = (128 - w) / 2;
    if (x < 0) {
        x = 0;
    }
    u8g2_DrawStr(u, (u8g2_uint_t)x, y, text);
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

    u8g2_ClearBuffer(u);

    /* 表达式：超长时显示末尾 */
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    draw_right(u, 10, (s_expr[0] != '\0') ? s_expr : "0");

    /* 结果 / 错误 */
    u8g2_SetFont(u, u8g2_font_4x6_tf);
    if (s_show_result) {
        char line[CALC_RESULT_MAX + 4];
        snprintf(line, sizeof(line), "= %s", s_result);
        draw_right(u, 19, line);
    }

    u8g2_DrawHLine(u, 0, 22, 128);

    /* 三格轮盘 */
    int count = 0;
    const calc_token_t *tokens = tokens_for(s_mode, &count);
    if (s_idx < 0 || s_idx >= count) {
        s_idx = 0;
    }

    const int prev = (s_idx + count - 1) % count;
    const int next = (s_idx + 1) % count;

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    draw_centered(u, 31, token_label(&tokens[prev]));

    u8g2_DrawBox(u, 0, 33, 128, 12);
    u8g2_SetDrawColor(u, 0);
    u8g2_SetFont(u, u8g2_font_6x10_tf);
    draw_centered(u, 43, token_label(&tokens[s_idx]));
    u8g2_SetDrawColor(u, 1);

    u8g2_SetFont(u, u8g2_font_4x6_tf);
    draw_centered(u, 53, token_label(&tokens[next]));

    /* 状态行 */
    char status[32];
    snprintf(status, sizeof(status), "%s %s%s   HOLD:BACK",
             k_mode_name[s_mode], s_deg ? "DEG" : "RAD",
             (s_mem != 0.0) ? " M" : "");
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
            int n = 0;
            (void)tokens_for(s_mode, &n);
            if (n > 0) {
                const int32_t step = delta % n;
                s_idx = (s_idx + (int)step + n) % n;
                dirty = true;
            }
        }

        if (ev & ENCODER_EVENT_SW_SHORT) {
            int n = 0;
            const calc_token_t *tokens = tokens_for(s_mode, &n);
            if (s_idx >= 0 && s_idx < n) {
                calc_activate(&tokens[s_idx]);
            }
            dirty = true;
        }

        if (dirty) {
            calc_render();
            dirty = false;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
