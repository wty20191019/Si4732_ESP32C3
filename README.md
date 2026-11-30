# Si4732 收音机（ESP32-C3 · ESP-IDF）

基于 **ESP-IDF 6.1 / ESP32-C3** 的 Si4732-A10 收音机工程骨架。
工程结构从 ESP32-C3 传感器采集模板复制而来，已裁掉 IMU / 温湿度 / 气压计 /
WiFi 网页 / CSV 日志等模块，替换为 Si4732 收音链路。

> 当前阶段：**骨架 + 基础收音 + SSB + 工具菜单（游戏 / 科学计算器）**。
> Si4732 驱动（复位、上电、REFCLK、调谐、搜台、音量、状态读取、SSB 补丁）
> 已实现；应用层（OLED 页面、编码器交互、串口命令）是可用但精简的骨架，
> 后续按“待办路线”继续补功能。

## 硬件平台

- **芯片**：ESP32-C3（RISC-V 单核，4MB Flash）
- **开发板**：ESP32-C3 Super Mini（原生 USB，下载走 GPIO18/19）
- **收音芯片**：Si4732-A10（FM / AM / SW / LW，7 位 I2C 地址 0x11，写地址 0x22）
- **显示**：0.96 寸 OLED（SSD1306/SSD1315，128×64，I2C 0x3C）
- **输入**：EC11 旋转编码器（A/B 相 + 按键）
- **音频**：Si4732 LOUT/ROUT → PAM8403 → 4Ω 3W 扬声器

### 硬件实物

![Si4732 收音机硬件实物](docs/hardware.jpg)

> 洞洞板原型：ESP32-C3 Super Mini、AMS1117-3.3 稳压模块、Si4732-A10 模块、
> 显示模块、EC11 编码器、PAM8403 功放与扬声器。
> 具体接线以“引脚分配”和“当前实测电路状态”为准。

### 引脚分配

| 编号 | ESP32-C3 | 连接 | 说明 |
|---|---|---|---|
| 1 | GPIO1 | Si4732 SDIO + OLED SDA | I2C 数据线，**外部 10 kΩ 上拉到 3V3** |
| 2 | GPIO2 | Si4732 SCLK + OLED SCL | I2C 时钟线，**外部 4.7–10 kΩ 上拉到 3V3** |
| 3 | GPIO3 | Si4732 GPO1（4 脚） | 复位时由固件推挽拉高，保证 GPO1=1；运行时轮询，不用中断 |
| 4 | GPIO4 | Si4732 RST | 复位，高电平正常工作 |
| 5 | GPIO5 | Si4732 RCLK | LEDC 输出 32.768 kHz |
| 6 | GPIO6 | EC11 A | 内部上拉 |
| 7 | GPIO7 | EC11 B | 内部上拉 |
| 8 | GPIO8 | 板载 LED | 状态指示 |
| 9 | GPIO9 | EC11 按键 | BOOT 脚，内部上拉，上电瞬间不要按住 |

> Si4732 的 **INT（INTB / GPO2/INT，3 脚）不接 ESP32，而是用外部 10 kΩ 电阻下拉到 GND**。
> 详见下方“当前实测电路状态”。

I2C 速率默认 **400 kHz**（`components/BSP/board/board.h` 中 `BOARD_I2C_CLK_HZ`）。
长导线或没有外部上拉时改到 100 kHz。

### 不能省的硬件

- SDA/SCL 各一个**外部 4.7–10 kΩ 上拉电阻**到 3V3（内部上拉太弱；当前实测 SDA 用 10 kΩ）
- Si4732 **INT（INTB / GPO2/INT，3 脚）外部 10 kΩ 下拉电阻到 GND**
  （否则可能被采样成 SPI，I2C 不稳定）
- FMI 串联 1 nF C0G 耦合电容
- RST 不能悬空
- SENB 接地（7 位地址 0x11）
- VDD 只能接 3.3 V，且必须稳定（两节 1.5 V 干电池带不动）

> **这里的上拉/下拉都是外接电阻**，不是启用 MCU 或芯片的内部上拉/下拉。
> 芯片内部只有 1 MΩ 弱上/下拉，仅用于 RST 期间的默认电平，不能代替 I2C 上拉和 INT 下拉。

### 当前实测电路状态

| 引脚 | 接法 | 作用 |
|---|---|---|
| **INT（INTB / GPO2/INT，3 脚）** | **外部 10 kΩ 电阻下拉到 GND** | RST 上升沿采样为 0，选中 2-wire；悬空或受干扰时可能进 SPI，I2C 时好时坏 |
| **GPIO1 / SDA** | **外部 10 kΩ 电阻上拉到 VDD（3.3 V）** | 外部上拉必须可靠，仅靠内部上拉会偶发 NACK |
| GPO1（4 脚） | GPIO3 复位时推挽拉高，之后释放为输入上拉 | 保证 GPO1=1，配合 INT=0 选中 2-wire |
| SENB | GND | 7 位 I2C 地址 0x11 |

**实测结论：**

- 上面这套接法下，芯片可以被**正常识别（0x11）并稳定工作**：调谐、FM/AM/SW、SSB 补丁都正常；
- **其他状态不稳定**，常见现象：
  - 芯片时有时无、I2C NACK、开机偶发识别失败；
  - INT 悬空或被上拉时，可能被采样成 **SPI 模式**，完全不响应 I2C；
  - GPO1 被下拉到 GND 时，会进 **3-wire 模式**，同样不响应 I2C；
  - SDA/SCL 只有内部上拉时，400 kHz 下波形上升沿太慢，容易误码。

### 供电

- **两节 1.5 V 干电池带不动**：标称 3.0 V，带载后会跌到 2.7 V 以下，
  ESP32-C3 + OLED + Si4732 一起工作时会复位、掉 I2C、屏幕闪烁；
- 需要稳定 **3.3 V**：
  - USB / 充电宝 + LDO（AMS1117-3.3、ME6211 等）；
  - 或 3.7 V 锂电池 + LDO；
  - VDD 附近加 **10 µF + 100 nF** 去耦，Si4732 的 VDD 单独走线更稳。

## 实测记录

### 2026-11-21

| 项目 | 结果 |
|---|---|
| FM 64–108 MHz | ✅ 正常，本地台可听 |
| SW 调谐（SSB/FT8） | ✅ USB / LSB 已测，FT8 可解部分强信号 |
| AM / LW 普通 AM 接收 | ⬜ **未测试** |
| SW 普通 AM 接收（非 SSB） | ⬜ **未测试** |
| SSB 补丁 | ✅ `PATCH=0x9D29`，OLED 显示 `P:OK` |
| SSB 边带 | ✅ USB / LSB 均能解调（边带位 D7:D6 修复后） |
| **FT8 接收** | ✅ 强信号可被 **FT8CN 部分解码** |
| 灵敏度 | ⚠️ 偏弱：5 m 线 + 1 nF、无地，RSSI 偏高但 SNR 常为 0 |

**当前限制：**

- 天线为 5 m 单线，接 FMI（6 脚）串 1 nF，**没有地线/counterpoise**；
- USB 供电，电脑/充电器的共模噪声会抬高短波底噪；
- 强信号能解出部分 FT8，弱信号基本是 `S0`；
- 目前只验证了 FT8，**语音尚未系统测试**。

**待验证：**

- [ ] `AM 1000 kHz` 普通 AM 接收
- [ ] `LW 200 kHz` 接收
- [ ] `SW` 普通 AM（非 SSB）接收
- [ ] `14.270 MHz USB` 业余语音
- [ ] `7.050–7.070 MHz LSB` 语音（夜间）
- [ ] `7.074 MHz LSB` FT8（夜间，台更多）
- [ ] 音频线直连（LOUT/ROUT → 1 µF + 分压）代替“喇叭 → 手机麦克风”
- [ ] 加 3–5 m 地线 + 电池供电后，对比 RSSI/SNR 和 FT8 解码率

## 目录结构

```
Si4732-A10/
├─ CMakeLists.txt              # project(Si4732_Radio)
├─ sdkconfig.defaults          # 目标芯片/Flash/分区/控制台/u8g2
├─ partitions-4MiB.csv         # 4MB Flash：应用分区 3MB
├─ main/
│  ├─ main.c                   # app_main + radio/ui/console/led 任务 + UI
│  ├─ settings.c/h             # NVS 设置持久化（每波段频率/带宽、音量/静音）
│  ├─ game.c                   # 游戏/工具菜单 + Snake/Tetris
│  ├─ survivor.c               # 星舰幸存者
│  ├─ calc.c/h                 # 科学计算器（三格轮盘 + MODE）
│  ├─ tinyexpr.c/h             # 表达式求值库（Zlib，第三方）
│  └─ rds.c/h                  # RDS 解析
├─ components/
│  ├─ BSP/                     # 板级支持
│  │  ├─ board/board.h         # 引脚映射（唯一改引脚的地方）
│  │  ├─ led/                  # LED
│  │  ├─ rclk/                 # LEDC 32.768 kHz 参考时钟
│  │  └─ encoder/              # EC11 正交解码 + 按键长短按
│  ├─ devices/                 # 外设驱动
│  │  ├─ i2c/                  # 共用 I2C 总线 + 互斥锁 + 扫描
│  │  └─ oled/                 # 128×64 OLED（u8g2）
│  ├─ radio/
│  │  └─ si4732/               # Si4732 驱动（AN332 命令层 + SSB 补丁）
├─ docs/
│  ├─ hardware.jpg             # 硬件实物照片（README 引用）
│  ├─ manual-notes.md          # Si4732/AN332/RDS 手册笔记
│  └─ calculator-notes.md      # 计算器开源方案参考与取舍
├─ tools/gen_cpp_properties.ps1
└─ .vscode/                    # IntelliSense 配置
```

## 软件架构

| 任务 | 优先级 | 职责 |
|---|---|---|
| `radio` | 6 | Si4732 初始化/重试、编码器状态机（主页/菜单/音量/BFO）、调谐、1s 状态轮询（RSSI/SNR 每秒刷新）、FM RDS 100ms 轮询、设置延时保存 |
| `encoder`（BSP 内部） | 5 | 2ms 扫描 A/B 相与按键，2ms 内消抖、长短按判定 |
| `ui` | 3 | 主页/设置菜单/音量/BFO 页面渲染（OLED 失败 2 秒重试） |
| `console` | 2 | UART0 读取调试命令 |
| `led` | 1 | 每 5 秒亮 0.5 秒；亮度由 `led.h` 的 `LED_BRIGHTNESS_PERCENT`（0~100）控制，默认 10 |

关键约束：

- **I2C 互斥**：Si4732 与 OLED 共用总线，驱动内部统一用 `board_i2c_lock()`
- **阻塞操作在任务里**：调谐/搜台最长等待 2 秒，但只阻塞 `radio` 任务
- **参考时钟先行**：`rclk_start()` → `board_i2c_init()` → `si4732_init()`
- **时钟模式固定**：本板无晶振，由 GPIO5 输出 32.768 kHz（XOSCEN=0）；若换成自带晶振的模块，把 `SI4732_BOARD_HAS_CRYSTAL` 改成 1
- **不启用 WiFi/BLE**：避免射频噪声串入接收链路

## 编译与烧录

```powershell
idf.py set-target esp32c3     # 首次
idf.py build
idf.py -p COM21 flash monitor # Ctrl+] 退出
```

首次构建会自动从组件仓库下载 `esp-idf-lib/i2cdev` 与 `nixy4/u8g2`。

分区表（`partitions-4MiB.csv`）：

| 分区 | 类型 | 偏移 | 大小 |
|---|---|---|---|
| nvs | data/nvs | 0x9000 | 24KB |
| phy_init | data/phy | 0xf000 | 4KB |
| factory | app | 0x10000 | 3MB |

### 串口命令（UART0，115200）

| 命令 | 功能 |
|---|---|
| `f101100` | FM 101.100 MHz（也可写 `f101`） |
| `a1000` | 中波 1000 kHz |
| `s9700` | 短波 9700 kHz |
| `l200` | 长波 200 kHz |
| `fm` / `am` / `sw` / `lw` | 切换波段 |
| `usb` / `lsb` | 进入 SSB 上边带 / 下边带（FM 时自动先切 SW） |
| `ssb0` | 退出 SSB，回到普通 AM |
| `bfo150` / `bfo-150` | 设置 BFO 偏移（Hz，范围 ±16383） |
| `bw0` ~ `bw5` | SSB 音频带宽：1.2k / 2.2k / 3k / 4k / 500Hz / 1kHz |
| `agc0` / `agc1` | AGC 关 / 开 |
| `agcr0` ~ `agcr2` | AGC 速度：快（2/96ms）/ 正常（4/140ms）/ 慢（8/200ms） |
| `ambw0` ~ `ambw6` | AM 信道滤波：6k / 4k / 3k / 2k / 1k / 1.8k / 2.5k |
| `cap0` / `capN` | 天线电容自动 / 手动（FM 1~191，MW/LW 1~143） |
| `scan` | 扫描天线电容，按 RSSI/SNR 找峰值并保存 |
| `i2c` / `diag` | 扫描 I2C 总线并打印 Si4732/OLED 在线状态与时钟模式 |
| `v` | 打印频率 / RSSI / SNR / 音量 / 静音 |
| `vol40` | 音量 0~63 |
| `mute` / `mute0` / `mute1` | 切换静音 / 取消静音 / 静音 |
| `save` | 立即把当前设置写入 NVS |
| `+` / `-` | 向上 / 向下搜台（SSB 下不支持） |
| `h` | 帮助 |

> 控制台主输出是 UART0（GPIO20/21），USB Serial/JTAG 作为副控制台。
> 用 USB 线看日志没问题，但**串口输入只从 UART0 读取**。

### 编码器操作（分区主页）

屏幕分三个区域，字体加大（频率 10×20，状态/列表 6×10）：

```
┌────────────────────────────┐
│       14.270000MHz         │  ← 上区：大字频率
│ SW USB P:OK R49 S0    ▮ ▮  │  ← 中区：波段/模式/补丁 + RSSI/SNR 数字和电平条
├────────────────────────────┤
│ BAND SW      VOL  30       │  ← 下区：3 行 × 2 列
│ BW   2.2k    SSB  USB      │     六个字段同时显示
│ BFO +0       MUTE OFF      │
└────────────────────────────┘
```

- 选中项规则：**未进入编辑时**，频率整条反色、下区字段反色第一个字符；**进入编辑后**，频率只反色当前调节的位、字段整个半屏反色
- R/S 电平条：屏幕最右侧两条 **2px 宽竖条**，从最下（y=63）一直画到最上（y=0）；RSSI 满格 **48**、SNR 满格 **12**（即 R24 / S6 正好半屏 32px），每秒刷新一次；频率显示区右侧预留 8px 给这两条
- **未编辑**：旋转移动选中项（`FREQ` / `BAND` / `BW` / `BFO` / `VOL` / `SSB` / `MUTE` / `RDS` / `SET`），短按进入编辑
- **未编辑双击**：向上自动搜台；**未编辑长按**：向下自动搜台（SSB 下不支持，直接忽略）
- **编辑中**：旋转修改当前项，短按退出编辑
- **编辑中长按**：退出编辑并回到 `FREQ`
- **自动搜台门限**：FM RSSI 5 dBµV；AM/SW/LW RSSI 不限、SNR 10 dB（参考 PU2CLR 示例 / 触摸屏工程）
- **频率编辑**：
  - 默认步进：**FM 0.1 MHz（100k）**、**SW 0.01 MHz（10k）**；切波段/进 SSB 时自动套用
  - 双击循环步进：
    - FM：`10M → 1M → 100k → 10k`
    - AM / LW：`100k → 10k → 1k`
    - SW（普通 AM）：`10M → 1M → 100k → 10k → 1k`
    - SW + SSB：`10M → 1M → 100k → 10k → 1k → 100 → 10 → 1 Hz`
  - 大字频率中当前要调的位会反白
  - SW 的 1 kHz 以下通过 BFO 实现，BFO 也可以单独调
- `BAND`：旋转切换 FM / AM / SW / LW
- `BW`：旋转切换 `1.2k / 2.2k / 3k / 4k / 500 / 1k`
- `SSB`：旋转切换 OFF / USB / LSB（FM 下自动切 SW；首次进入下载补丁约 3 秒）
- `MUTE`：旋转 ON / OFF
- `BFO`：旋转 ±10 Hz
- **按住 5 秒**：进入游戏菜单（收音机没就绪也可以进）

### SET 设置页（AGC / AM 滤波 / 天线电容）

旋转到 `SET` 字段后：

```
SET
> AGC  NORM    AMFIL 3k
  CAP  AUTO    SCAN >
```

- 未编辑：旋转选择设置项；**从 `SCAN` 继续向前 / 从 `AGC` 继续向后会翻到相邻页**（`SET → FREQ`、`SET → RDS`），所有页面构成一个循环
- 未编辑短按：进入编辑；`SCAN` 项短按直接开始扫描
- 编辑中：旋转修改值，短按退出编辑
- **长按**：快速退出 SET 页，回到 `FREQ`
- `AGC`：**OFF / FAST / NORM / SLOW** 四档合一
  - FAST：启动 2ms / 释放 96ms
  - NORM：启动 4ms / 释放 140ms
  - SLOW：启动 8ms / 释放 200ms
- `AMFIL`：6k / 4k / 3k / 2k / 1k / 1.8k / 2.5k（AM 信道滤波，仅 AM/SW/LW 生效）
  - 注意：主页 `BW` 是 **SSB 音频带宽**，和 `AMFIL` 不是同一个设置
- `CAP`：AUTO 或手动值（FM 1~191，MW/LW 1~143）
- `SCAN`：当前频率不变，粗扫 → 峰值附近细扫，按 `RSSI×2 + SNR×3` 选最佳值，**自动应用并保存 NVS**
  - 扫描时状态行显示 `SCAN 45/191 B57`
  - **SW 不能扫**：AN332 规定 SW 的 ANTCAPH=0、ANTCAPL=1（约 7pF），扫描不会改变接收
  - MW/LW 只有接 AMI 天线（磁棒/环）时扫描才有意义

### RDS（FM）

- FM 调谐后自动启用 RDS（`FM_RDS_CONFIG`：BLETHA/B/C/D = 3,3,3,3，RDSEN=1，先尽量接收）；
- 旋转到 **RDS** 字段，下区显示：
  - `PI 40A7  PTY 10`
  - `PS <8 字符电台名>`
  - `RT <RadioText>`，超过 30 字符自动滚动；
- FM 状态下，状态行优先显示 **PS**：`FM <PS> R49 S0`；
- AM/SW/LW 下 RDS 页显示 `RDS: FM ONLY`；
- 每 **100 ms** 读一次 RDS FIFO，每次最多 5 组，避免长时间占用 I2C；
- 没有数据时 RDS 页显示诊断：
  - `SYNC 0` → 芯片还没同步到 RDS（电台没发 RDS，或信号太弱）；
  - `SYNC 1  FIFO 0` → 已同步，等待组数据；
  - `SYNC 1  FIFO >0` 但 PI 仍为 0 → 解析/读取异常；
- RDS 组解析依据 `docs/manual-notes.md`（来自 AN332 第 27–28/52–53 页与 PU2CLR 实现）。

频率显示格式：

| 波段 | 显示 |
|---|---|
| FM | `101.100MHz` |
| SW | `14.270000MHz`（MHz，6 位小数） |
| AM / LW | `1000kHz` / `200kHz` |

> 短按会延迟约 350 ms 再上报，用来区分单击和双击；双击只循环步进，不会触发进入/退出编辑。
> UI **只在显示内容变化时重绘**：RSSI/SNR 变化 ≥2 才刷新，静止时不产生整屏 I2C 流量。

### 小游戏

按住编码器按键 **5 秒**进入游戏/工具菜单（收音机没就绪也能进）：

```
GAMES & TOOLS
> Snake
  Tetris
  Survivor
  Calculator
  Exit
ROTATE  SHORT:OK  5s:EXIT
```

| 位置 | 操作 |
|---|---|
| 菜单 | 旋转选择，短按开始，长按或按住 5 秒退出到收音机 |
| **贪吃蛇 Snake** | 旋转转向（每个移动周期只能转一次），短按暂停/继续，长按回菜单 |
| **俄罗斯方块 Tetris** | 旋转左右移动，短按旋转方块，长按硬降；游戏结束时短按重开、长按回菜单 |
| **星舰幸存者 Survivor** | 旋转**水平移动**，短按**冲刺**，升级时旋转选卡、短按确认；长按回菜单 |
| **计算器 Calculator** | 旋转选令牌，短按插入/执行，长按回菜单；按住 5 秒直接收音机 |
| 任意位置 | 按住 5 秒直接退出游戏，回到收音机 |

### 科学计算器

参考开源方案：

- **RotaryCalbasic**：旋钮 + tinyexpr 求值 + 分页键盘；
- **TinyExpr**（Zlib License，源码 `main/tinyexpr.c`）：中缀表达式解析，支持函数、括号、幂、阶乘、排列组合；
- 原版 RotaryCalbasic 用第二个 ADC 按键切模式；本机只有编码器按键，所以改成**一个可滚动的 5 列键盘**，所有键在同一张键盘里，不再需要 MODE。

```
┌────────────────────────────┐
│ 12+3*4                     │  ← 表达式（超长显示末尾）
│ = 24                       │  ← 按 = 后的结果
├────┬────┬────┬────┬────┤
│ 7  │ 8  │ 9  │ /  │ C  │
│ 4  │ 5  │ 6  │ *  │DEL │
│ 1  │ 2  │ 3  │ -  │ (  │
├────┴────┴────┴────┴────┤
│ ^ DEG M v   HOLD:BACK      │
└────────────────────────────┘
```

- 键盘：**5 列 × 12 行，共 60 键**；屏幕一次显示 **3 行**，选中项走到第 3 行后继续转，窗口自动上下滚动；
- 旋转：逐键移动，首尾循环；
- 短按：插入当前键 / 执行 `=`、`DEL`、`C`、`DEG`、`M±`；
- 长按 1 秒：返回游戏菜单；继续按住到 5 秒：直接退回收音机。

| 行 | 键 |
|---|---|
| 0 | `7 8 9 / C` |
| 1 | `4 5 6 * DEL` |
| 2 | `1 2 3 - (` |
| 3 | `0 . = + )` |
| 4 | `^ , MOD SIN COS` |
| 5 | `TAN ASIN ACOS ATAN SINH` |
| 6 | `COSH TANH ASNH ACSH ATNH` |
| 7 | `LOG LN SQRT CBRT ABS` |
| 8 | `EXP X^2 X^3 X^-1 N!` |
| 9 | `NPR NCR PI E DEG` |
| 10 | `M+ M- MR MC ANS` |
| 11 | `EE 10^ FLR CEIL RND` |

**按键行为（对标 Casio 线性输入）：**

- `SIN/COS/TAN` 按当前 `DEG/RAD` 解释，`ASIN/ACOS/ATAN` 也按当前角度制返回；
- `DEG` 键在角度制 / 弧度制之间切换，状态行显示 `DEG` 或 `RAD`；
- `LOG` 是常用对数（底 10），`LN` 是自然对数；
- `X^2 / X^3 / X^-1` 直接插入 `^2 / ^3 / ^-1`；
- `N!` 插入 `fac(`，`NPR` 插入 `npr(`，`NCR` 插入 `ncr(`，用逗号分隔参数，例如 `npr(5,2)`；
- `PI` 是 π，`E` 是自然常数 e，`EE` 插入科学计数法的 `E`（例如 `1EE3` = 1000）；
- `ANS` 是上一次 `=` 的结果，`M` 是内存；`M+ / M-` 把当前值（表达式有效时）累加到内存，`MR` 插入 `M`，`MC` 清零；
- `FLR / CEIL / RND` 分别插入 `floor( / ceil( / round(`；
- 按完 `=` 再按数字 → 开始新表达式；按运算符 → 自动用 `Ans` 继续算；
- 按 `=` 时自动补齐未闭合的右括号（Casio 习惯）；
- 出错时显示 `ERR @n`（n 为出错字符位置）或 `MATH ERR`；
- 结果用 `%.10g` 显示，绝对值 ≥1e10 或 <1e-9 时自动转科学计数法。

> 计算器是**线性输入**，不是 Casio 的 Natural-V.P.A.M. 自然书写显示；复数、矩阵、统计、方程求解、单位换算、DMS 暂未实现。


**星舰幸存者机制：**

- **移动**：只能水平移动（编码器），目的是躲敌人和捡经验，没有圆形轨道；
- **冲刺**：短按向左/右瞬移 24px，无敌 0.4 秒，冷却 4 秒，HUD 有冷却条；
- **自动攻击**：自动瞄准最近的敌人，**子弹会持续追踪**（基础转向速度，追踪卡可增强）；
- **敌人**：实心点 / 空心圈 / 叉形 / 大点精英，从顶部下落，带轻微横向漂移；
- **经验**：击杀后掉落闪烁经验点，向下掉到玩家线，左右移动扫过去拾取；
- **生命**：数字显示 `HP 100`，**没有上限**；受击后 1.2 秒无敌闪烁；
- **升级**：经验满后暂停，**三张图标卡三选一**：
  - 伤害、攻速、多重、生命、**吸血（按伤害百分比）**、**生命恢复**、护盾、
    磁力、**经验范围（拾取半径 +10px/层）**、移动速度、穿透、**暴击**、**减速**、**爆炸**、**追踪**；
- **难度**：随时间提高生成速度、血量和敌人种类；20/40/60 秒解锁新敌人；
- **Boss**：**每 10 级出现一个**，血量 = **等级 × 10**，从顶部缓慢下降，顶部显示 Boss 血条；击杀掉落 20 经验，突破危险线会造成 50 伤害；
- **失败**：HP 归零，短按重开、长按回菜单、按住 5 秒退出；
- **全图形**：卡牌和敌人全部用图标/形状表示，只有 HP、等级等数值用数字。

- 进入游戏时**收音机静音**（频率/音量不变），退出后恢复进入前的静音状态；
- 游戏模式会把编码器切到“短按立即上报”，按键没有 350 ms 双击延迟；
- 不保存最高分；
- 代码：`main/game.c`（菜单/贪吃蛇/俄罗斯方块）、`main/survivor.c`（星舰幸存者）。

## 低功耗

当前软件侧已做的省电措施：

| 措施 | 说明 |
|---|---|
| **CPU 80 MHz** | 160 → 80 MHz，I2C/OLED/游戏仍够用 |
| **FreeRTOS 500 Hz** | tick 中断从 1000 Hz 减半，编码器 2 ms 仍为 1 tick |
| **OLED 30 秒自动关屏** | 无操作 30 秒 `u8g2_SetPowerSave(1)`，任意编码器操作立即唤醒 |
| **只在变化时重绘** | RSSI/SNR 变化 ≥2 才刷新，静止时没有整屏 I2C 突发 |
| **串口阻塞读取** | 控制台没数据时真正阻塞，不再 20 ms 轮询 |

预计整机省 **20–30 mA**。进一步省电需要硬件配合：

- 换 **ME6211/XC6206** 低静态 LDO（AMS1117 静态约 5 mA）；
- **PAM8403 SHDN** 接 GPIO，不用时关功放（省 10–20 mA）；
- 给 Si4732 加 **32.768 kHz 晶振**（13/2 脚 + 22 pF），
  ESP32 不再输出 RCLK，才能进入 light sleep 做 mA 级待机。

## 设置持久化（NVS）

- 命名空间：`radio`
- 保存项：**最后波段、每波段频率、每波段 SSB 带宽、音量、静音、AGC、AM 带宽、天线电容**
- 切波段：自动记住当前波段的频率/带宽，恢复目标波段上次的频率/带宽
- **SSB 不保存**：开机和每次切波段后**强制关闭**；进入 SSB 时使用该波段记住的带宽
- 任何修改后 **延时 2 秒** 自动写入，连续拧编码器只写一次
- 上电：恢复最后波段 + 该波段频率/带宽 + 音量/静音 + AGC/AM 带宽/天线电容，**SSB 始终为 OFF**
- `BOOT_ALWAYS_FM` 默认为 0；改成 1 可让开机固定 FM 101.100MHz
- 想立即保存可在串口发 `save`
- 擦除设置：`idf.py erase-flash`，或串口发默认值后再触发保存

## SSB（USB/LSB）

Si4732-A10 与 Si4735-D60 同 die，支持通过补丁开启 SSB：

1. 首次进入 SSB 时，`si4732_ssb_enable()` 会：
   - 先 `POWER_UP(FUNC=15)` 查询 library ID
   - 以 **PATCH=1** 重新 POWER_UP
   - 把 `components/radio/si4732/ssb_patch_full.h`（完整补丁，约 15.8 KB，
     补丁 ID **0x9D29**，来源 Pocket-FT8 / SI4735 Touchscreen 工程）
     按 8 字节一行、每行等待 CTS 下载到芯片内部 RAM
   - 写 `SSB_MODE`（带宽/边带滤波/AVC/AFC）和 `SSB_BFO`
   - 补丁最后一行 CTS 置高即完成 boot（AN332 7.2.2，不再重复 POWER_UP），
     随后重新写 REFCLK/音量，并以 `AM_TUNE_FREQ` 的 ARG1 **D7:D6 边带位**调谐
     （`10`=USB，`01`=LSB；与 PU2CLR 库一致）
2. 补丁保存在芯片 RAM，**掉电或复位后丢失**；切换 FM/AM 不需要重新下载
3. 完整补丁约 2000 行，400 kHz 下下载约 2~4 秒；期间 UI 暂停刷新、跳过总线扫描

> **注意**：补丁内容来自 PU2CLR 库收录的 Vadim Afonkin 版本，仅建议个人实验使用，
> 不要用于商业产品。本板无晶振，SSB 补丁也使用外部 RCLK（XOSCEN=0）。

SSB 只影响 AM 模式（MW/SW/LW），FM 下调用会返回错误；SSB 模式没有硬件搜台，
`si4732_seek()` 会返回 `ESP_ERR_NOT_SUPPORTED`。

## Si4732 驱动 API（`components/radio/si4732/si4732.h`）

```c
si4732_init();                 // 复位 + 上电 FM + REFCLK + 音量
si4732_set_band(SI4732_BAND_SW);
si4732_tune(9700);             // kHz
si4732_seek(true);             // 向上搜台
si4732_set_volume(40);         // 0~63
si4732_get_status(&status);    // 频率 / RSSI / SNR / SSB / valid
si4732_set_property(prop, v);  // AN332 通用属性

si4732_ssb_enable(true);        // 下载补丁并进入 USB（仅首次下载）
si4732_ssb_set_bfo(-150);       // BFO 偏移 Hz
si4732_ssb_set_bandwidth(SI4732_SSB_BW_2K2);
si4732_ssb_disable();           // 回到普通 AM
```

实现要点：

1. 每条命令前/后都轮询 STATUS 的 CTS 位（bit7），ERR 位（bit6）置位时报错
2. `POWER_UP` 参数：FM 用 `FUNC=0`，AM/SW/LW 用 `FUNC=1`，OPMODE=0x05（模拟输出），XOSCEN=0（外部 RCLK）
3. 上电后设置 `REFCLK_FREQ=32768`、`REFCLK_PRESCALE=1`，否则频率整体偏移
4. FM 与 AM 模式切换需要重新 `POWER_UP`；MW/SW/LW 之间只改频率
5. TUNE_STATUS 的 READFREQ：FM 单位 10 kHz，AM 单位 kHz；**调谐完成看 STATUS 的 STC 位，不看 VALID**
   （VALID 只表示信号达到搜台门限，没接天线时调谐已完成但 VALID=0）
6. `FM_TUNE_FREQ` 必须带 4 个参数（最后一个 `ANTCAP=0` 表示自动）；`AM_TUNE_FREQ` / `AM_SEEK_START` 带满 6 字节，ANTCAPL 在短波（>1800 kHz）时置 1
7. 每次切换波段都会写入 seek 上下限与步进（FM 属性单位 10 kHz），避免 SW/LW 搜台跑回中波范围
8. 音量与静音分离：`si4732_set_volume()` 只写 RX_VOLUME，静音用 `si4732_set_mute()`
9. SSB 补丁：PATCH 模式上电 → 8 字节/行、每行等 CTS 下载 → 写 `SSB_MODE`/`SSB_BFO`
   → 正常 AM 模式重新上电 → `AM_TUNE_FREQ` 的 **ARG1 D7:D6** 选择边带（01=LSB，10=USB）
10. `SSB_BFO` 是有符号 Hz，写成 16 位补码；`SSB_MODE` **高字节**是
    `AVC_DIVIDER / AVCEN / SMUTESEL / DSP_AFCDIS`，**低字节**是 `AUDIOBW[3:0] | SBCUTFLT[7:4]`
11. **总线模式在 RST 上升沿由 GPO1/GPO2 采样决定**（AN332 第 6 节）：
    2-wire 要求 GPO1=1、GPO2=0。驱动在复位前把 GPO1（GPIO3）推挽拉高，
    RST 上升 50 µs 后再释放为输入上拉，避免落进 3-wire 模式导致 I2C 完全不应答

## 参考资料

| 资料 | 位置 | 用途 |
|---|---|---|
| PU2CLR SI4735 Arduino 库 | `D:\Desktop\SI4735` | 命令参数、波段配置、RDS / SSB 实现参考 |
| AN332 官方示例代码 | `AN332_Si47xxExampleCode/` | 复位时序、CTS 轮询、FM/AM 命令格式 |
| AN332 编程手册 | `AN332.pdf` | 完整命令与属性定义 |
| Si4732-A10 数据手册 | `Si4732-A10.pdf` | 引脚、电气参数、RCLK 要求 |

## 待办路线（骨架之后）

- [ ] GPO1 下降沿中断 + 信号量替代 TUNE_STATUS 轮询（降低调谐期间的 I2C 占用）
- [ ] OLED 多页面：主界面 / 信号质量 / 版本信息 / 音量条
- [ ] 频率收藏与掉电保存（NVS：频率、波段、音量、静音状态）
- [ ] FM 立体声指示（解析 `FM_RSQ_STATUS` 的 STEREO 位）
- [ ] RDS：`FM_RDS_STATUS` 读取电台名 / 节目类型
- [ ] RSSI/SNR 滑动平均平滑（降低读数跳动）
- [ ] 编码器加速（快速旋转时步进加倍）
- [ ] 电池供电与低功耗

## 调试顺序

1. 上电看日志：`I2C 扫描` 应出现 `0x11`（Si4732）和 `0x3C`（OLED）
2. 若没有 0x11：查 SENB 是否接地、RST 是否被拉低、**SDA 外部 10 kΩ 上拉**、
   **INT（INTB / GPO2/INT，3 脚）外部 10 kΩ 下拉到 GND**，以及供电是否稳定 3.3 V
3. 若频率偏移：确认 GPIO5 有 32.768 kHz 波形、`REFCLK_FREQ` 设置为 32768
4. 串口发 `f101100`，听扬声器是否有声音
5. 切 `am` + `a1000` 测磁棒天线
6. 发 `sw` + `s9700`，再发 `usb`/`lsb`，听 SSB 是否有啸叫/语音
7. 最后再接编码器和 OLED 排查交互

## 常见问题

| 现象 | 原因 / 处理 |
|---|---|
| I2C 扫描不到 0x11 | SENB 未接地、RST 悬空、上拉缺失、模块没供电 |
| 芯片时有时无 / 偶发 NACK | **INT（3 脚）悬空或被上拉** → 外部 10 kΩ 下拉到 GND；**SDA 只有内部上拉** → 外部加 10 kΩ 到 3V3 |
| 冷启动正常，按 RST 后 `POWER_UP` 失败 | Si4732 没有真正复位（RST 线未接/虚焊），芯片仍在 powerup，`POWER_UP` 返回 ERR；固件已加“先 POWER_DOWN 再重试”兜底，仍建议检查 GPIO4 → RST（9 脚） |
| 加/拔 INT 后 I2C 完全无响应 | INT 被上拉时芯片采样成 **SPI 模式**；INT 被下拉（0）且 GPO1=0 时进 **3-wire**。2-wire 必须 INT=0、GPO1=1 |
| 两节 1.5 V 干电池供电不稳定 | 标称 3.0 V，带载跌破 2.7 V；需要稳定 3.3 V（USB/充电宝 + LDO，或 3.7 V 锂电 + LDO） |
| 频率整体偏移 | RCLK 没输出或 `REFCLK_FREQ` 没设成 32768 |
| 调谐总超时 | 芯片未正常上电（检查 POWER_UP 后的 CTS），或天线/波段不匹配 |
| OLED 花屏 | I2C 速率过高，把 `BOARD_I2C_CLK_HZ` 降到 400k 以下 |
| 上电直接进下载模式 | GPIO9（BOOT/编码器按键）上电瞬间被按住 |
| 串口命令没反应 | 命令走 UART0（GPIO20/21），不是 USB |
| SSB 没声音或啸叫 | 先用 `bfo150`/`bfo-150` 微调；确认在 SW/AM 波段 |
| SSB 切换后频率偏移 | 补丁模式上电后没有重新写 `REFCLK_FREQ`，检查 RCLK 与 `si4732_patch_power_up()` |
| OLED 显示 `Si4732 NOT READY` | 屏幕第二行：`SI47` 是 0x11 是否在线，`RCLK` 是时钟是否启动；第三行 `ERR 阶段 错误码` 指出卡在哪一步；也可发 `diag` |
| 日志 `复位后等待 CTS 失败` | I2C 没有应答：SENB 是否接 GND、模块是否供电、地址是否 0x11（不是 0x22） |
| 日志 `等待 CTS 超时` | RCLK 没有到达芯片：量 GPIO5 应为约 1.6V（32.768kHz 50% 方波），检查到模块 RCLK 的连线 |
