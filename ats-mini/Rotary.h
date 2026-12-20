// Rotary encoder library for Arduino.
#include "Arduino.h"

#ifndef rotary_h
#define rotary_h

#define ENABLE_PULLUPS  // Enable weak pullups

// Values returned by 'process'
#define DIR_NONE 0x0    // No complete step yet
#define DIR_CW   0x10   // Clockwise step
#define DIR_CCW  0x20   // Anti-clockwise step

class Rotary
{
  public:
    Rotary(char, char, bool);
    // Process pin(s)
    unsigned char process();
    // Emit codes at both 00 and 11 instead of at 00 only
    void setHalfStep(bool);
    // R555: 按当前 A/B 引脚电平把解码状态机同步到自稳态。上电 / 唤醒后旋钮
    // 若停在 00 相位而 state 仍是 R_START, 第一次转动会先花一整个 detent 对齐
    // 状态机(不输出方向), 表现为"转两下才动一格"。构造 / setHalfStep / 睡眠
    // 唤醒后调用, 第一下即可正确解码。
    void sync();
  private:
    unsigned char state;
    unsigned char pin1;
    unsigned char pin2;
    const unsigned char (*table)[4];
};
#endif
