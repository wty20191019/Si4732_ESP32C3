# 科学计算器设计笔记（开源方案参考）

> 本文记录计算器的参考来源、取舍和实现位置，避免以后重复调研。

## 1. 参考项目

### 1.1 RotaryCalbasic

- 地址：<https://github.com/PunPun260/RotaryCalbasic>
- 硬件：Arduino + EC11 旋钮 + u8g2 OLED + **第二个 ADC 按键**（电阻分压按键阵列）
- UI：
  - 左侧固定显示 `NUM / S1 / MODE`；
  - 右侧是“上一项 / 当前项 / 下一项”三格轮盘；
  - 旋转滚动，按下插入当前项；
  - 第二按键切换 `NUMBER / SYMBOL / MENU / TRIG / FUNC / CONST` 模式；
  - 表达式用 `tinyexpr.h` 求值，保留最近 3 次结果。

**本机适配**：本机只有编码器按键，没有第二个 ADC 按键。最初实现为
“三格轮盘 + MODE 令牌”，后来按需求改为**单个可滚动键盘**：
5 列 × 12 行、共 60 键，屏幕一次显示 3 行，选中项到边缘时窗口自动滚动。
长按 1 秒返回菜单，按住 5 秒退回收音机。

### 1.2 TinyExpr

- 地址：<https://github.com/codeplea/tinyexpr>
- 许可证：**Zlib**（源码头部保留原始版权与许可声明）
- 源码：`main/tinyexpr.c`、`main/tinyexpr.h`
  - 本工程只做了一处修改：启用 `TE_POW_FROM_RIGHT`，让
    `2^3^2 = 2^(3^2)`、`-2^2 = -(2^2)`，与 Casio 一致；
  - 其余代码保持原样，版权与 Zlib 许可声明保留在文件头部。
- 能力：
  - 中缀表达式、括号、`+ - * / ^ %`、比较/逻辑运算；
  - 内置 `abs acos asin atan atan2 ceil cos cosh exp fac floor ln log log10 ncr npr pow sin sinh sqrt tan tanh`；
  - 常量/0 参数函数 `pi`、`e`；
  - `te_compile()` 可传入自定义变量/函数，**用户表优先于内置表**，
    因此可以用同名 `sin/cos/tan/asin/acos/atan` 覆盖内置实现，实现 DEG/RAD。
- 注意：
  - `!` 在 TinyExpr 里是**逻辑非**，不是阶乘；阶乘用 `fac(n)`；
  - 内置三角函数使用**弧度**；本工程通过自定义同名函数处理角度制。

## 2. 本工程实现

- `main/calc.c` / `main/calc.h`：计算器状态机、可滚动键盘 UI、表达式编辑；
- `main/tinyexpr.c` / `main/tinyexpr.h`：第三方求值库；
- `main/game.c`：菜单新增 `Calculator`，`calc_run()` 运行期间独占编码器/OLED；
- 表达式缓冲区 96 字节，结果 32 字节；
- 使用 `te_compile()`（而不是 `te_interp()`），以便注入自定义函数和
  `Ans` / `M` 变量；
- 每次 `=` 重新编译，`DEG/RAD` 切换后不需要清缓存；
- 自动补右括号、`Ans` 续算、内存 `M+/M-/MR/MC`。

## 3. Casio 对标范围

已实现（线性输入 LineIO）：

- 四则、幂、括号、取模；
- `sin cos tan` / 反三角 / 双曲 / 反双曲；
- `log`（底 10）、`ln`、`sqrt`、`cbrt`、`abs`、`exp`、`floor/ceil/round`；
- `x²`、`x³`、`x⁻¹`、`n!`、`nPr`、`nCr`；
- `π`、`e`、工程计数法 `E`、`10^x`；
- DEG / RAD；
- `Ans`、内存 `M`；
- 科学计数法显示、`ERR @位置`。

未实现：

- Natural-V.P.A.M. 自然书写显示（本机为单行线性输入）；
- 复数、矩阵、向量、统计、回归、方程求解、积分/微分；
- 单位换算、物理常数表、DMS 角度换算、随机数、GCD/LCM；
- 分数显示、循环小数。
