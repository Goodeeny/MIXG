#include "dsp/Kernel.h"
#include "dsp/DragonflyHall.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>
using namespace mixg;
int main(){
    const KernelDesc* d = dsp::dfHallDesc();
    if(!d){ printf("no dfhall\n"); return 0; }
    // Как движок: выделяем ровно state_bytes с выравниванием 16.
    void* st = ::operator new(d->state_bytes, std::align_val_t(16));
    std::memset(st, 0, d->state_bytes);
    printf("state_bytes=%u\n", d->state_bytes);
    if(!d->init(st,48000)){ printf("init fail\n"); return 1; }
    std::vector<float> v(d->n_params);
    for(int i=0;i<d->n_params;++i) v[i]=d->params[i].def;
    d->set(st, v.data(), false);

    const int N=64; float L[N], R[N];
    double eSum=0; float pk=0; bool nan=false;
    for(int blk=0;blk<4000;++blk){
        for(int i=0;i<N;++i){ int idx=blk*N+i; L[i]=R[i]=(idx==0?0.5f:0.0f); }
        ScParams sc{};
        d->process(st, L, R, N, sc);
        for(int i=0;i<N;++i){ if(std::isnan(L[i])||std::isinf(L[i])) nan=true; pk=std::max(pk,std::fabs(L[i])); eSum+=(double)L[i]*L[i]; }
    }
    printf("reverb: 4000 blk, pk=%.4f energy=%.4f nan=%d\n", pk, eSum, nan);
    // Проверим что хвост есть (энергия после импульса > 0) и не взорвался.
    printf("%s\n", (!nan && pk<100 && eSum>1e-4) ? "OK: есть реверб-хвост, стабильно" : "FAIL");
    d->destroy(st);
    ::operator delete(st, std::align_val_t(16));
    return (!nan && pk<100 && eSum>1e-4)?0:1;
}
