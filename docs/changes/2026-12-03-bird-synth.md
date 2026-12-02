# 变更说明：鸟鸣合成功能（2423 种）

| 项目 | 内容 |
| --- | --- |
| 分支 | `feature/bird-synth`（基于 `feature/board-rev20261126`） |
| 日期 | 2026-12-03 |
| 范围 | 只移植鸟叫合成与播放；不含 BirdNET 识别、AMOLED UI、ES8311 codec |
| 状态 | 新板/旧板编译通过；未烧录、未试听 |

## 1. 功能

- 2423 种鸟、12724 个音节、2442 首鸣唱，全部参数编译进 flash
- 位置 0 = 群鸟合唱（从全库抽 12 种轮换），位置 1–2423 = 单种鸟
- 单种鸟默认独奏，一只鸟连续鸣唱；群鸟位置为合唱
- 中文名 + 英文名回退；中文缺字时英文行仍可读

## 2. 来源与移植范围

来自 [emwstudio/esp32-perch](https://github.com/emwstudio/esp32-perch)，上游为
[sha5b/M5Stack-Lyrebird](https://github.com/sha5b/M5Stack-Lyrebird)。

直接复制并适配：

- `components/bird/syrinx.cpp/.h`：Mindlin–Laje 鸣管模型，8 voice
- `components/bird/chorus.cpp/.h`：Poisson 鸣叫调度、个体差异、合唱/独奏
- `bird_data.h`、`calibration.h`、`bird_names_zh.h`

未复制：

- ES8311 codec / Arduino I2S（换成工程的 `Audio::PcmOutput` + MAX98357A）
- AMOLED、触摸、星图、AXP2101、Wi-Fi/BirdNET 主机桥

## 3. 接入方式

- 新增 `components/bird/`，单独 `-O2`（工程其余仍是 `-Og`）
- `Bird::Player`：
  - 独立任务 core 1、优先级 5、8 KB 栈
  - 22.05 kHz / 16-bit 立体声，256 帧一块（约 11.6 ms）
  - 通过 `PcmOutput` 写 I2S，阻塞写作为 DMA 背压
  - 20 ms 淡入；停止时两个淡出块再关通道
- 页面：设置 → 鸟叫合成
  - UP/DOWN 逐个选，LEFT/RIGHT 跳 10 个
  - OK 播放/停止，MINUS/ADD 音量 ±5%
  - HOME 短按返回，长按回主页
- 音频仲裁：
  - 首次播放前调用 `stopPlayback()`，先停音乐/视频
  - BLE 启动音乐时 `playCurrentAt()` 会先停鸟鸣
  - 打开视频前也会停鸟鸣
- `syrinx.h` 不再包含 4 MB 的 `bird_data.h`，只在 `syrinx.cpp` 内包含，减少编译重复实例化

## 4. 资源

| 项目 | 结果 |
| --- | --- |
| 新板镜像 | `0x3D9B50`（约 3.85 MB），分区余量 51% |
| 旧板镜像 | `0x3D9A50`，分区余量 51% |
| 鸟数据 | 编译后约 1.3 MB，放 flash，不占 PSRAM |
| 运行 RAM | 8 个 voice + 调度器，几 KB 级 |
| 采样率 | 22.05 kHz，单声道合成后复制到左右声道 |

## 5. 许可

代码与数据为 **CC BY-NC-SA 4.0（非商业、署名、相同方式共享）**。故事盒按个人练手项目
使用，符合非商业条款；`components/bird/NOTICE.md` 保留了来源、数据来源和许可证链接。
若以后商用，需要作者书面授权或换实现。

## 6. 已知限制与待验证

1. **未实机试听**：CPU 负载、实际响度、爆音、声道平衡都要上板确认；页面已显示
   `CPU %`（渲染时间 / 11.6 ms）。
2. **群鸟合唱不是 2423 种同时叫**：硬件只有 8 个 voice，原项目也是抽 12 种轮换。
3. **中文缺字**：efont 子集可能缺少数生僻鸟名，已加英文名回退。
4. **音量不持久化**：页面默认 40%，退出后不写入设置；需要的话再加到 MPL6 的 reserved 位。
5. **音频独占**：鸟鸣与音乐/视频不能同时播放；仲裁已覆盖常规入口，USB/BLE 的边角命令仍要回归。
6. **字体/名称对齐**：`static_assert` 已锁定 2423 条中英文表；改数据时要一起重生成。
