#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "NonBlockingBuzzer.h"

// =======================
// === 硬件与引脚配置 ===
// =======================
#define BUZZER_PIN 27
#define SD_CS_PIN 4
#define OLED_CLK 14
#define OLED_MOSI 13
#define OLED_CS 15
#define OLED_DC 26
#define OLED_RESET 33
SPIClass* hspi = new SPIClass(HSPI);
Adafruit_SSD1306 display(128, 64, hspi, OLED_DC, OLED_RESET, OLED_CS);
NonBlockingBuzzer buzzer(BUZZER_PIN);

// =======================
// === 数据结构与缓存 ===
// =======================
#define MAX_FRAME_SIZE 1024  // 支持最大 128x64/8 的帧数据体积

// 视频帧传输体
struct VideoFrame {
    uint32_t frameIndex;  // 帧号 (0xFFFFFFFF 表示 EOF)
    uint32_t width;
    uint32_t height;
    float fps;
    uint8_t data[MAX_FRAME_SIZE];  // 实际像素数据
};

// 音频事件传输体
struct AudioEvent {
    uint32_t timeMs;  // 绝对时间戳 (0xFFFFFFFF 表示 EOF)
    uint32_t frequency;  // 频率
    uint32_t durationMs;   // 持续时间 (由滑动窗口预先计算)
};

// =======================
// === FreeRTOS 全局句柄 ===
// =======================
QueueHandle_t videoQueue;
QueueHandle_t audioQueue;

SemaphoreHandle_t sdMutex;  // 保护 SD 卡文件读写的互斥锁

// =======================
// === 全局状态与控制 ===
// =======================
EventGroupHandle_t syncEventGroup;
#define EVT_VIDEO_DONE (1 << 0)     // 视频结束标志
#define EVT_AUDIO_DONE (1 << 1)     // 音频结束标志
#define EVT_VIDEO_READ (1 << 2)     // 视频读取标志
#define EVT_AUDIO_READ (1 << 3)     // 音频读取标志
#define EVT_VIDEO_PLAY (1 << 4)     // 视频播放标志
#define EVT_AUDIO_PLAY (1 << 5)     // 音频播放标志
volatile uint32_t startTimeMs = 0;  // 本次播放的绝对基准时间

String currentVideoPath;
String currentAudioPath;

// 循环播放列表
String playlist[255];
uint8_t playlistSize = 0;
uint8_t currentTrackIndex = 0;

// =======================
// === 任务声明 ===
// =======================
void VideoReaderTask(void* parameters);
void AudioReaderTask(void* parameters);
void VideoPlayerTask(void* parameters);
void AudioPlayerTask(void* parameters);

// =======================
// === 初始化 Setup ===
// =======================
void setup() {
    Serial.begin(115200);

    // 1. 蜂鸣器初始化
    buzzer.begin();

    // 2. OLED 初始化
    hspi->begin(OLED_CLK, -1, OLED_MOSI, OLED_CS);
    display.begin(SSD1306_SWITCHCAPVCC);
    display.setTextColor(SSD1306_WHITE);  // 设置颜色
    display.setTextSize(1);               // 1号字体(8像素高)
    display.clearDisplay();
    display.setCursor(10, 20);
    display.print("Init SD Card...");
    display.display();

    // 3. SD 卡初始化
    if (!SD.begin(SD_CS_PIN)) {
        delay(100);
        while (!SD.begin(SD_CS_PIN)) {  // 自动重试
            display.clearDisplay();
            display.setCursor(10, 20);
            display.println("Failed to Init");
            display.println("SD Card,");
            display.print("Retrying...");
            display.display();
            Serial.println("SD Begin Failed, Retrying...");
            delay(1000);
        }
    }
    display.clearDisplay();
    display.setCursor(10, 20);
    display.print("SD Inited!");
    display.display();
    Serial.println("SD Inited!");
    delay(500);

    // 4. 读取播放列表
    File file = SD.open("/playlist.txt", FILE_READ);
    display.clearDisplay();
    display.setCursor(10, 20);
    display.print("Read Playlist...");
    display.display();
    Serial.println("Read Playlist...");
    if (!file) {
        display.clearDisplay();
        display.setCursor(10, 20);
        display.println("Failed to Open");
        display.print("/playlist.txt");
        display.display();
        Serial.println("Failed to Open /playlist.txt! Please Check and Restart.");
        while (true) {
            delay(114514);
        }
    }
    while (file.available() && playlistSize < 255) {
        String line = file.readStringUntil('\n');
        line.trim();  // 剔除首尾空格和Windows的换行符 \r
        if (line.length() > 0 && line.length() < 100) {
            playlist[playlistSize] = line; // String 类深拷贝
            playlistSize ++;
        }
    }
    file.close();
    if (playlistSize == 0) {
        display.clearDisplay();
        display.setCursor(10, 20);
        display.println("/playlist.txt");
        display.print("is Invalid");
        display.display();
        Serial.println("There is No Valid Media Name in /playlist.txt! Please Check and Restart.");
        while (true) {
            delay(114514);
        }
    }
    Serial.println("Playlist Set!");

    // 5. 预分配字符串空间，避免产生内存碎片
    currentVideoPath.reserve(128);
    currentAudioPath.reserve(128);

    // 6. FreeRTOS 资源分配
    // 队列深度：视频 10 帧 (约 10KB)，音频 100 事件 (约 1.2KB)，在 ESP32 内存承受范围内
    videoQueue = xQueueCreate(10, sizeof(VideoFrame));
    audioQueue = xQueueCreate(100, sizeof(AudioEvent));

    syncEventGroup = xEventGroupCreate();
    sdMutex = xSemaphoreCreateMutex();

    // 7. 创建任务 (严格绑定核心)
    // Core 0 负责阻塞式的 SD 卡 IO 读取
    xTaskCreatePinnedToCore(VideoReaderTask, "VideoReader", 4096, NULL, 1, NULL, 0);
    xTaskCreatePinnedToCore(AudioReaderTask, "AudioReader", 4096, NULL, 1, NULL, 0);

    // Core 1 负责精准定时与硬件渲染操作
    xTaskCreatePinnedToCore(VideoPlayerTask, "VideoPlayer", 8192, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(AudioPlayerTask, "AudioPlayer", 4096, NULL, 2, NULL, 1);
}

// =======================
// === 主循环 Main Loop ===
// =======================
// 主循环运行在 Core 1，负责媒体列表管理、缓冲协调和状态机流转
void loop() {
    // 1. 拼接当前需要播放的文件路径
    String baseName = playlist[currentTrackIndex];
    currentVideoPath = "/";
    currentVideoPath += baseName;
    currentVideoPath += "_video.bin";
    currentAudioPath = "/";
    currentAudioPath += baseName;
    currentAudioPath += "_melody.bin";

    display.clearDisplay();
    display.setCursor(10, 20);
    display.println("Loading:");
    display.print(baseName);
    display.display();
    Serial.println("Loading Track: " + baseName);

    // 2. 初始化播放状态并清空队列残留
    xEventGroupClearBits(syncEventGroup, EVT_VIDEO_DONE | EVT_AUDIO_DONE | EVT_VIDEO_READ | EVT_AUDIO_READ | EVT_VIDEO_PLAY | EVT_AUDIO_PLAY);
    xQueueReset(videoQueue);
    xQueueReset(audioQueue);
    buzzer.noTone();

    // 3. 设置事件位，唤醒 Core 0 的两个读取任务
    xEventGroupSetBits(syncEventGroup, EVT_VIDEO_READ | EVT_AUDIO_READ);

    // 4. 缓冲期 (Buffering)
    // 等待 1.5 秒让 Reader 任务充分把 FreeRTOS 队列填满，防止起步卡顿
    Serial.println("Buffering...");
    delay(1500);

    // 5. 记录全局起跑时间，设置事件位，唤醒 Core 1 的两个播放任务
    Serial.println("Play!");
    startTimeMs = millis();
    xEventGroupSetBits(syncEventGroup, EVT_VIDEO_PLAY | EVT_AUDIO_PLAY);

    // 6. 阻塞主循环，等待音视频双端都设置 DONE 标志
    // 参数：句柄, 等待的位, 等待后是否自动清除位(pdTRUE), 是否等待所有位满足(pdTRUE), 超时时间
    xEventGroupWaitBits(syncEventGroup, EVT_VIDEO_DONE | EVT_AUDIO_DONE, pdTRUE, pdTRUE, portMAX_DELAY);

    // 7. 曲目结束处理
    Serial.println("Track Finished!");
    buzzer.noTone();

    // 列表索引 +1，实现循环播放
    currentTrackIndex = (currentTrackIndex + 1) % playlistSize;

    // 曲目切换间隙停留 2 秒
    delay(2000);
}

// =======================================================
// === Core 0: Video Reader Task (视频文件读取生产者) ===
// =======================================================
void VideoReaderTask(void* parameters) {
    while (true) {
        // 等待主循环发出读取指令
        xEventGroupWaitBits(syncEventGroup, EVT_VIDEO_READ, pdTRUE, pdTRUE, portMAX_DELAY);

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        File file = SD.open(currentVideoPath.c_str(), FILE_READ);
        xSemaphoreGive(sdMutex);

        if (!file) {
            Serial.println("Failed to Open Video File");
            // 发送 EOF 特殊帧
            VideoFrame eofFrame;
            eofFrame.frameIndex = 0xFFFFFFFF;
            xQueueSend(videoQueue, &eofFrame, portMAX_DELAY);
            continue;
        }

        // 读取 16 字节文件头
        uint32_t width = 0, height = 0, totalFrames = 0;
        float fps = 0;

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.read((uint8_t*)&width, 4);
        file.read((uint8_t*)&height, 4);
        file.read((uint8_t*)&fps, 4);
        file.read((uint8_t*)&totalFrames, 4);
        xSemaphoreGive(sdMutex);

        uint32_t frameSize = (width * height + 7) / 8;
        if (frameSize > MAX_FRAME_SIZE)
            frameSize = MAX_FRAME_SIZE;  // 安全截断防止溢出

        // 循环读取每一帧
        for (uint32_t i = 0; i < totalFrames; i++) {
            VideoFrame videoFrame;
            videoFrame.frameIndex = i;
            videoFrame.width = width;
            videoFrame.height = height;
            videoFrame.fps = fps;

            xSemaphoreTake(sdMutex, portMAX_DELAY);
            size_t bytesRead = file.read(videoFrame.data, frameSize);
            xSemaphoreGive(sdMutex);

            if (bytesRead < frameSize)
                break;  // 文件提前意外结束

            // 阻塞推入队列 (如果队列满，任务会在此挂起，起到背压限流的作用)
            xQueueSend(videoQueue, &videoFrame, portMAX_DELAY);
        }

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.close();
        xSemaphoreGive(sdMutex);

        // 发送 EOF 特殊帧
        VideoFrame eofFrame;
        eofFrame.frameIndex = 0xFFFFFFFF;
        xQueueSend(videoQueue, &eofFrame, portMAX_DELAY);
    }
}

// =======================================================
// === Core 0: Audio Reader Task (音频文件读取生产者) ===
// =======================================================
void AudioReaderTask(void* parameters) {
    // 临时结构用于从文件提取数据
    struct RawEvent {
        uint32_t timeMs;
        uint32_t frequency;
    };

    while (true) {
        // 等待主循环发出读取指令
        xEventGroupWaitBits(syncEventGroup, EVT_AUDIO_READ, pdTRUE, pdTRUE, portMAX_DELAY);

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        File file = SD.open(currentAudioPath.c_str(), FILE_READ);
        xSemaphoreGive(sdMutex);

        if (!file) {
            Serial.println("Failed to Open Audio File");
            // 发送 EOF 特殊事件
            AudioEvent eofEvent;
            eofEvent.timeMs = 0xFFFFFFFF;
            xQueueSend(audioQueue, &eofEvent, portMAX_DELAY);
            continue;
        }

        uint32_t totalEvents = 0;
        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.read((uint8_t*)&totalEvents, 4);
        xSemaphoreGive(sdMutex);

        if (totalEvents > 0) {
            RawEvent currentRaw;
            xSemaphoreTake(sdMutex, portMAX_DELAY);
            file.read((uint8_t*)&currentRaw, 8);  // 初始化滑动窗口
            xSemaphoreGive(sdMutex);

            // 滑动窗口法：每次读取下一个，用于计算当前事件的 90% 持续时间
            for (uint32_t i = 1; i < totalEvents; i++) {
                RawEvent nextRaw;
                xSemaphoreTake(sdMutex, portMAX_DELAY);
                file.read((uint8_t*)&nextRaw, 8);
                xSemaphoreGive(sdMutex);

                if (currentRaw.frequency != 0) {
                    AudioEvent audioEvent;
                    audioEvent.timeMs = currentRaw.timeMs;
                    audioEvent.frequency = currentRaw.frequency;
                    // 核心逻辑: 按90/10 原则预先计算持续时长
                    audioEvent.durationMs = (uint32_t)((nextRaw.timeMs - currentRaw.timeMs) * 0.9f);

                    // 极短音符兜底防止消音失败
                    if (audioEvent.durationMs == 0)
                        audioEvent.durationMs = 1;

                    xQueueSend(audioQueue, &audioEvent, portMAX_DELAY);
                }

                // 窗口向前滑动
                currentRaw = nextRaw;
            }

            // 处理最后一个事件
            if (currentRaw.frequency != 0) {
                AudioEvent lastEvent;
                lastEvent.timeMs = currentRaw.timeMs;
                lastEvent.frequency = currentRaw.frequency;
                lastEvent.durationMs = 50;  // 最后一个音符给 50ms 固定长度
                xQueueSend(audioQueue, &lastEvent, portMAX_DELAY);
            }
        }

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.close();
        xSemaphoreGive(sdMutex);

        // 发送 EOF 特殊事件
        AudioEvent eofEvent;
        eofEvent.timeMs = 0xFFFFFFFF;
        xQueueSend(audioQueue, &eofEvent, portMAX_DELAY);
    }
}

// =======================================================
// === Core 1: Video Player Task (视频同步播放消费者) ===
// =======================================================
void VideoPlayerTask(void* parameters) {
    while (true) {
        // 等待主循环发出播放指令
        xEventGroupWaitBits(syncEventGroup, EVT_VIDEO_PLAY, pdTRUE, pdTRUE, portMAX_DELAY);

        VideoFrame videoFrame;
        while (xQueueReceive(videoQueue, &videoFrame, portMAX_DELAY)) {
            // 处理 EOF 标志
            if (videoFrame.frameIndex == 0xFFFFFFFF) {
                xEventGroupSetBits(syncEventGroup, EVT_VIDEO_DONE);  // 设置结束标志
                break;
            }

            // 时间轴同步计算
            uint32_t expectedTime = (uint32_t)(videoFrame.frameIndex * (1000.0f / videoFrame.fps));
            uint32_t currentTime = millis() - startTimeMs;

            if (currentTime < expectedTime) {
                // 提前了：精确休眠等待 (FreeRTOS 会在这期间让出 Core 1 给其他任务)
                vTaskDelay((expectedTime - currentTime) / portTICK_PERIOD_MS);
            } else if (currentTime > expectedTime + 40) {
                // 严重滞后 (超过40ms)：触发丢帧保护，直接 continue 跳过渲染，去拉取下一帧
                continue;
            }

            // 画布渲染逻辑 (使用 XBM 对齐方式)
            // 动态计算偏移量，实现画面完美居中
            int xOffset = (128 - videoFrame.width) / 2;
            int yOffset = (64 - videoFrame.height) / 2;

            display.clearDisplay();
            // 参数顺序：x, y, 数据, 宽, 高, 颜色(必须带颜色)
            display.drawXBitmap(xOffset, yOffset, videoFrame.data, videoFrame.width, videoFrame.height, SSD1306_WHITE);
            display.display();
        }
    }
}

// =======================================================
// === Core 1: Audio Player Task (音频同步播放消费者) ===
// =======================================================
void AudioPlayerTask(void* parameters) {
    while (true) {
        // 等待主循环发出播放指令
        xEventGroupWaitBits(syncEventGroup, EVT_AUDIO_PLAY, pdTRUE, pdTRUE, portMAX_DELAY);

        AudioEvent audioEvent;
        while (xQueueReceive(audioQueue, &audioEvent, portMAX_DELAY)) {
            // 处理 EOF
            if (audioEvent.timeMs == 0xFFFFFFFF) {
                xEventGroupSetBits(syncEventGroup, EVT_AUDIO_DONE);  // 设置结束标志
                break;
            }

            // 时间轴同步
            uint32_t currentTime = millis() - startTimeMs;
            if (currentTime < audioEvent.timeMs) {
                // 等待直到事件触发时刻
                vTaskDelay((audioEvent.timeMs - currentTime) / portTICK_PERIOD_MS);
            }

            buzzer.tone(audioEvent.frequency, audioEvent.durationMs);
        }
    }
}