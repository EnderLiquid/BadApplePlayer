#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// =======================
// === 硬件与引脚配置 ===
// =======================
#define BUZZER_PIN 27
#define SD_CS_PIN 4

// 初始化 OLED 屏幕对象 (I2C 协议, SSD1306 128x64)
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, /* reset=*/U8X8_PIN_NONE);

// =======================
// === 数据结构与缓存 ===
// =======================
#define MAX_FRAME_SIZE 1024  // 支持最大 128x64/8 的帧数据体积

// 视频帧传输体
struct VideoFrame {
    uint32_t frame_index;  // 帧号 (0xFFFFFFFF 表示 EOF)
    uint32_t width;
    uint32_t height;
    float fps;
    uint8_t data[MAX_FRAME_SIZE];  // 实际像素数据
};

// 音频事件传输体
struct AudioEvent {
    uint32_t timestamp_ms;  // 绝对时间戳 (0xFFFFFFFF 表示 EOF)
    uint32_t frequency_hz;  // 频率
    uint32_t duration_ms;   // 持续时间 (由滑动窗口预先计算)
};

// =======================
// === FreeRTOS 全局句柄 ===
// =======================
QueueHandle_t videoQueue;
QueueHandle_t audioQueue;

SemaphoreHandle_t sdMutex;              // 保护 SD 卡文件读写的互斥锁
SemaphoreHandle_t videoReaderStartSem;  // 通知视频 Reader 开始读取新文件
SemaphoreHandle_t audioReaderStartSem;  // 通知音频 Reader 开始读取新文件

// =======================
// === 全局状态与控制 ===
// =======================
EventGroupHandle_t syncEventGroup;
#define EVT_PLAY_START (1 << 0)     // 开始播放标志
#define EVT_VIDEO_DONE (1 << 1)     // 视频结束标志
#define EVT_AUDIO_DONE (1 << 2)     // 音频结束标志
volatile uint32_t startTimeMs = 0;  // 本次播放的绝对基准时间

String currentVideoPath;
String currentAudioPath;

// 循环播放列表模拟 (增加曲目只需在这里添加 base_name)
const char* playlist[] = {"bad_apple"};
const int playlistSize = sizeof(playlist) / sizeof(playlist[0]);
int currentTrackIndex = 0;

// =======================
// === 任务声明 ===
// =======================
void VideoReaderTask(void* pvParameters);
void AudioReaderTask(void* pvParameters);
void VideoPlayerTask(void* pvParameters);
void AudioPlayerTask(void* pvParameters);

// =======================
// === 初始化 Setup ===
// =======================
void setup() {
    Serial.begin(115200);
    pinMode(BUZZER_PIN, OUTPUT);
    noTone(BUZZER_PIN);

    // 1. OLED 初始化
    u8g2.begin();
    Wire.setClock(400000);  // 开启 I2C 狂暴模式 (400kHz)
    u8g2.clearBuffer();
    u8g2.setFont(u8g2_font_ncenB08_tr);
    u8g2.drawStr(10, 20, "Init SD Card...");
    u8g2.sendBuffer();

    // 2. SD 卡初始化重试机制
    if (!SD.begin(SD_CS_PIN)) {
        delay(100);
        while (!SD.begin(SD_CS_PIN)) {
            u8g2.clearBuffer();
            u8g2.drawStr(10, 20, "Failed To Load");
            u8g2.drawStr(10, 40, "SD Card. Retrying...");
            u8g2.sendBuffer();
            Serial.println("SD Begin Failed, retrying...");
            delay(1000);
        }
    }
    u8g2.clearBuffer();
    u8g2.drawStr(10, 20, "SD Loaded!");
    u8g2.sendBuffer();
    delay(500);

    // 3. FreeRTOS 资源分配
    // 队列深度：视频 10 帧 (约 10KB)，音频 100 事件 (约 1.2KB)，完全在 ESP32
    // 内存承受范围内
    videoQueue = xQueueCreate(10, sizeof(VideoFrame));
    audioQueue = xQueueCreate(100, sizeof(AudioEvent));

    syncEventGroup = xEventGroupCreate();
    sdMutex = xSemaphoreCreateMutex();
    videoReaderStartSem = xSemaphoreCreateBinary();
    audioReaderStartSem = xSemaphoreCreateBinary();

    // 4. 创建任务 (严格绑定核心)
    // Core 0 负责阻塞式的 SD 卡 IO 读取
    xTaskCreatePinnedToCore(VideoReaderTask, "VideoReader", 4096, NULL, 1, NULL,
                            0);
    xTaskCreatePinnedToCore(AudioReaderTask, "AudioReader", 4096, NULL, 1, NULL,
                            0);

    // Core 1 负责精准定时与硬件渲染操作
    xTaskCreatePinnedToCore(VideoPlayerTask, "VideoPlayer", 8192, NULL, 2, NULL,
                            1);
    xTaskCreatePinnedToCore(AudioPlayerTask, "AudioPlayer", 4096, NULL, 2, NULL,
                            1);
}

// =======================
// === 主循环 Main Loop ===
// =======================
// 主循环运行在 Core 1，负责媒体列表管理、缓冲协调和状态机流转
void loop() {
    // 1. 拼接当前需要播放的文件路径
    String baseName = playlist[currentTrackIndex];
    currentVideoPath = "/" + baseName + "_video.bin";
    currentAudioPath = "/" + baseName + "_melody.bin";

    Serial.println("Loading Track: " + baseName);
    u8g2.clearBuffer();
    u8g2.drawStr(10, 30, ("Loading " + baseName + "...").c_str());
    u8g2.sendBuffer();

    // 2. 初始化播放状态并清空队列残留
    xEventGroupClearBits(syncEventGroup,
                         EVT_PLAY_START | EVT_VIDEO_DONE | EVT_AUDIO_DONE);
    xQueueReset(videoQueue);
    xQueueReset(audioQueue);
    noTone(BUZZER_PIN);

    // 3. 给信号量，唤醒 Core 0 的两个读取任务开始干活
    xSemaphoreGive(videoReaderStartSem);
    xSemaphoreGive(audioReaderStartSem);

    // 4. 缓冲期 (Buffering)
    // 等待 1.5 秒让 Reader 任务充分把 FreeRTOS 队列填满，防止起步卡顿
    Serial.println("Buffering...");
    delay(1500);

    // 5. 记录全局起跑时间，释放 Player 任务起跑锁
    Serial.println("Play!");
    startTimeMs = millis();
    xEventGroupSetBits(syncEventGroup, EVT_PLAY_START);

    // 6. 阻塞主循环，等待音视频双端都设置 DONE 标志
    // 参数：句柄, 等待的位, 等待后是否自动清除位(pdTRUE),
    // 是否等待所有位满足(pdTRUE), 超时时间
    xEventGroupWaitBits(syncEventGroup, EVT_VIDEO_DONE | EVT_AUDIO_DONE, pdTRUE,
                        pdTRUE, portMAX_DELAY);

    // 7. 曲目结束处理
    Serial.println("Track finished!");
    xEventGroupClearBits(syncEventGroup, EVT_PLAY_START);
    noTone(BUZZER_PIN);

    // 列表索引 +1，实现循环播放
    currentTrackIndex = (currentTrackIndex + 1) % playlistSize;

    // 曲目切换间隙停留 2 秒
    delay(2000);
}

// =======================================================
// === Core 0: Video Reader Task (视频文件读取生产者) ===
// =======================================================
void VideoReaderTask(void* pvParameters) {
    while (true) {
        // 等待主循环发出读取指令
        xSemaphoreTake(videoReaderStartSem, portMAX_DELAY);

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        File file = SD.open(currentVideoPath.c_str(), FILE_READ);
        xSemaphoreGive(sdMutex);

        if (!file) {
            Serial.println("Failed to open video file");
            xEventGroupSetBits(syncEventGroup, EVT_VIDEO_DONE);  // 触发空跑机制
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
            VideoFrame vf;
            vf.frame_index = i;
            vf.width = width;
            vf.height = height;
            vf.fps = fps;

            xSemaphoreTake(sdMutex, portMAX_DELAY);
            size_t bytesRead = file.read(vf.data, frameSize);
            xSemaphoreGive(sdMutex);

            if (bytesRead < frameSize)
                break;  // 文件提前意外结束

            // 阻塞推入队列 (如果队列满，任务会在此挂起，起到背压限流的作用)
            xQueueSend(videoQueue, &vf, portMAX_DELAY);
        }

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.close();
        xSemaphoreGive(sdMutex);

        // 发送 EOF 特殊帧
        VideoFrame eofFrame;
        eofFrame.frame_index = 0xFFFFFFFF;
        xQueueSend(videoQueue, &eofFrame, portMAX_DELAY);
    }
}

// =======================================================
// === Core 0: Audio Reader Task (音频文件读取生产者) ===
// =======================================================
void AudioReaderTask(void* pvParameters) {
    // 临时结构用于从文件提取数据
    struct RawEvent {
        uint32_t timeMs;
        uint32_t freq;
    };

    while (true) {
        xSemaphoreTake(audioReaderStartSem, portMAX_DELAY);

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        File file = SD.open(currentAudioPath.c_str(), FILE_READ);
        xSemaphoreGive(sdMutex);

        if (!file) {
            Serial.println("Failed to open audio file");
            xEventGroupSetBits(syncEventGroup, EVT_AUDIO_DONE); // 触发空跑机制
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

                AudioEvent ev;
                ev.timestamp_ms = currentRaw.timeMs;
                ev.frequency_hz = currentRaw.freq;
                // 核心逻辑: 90/10 原则预先计算好
                ev.duration_ms =
                    (uint32_t)((nextRaw.timeMs - currentRaw.timeMs) * 0.9f);

                // 极短音符兜底防止消音失败
                if (ev.duration_ms == 0 && ev.frequency_hz > 0)
                    ev.duration_ms = 1;

                xQueueSend(audioQueue, &ev, portMAX_DELAY);

                // 窗口向前滑动
                currentRaw = nextRaw;
            }

            // 处理最后一个事件
            AudioEvent lastEv;
            lastEv.timestamp_ms = currentRaw.timeMs;
            lastEv.frequency_hz = currentRaw.freq;
            lastEv.duration_ms = 50;  // 最后一个音符给 50ms 固定长度
            xQueueSend(audioQueue, &lastEv, portMAX_DELAY);
        }

        xSemaphoreTake(sdMutex, portMAX_DELAY);
        file.close();
        xSemaphoreGive(sdMutex);

        // 发送 EOF 特殊事件
        AudioEvent eofEv;
        eofEv.timestamp_ms = 0xFFFFFFFF;
        xQueueSend(audioQueue, &eofEv, portMAX_DELAY);
    }
}

// =======================================================
// === Core 1: Video Player Task (视频同步播放消费者) ===
// =======================================================
void VideoPlayerTask(void* pvParameters) {
    while (true) {
        VideoFrame vf;
        // 一直死等，直到拿到帧
        if (xQueueReceive(videoQueue, &vf, portMAX_DELAY)) {
            // 处理 EOF 标志
            if (vf.frame_index == 0xFFFFFFFF) {
                xEventGroupSetBits(syncEventGroup, EVT_VIDEO_DONE); // 设置结束标志
                continue;
            }

            // 起跑线等待：阻塞等待 START 位被设置 (pdFALSE 不清除该位，让其他轮次循环和别的任务也能读到)
            xEventGroupWaitBits(syncEventGroup, EVT_PLAY_START, pdFALSE, pdTRUE, portMAX_DELAY);

            // 时间轴同步计算
            uint32_t expectedTime =
                (uint32_t)(vf.frame_index * (1000.0f / vf.fps));
            uint32_t currentTime = millis() - startTimeMs;

            if (currentTime < expectedTime) {
                // 提前了：精确休眠等待 (FreeRTOS 会在这期间让出 Core 1
                // 给其他任务)
                vTaskDelay((expectedTime - currentTime) / portTICK_PERIOD_MS);
            } else if (currentTime > expectedTime + 40) {
                // 严重滞后 (超过40ms)：触发丢帧保护，直接 continue
                // 跳过渲染，去拉取下一帧
                continue;
            }

            // 画布渲染逻辑 (使用 XBM 对齐方式)
            // 动态计算偏移量，实现画面完美居中
            int x_offset = (128 - vf.width) / 2;
            int y_offset = (64 - vf.height) / 2;

            u8g2.clearBuffer();
            u8g2.drawXBM(x_offset, y_offset, vf.width, vf.height, vf.data);
            u8g2.sendBuffer();
        }
    }
}

// =======================================================
// === Core 1: Audio Player Task (音频同步播放消费者) ===
// =======================================================
void AudioPlayerTask(void* pvParameters) {
    while (true) {
        AudioEvent ev;
        if (xQueueReceive(audioQueue, &ev, portMAX_DELAY)) {
            // 处理 EOF
            if (ev.timestamp_ms == 0xFFFFFFFF) {
                xEventGroupSetBits(syncEventGroup, EVT_AUDIO_DONE); // 设置结束标志
                continue;
            }

            // 起跑线等待
            xEventGroupWaitBits(syncEventGroup, EVT_PLAY_START, pdFALSE, pdTRUE, portMAX_DELAY);

            // 时间轴同步
            uint32_t currentTime = millis() - startTimeMs;
            if (currentTime < ev.timestamp_ms) {
                // 等待直到事件触发时刻
                vTaskDelay((ev.timestamp_ms - currentTime) /
                           portTICK_PERIOD_MS);
            }

            // 频率大于0才发声
            if (ev.frequency_hz > 0) {
                // 这里的 tone 是非阻塞的，它会向 ESP32
                // 的底层队列发送控制消息后立即返回，
                // 并依靠硬件/底层软件定时器在 duration_ms 后自动消音。
                tone(BUZZER_PIN, ev.frequency_hz, ev.duration_ms);
            }
        }
    }
}