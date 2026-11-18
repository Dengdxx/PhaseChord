#include "app/trace.hpp"
#include <cassert>
int main() {
  phasechord::TraceCapture trace;
  G431_Snapshot sample{};
  phasechord::AxisStatus state;
  assert(!trace.Arm(0,true));
  assert(trace.Arm(2,true));
  for(unsigned i=0;i<100;++i) {trace.Sample(sample,state);}
  assert(trace.count()==0);
  trace.Trigger();
  assert(!trace.Arm(1,false));
  for(unsigned i=0;i<128;++i) {
    sample.cycle=i; sample.current_tick=0xfffffff0U+i*8500U;
    state.current.iq_a=float(i); state.current.duty_a=.6f;
    if(i>=64) state.fault=phasechord::AxisFault::kOvercurrent;
    trace.Sample(sample,state);
  }
  assert(trace.ready() && trace.count()==64);
  phasechord::TraceRecord r;
  assert(trace.Read(0,r) && r.cycle==0 && r.fault==0);
  assert(trace.Read(63,r) && r.cycle==126 && r.iq==126 && r.da==.6f && r.fault!=0);
  assert(!trace.Read(64,r));
  assert(trace.Arm(1,false));
  assert(!trace.ready() && trace.count()==0);
}
