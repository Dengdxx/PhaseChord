// 录波测试：覆盖触发/抽点采集、64 点缓冲、故障字段和读出门控。
#include "app/trace.hpp"
#include <cassert>
int main() {
  phasechord::TraceCapture trace;
  G431_Snapshot sample{};
  phasechord::AxisStatus state;
  // 抽点数为 0 非法；Arm(2,true) 先等待触发。
  assert(!trace.Arm(0,true));
  assert(trace.Arm(2,true));
  // 未触发前采样不得占用缓冲。
  for(unsigned i=0;i<100;++i) {trace.Sample(sample,state);}
  assert(trace.count()==0);
  trace.Trigger();
  // 采集中不能重新配置。
  assert(!trace.Arm(1,false));
  // 2 抽点把 128 个样本压成 64 条记录，tick 跨过回绕。
  for(unsigned i=0;i<128;++i) {
    sample.cycle=i; sample.current_tick=0xfffffff0U+i*8500U;
    state.current.iq_a=float(i); state.current.duty_a=.6f;
    // 前半段无故障、后半段注入过流，用于检查记录中的故障字段。
    if(i>=64) state.fault=phasechord::AxisFault::kOvercurrent;
    trace.Sample(sample,state);
  }
  assert(trace.ready() && trace.count()==64);
  phasechord::TraceRecord r;
  assert(trace.Read(0,r) && r.cycle==0 && r.fault==0);
  assert(trace.Read(63,r) && r.cycle==126 && r.iq==126 && r.da==.6f && r.fault!=0);
  assert(!trace.Read(64,r));
  // 重新 Arm 清空已有记录。
  assert(trace.Arm(1,false));
  assert(!trace.ready() && trace.count()==0);
}
