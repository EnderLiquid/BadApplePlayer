#ifndef SAFE_BUZZER_H
#define SAFE_BUZZER_H

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

enum class BuzzerTrigger {
    Low,   // 低电平触发（默认）
    High   // 高电平触发
};

class SafeBuzzer {
public:
    SafeBuzzer(uint8_t pin, BuzzerTrigger trigger = BuzzerTrigger::Low);
    ~SafeBuzzer();
    
    void begin();
    void tone(unsigned int frequency, unsigned long duration = 0);
    void noTone();

private:
    enum class Cmd { Play, Stop };
    
    struct Msg {
        Cmd cmd;
        unsigned int frequency;
        unsigned long duration;
    };
    
    uint8_t pin;
    uint8_t safeState;
    QueueHandle_t queue;
    TaskHandle_t task;
    
    static void taskWrapper(void* param);
    void taskLoop();
};

#endif