# 鸟鸣合成组件来源与许可

本目录的 `syrinx.cpp`、`chorus.cpp`、`bird_data.h`、`calibration.h`、
`bird_names_zh.h` 来自：

- [emwstudio/esp32-perch](https://github.com/emwstudio/esp32-perch)（PERCH）
- 上游：[sha5b/M5Stack-Lyrebird](https://github.com/sha5b/M5Stack-Lyrebird)，基线
  `9e213a6a8a26f7b67444b732f2d28b52a0f24a46`

原项目与本移植遵循 **CC BY-NC-SA 4.0（署名—非商业性使用—相同方式共享）**：

- 许可证全文：https://creativecommons.org/licenses/by-nc-sa/4.0/legalcode
- 仅用于非商业用途；再分发或修改后的合成器部分需保留署名并以相同协议共享。
- 本项目其余部分（板级、UI、存储、播放等）不属于该组件。

数据来源：

- 鸟叫参数由原始录音分析而来，录音来自 xeno-canto 与 iNaturalist，仓库不分发原始音频。
- 中文鸟名来自 IOC World Bird List（CC BY 3.0）与 AviList / 花叔鸟类贴纸编译数据
  （CC BY 4.0），详见 `bird_names_zh.h` 文件头。
- 合成算法为 Mindlin–Laje 鸟类鸣管模型与音高跟踪声道模型。

未包含：BirdNET 识别、ES8311 codec、AMOLED/QSPI 显示、触摸、AXP2101 电源管理。
音频输出由本工程的 `Audio::PcmOutput` 与 MAX98357A 完成。
