#include "NonBlockingBuzzer.h"

NonBlockingBuzzer::NonBlockingBuzzer(uint8_t pin)
    : pin(pin), queue(nullptr), task(nullptr) {
}

NonBlockingBuzzer::~NonBlockingBuzzer() {
    if (task != nullptr) {
        vTaskDelete(task);
    }
    if (queue != nullptr) {
        vQueueDelete(queue);
    }
}

void NonBlockingBuzzer::begin() {
    pinMode(pin, OUTPUT);
    
    queue = xQueueCreate(2, sizeof(Msg));
    xTaskCreate(taskWrapper, "BuzzerCtrl", 2048, this, 2, &task);
}

void NonBlockingBuzzer::tone(unsigned int frequency, unsigned long duration) {
    Msg msg = {Cmd::Play, frequency, duration};
    xQueueReset(queue);
    xQueueSend(queue, &msg, 0);
}

void NonBlockingBuzzer::noTone() {
    Msg msg = {Cmd::Stop, 0, 0};
    xQueueReset(queue);
    xQueueSend(queue, &msg, 0);
}

void NonBlockingBuzzer::taskWrapper(void* param) {
    static_cast<NonBlockingBuzzer*>(param)->taskLoop();
}

void NonBlockingBuzzer::taskLoop() {
    Msg msg;
    
    while (true) {
        if (xQueueReceive(queue, &msg, portMAX_DELAY) == pdTRUE) {
            bool processNewMsg = true;
            
            while (processNewMsg) {
                processNewMsg = false;
                
                if (msg.cmd == Cmd::Stop) {
                    ::noTone(pin);
                } else if (msg.cmd == Cmd::Play) {
                    ::tone(pin, msg.frequency);
                    
                    if (msg.duration > 0) {
                        if (xQueueReceive(queue, &msg, pdMS_TO_TICKS(msg.duration)) == pdTRUE) {
                            processNewMsg = true;
                        } else {
                            ::noTone(pin);
                        }
                    }
                }
            }
        }
    }
}