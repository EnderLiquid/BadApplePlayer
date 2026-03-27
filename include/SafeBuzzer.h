#ifndef SAFE_BUZZER_H
#define SAFE_BUZZER_H

#include <Arduino.h>

// 初始化蜂鸣器引脚与触发类型（请在主程序的 setup 中调用）
// 参数：引脚号，是否为低电平触发（默认 true 为低电平触发模块）
void initSafeBuzzer(uint8_t pin, bool isActiveLow = true);

// 安全发声函数（即时生效，打断排队，防发热）
// 参数：引脚号，频率(Hz)，持续时间(毫秒，默认为0表示一直响)
void safeTone(uint8_t pin, unsigned int frequency, unsigned long duration = 0);

// 安全静音函数（即时生效，防发热）
// 参数：引脚号
void safeNoTone(uint8_t pin);

#endif