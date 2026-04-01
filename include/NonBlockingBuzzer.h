#ifndef NON_BLOCKING_BUZZER_H
#define NON_BLOCKING_BUZZER_H

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

class NonBlockingBuzzer {
public:
    NonBlockingBuzzer(uint8_t pin);
    ~NonBlockingBuzzer();
    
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
    QueueHandle_t queue;
    TaskHandle_t task;
    
    static void taskWrapper(void* param);
    void taskLoop();
};

#endif