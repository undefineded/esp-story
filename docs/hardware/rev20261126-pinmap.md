# rev20261126 引脚与器件对照表

> 依据：`Netlist_Schematic1_2_2026-12-01.enet`（立创 EDA 网表，U1 = ESP32-S3-WROOM-1U-N16R8）。
> 本文逐脚核对 U1 的 `pinInfoMap` 与各外设连接，不是从旧板文档推断。
> 固件侧的唯一定义在 `components/board/include/board_pins.h`，本文只作核对依据。

## 1. 与上一版的关键差异

| 项目 | 旧板 (2026-10-08 / 10-28) | rev20261126 |
| --- | --- | --- |
| 按键 | EC11 编码器 + 3 个独立按键 | TCA8418 上 8 个独立按键，无编码器 |
| I2S 功放使能 | GPIO38（旧板） | GPIO15 `MAX_SD` |
| 外设 3V3 | 常开 | U10 受 GPIO42 `POWER_1` 控制，默认下拉 |
| SD 数据线 | 1-bit（DAT0） | DAT0/1/2/3 = 13/14/38/10，可 4-bit |
| 霍尔 | GPIO40 | 未安装，GPIO40/41 悬空 |
| 麦克风 | 无 | ICS-43434，`MIC_DATA` = GPIO47 |
| PN532 复位 | 未接 | `RSTPD` = GPIO48，10 k 上拉 |
| 新增器件 | — | INA226、BH1750、FRTC8900CE、AT24C512C |

## 2. ESP32-S3 引脚（U1）

| GPIO | 网名 | 功能 | 备注 |
| ---: | --- | --- | --- |
| 1 | `SDA` | I2C SDA | 4.7 k 上拉至受控 3V3 |
| 2 | `SCL` | I2C SCL | 4.7 k 上拉至受控 3V3 |
| 4 | `SDA_SCREEN` | TFT MOSI | SPI2 |
| 5 | `SCL_SCREEN` | TFT SCK | SPI2 |
| 6 | `D/C` | TFT DC | |
| 7 | `RESET` | TFT RST | |
| 8 | `CS` | TFT CS | |
| 9 | `BL` | 背光 PWM | 经 Q2 驱动 LEDK，高有效 |
| 10 | `SD_CD/DAT3` | SD DAT3 | **不是**机械卡检测 |
| 11 | `SD_CMD` | SD CMD | 10 k 上拉 |
| 12 | `SD_CLK` | SD CLK | |
| 13 | `SD_DAT0` | SD DAT0 | 10 k 上拉 |
| 14 | `SD_DAT1` | SD DAT1 | 10 k 上拉；旧板的编码器 A |
| 15 | `MAX_SD` | MAX98357A SD_MODE | 10 k 下拉，默认静音 |
| 16 | `MAX_BCLK` | I2S BCLK | 功放与麦克风共用 |
| 17 | `MAX_LRCLK` | I2S WS | 功放与麦克风共用 |
| 18 | `MAX_DIN` | I2S DOUT → 功放 | |
| 19 / 20 | `D-` / `D+` | USB | |
| 21 | `WAKE` | SW8 唤醒键 | 47 k 上拉，按下拉低；RTC GPIO |
| 38 | `SD_DAT2` | SD DAT2 | 10 k 上拉；旧板的功放使能 |
| 39 | `IRQ` | PN532 IRQ | R67 未贴（NC），IRQ 悬空；固件仍用 RDY 轮询 |
| 40 / 41 | — | 未连接 | 旧板霍尔/编码器相关，禁止沿用 |
| 42 | `POWER_1` | U10 EN（受控 3V3） | 100 k 下拉，启动必须先拉高 |
| 47 | `MIC_DATA` | ICS-43434 SD | 100 k 下拉至 GND |
| 48 | `RSTPD` | PN532 复位 | 10 k 上拉 |

启动相关：`IO0` 经 SW3 拉低进下载模式，`IO46` 10 k 下拉，`EN` 由 R22/C20/SW2 复位。

## 3. I2C 器件

| 器件 | 地址 | 说明 |
| --- | --- | --- |
| IP5306_I2C | 0x75 | 充电管理；LED1(pin2)→R3 0Ω→SCL、LED2(pin3)→R16 0Ω→SDA。引脚复用为 I2C 是该定制版的正常用法，LED1/LED2 不再驱动电量灯。寄存器掉电复位，固件每次启动重写 4.35 V 充电上限 |
| FM24CL64B | 0x51 | 8 KiB FRAM，A0=3V3、A1/A2=GND；设置/记录存储 |
| AT24C512C | 0x50 | 64 KiB EEPROM，E0–E2=GND、WP=GND；暂未使用，**不做写探测** |
| TCA8418 | 0x34 | 按键扩展，INT# 未接 |
| PN532 | 0x24 | SEL0=DVDD、SEL1=GND，I2C 模式 |
| INA226 | 0x40 | A0/A1=GND，10 mΩ 分流（R31） |
| BH1750 | 0x5C | ADDR 经 100 k 上拉至 3V3 |
| FRTC8900CE | 0x32 | RTC，CR1220 备份（待上板确认） |

INA226 极性：`VIN+` = `BAT+`，`VIN-` = `VBUS` = 电池接口侧 `$2N90`。按 VIN+ − VIN− 定义，**充电为正、放电为负**，符号需实机校准。

## 4. TCA8418 按键映射

> 实物校准（2026-12-29，两轮实测）：原理图网络名与打样板实际接线不同——实物为
> ROW1=左、ROW3=右；COL0=音量+、COL1=音量−、COL2=HOME。上表与
> `components/input/input_tca8418.cpp` 的 `KeyIndex` 均按实物映射（童锁 OK+右键组合跟随实物右键）。


8 个按键一端接 GND，另一端直接接 ROW/COL，属于独立按键而非矩阵短接；`INT#` 悬空，因此固件把 18 个引脚都配置成带内部上拉的 GPIO 输入，轮询 `GPIO_DAT_STAT1..3`，按下读回 0。

物理布局：

```
[音量-] [HOME] [音量+]
         [ 上 ]
   [ 左 ] [ OK ] [ 右 ]
         [ 下 ]
```

| 引脚 | 网名 | 固件接口 | 页面行为 |
| --- | --- | --- | --- |
| ROW0 | `DOWN` | `downEvent()` | 列表/菜单下移一项；设置/家长页选择下一行 |
| ROW1 | `LEFT`（实物） | `leftEvent()` | 列表/菜单上一项；设置/家长页调小；播放页上一首 |
| ROW2 | `OK` | `okEvent()` | 单击确认/播放暂停，长按收藏或返回，双击兼容旧板 |
| ROW3 | `RIGHT`（实物） | `rightEvent()` | 列表/菜单下一项；设置/家长页调大；播放页下一首 |
| ROW4 | `UP` | `upEvent()` | 列表/菜单上移一项；设置/家长页选择上一行 |
| COL0 | `ADD`（实物音量+） | `volumeSteps()` +1 | 全局音量加（任意页面生效） |
| COL1 | `MINUS`（实物音量−） | `volumeSteps()` −1 | 全局音量减（任意页面生效） |
| COL2 | `HOME`（实物） | `homeEvent()` | 短按回主页；PIN 输入页短按删除、长按取消 |

方向键支持按住连发（400 ms 后每 80 ms 一步）；`HOME` 长按用于 PIN 输入页取消。童锁本地解锁组合为 `OK + 右` 按住 5 秒。未用的 ROW5–7、COL3–9 均有 10 k 外部上拉。RESET# 由 R34 10 k + C10 100 nF 做上电复位，无需 GPIO 控制。

## 5. 电源域

| 电源 | 来源 | 受控 | 负载 |
| --- | --- | --- | --- |
| `3V3_ESP` | U6 TLV75733（EN 接 5V） | 否 | MCU、SW8 上拉 |
| `3V3` | U10 TLV75733（EN = GPIO42） | 是 | TFT、SD、麦克风、全部 I2C 器件 |
| `5V` | IP5306 | 否 | 功放、U10/U6 输入 |

电池为**半固态电芯**（自带保护板），热失控风险低于普通液态锂电，因此本版没有额外 NTC。
IP5306 使用 **I2C 定制版（0x75）**：电芯标称 4.4 V，但充电上限压在 4.35 V；固件启动写
`0x22=4.35 V + 14 mV`、`0x20=4.335 V` 满充停止、`0x21=200 mA` 终止电流 + 4.8 V 充电环；寄存器掉电复位，必须每次启动重写。仍需核对
IP5306 最大充电电流 2.1 A 不超过电芯建议充电倍率；IP5306 的“整机过温保护”是芯片结温，
不是电芯温度。

固件启动顺序（`components/app/src/app.cpp`）：`Board::powerAcquire()` → `Display::begin()` → `Board::beginSharedI2c()` → `Input::begin()`。深睡在 `CONFIG_STORYBOX_POWER_CUTOFF_VERIFIED` 打开前一律拒绝，避免在未验证断电顺序时把设备睡死。

## 6. 固件落点

| 内容 | 文件 |
| --- | --- |
| 引脚表 / 板型档案 | `components/board/include/board_pins.h`、`board_profile.h` |
| 电源域、功放使能 | `components/board/board.cpp` |
| 共享 I2C | `components/board/i2c_bus.cpp` |
| TCA8418 驱动 | `components/input/tca8418.cpp` |
| 按键语义映射 | `components/input/input_tca8418.cpp` |
| INA226 电量 | `components/battery/`（0x40，10 mΩ，充电为正） |
| IP5306 充电配置 | `components/power/ip5306.cpp`（0x75，4.35 V 上限） |
| BH1750 环境光 | `components/sensor/`（0x5C，单次高分辨率测量） |
| 板型选择 | `main/Kconfig.projbuild` → `STORYBOX_BOARD_REV_20261126` |

## 7. 待实机确认

- [ ] 确认 IP5306 为 I2C 定制版且 0x75 有应答；4.35 V 配置写入后回读 `0x20/0x21/0x22` 正确。
- [ ] 2.1 A 最大充电电流不超过半固态电芯建议倍率。
- [ ] 用实际放电数据校准 `battery_curve.h` 的 4.35 V 百分比曲线。
- [ ] GPIO42 上电时序与 3V3 建立时间（当前等待 20 ms）。
- [ ] TCA8418 八键消抖与长按手感；I2C 100 kHz 下的轮询负载。
- [ ] MAX98357A SD_MODE 使能时序、声道模式与爆音。
- [ ] SD 1-bit 长时读写后再切 4-bit（`CONFIG_STORYBOX_SD_4BIT`）。
- [ ] PN532 复位脉冲与实卡轮询；IRQ 下拉是否影响模块。
- [ ] INA226 充放电符号与分流校准；BH1750 地址与自动亮度。
- [ ] SW8 唤醒、U10 断电顺序与 IP5306 轻载关机。
- [ ] RTC 0x32 是否存在、掉电保持与校时。
