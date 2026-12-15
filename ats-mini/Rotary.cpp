/* Rotary encoder handler for arduino. v1.1

   Copyright 2011 Ben Buxton. Licenced under the GNU GPL Version 3.
   Contact: bb@cactii.net

   A typical mechanical rotary encoder emits a two bit gray code
   on 3 output pins. Every step in the output (often accompanied
   by a physical 'click') generates a specific sequence of output
   codes on the pins.

   There are 3 pins used for the rotary encoding - one common and
   two 'bit' pins.

   The following is the typical sequence of code on the output when
   moving from one step to the next:

   Position Bit1 Bit2
   ----------------------
   Step1 0 0
   1/4   1 0
   1/2   1 1
   3/4   0 1
   Step2 0 0

   From this table, we can see that when moving from one 'click' to
   the next, there are 4 changes in the output code.

   - From an initial 0 - 0, Bit1 goes high, Bit0 stays low.
   - Then both bits are high, halfway through the step.
   - Then Bit1 goes low, but Bit2 stays high.
   - Finally at the end of the step, both bits return to 0.

   Detecting the direction is easy - the table simply goes in the other
   direction (read up instead of down).

   To decode this, we use a simple state machine. Every time the output
   code changes, it follows state, until finally a full steps worth of
   code is received (in the correct order). At the final 0-0, it returns
   a value indicating a step in one direction or the other.

   It's also possible to use 'half-step' mode. This just emits an event
   at both the 0-0 and 1-1 positions. This might be useful for some
   encoders where you want to detect all positions.

   If an invalid state happens (for example we go from '0-1' straight
   to '1-0'), the state machine resets to the start until 0-0 and the
   next valid codes occur.

   The biggest advantage of using a state machine over other algorithms
   is that this has inherent debounce built in. Other algorithms emit spurious
   output with switch bounce, but this one will simply flip between
   sub-states until the bounce settles, then continue along the state
   machine.
   A side effect of debounce is that fast rotations can cause steps to
   be skipped. By not requiring debounce, fast rotations can be accurately
   measured.
   Another advantage is the ability to properly handle bad state, such
   as due to EMI, etc.
   It is also a lot simpler than others - a static state table and less
   than 10 lines of logic. */

#include "Arduino.h"
#include "Rotary.h"
// R525: ISR 内 IRAM 安全的 GPIO 读（gpio_input_get）与段属性宏声明
#include "esp_attr.h"
#include "rom/gpio.h"

/* The below state table has, for each state (row), the new state
   to set based on the next encoder output. From left to right in,
   the table, the encoder outputs are 00, 01, 10, 11, and the value
   in that position is the new state to set. */

// Use the half-step state table (emits a code at 00 and 11)
#define R_START       0x0
#define R_CW_BEGIN    0x2
#define H_CCW_BEGIN   0x1
#define H_START_M     0x3
#define H_CW_BEGIN_M  0x4
#define H_CCW_BEGIN_M 0x5
// R525（代码审查 H4）：状态表被 ISR 读取，放 DRAM（flash cache 关闭时仍可访问）。
static const DRAM_ATTR unsigned char halfStepTable[7][4] = {
  // R_START (00)
  {H_START_M, R_CW_BEGIN, H_CCW_BEGIN, R_START},
  // H_CCW_BEGIN
  {H_START_M | DIR_CCW, R_START, H_CCW_BEGIN, R_START},
  // R_CW_BEGIN
  {H_START_M | DIR_CW, R_CW_BEGIN, R_START, R_START},
  // H_START_M (11)
  {H_START_M, H_CCW_BEGIN_M, H_CW_BEGIN_M, R_START},
  // H_CW_BEGIN_M
  {H_START_M, H_START_M, H_CW_BEGIN_M, R_START | DIR_CW},
  // H_CCW_BEGIN_M
  {H_START_M, H_CCW_BEGIN_M, H_START_M, R_START | DIR_CCW},
  // Invalid in half-step mode; safely restart after a runtime mode change
  {R_START, R_START, R_START, R_START},
};

// Use the full-step state table (emits a code at 00 only)
#define R_CW_FINAL  0x1
#define R_CW_NEXT   0x3
#define R_CCW_BEGIN 0x4
#define R_CCW_FINAL 0x5
#define R_CCW_NEXT  0x6

// R525: 同上，放 DRAM 供 ISR 在 flash cache 关闭时读取。
static const DRAM_ATTR unsigned char fullStepTable[7][4] = {
  // R_START
  {R_START, R_CW_BEGIN, R_CCW_BEGIN, R_START},
  // R_CW_FINAL
  {R_CW_NEXT, R_START, R_CW_FINAL, R_START | DIR_CW},
  // R_CW_BEGIN
  {R_CW_NEXT, R_CW_BEGIN, R_START, R_START},
  // R_CW_NEXT
  {R_CW_NEXT, R_CW_BEGIN, R_CW_FINAL, R_START},
  // R_CCW_BEGIN
  {R_CCW_NEXT, R_START, R_CCW_BEGIN, R_START},
  // R_CCW_FINAL
  {R_CCW_NEXT, R_CCW_FINAL, R_START, R_START | DIR_CCW},
  // R_CCW_NEXT
  {R_CCW_NEXT, R_CCW_FINAL, R_CCW_BEGIN, R_START},
};

// Constructor. Each arg is the pin number for each encoder contact
Rotary::Rotary(char _pin1, char _pin2, bool _halfStep) {
  // Assign variables
  pin1 = _pin1;
  pin2 = _pin2;
  // Set pins to input.
  pinMode(pin1, INPUT);
  pinMode(pin2, INPUT);
#ifdef ENABLE_PULLUPS
  digitalWrite(pin1, HIGH);
  digitalWrite(pin2, HIGH);
#endif
  // Initialise state (setHalfStep 末尾会调 sync 对齐上电瞬间的引脚电平)
  setHalfStep(_halfStep);
}

// R525（代码审查 H4）：本函数由编码器 ISR(IRAM_ATTR) 调用，必须驻留 IRAM，
// 且不能调用位于 flash 的 digitalRead()（flash cache 关闭时会崩）。改用 ROM
// 函数 gpio_input_get()（IRAM 安全）直接读 GPIO 输入位图。ESP32-S3 标准 variant
// 下 Arduino pin 号 = GPIO 号，BIT(pin) 即该引脚电平。
IRAM_ATTR unsigned char Rotary::process() {
  uint32_t inputs = gpio_input_get();
  unsigned char pinstate =
    ((inputs & (1UL << pin2)) ? 2 : 0) |
    ((inputs & (1UL << pin1)) ? 1 : 0);
  // Determine new state from the pins and state table (table 已在 DRAM)
  state = table[state & 0xf][pinstate];
  // Return emit bits, ie the generated event
  return state & 0x30;
}

void Rotary::setHalfStep(bool enabled) {
  // Decoder states differ between the two tables, so restart decoding.
  table = enabled? halfStepTable : fullStepTable;
  // R555: 按当前引脚电平对齐到自稳态。上电/唤醒/切半步模式后若旋钮停在 00
  // 而 state 是 R_START, 第一次转动要先花一整个 detent 对齐状态机(不输出方向),
  // 表现为"转两下才动一格"。sync 后第一下即可正确解码。
  sync();
}

// R555: 按当前 A/B 引脚电平把解码状态机设到"自稳态"(table[state][pinstate]==state
// 且不带方向位)。这样下一拍无论往哪个方向转, 第一个边沿就进入正确的方向路径,
// 不再浪费一个 detent 做相位同步。上电 / setHalfStep / 睡眠唤醒后调用。
void Rotary::sync() {
  uint32_t inputs = gpio_input_get();
  const unsigned char pinstate =
    ((inputs & (1UL << pin2)) ? 2 : 0) |
    ((inputs & (1UL << pin1)) ? 1 : 0);
  // state 单字节赋值原子, 且 sync 只在"中断未 attach(构造期)"或"刚 attach、
  // 无编码器边沿(唤醒后)"时调用, 无需开关中断(构造期调 noInterrupts/interrupts
  // 也不合适)。
  if(table == halfStepTable)
  {
    // half-step 稳态: 00→H_START_M, 01→R_CW_BEGIN, 10→H_CCW_BEGIN, 11→R_START
    static const unsigned char selfStable[4] =
      {H_START_M, R_CW_BEGIN, H_CCW_BEGIN, R_START};
    state = selfStable[pinstate];
  }
  else
  {
    // full-step 本机型不用, 保守归 R_START(下一拍真实边沿自然推进)
    state = R_START;
  }
}
