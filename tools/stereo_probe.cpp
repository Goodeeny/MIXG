#include "plan/PlanCompiler.h"
#include "plan/PlanMatrix.h"
#include <cstdio>
#include <vector>
#include <algorithm>
#include <cmath>
using namespace mixg;

int main(){
  // Сигнал только на первом входе стерео-пары (как в реальности)
  EngineModel m; m.sampleRate=48000; m.period=64; m.stripCount.store(1);
  m.busCount.store(0); m.auxCount.store(0); m.fxCount.store(0); m.outCount.store(2);
  auto& s=m.strips[0]; s.active.store(1); s.physInput.store(0);
  s.stereo.store(1); s.pan.value.store(0.f); s.faderDb.value.store(0.f); s.slotCount.store(0);
  for(int o=0;o<2;++o){m.outs[o].physOutput.store(o); m.outs[o].active.store(1);}
  m.outs[0].enabled[outSrcMasterL(0)].store(1); m.outs[1].enabled[outSrcMasterR(0)].store(1);
  m.bumpRevision();
  PlanCompiler c; std::string err; auto p=c.compile(m,nullptr,&err);
  std::vector<float> inL(64,0.5f), inR(64,0.0f), o0(64),o1(64);
  const float* ip[2]={inL.data(),inR.data()}; float* op[2]={o0.data(),o1.data()};
  for(int b=0;b<10;++b){
    std::fill(o0.begin(),o0.end(),0.f); std::fill(o1.begin(),o1.end(),0.f);
    p->run(ip,2,op,2,64);
  }
  printf("L=0.5 R=0 -> masterL=%.3f masterR=%.3f\n", p->masterL[63], p->masterR[63]);
  printf("  для стерео-канала правильно: L в L, R в R, без -3 dB\n");
  return 0;
}
