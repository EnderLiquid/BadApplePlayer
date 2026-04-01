#include "SafeBuzzer.h"

SafeBuzzer::SafeBuzzer(uint8_t pin, BuzzerTrigger trigger)
    : pin(pin), queue(nullptr), task(nullptr) {
    safeState = (trigger == BuzzerTrigger::LOW_LEVEL) ? HIGH : LOW;
}

SafeBuzzer::~SafeBuzzer() {
    if (task != nullptr) {
        vTaskDelete(task);
    }
    if (queue != nullptr) {
        vQueueDelete(queue);
    }
}

void SafeBuzzer::begin() {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, safeState);
    
    queue = xQueueCreate(2, sizeof(Msg));
    xTaskCreate(taskWrapper, "BuzzerCtrl", 2048, this, 2, &task);
}

void SafeBuzzer::tone(unsigned int frequency, unsigned long duration) {
    Msg msg = {Cmd::Play, frequency, duration};
    xQueueReset(queue);
    xQueueSend(queue, &msg, 0);
}

void SafeBuzzer::noTone() {
    Msg msg = {Cmd::Stop, 0, 0};
    xQueueReset(queue);
    xQueueSend(queue, &msg, 0);
}

void SafeBuzzer::taskWrapper(void* param) {
    static_cast<SafeBuzzer*>(param)->taskLoop();
}

void SafeBuzzer::taskLoop() {
    Msg msg;
    
    while (true) {
        if (xQueueReceive(queue, &msg, portMAX_DELAY) == pdTRUE) {
            bool processNewMsg = true;
            
            while (processNewMsg) {
                processNewMsg = false;
                
                if (msg.cmd == Cmd::Stop) {
                    ::noTone(pin);
                    pinMode(pin, OUTPUT);
                    digitalWrite(pin, safeState);
                } else if (msg.cmd == Cmd::Play) {
                    ::tone(pin, msg.frequency);
                    
                    if (msg.duration > 0) {
                        if (xQueueReceive(queue, &msg, pdMS_TO_TICKS(msg.duration)) == pdTRUE) {
                            processNewMsg = true;
                        } else {
                            ::noTone(pin);
                            pinMode(pin, OUTPUT);
                            digitalWrite(pin, safeState);
                        }
                    }
                }
            }
        }
    }
}