// MIX.G — табличные модели ламп (порт из guitarix valve.h + tube_tables/*.cc,
// GPL-2+, через Bass.G core/valve_tables.hpp).
//
// Каждая лампа — пара одномерных передаточных таблиц (линейная интерполяция
// по сетке Vgk = -5..5 В, 2001 точка):
//
//   tubetable_<TUBE>[68k,250k]  -> напряжение анода от напряжения сетки (Ftube)
//   tubetable2_<TUBE>[68k,250k] -> внутреннее сопротивление анода        (Ranode)
//
// Таблицы — src/dsp/valve/valve_<TUBE>_data.inc (сгенерированы guitarix
// tools/tube_transfer.py). У 6L6CG таблицы Ranode нет — номинал 3000 Ом.
#pragma once
#include <cstdint>
#include <cmath>

namespace mixg::dsp {
namespace valve {

struct table1d
{
    float low;
    float high;
    float istep;
    int32_t size;
    float data[];
};

template <int32_t tab_size>
struct table1d_imp
{
    float low;
    float high;
    float istep;
    int32_t size;
    float data[tab_size];
    operator table1d&() const { return *(table1d*)this; }
};

#include "dsp/valve/valve_12ax7_data.inc"
#include "dsp/valve/valve_6L6CG_data.inc"
#include "dsp/valve/valve_EL34_data.inc"
#include "dsp/valve/valve_6V6_data.inc"
#include "dsp/valve/valve_7199P_data.inc"

enum ValveType
{
    k12AX7 = 0,
    k6L6CG,
    kEL34,
    k6V6,
    k7199P,     // пентод предусилителя
    kValveTypeCount
};

// Вариант внутреннего сопротивления: 68k = 0, 250k = 1.
enum { kRi68k = 0, kRi250k = 1 };

static inline const table1d& plateTable(int type, int ri)
{
    switch (type)
    {
    case k6L6CG: return static_cast<const table1d&>(tubetable_6L6CG[ri]);
    case kEL34:  return static_cast<const table1d&>(tubetable_EL34[ri]);
    case k6V6:   return static_cast<const table1d&>(tubetable_6V6[ri]);
    case k7199P: return static_cast<const table1d&>(tubetable_7199P[ri]);
    case k12AX7:
    default:     return static_cast<const table1d&>(tubetable_12AX7[ri]);
    }
}

// nullptr — у лампы нет таблицы сопротивления анода (6L6CG).
static inline const table1d* anodeTable(int type, int ri)
{
    switch (type)
    {
    case k12AX7: return &static_cast<const table1d&>(tubetable2_12AX7[ri]);
    case kEL34:  return &static_cast<const table1d&>(tubetable2_EL34[ri]);
    case k6V6:   return &static_cast<const table1d&>(tubetable2_6V6[ri]);
    case k7199P: return &static_cast<const table1d&>(tubetable2_7199P[ri]);
    default:     return nullptr;
    }
}

static inline double interp(const table1d& tab, double Vgk)
{
    double f = (Vgk - tab.low) * tab.istep;
    int32_t i = static_cast<int32_t>(f);
    if (i < 0) return tab.data[0];
    if (i >= tab.size - 1) return tab.data[tab.size - 1];
    f -= i;
    return tab.data[i] * (1 - f) + tab.data[i + 1] * f;
}

// Напряжение анода для напряжения сетки Vgk (guitarix Ftube).
static inline double Ftube(int type, int ri, double Vgk)
{
    return interp(plateTable(type, ri), Vgk);
}

// Внутреннее сопротивление анода (guitarix Ranode).
static inline double Ranode(int type, int ri, double Vgk)
{
    const table1d* t = anodeTable(type, ri);
    if (!t) return 3000.0;
    return interp(*t, Vgk);
}

} // namespace valve
} // namespace mixg::dsp
