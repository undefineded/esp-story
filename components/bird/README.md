# 鸟鸣合成

把 PERCH / Lyrebird 的鸟叫合成器接到故事盒上的最小移植：只保留合成与播放，
不含 BirdNET 识别、AMOLED 界面和 ES8311 codec。

## 用法

设置 → 鸟叫合成：

| 按键 | 作用 |
| --- | --- |
| UP / DOWN | 上一个 / 下一个位置（0 = 群鸟合唱，1–2423 = 单种鸟） |
| LEFT / RIGHT | 跳 10 个位置 |
| OK | 播放 / 停止 |
| MINUS / ADD | 音量 ±5% |
| HOME 短按 | 返回设置 |
| HOME 长按 | 回主页 |

单种鸟默认独奏（一只鸟连续鸣唱），群鸟位置是合唱。进入页面不会自动播放；
第一次按 OK 会先停掉正在播放的音乐/视频，再打开 22.05 kHz I2S。

## 数据

- 2423 种鸟、12724 个音节、2442 首鸣唱
- `bird_data.h` / `calibration.h` 编译进 flash，占约 1.3 MB；不占 PSRAM
- 中文名来自 `bird_names_zh.h`，英文名回退来自 `bird_names_en.h`；
  中文字体缺字时英文行仍可读

## 实现

- `syrinx.cpp`：Mindlin–Laje 鸣管模型，单精度浮点，8 voice
- `chorus.cpp`：Poisson 鸣叫调度、个体差异、合唱/独奏；已去掉 Arduino `millis()`
- `bird_player.cpp`：独立任务（core 1、优先级 5、8 KB 栈），256 帧一块，
  通过 `Audio::PcmOutput` 写 I2S；启停有 20 ms 淡入淡出
- 组件单独 `-O2`，工程其它部分仍是 `-Og`

## 许可

代码与数据来自 [emwstudio/esp32-perch](https://github.com/emwstudio/esp32-perch)
与 [sha5b/M5Stack-Lyrebird](https://github.com/sha5b/M5Stack-Lyrebird)，
**CC BY-NC-SA 4.0，仅非商业使用**。详见 [NOTICE.md](NOTICE.md)。
