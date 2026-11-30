# Si4732 / AN332 手册笔记

> 目的：记录查阅手册、脚本解析和网络检索得到的可复用结论，避免以后重复解析 PDF。
> 本次来源：
> - `Si4732-A10.pdf`（仅有 3 页的 short datasheet）
> - `AN332.pdf`（180 页编程手册，Rev 1.2 / 2024）
> - UV4732_03 KiCad 原理图（Si4732-A10-GS 参考电路）
> - LilyGO T-Embed-SI4732 原理图
> - PU2CLR SI4735 文档（Si4735/Si4732 引脚对照与 SENB 地址说明）

## 1. Si4732-A10-GS 引脚（16L SOIC）

| 脚 | 名称 | 说明 |
|---|---|---|
| 1 | LOUT/DFS | 左声道音频输出 / 数字音频 DFS |
| 2 | GPO3/DCLK | 外部 RCLK 模式悬空；晶振模式接晶振另一端 |
| 3 | GPO2/INTB | 中断输出，兼总线模式采样；2-wire 需为 0 |
| 4 | GPO1 | 总线模式采样；2-wire 需为 1 |
| 5 | NC | 悬空 |
| 6 | FMI | FM / SW 天线输入 |
| 7 | RFGND | 射频地，接 GND |
| 8 | AMI | AM / LW 天线输入 |
| 9 | RST | 复位，低有效 |
| 10 | SENB | I2C 地址选择（Si4732 与 Si4735 相反） |
| 11 | SCLK | I2C 时钟 |
| 12 | SDIO | I2C 数据 |
| 13 | RCLK | 32.768 kHz 参考时钟输入 |
| 14 | VDD | 2.7–3.6 V |
| 15 | GND | 地 |
| 16 | ROUT/DOUT | 右声道音频输出 / 数字音频 DOUT |

## 2. I2C 地址与 SENB

| 芯片 | SEN/SENB 接法 | 7 位地址 | 8 位写地址 |
|---|---|---|---|
| Si4735-D60 | SEN → GND | 0x11 | 0x22 |
| Si4735-D60 | SEN → VCC | 0x63 | 0xC6 |
| **Si4732-A10** | **SENB → VCC(3.3 V)** | **0x11** | **0x22** |
| **Si4732-A10** | **SENB → GND** | **0x63** | **0xC6** |

> 这是 Si4732 和 Si4735 最容易接错的地方。本工程固件使用 0x11，
> 因此 Si4732 的 SENB（10 脚）应当接 3.3 V；若接 GND，需要把固件地址改成 0x63。
> 本板实测 0x11 可通信，说明模块的 SENB 实际为高电平。

## 3. 总线模式选择（AN332 第 6 节）

总线模式在 **RST 上升沿**采样 GPO1 和 GPO2/INTB：

| GPO2/INTB（3 脚） | GPO1（4 脚） | 总线模式 |
|---|---|---|
| 0 | 1 | **2-wire（I2C）** |
| 0 | 0 | 3-wire |
| 1 | 1 | SPI |

- GPO1 内部有 1 MΩ 上拉（RST 低电平期间生效）；
- GPO2/INTB 内部有 1 MΩ 下拉；
- 靠内部电阻时，GPO1 需在 RST 上升沿前稳定 ≥100 µs；
- 主动驱动时建立时间只需 ≥30 ns；
- 因此：3 脚外部 10 kΩ 下拉、4 脚复位时拉高，是最稳的 2-wire 组合。

## 4. RCLK / REFCLK（AN332 属性 0x0201 / 0x0202）

### REFCLK_FREQ（0x0201）

> 原文：The REFCLK range is **31130 to 34406 Hz (32768 ±5% Hz)**, or 0 (to disable AFC).
> RCLK frequencies between **31130 Hz and 40 MHz** are supported, however, there are gaps
> in frequency coverage for prescaler values ranging from 1 to 10.

- 默认 32768 Hz，单位 1 Hz；
- **直连（预分频=1）时，RCLK 必须在 31.130–34.406 kHz**；
- 低于 31.130 kHz 超出规格，PLL/AFC 无法正常工作；
- 高于 34.406 kHz 必须用预分频，把 REFCLK 分回 31.13–34.4 kHz。

### RCLK 允许范围（Table 7）

| 预分频 | RCLK 最低 | RCLK 最高 |
|---|---|---|
| 1 | 31,130 Hz | 34,406 Hz |
| 2 | 62,260 Hz | 68,812 Hz |
| 3 | 93,390 Hz | 103,218 Hz |
| 4 | 124,520 Hz | 137,624 Hz |
| 5 | 155,650 Hz | 172,030 Hz |
| 6 | 186,780 Hz | 206,436 Hz |
| 7 | 217,910 Hz | 240,842 Hz |
| 8 | 249,040 Hz | 275,248 Hz |
| 9 | 280,170 Hz | 309,654 Hz |
| 10 | 311,300 Hz | 344,060 Hz |

### REFCLK_PRESCALE（0x0202）

- 取值 1–4095，默认 1；
- 用于把外部 RCLK 分频到 31.13–34.4 kHz；
- 例：RCLK 13 MHz → 预分频 400 → REFCLK 32.5 kHz，`REFCLK_FREQ` 写 32500；
- 第 12 位 `RCLKSEL`：0 = RCLK 引脚，1 = DCLK 引脚。

### RCLK 时序要求

> The RCLK must be valid **10 ns before** sending and **20 ns after** completing
> `FM_TUNE_FREQ` / `SEEK_START`. In addition, RCLK must be valid **at all times
> for proper AFC operation**.

- 调谐命令前后必须有时钟；
- AFC 期间必须始终有时钟；
- 其他时间可以移除/重配置。

### XOSCEN（POWER_UP ARG1 bit4）

| XOSCEN | 含义 |
|---|---|
| 0 | 使用外部 RCLK（晶振关闭） |
| 1 | 使用晶振（RCLK 与 GPO3/DCLK 接 32.768 kHz 晶振） |

- 本板：ESP32 GPIO5 → 13 脚 RCLK，`XOSCEN=0`，2 脚 GPO3/DCLK 悬空；
- 若模块自带晶振：13/2 脚接晶振 + 22 pF，`XOSCEN=1`，不要再驱动 13 脚。

## 5. 频段与电源

| 项目 | 范围 |
|---|---|
| FM | 64–108 MHz |
| AM | 520–1710 kHz |
| SW | 2.3–26.1 MHz |
| LW | 153–279 kHz |
| VDD | 2.7–3.6 V（典型 3.3 V） |
| 电流 | 约 25–85 mA（随模式/音量） |

## 6. 天线与音频

| 脚 | 接法 |
|---|---|
| 6 FMI | FM/SW 天线，串 1 nF C0G |
| 7 RFGND | 接 GND（可单独走线到地） |
| 8 AMI | AM/LW 天线（磁棒/环天线） |
| 1 LOUT / 16 ROUT | 音频输出，串耦合电容到功放 |
| 2 GPO3/DCLK | 外部 RCLK 模式悬空 |

## 7. 常见坑

1. **SENB 极性**：Si4732 与 Si4735 相反，接错会导致 0x11 永远 NACK；
2. **3 脚上拉**：GPO2/INTB 被拉高会在 RST 上升沿选到 SPI，I2C 完全无响应；
3. **4 脚下拉**：GPO1 被拉低会选到 3-wire，I2C 同样无响应；
4. **SCLK 是 11 脚**：不要把模块排针编号和芯片脚号混用；
5. **RCLK 低于 31.13 kHz**：超出规格，不能靠降频省电/降噪；
6. **RCLK 方波边沿**：EMI 主要来自边沿高次谐波，可串 100–470 Ω 或改用晶振；
7. **两个 3.3 V LDO 并联**：会互相灌电流/振荡，只能保留一个 3.3 V 源；
8. **两节 1.5 V 干电池**：带不动 ESP32 + OLED + Si4732。

## 8. 本板实测结论

- Si4732 模块**直接焊死**，当前可以正常收音，不再改动硬件；
- 曾测到 SCL（11 脚）对 GND 约 0.1 kΩ，拆下模块后总线恢复，属于模块/焊点短路；
- 当前 I2C 地址 0x11 可通信，说明模块 SENB 为高；
- 外部 RCLK 由 ESP32 GPIO5 提供 32.768 kHz，`XOSCEN=0`；
- GPO2/INTB（3 脚）外部 10 kΩ 下拉，GPO1（4 脚）复位时由 GPIO3 拉高。

## 9. 参考

- `Si4732-A10.pdf`（3 页 short datasheet）
- `AN332.pdf`（180 页，属性 0x0201/0x0202、总线模式、RCLK 时序）
- UV4732_03 原理图（Si4732-A10-GS 引脚与外围）
- LilyGO T-Embed-SI4732 原理图
- PU2CLR SI4735 文档：Si4735/Si4732 引脚对照、SENB 地址说明
