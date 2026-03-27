#include "SafeBuzzer.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

// 1. 定义指令类型和消息结构体
enum BuzzerCmd {
    CMD_PLAY,
    CMD_STOP
};

struct BuzzerMsg {
    BuzzerCmd cmd;
    uint8_t pin;
    unsigned int freq;
    unsigned long duration;
};

// 2. 声明队列句柄
static QueueHandle_t buzzerQueue = NULL;

// 3. 记录当前蜂鸣器的安全断电电平（默认 HIGH，对应低电平触发模块）
static uint8_t g_safe_state = HIGH; 

// 4. 蜂鸣器后台守护任务（核心状态机）
static void buzzerControlTask(void* pvParameters) {
    BuzzerMsg msg;

    while (true) {
        // 状态A：空闲死等（完全不消耗CPU）
        if (xQueueReceive(buzzerQueue, &msg, portMAX_DELAY) == pdTRUE) {
            bool process_new_msg = true;  // 用于处理打断逻辑的标志

            while (process_new_msg) {
                process_new_msg = false;

                if (msg.cmd == CMD_STOP) {
                    // --- 执行静音 ---
                    noTone(msg.pin);              // 调用原版库剥离PWM
                    pinMode(msg.pin, OUTPUT);     // 强转输出
                    digitalWrite(msg.pin, g_safe_state);  // 拉高电平，防止发热
                } else if (msg.cmd == CMD_PLAY) {
                    // --- 执行播放 ---
                    tone(msg.pin, msg.freq);  // 调用原版库开始发声（不带时长）

                    if (msg.duration > 0) {
                        // 状态B：播放中等待（带超时的监听）
                        if (xQueueReceive(buzzerQueue, &msg, pdMS_TO_TICKS(msg.duration)) == pdTRUE) {
                            // 发生打断: 收到新命令，立即处理
                            process_new_msg = true;
                        } else {
                            // 正常结束: 超时，说明没有被新命令打断
                            noTone(msg.pin);
                            pinMode(msg.pin, OUTPUT);
                            digitalWrite(msg.pin, g_safe_state);  // 拉高电平，防止发热
                        }
                    }
                }
            }
        }
    }
}

// 4. 内部初始化函数（按需懒加载）
static void initBuzzerWrapper() {
    if (buzzerQueue == NULL) {
        buzzerQueue = xQueueCreate(2, sizeof(BuzzerMsg));
        // 优先级设为 2，确保发声响应迅速
        xTaskCreate(buzzerControlTask, "BuzzerCtrl", 2048, NULL, 2, NULL);
    }
}

// ==========================================
// 暴露给外部调用的 API 接口实现
// ==========================================

// 配置引脚，并立刻设置为安全状态
void initSafeBuzzer(uint8_t pin, bool isActiveLow) {
  // 低电平触发的模块，安全状态是 HIGH；高电平触发，安全状态是 LOW
  g_safe_state = isActiveLow ? HIGH : LOW; 
  
  pinMode(pin, OUTPUT);
  digitalWrite(pin, g_safe_state); // 上电瞬间立刻锁定安全状态，防止发热
}

void safeTone(uint8_t pin, unsigned int frequency, unsigned long duration) {
    initBuzzerWrapper();
    BuzzerMsg msg = {CMD_PLAY, pin, frequency, duration};

    xQueueReset(buzzerQueue);          // 清空积压，保证当前指令瞬间打断
    xQueueSend(buzzerQueue, &msg, 0);  // 发送给后台任务
}

void safeNoTone(uint8_t pin) {
    initBuzzerWrapper();
    BuzzerMsg msg = {CMD_STOP, pin, 0, 0};

    xQueueReset(buzzerQueue);
    xQueueSend(buzzerQueue, &msg, 0);
}