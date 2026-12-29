/* 输入组件:
   新板 rev20261126: TCA8418 八键 — 上/下/左/右 + OK + HOME + 音量-/音量+
   旧板: OK/NEXT/PREV 三键 + EC11 旋转编码器
   方向键 API (up/down/left/right/homeEvent) 只在八键板上产生事件，编码器板返回 0；
   旧 API (nextEvent/prevEvent/encEvent/encoderSteps) 保留给编码器板，八键板返回 0。 */
#pragma once
#include <stdint.h>

namespace Input {
  void   begin();

  int8_t okEvent();        // OK 键: 1=单击, 2=双击, 3=长按, 0=无
  int8_t nextEvent();      // 旧板 NEXT 键: 1=短按, 2=长按, 0=无 (八键板恒 0)
  int8_t prevEvent();      // 旧板 LAST 键: 1=短按, 2=长按, 0=无 (八键板恒 0)
  int8_t encEvent();       // 旧板编码器 SET: 1=短按(释放), 2=长按(达到阈值), 0=无

  int    encoderSteps();   // 旧板编码器旋转步数 (+顺时针 / -逆时针); 八键板恒 0

  /* 八键板方向键: 0=无, 1=按下, 2=按住连发 (长按 400 ms 后每 80 ms 一次) */
  int8_t upEvent();
  int8_t downEvent();
  int8_t leftEvent();
  int8_t rightEvent();

  /* 八键板 HOME 键: 1=短按, 2=长按, 0=无 */
  int8_t homeEvent();

  /* 独立音量键 (新板的 MINUS/ADD)。编码器板没有这对按键, 固定返回 0;
     列表页只用方向键/编码器移动选中项, 播放页也把音量键独立处理。 */
  int    volumeSteps();

  /* 熄屏期间主循环会跳过所有界面逻辑, 按键/旋钮就没有人去读了;
     必须每轮调用它扫描一次, 只更新"最近活动时间"(供电源管理唤醒),
     事件全部丢弃, 不会误触发功能。亮屏时不要调用, 否则会吞掉本轮事件。 */
  void   poll();

  /* 最近一次按键/旋钮动作的时刻 (ms), 供电源管理判断空闲;
     童锁期间同样记录, 便于熄屏时能被本地按键唤醒。 */
  uint32_t lastActivityMs();

  /* 唤醒用: 短暂丢弃所有输入, 避免"点亮屏幕"那一下顺带触发按键功能 */
  void   swallowFor(uint32_t ms);

  /* 童锁: 锁定期间仍持续读取并更新按键状态, 但所有事件返回 0;
     编码器步数直接丢弃, 避免解锁瞬间补发。 */
  void   setLocked(bool locked);
  bool   childUnlockHeld(); // 童锁下组合键: 八键板 OK + 右 5 秒; 旧板 OK + NEXT 5 秒
}
