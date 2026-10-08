# ESP32-C3-SuperMini + ST7789 —— futu 持仓桌面看板

**状态:看板固件已实现并编译通过 ✅**

- 当前固件 `src/main.cpp` = **futu 持仓看板**（数据源:腾讯批量行情接口）
- 接线、屏幕参数、颜色配置与点亮测试阶段**完全一致，未改动**
- 颜色配置锁定为 `3 RGB/INVOFF`（见「二、颜色配置」）
- 旧的 5 阶段点亮测试已精简为串口命令 `d`（视觉自检）

> ⚠️ **变更记载**：点亮测试阶段的旧 `src/main.cpp` 已被看板固件覆盖。
> 它的全部结论（接线表、颜色配置、6 个坑、排障表）都完整保留在本文档中；
> 自检能力（彩条 / 边界 / 四角 / 中文抽查 / 背光 PWM）保留在串口命令 `d` 里。

---

## 目录

| 章节 | 内容 |
|---|---|
| 一 | 接线表（已实测确认） |
| 二 | 颜色配置（踩过坑） |
| 三 | 点亮测试内容 |
| 四 | 串口命令 |
| 五 | 编译 / 烧录 |
| 六 | 踩过的 6 个坑 |
| 七 | 排障速查 |
| 八 | 画面函数（历史） |
| 九 | 文件说明 |
| **十** | **futu 持仓看板（当前固件）** |
| 十一 | 中文字库 |
| 十二 | 可选：走 futu OpenD 的桥 |

---

## 一、接线表(已实测确认)

| 屏幕丝印 | ESP32-C3-SuperMini | 备注 |
|---|---|---|
| VCC | 3V3 | 不要接 5V |
| GND | GND | |
| SCL | **GPIO4** | 时钟。注意:不是 C3 的默认 SPI 脚 |
| SDA | **GPIO6** | 数据(MOSI) |
| RES | **GPIO3** | 复位 |
| A0 (= DC) | **GPIO5** | 数据/命令选择,有些模块标 `DC` 或 `RS` |
| CS | **GPIO7** | 片选 |
| BLK | **GPIO10** | 背光,PWM 调光 |

> ⚠️ 这套引脚**不是** ESP32-C3 的硬件 SPI 默认脚(默认是 SCK=6 / MOSI=7)。
> 走 GPIO 矩阵也能正常工作,但频率上限比 IO_MUX 低,所以本工程用 **20MHz** 而不是 40MHz。
> 想提速就把 `platformio.ini` 里的 `-DTFT_SPEED` 往上调,花屏就退回来。

### 避开的脚

| 脚 | 原因 |
|---|---|
| GPIO8 | 板载 LED |
| GPIO9 | BOOT 按键(本工程用它做配置切换) |
| GPIO2 | strapping 脚,上电电平影响启动 |
| GPIO11–17 | 内部接 flash,不可用 |
| GPIO18/19 | USB D-/D+ |
| GPIO20/21 | UART0 TX/RX(本工程串口已走 USB CDC) |

---

## 二、颜色配置(重要,踩过坑)

### 结论

**正确配置是 `3 RGB/INVOFF`**,已写死为默认值。

### 为什么需要手动关掉反色

Adafruit 的 ST7789 `init()` 序列里**硬编码发送了 `INVON`**(源码 `Adafruit_ST7789.cpp` 中那行注释写着 `// 7: hack`)。

所以库的默认基准是 **反色开启**,而这块面板需要 **不反色**。结果是:

| 发出的颜色 | 实际显示 | 现象 |
|---|---|---|
| 白 (255,255,255) | 黑 | 白底变黑底 |
| 红 (255,0,0) | 青 | 红变青 |
| 绿 (0,255,0) | 品红 | |
| 蓝 (0,0,255) | 黄 | |

修法就是 init 之后调 `tft.invertDisplay(false)` 发一次 `INVOFF`。

### 四种配置的含义

| 编号 | 配置 | 说明 |
|---|---|---|
| 1 | `RGB/INVON` | 库的默认状态 |
| 2 | `BGR/INVON` | 红蓝互换时用 |
| 3 | `RGB/INVOFF` | ✅ **本机正确** |
| 4 | `BGR/INVOFF` | 两者都反 |

> 补充:`ST77XX_MADCTL_BGR` 这个宏在本版本库里**不存在**,BGR 位要自己定义 `0x08`。

### 切换配置的两种方式

1. **长按板子上的 `BOOT` 键 700ms** —— 循环切换 4 种配置,底部状态栏和串口日志会显示当前配置
   - 长按而不是短按,是为了避免误触把已经正确的颜色弄乱
   - 开机前 3 秒不响应(GPIO9 是 strapping 脚,上电瞬间电平未稳)
2. **串口命令** —— 见下文"串口命令"

---

## 三、测试内容(无限循环,约 28 秒一轮)

| 阶段 | 屏幕标题 | 内容 | 时长 | 检查什么 |
|---|---|---|---|---|
| P0 | `CAL n/4` | 4 种颜色配置各演一遍红/绿/蓝/黑白 | 16s | 只在**开机**和串口发 `c` 时跑 |
| P1 | 无 | 8 种纯色铺满全屏,色名居中大字 | 8.8s | 颜色对不对 |
| P2 | `BOUNDS` | 白边框 + 四角方块 + 四边中点 + 十字 + 正圆 | 3.5s | 分辨率选没选错、有无偏移 |
| P3 | `BARS` | 上半 8 色彩条,下半 16 级灰阶 | 3.5s | 是否平滑无跳变 |
| P4 | `TEXT` | 三种字号文字 + 引脚与配置信息 | 3.5s | 字体渲染 |
| P5 | `BLK TEST` | 背光硬开关闪 3 次 + PWM 呼吸 2 次 | 5s | 背光是否受 GPIO10 控制 |

**P2 最关键** —— 四条白边要紧贴屏幕物理边缘,四角方块要真在角上,中间的圆要**正圆**而不是椭圆。
出现黑边 / 偏移 / 画面截断,说明 `main.cpp` 顶部的 `PANEL_xxx` 宏选错了。

屏幕底部一直显示 `cfg <配置名> rot<N> round<轮号>`,`round` 在变就说明程序活着。

---

## 四、串口命令

```bash
python capture.py          # 抓 20 秒
python capture.py 60       # 抓 60 秒
python capture.py 30 COM5  # 指定串口
```

`capture.py` 只读,不发命令。要发命令需要自己开串口写(注意下面的坑)。

| 命令 | 作用 |
|---|---|
| `1` `2` `3` `4` | 锁定某种颜色配置 |
| `b` | 在 RGB / BGR 之间切换 |
| `i` | 在 INVON / INVOFF 之间切换 |
| `r` | 旋转 90 度 |
| `a` | 恢复自动轮换 |
| `c` | 重新跑一次配色校准 |
| `h` | 显示帮助 |

---

## 五、编译 / 烧录

```bash
cd H:/VSCODE/ESP32-C3-ST7789
pio run                 # 只编译
pio run -t upload       # 编译并烧录
```

> ⚠️ **别用 `pio device monitor`** —— 它在管道/重定向环境下无法运行,而且会拨 DTR/RTS。
> 看串口用 `capture.py`。

### 修改引脚 / 速度

不用动 `main.cpp`,改 `platformio.ini` 的 `build_flags`:

```ini
-DTFT_SCLK=4
-DTFT_MOSI=6
-DTFT_CS=7
-DTFT_DC=5
-DTFT_RST=3
-DTFT_BLK=10
-DTFT_SPEED=20000000
```

### 修改分辨率

`src/main.cpp` 顶部三选一(本机实测为 240x320):

```cpp
#define PANEL_240x320   // 2.0" / 2.4"  ← 默认
// #define PANEL_240x240   // 1.3" 方形
// #define PANEL_135x240   // 1.14" 长条
```

---

## 六、踩过的 7 个坑(都已修)

### 1. 串口一个字都收不到

ESP32-C3-SuperMini 的串口走 **USB CDC**,但 `esp32-c3-devkitm-1` 板默认把 `Serial`
映射到 UART0(GPIO20/21),而那两个脚正好是 USB 的 D-/D+,所以电脑端完全收不到。

```ini
build_flags =
    -DARDUINO_USB_CDC_ON_BOOT=1
    -DARDUINO_USB_MODE=1
```

### 2. `spiAttachMISO(): SPI does not have default pins on ESP32C3!`

ESP32-C3 没有默认 MISO 脚。不要自己调 `SPI.begin(sck, -1, mosi, -1)`,
用显式指定引脚的构造函数让库自己管:

```cpp
Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);
```

### 3. 没有串口监视器时程序卡死

USB CDC 下没人在读串口时 `Serial.print` 会阻塞,加一行:

```cpp
Serial.setTxTimeoutMs(0);
```

### 4. 打开串口会把芯片按在复位态,COM 口直接消失

ESP32-C3 的 USB **DTR/RTS 直通内置 USB-Serial-JTAG 复位电路**。
pyserial 打开串口时默认拉高 DTR/RTS 会导致芯片复位;若脚本异常退出时线还被按着,
芯片卡在复位态,**USB 设备从系统消失,COM5 不见了**,而且不会自恢复。

- 恢复方法:**拔插 USB 线**(或按板子 `RST` 键)
- 预防方法:用 `capture.py`,它打开后立刻 deassert DTR/RTS,并在 `finally` 里必定释放

### 5. `ledcAttach` 不存在

本工程装的是 Arduino core **2.0.17**。`ledcAttach` 是 core 3.x 的 API。

| | core 2.x | core 3.x |
|---|---|---|
| 初始化 | `ledcSetup(ch,freq,bits)` + `ledcAttachPin(pin,ch)` | `ledcAttach(pin,freq,bits)` |
| 写占空比 | `ledcWrite(ch,duty)` | `ledcWrite(pin,duty)` |

代码里用 `ESP_ARDUINO_VERSION_MAJOR` 做了兼容。

### 6. `ST77XX_DARKGREEN` / `PURPLE` / `DARKGREY` / `MADCTL_BGR` 不存在

Adafruit 只定义了 9 种 `ST77XX_*` 颜色:`BLACK WHITE RED GREEN BLUE CYAN MAGENTA YELLOW ORANGE`。
要别的颜色自己算:

```cpp
tft.color565(128, 0, 128)   // 紫
#define ST77XX_MADCTL_BGR 0x08  // 本版本库没定义, 自己补
```

### 7. 重启后花屏（GRAM 残留 + 背光开太早）

ST7789 的显存（GRAM）**不随 ESP32 重启而清零** —— 板子复位时 3.3V 只是跌落一下，
屏幕并未真正断电。而 `Adafruit_ST7789::init()` 只发复位和配置命令，**从不发 RAMWR**，
也就是说**它不清屏**（源码里 `init()` 最后只有 `displayInit(generic_st7789); setRotation(0);`）。

于是重启后屏上是上一次的画面。而代码又犯了三件事：

1. 背光在 `tft.init()` **之前**就开到 255 → 用户立刻看到残留画面
2. `uiDrawFrame()` 只画顶栏(24px)和底栏，中间 276px 要等 `uiSetPage()` 才覆盖
3. `ROW_TOP + 6*46 = 300`，而底栏从 `320-18 = 302` 开始画 → **y=300/301 两像素永远没人画**

修法：

- `uiBegin()` 里初始化期间先 `uiBacklight(0)`，画面就绪后再点亮
- `tft.init()` 之后立即 `tft.fillScreen(COLOR_BG)` 全屏清一次
- 底栏起点改用 `ROW_TOP + ROWS_PER_PAGE * ROW_H`，消除 2px 死角

> 经验：**只要屏幕不断电，就假设 GRAM 里是脏的**。开机流程应该是：
> 关背光 → 初始化 → 全屏清 → 画完画面 → 再开背光。

---

## 七、排障速查

| 现象 | 可能原因 |
|---|---|
| 重启后花屏（内容像上一次的画面） | GRAM 残留，见「六、坑 7」；已修 |
| 花屏是随机雪花/彩条且持续不消 | SPI 太快：`-DTFT_SPEED=10000000`；或串口发 `d` 看自测图是否仍花 |
| 背光不亮 | BLK 没接对（有些模块 BLK 板内直连 VCC，则不受 GPIO10 控制，背光常亮） |
| 屏幕全黑但背光亮 | DC / RES / CS 接错,或 SCL/SDA 接反 |
| 花屏、雪花点 | 降速:`-DTFT_SPEED=10000000` |
| 画面偏移、有黑边 | 分辨率宏选错 |
| 颜色发青/发暗(全反色) | 需要 `INVOFF`,长按 BOOT 切到配置 3 |
| 红蓝互换 | 需要 BGR,长按 BOOT 切到配置 4 |
| 画面上下/左右颠倒 | 串口发 `r` 旋转,或改 `g_rot` 初值 |
| 串口无输出 | 漏了 `-DARDUINO_USB_CDC_ON_BOOT=1` |
| **COM 口整个消失** | DTR/RTS 把芯片按在复位态了。拔插 USB 或按 RST;以后用 `capture.py` |
| 串口偶发乱码/断行 | USB CDC 无流控,属正常现象;按 `round N` 计数判断进度 |

---

## 八、画面函数（历史）

点亮测试固件里那批 `phaseXxx()` 函数已被看板固件取代，本节仅存档它们的用途，
要看现行实现请直接读 `src/ui.cpp`（`drawRow()` / `drawTopBar()` / `drawBottomBar()` / `uiDrawCnText()`）。

| 旧函数 | 现在在哪 |
|---|---|
| `phaseSolid()` / `phaseBacklight()` | 合并进串口命令 `d` 的视觉自检 |
| `phaseBounds()` / `drawBars()` | 合并进串口命令 `d` 的视觉自检 |
| `phaseText()` | 被 `uiDrawCnText()`（中文点阵）取代 |
| `phaseCalibrate()` | 被「串口 `1`-`4` + BOOT 长按」取代（配置已定，不用每次校准） |
| `logf()` / `smartDelay()` | `logf()` 保留在 `main.cpp`；看板循环不再需要可打断延时 |

### 1. 旧测试固件的阶段函数

```
phaseSolid()      阶段1 纯色          -> 并入串口命令 d
phaseBounds()     阶段2 边界测试      -> 并入串口命令 d
drawBars()        阶段3 彩条+灰阶     -> 并入串口命令 d
phaseText()       阶段4 文字          -> 被 uiDrawCnText() 取代
phaseBacklight()  阶段5 背光          -> 并入串口命令 d
```

### 2. 旧工具函数 → 现役对应

| 旧函数 | 现在叫什么 |
|---|---|
| `logf("...", ...)` | `logf()`（保留在 `main.cpp`） |
| `smartDelay(ms)` | 不再需要（看板循环是事件驱动，不阻塞） |
| `banner(title,bg,fg)` | `drawTopBar()`（`ui.cpp`，内部静态） |
| `footer(round)` | `drawBottomBar()`（`ui.cpp`，内部静态） |
| `applyColorCfg()` | `uiSetColorCfg(idx)`（`ui.h` 导出） |
| `blkWrite(0..255)` | `uiBacklight(0..255)`（`ui.h` 导出） |

### 3. 画图 API 速查

```cpp
tft.fillScreen(color);
tft.fillRect(x, y, w, h, color);
tft.drawRect(x, y, w, h, color);
tft.drawCircle(x, y, r, color);
tft.fillCircle(x, y, r, color);
tft.drawLine(x0,y0,x1,y1,color);
tft.setCursor(x, y);
tft.setTextSize(1..);
tft.setTextColor(fg);
tft.setTextColor(fg, bg);   // 带背景色, 避免残影
tft.print("...");  tft.printf("%d", n);
tft.color565(r, g, b);      // 自定义颜色
```

> 刷新局部区域时用 `setTextColor(fg, bg)` 或先 `fillRect` 清底,否则会有残影。

### 已知可用配置

| 项 | 值 |
|---|---|
| 分辨率 | 240x320 |
| 颜色配置 | `3 RGB/INVOFF` |
| SPI 速度 | 20MHz(可试着提到 40MHz) |
| rotation | 0(`g_rot` 初值) |
| 背光 | GPIO10,PWM 5kHz 8bit |

---

## 九、文件说明

| 文件 | 内容 |
|---|---|
| `platformio.ini` | PlatformIO 配置，引脚和速度都在 `build_flags` 里 |
| `src/config.h` | 引脚 / 分辨率 / 布局 / 刷新周期 / 颜色，**改配置先看这里** |
| `src/main.cpp` | 看板主流程：WiFi、定时拉行情、翻页、串口命令、视觉自检 |
| `src/market.h/.cpp` | 腾讯批量行情：HTTP 拉取 + 流式解析（不依赖 ArduinoJson） |
| `src/ui.h/.cpp` | 屏幕：色彩配置、中文点阵渲染、行布局、**局部刷新** |
| `src/wifi_setup.h/.cpp` | **Web 配网**：AP 热点 + 通配 DNS + captive portal 探测 + 配置页面 + NVS 凭据 |
| `src/holdings.h` | **自动生成**：持仓表（代码/名称/成本/数量），源 `tools/gen_holdings.py` |
| `src/font_cn.h` | **自动生成**：16x16 中文点阵字库，源 `tools/gen_font.py` |
| `src/secrets.h` | WiFi 凭据的**可选兜底**（NVS 优先；正常使用不需要这个文件） |
| `tools/gen_holdings.py` | 读 `stocks.txt` 生成 `holdings.h` |
| `tools/gen_font.py` | 用 PIL 渲染生成 `font_cn.h` + 预览图 |
| `tools/serial_cmd.py` | 安全地发串口命令并读回应（`capture.py` 的写版） |
| `tools/provision.py` | **串口配网**：不用热点/手机，直接输 SSID+密码（已端到端验证） |
| `capture.py` | 安全抓串口（不拨 DTR/RTS，`finally` 必定释放） |
| `README.md` | 本文件 |

---

## 十、futu 持仓看板（当前固件）

### 1. 它长什么样

240x320 竖屏，一页 6 行，14 个持仓分 3 页自动轮播：

```
┌───────────────顶栏 24px──────────────┐
│ 持仓看板                ● 1/3        │
├───────────────每行 46px──────────────┤
│ NFLX     +0.44      ┌ +0.66% ┐       │  第一行：代码 / 涨跌额 / 涨跌幅色块
│ 奈飞                   67.50         │  第二行：中文名 / 现价（右对齐）
│ ──────────────────────────────────── │  分隔线
│ SKHY     -0.11      ┌ -0.06% ┐       │
│ SK海力士              195.02         │
│ ...（共 6 行）                         │
├───────────────底栏 18px──────────────┤
│ update 3s ago              已更新    │
└──────────────────────────────────────┘
```

- 中式习惯 **红涨绿跌**；改美式就把 `config.h` 的 `COLOR_UP` / `COLOR_DOWN` 对调
- 停牌/取不到数据的标的显示灰色 `--`
- 涨跌幅用整块色块包裹，扫一眼就知道强弱

### 2. 数据源：为什么是腾讯，不是 futu OpenD

| 方案 | 优点 | 缺点 |
|---|---|---|
| **腾讯 `qt.gtimg.cn`（默认）** | ESP32 **独立运行**，PC 不用开机，无需 OpenD，零额外依赖 | 非券商级数据源 |
| futu OpenD（可选桥） | 券商级数据，可拿持仓成本 | 必须 PC 常开 + OpenD 常登，数据要绕一道 HTTP |

选腾讯的理由：看板挂在桌上，**不应该依赖 PC 是否开机**。实测 14 个标的响应体只有 **5.4KB**，一次请求 200~400ms。
如果你更信任券商源，用第十二章的桥，把 `market.cpp` 里的 URL 换掉即可（JSON 字段已对齐）。

### 3. 上手：烧录 → 配网 → 出画面

```bash
python tools/gen_holdings.py     # 1) 从 stocks.txt 生成持仓表
python tools/gen_font.py         # 2) 生成中文字库（详见第十一章）
pio run -t upload                # 3) 烧录（USB 线插板子，COM5）
```

烧完后设备**自己开热点**，不用改任何代码、不用重新编译：

| 步骤 | 操作 |
|---|---|
| 1 | 手机/电脑连热点 `FutuBoard-XXXX`（**开放热点，无密码**，名字在屏上） |
| 2 | 浏览器打开 `http://192.168.4.1`（其实随手输个网址也会跳到配网页） |
| 3 | 下拉列表选你的 WiFi（或手动输入隐藏网络），填密码，点「保存并重启」 |
| 4 | 设备重启后自动联网并开始显示行情 |

#### 开放热点会不会被手机自动断开？不会（已专门处理）

Android/iOS/Windows 连上后会偷偷探测「能不能上网」。探测失败时手机就把这个 WiFi
标成「无互联网」，然后**自动切回移动数据或家里 WiFi** —— 现象就是「连了一下就断」。

本项目不用密码，而是把这个探测链路接完整：

| 环节 | 做法 |
|---|---|
| DNS | `DNSServer` 通配：所有域名都解析到 `192.168.4.1` |
| Android | `GET /generate_204` → **204 No Content** |
| iOS / macOS | `GET /hotspot-detect.html` → `Success` 页面 |
| Windows | `GET /connecttest.txt` → `Microsoft Connect Test` |
| 任意其它路径 | 302 重定向到配网页 |

系统以为网络正常，就会稳定保持连接。资源开销可忽略（内存 +0.4KB）。

> ⚠️ 如果你连过之前的**带密码版**热点，手机可能因为「加密方式变了」而连不上 ——
> 到 WiFi 设置里**忘记/删除 `FutuBoard-XXXX`**，再重新连接（无密码）。
>
> 想加密码的话：把 `src/wifi_setup.cpp` 里的 `AP_USE_PASSWORD` 改为 `1`。

凭据存在 **NVS** 里，断电不丢，**以后不用再进配网**。

> `src/secrets.h` 现在只是**可选的编译期兜底**（比如批量刷多台时想内置固定 WiFi）。
> 优先级：NVS > secrets.h > 进配网。正常使用完全不需要这个文件。

### 4. 配网交互与兑底行为

| 场景 | 怎么做 |
|---|---|
| 换 WiFi / 连不上想重配 | 串口发 `w`，或 BOOT 键**长按 3 秒**（会先清除旧凭据） |
| 只进配网页面、保留旧凭据 | 串口发 `w` |
| 连不上时不按键也能配网 | STA **连续失败 3 次会自动进配网** |
| 配网页开太久忘了关 | **30 分钟无客户端连接**才超时，超时自动重启（热点必定重新广播） |
| 手机搜不到热点 | 先看屏上是否处于配网模式；串口发 `i` 看 `ap_ip` 是否 `192.168.4.1` |
| 不想重新烧录就清凭据 | 配网页底部「清除已保存的 WiFi」，或串口发 `W` |

#### 【已修的 bug】热点关掉后再也开不回来
初版有个隐蔽的状态机 bug，正好就是「连接了一下就再也搜不到热点」的元凶：

```cpp
static void leaveConfigMode() {
  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  // ← 没有重置 g_mode！
}
```

而所有「进配网」入口都有短路保护：

```cpp
void wfEnterConfigMode() {
  if (g_mode == WIFI_MODE_CONFIG) return;   // ← 被永久卡住
```

于是配网超时后：AP 被关、`g_mode` 仍是 `CONFIG`、再调 `wfEnterConfigMode()` 直接 return
——**热点永远开不回来**，除非重新烧录。

现在做了三层防护：
1. `leaveConfigMode()` 重置 `g_mode = WIFI_MODE_STA_FAIL`
2. 配网超时不再走 `leaveConfigMode`，而是直接 `ESP.restart()`
   —— 重启后没凭据一定会重新进配网，热点必定重新广播
3. 每个 `wfPoll()` 周期调 `ensureApAlive()`：发现 `softAPIP()` 为 `0.0.0.0` 就自动重开热点

教训：**任何带「已进入某模式」短路保护的函数，退出时必须重置模式变量。**

配网页是 **纯手写 HTML + 零外部资源**（不能用 CDN —— 配网时设备还没上外网），
自带附近 WiFi 扫描列表（带信号强度）。

#### 串口配网（完全绕开手机和热点）★ 推荐

网页配网要依赖「手机能搜到热点」+「浏览器能打开页面」。手机侧一旦有
玄学问题（WiFi 列表缓存、省电扫描限制、随机 MAC、自动切回移动数据…），
整个配网就卡住了 —— 这时用串口配网，只有一根 USB 线，没有那些变量：

```bash
python tools/provision.py                       # 交互式，会问 SSID 和密码
python tools/provision.py --ssid "MyWiFi" --pass "12345678"    # 一行式
python tools/provision.py --ssid "OpenWiFi" --pass ""          # 开放网络
```

设备侧会**先真连一次、连上才写 NVS**，并回读校验：

```
[CFG] verify OK: ip=192.168.1.43 rssi=-59 ch=2 after 9900ms
[CFG] nvs write: ssid=13 pass=0 bytes; handle closed (committed)
[CFG] nvs readback: "IP-COM_02A120" -> MATCH
[PROV] OK
```

脚本最后**不依赖设备输出**，而是再查一次 `saved_ssid` 来确认（见下文 CDC 丢输出）。

也可手动用串口命令：发 `C` 后设备会逐步问 SSID / 密码（交互式）。

#### 关于 WiFi 扫描（踩过的坑，有实测数据）

**结论：ESP32 只有在"纯 STA 模式、没有 AP 在跑"时扫描才可靠。**

| 扫描时的状态 | 实测结果 |
|---|---|
| AP 已开 + 有客户端连着 | 扫不到 / 返回失败 |
| AP 已开 + 无客户端 | 只扫到 6 个 |
| **纯 STA、射频空闲**（现在的做法） | **扫到 11~14 个，4~7 秒** |

C3 只有一个射频，APSTA 共存时 AP 必须常驻一个信道，扫描要逐个信道切过去 —— 结果就是丢包甚至失败。
所以现在的顺序是：**先纯 STA 独占扫描 → 缓存结果 → 再开 AP**。

代价与应对：
- 扫描要 4~7 秒，这期间**热点还没开**。屏幕会先显示「正在扫描附近的 WiFi」，不会让你干等黑屏。
- 点页面上的「重新扫描」必须先关 AP 才能扫，所以**热点会断 5~10 秒**。
  页面会先弹出提示页，扫完自动重开热点，手机重连后刷新即可（提示页 12 秒自动跳回）。
- 扫描失败也不影响配网：列表为空时，**页面下方的「手动输入名称」照样能用**。

串口发 `s` 可以随时做一次诊断扫描，逐条打印 SSID / 信道 / RSSI：

```
[SCAN] start mode=1 ap_clients=0 ch=1 heap=230816
[SCAN] result n=14 (OK) dt=3789ms
[SCAN]    0) ssid="BBC" rssi=-34 ch=8 enc=4
[SCAN] end   mode=1 ap_clients=0 ch=1
```

`n` 为负数就是失败（`-1` = RUNNING，`-2` = FAILED）。
`GET /status` 也会返回 `ap_clients` / `channel` / `last_scan_n` / `scan_options`，方便脚本排查。

### 5. 持仓清单怎么改

`stocks.txt`（`C:\Users\Subuntu\.pi\agent\skills\futu-daily-report\stocks.txt`）是唯一数据源：

```
# 代码 名称 [买入价 数量]
US.NFLX 奈飞 77.06 10
US.RKLB Rocket Lab 67.123 30     <- 名称含空格也能解析
```

改完重跑 `python tools/gen_holdings.py` 再编译即可。
脚本会报出解析问题（字段不足、代码非法、代码重复）以及每页行数统计。

### 6. 局部刷新 —— 为什么它不卡

这是看板能每 5 秒刷 14 个标的的关键。全屏重画 vs 单行重画：

| 操作 | 数据量 | @20MHz SPI 耗时 |
|---|---|---|
| 全屏（不刷新） | 153,600 B | ~61 ms |
| **单行（实际做法）** | 240x45x2 = 21,600 B | **~9 ms** |
| 底栏（每秒走字） | 240x18x2 = 8,640 B | ~3.5 ms |

`uiRefreshPage()` 只重画内容和上次**不一致**的行（价格/涨跌幅变化超过 0.0005 才认为脏）。
所以 14 个标的实际只改几个时，一帧开销几乎为 0。

### 7. 看板专属串口命令

| 命令 | 作用 |
|---|---|
| `p` | 下一页（同时关掉自动轮播） |
| `n` | 自动轮播 开/关 |
| `r` | 立即刷新行情 |
| `m` | **演示模式 开/关**（不联网，用持仓成本造数据） |
| `s` | 诊断扫描 WiFi（逐条打印 SSID/信道/RSSI） |
| `C` | **串口配网**（不用热点/手机，直接输 SSID 和密码） |
| `i` | 打印完整设备状态（WiFi/AP/客户端/扫描/内存） |
| `t` | **HTTP 自测**：请求自己的配网页/探测端点/DNS，验证整条链路 |
| `w` | 进入配网模式（保留已存凭据） |
| `W` | 清除 WiFi 凭据并配网 |
| `d` | 视觉自检（彩条 / 边界四角 / 中文抽查 / 背光 PWM） |
| `c` | 重连 WiFi |
| `1`-`4` | 锁定色彩配置 |
| `h` | 帮助 |

板载 **BOOT 键**三档：短按翻页 / 长按 0.7s 切色彩配置 / 长按 3s 清除凭据并配网。

### 8. 看板排障

| 现象 | 原因 / 处理 |
|---|---|
| 配网模式，但手机搜不到热点 | 到手机 WiFi 设置里**忘记 `FutuBoard-XXXX`**（加过/去掉密码后加密方式变了，不会自动重连）；串口发 `i` 确认 `ap_ip=192.168.4.1` |
| 提示「无法访问互联网」 | 正常（设备本身没接外网），选「保持连接」即可；探测端点已处理好，不会自动切走 |
| 顶栏圆点红 + 底栏「无网络」 | 密码错 / 不在信号范围；串口发 `w` 重新配网 |
| 底栏「连不上行情源」 | 设备所在网络访问不了 `qt.gtimg.cn`（防火墙/代理）；换网络或用第十二章的桥 |
| 价格行卡在 `--` | 该标的代码在腾讯查不到（停牌/退市）；改 `stocks.txt` 后重新生成 |
| 汉字显示为暗红框 | 字库缺这个字；重跑 `tools/gen_font.py` 扩充字符集 |
| 配网页打不开 | 确认连的是 `FutuBoard-XXXX` 而不是家里 WiFi；地址是 `http://192.168.4.1`（**http**，不是 https） |
| 配网页 WiFi 列表是空的 | 扫描失败；**下方「手动输入名称」照样能用**；串口发 `s` 看诊断日志 |
| 点「重新扫描」后热点断了 | 正常 —— 扫描要独占射频，5~10 秒后热点回来，重连并刷新即可 |
| 屏幕花 | SPI 太快；把 `platformio.ini` 的 `-DTFT_SPEED` 降到 `10000000` |

### 9. 内存与 Flash 占用（实测）

```
RAM:   12.4% (40,604 / 327,680 bytes)     <- 含 WiFi + WebServer + Preferences
Flash: 62.1% (814,600 / 1,310,720 bytes)  <- 含 WiFi 栈与配网页面，字库还没加
```

字库每字 36 字节，300 字约 11KB —— flash 完全不是问题（剩 ~480KB）。
真正的紧张点是 RAM：C3 只有 320KB，WiFi 栈就吃掉一大块，
配网时还要额外开销（`WIFI_AP_STA` + WebServer 同时在线）。
所以：**WebServer 只在配网模式 `begin()`，配完立即 `stop()`**，不常驻。
**不要在这个固件上再加 TLS/HTTPS 或 PSRAM 依赖库。**

---

## 十一、中文字库

Adafruit_GFX 内置字体只有 ASCII，中文必须自己做点阵。本项目用 PIL 离屏渲染生成：

```bash
python tools/gen_font.py          # 重新生成 src/font_cn.h + tools/font_preview.png
python tools/gen_holdings.py --check
```

字库接口（`src/font_cn.h`，自动生成）：

```c
#define CN_FONT_W 16
#define CN_FONT_H 16
typedef struct { uint32_t cp; uint8_t bmp[32]; } CnGlyph;
extern const CnGlyph kCnGlyphs[];
extern const uint16_t kCnGlyphCount;
```

- 16x16、1-bit、行优先、每行 2 字节、**MSB = 最左像素**（与 `tft.drawBitmap()` 一致）
- 按 `cp` 升序，`ui.cpp` 里用**二分查找**
- 缺字不会崩，会画一个暗红框提醒你扩字符集

字符集从 `stocks.txt` 的股票中文名 + 界面文案自动汇集（含“持仓看板”“涨跌幅”“无数据”等）。
增删界面文字后**重新跑一次脚本**，否则新字会显示成红框。

---

## 十二、为什么不需要 futu OpenD

本项目**直接用腾讯行情接口**，不依赖 futu OpenD、不依赖 PC 常开、不依赖任何中间进程。

| 对比 | 腾讯直连（现方案） | futu OpenD |
|---|---|---|
| ESP32 能不能直接说 | ✅ 纯 HTTP 文本 | ❌ 要讲 protobuf，必须加一层桥 |
| PC 需要常开吗 | 不需要 | 需要，而且 OpenD 得登着 |
| 内存开销 | 无额外（不用 TLS） | 要么桥，要么在 C3 上跑 TLS（吃 ~40KB） |
| 数据 | 实测 14 个标的 5.4KB / 200~400ms | 券商级，但要走一道 HTTP |

看板是挂在桌上的东西，**不应该依赖 PC 是否开机** —— 这是选腾讯的核心原因。

如果以后确实想换成券商级数据源，最省事的做法是：
在 PC 上起个把 futu 快照转成精简 JSON 的 HTTP 服务（futu-api 已装、OpenD 已在跑），
然后把 `src/market.cpp` 里的 `kHost` / `kPath` / `handleRecord()` 换成 JSON 解析即可。
需要的字段与现在完全一致：现价 / 涨跌额 / 涨跌幅 / 昨收 / 行情时间。

---

## 十三、性能帐（与其它方案对比）

全屏一帧都是 240x320x2 = 153,600 B：

| 平台 | SPI | 理论帧率上限 | 实际估计 | 能不能放视频 |
|---|---|---|---|---|
| ESP32-C3（本项目） | 20MHz | 16.3 fps | 10~13 fps | ❌ 不能 |
| ESP32-C3（GPIO6/7 换到 IO_MUX） | 40MHz | 32 fps | 20 fps | 勉强 |
| 树莓派 3B（fbtft / mipi-dbi） | 31MHz | 25 fps | 15~20 fps | ✅ 可以，15~25fps |
| ESP32-S3 + PSRAM | 40MHz | 32 fps | 25~30 fps | ✅ 推荐 |

用户实际需求是“看板”——**局部刷新完全避开了这个瓶颈**，所以 C3 完全够用。

---

_最后更新：看板固件实现完成，点亮测试的全部结论保留在本文档。_