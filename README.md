# BadApplePlayer

基于 FreeRTOS 的 ESP32 播放器，通过控制 OLED 与无源蜂鸣器，实现音视频同步播放。

## 功能

- 基于双核 FreeRTOS 的生产者-消费者架构
- 音视频精确同步播放
- 支持 SSD1306 OLED 显示
- 支持无源蜂鸣器音频输出
- SD 卡读取，支持播放列表循环播放
- 丢帧保护机制，防止播放卡顿

## 硬件要求

- ESP32 开发板
- SSD1306/SSD1309 单色 OLED 显示屏 (128x64, SPI 接口)
- 无源蜂鸣器
- SD 卡模块

## 接线说明

| 模块        | 引脚   | ESP32 GPIO |
| --------- | ---- | ---------- |
| 蜂鸣器       | -    | 27         |
| SD 卡      | CS   | 4          |
| OLED CLK  | CLK  | 14         |
| OLED MOSI | MOSI | 13         |
| OLED CS   | CS   | 15         |
| OLED DC   | DC   | 26         |
| OLED RST  | RST  | 33         |

## 文件格式

### 视频文件 (`*_video.bin`)

与 [BadAppleVideoConverter](https://github.com/EnderLiquid/BadAppleVideoConverter) 生成的格式一致：

**文件头** (16 字节, 小端):

| 偏移    | 类型    | 说明  |
| ----- | ----- | --- |
| 0-3   | int   | 宽度  |
| 4-7   | int   | 高度  |
| 8-11  | float | 帧率  |
| 12-15 | int   | 总帧数 |

**帧数据**: 每帧 `(宽×高+7)/8` 字节，位序 LSB First，1=白，0=黑。

### 音频文件 (`*_melody.bin`)

与 [BadAppleMidiConverter](https://github.com/EnderLiquid/BadAppleMidiConverter) 生成的格式一致：

**文件头** (4 字节, 小端):

| 偏移  | 类型  | 说明   |
| --- | --- | ---- |
| 0-3 | int | 事件总数 |

**事件数据** (每个事件 8 字节, 小端):

| 偏移  | 类型  | 说明         |
| --- | --- | ---------- |
| 0-3 | int | 绝对时间戳 (ms) |
| 4-7 | int | 频率 (Hz)    |

频率为 0 表示消音。

### 播放列表 (`/playlist.txt`)

SD 卡根目录下的文本文件，每行一个媒体名称（不含扩展名）：

```
bad_apple
rolling_girl
wrong_world
...
```

程序会自动拼接 `_video.bin` 和 `_melody.bin` 后缀查找对应文件。

## 使用方法

1. 使用 BadAppleVideoConverter 转换视频为 `_video.bin`
2. 使用 BadAppleMidiConverter 转换 MIDI 为 `_melody.bin`
3. 将文件复制到 SD 卡，并创建 `playlist.txt`
4. 编译上传程序到 ESP32

## 架构说明

程序采用双核四任务架构：

| 核心  | 任务          | 职责           |
| --- | ----------- | ------------ |
| 0   | VideoReader | 从 SD 卡读取视频帧  |
| 0   | AudioReader | 从 SD 卡读取音频事件 |
| 1   | VideoPlayer | 渲染视频到 OLED   |
| 1   | AudioPlayer | 控制蜂鸣器播放音频    |

- Core 0 负责阻塞式 SD 卡 IO
- Core 1 负责精确时序控制
- FreeRTOS 队列实现任务间通信
- 事件组实现播放状态同步

## 依赖

- [Adafruit SSD1306](https://github.com/adafruit/Adafruit_SSD1306) - OLED 库

## 许可证

Copyright (C) 2026 EnderLiquid  
This project is licensed under the GNU General Public License v3.0.  
See the `LICENSE` file for the full license text.