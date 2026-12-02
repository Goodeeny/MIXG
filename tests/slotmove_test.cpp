// MIX.G — перестановка слотов: порядок обработки и сохранность данных.
//
// Порядок вставок слышен (гейт до/после компрессора — разный звук), поэтому
// move обязан двигать слот вместе с параметрами и CLAP-типом, а не только
// название. Проверяем на модели через API-нет (он тонкий) — на самом SlotModel.
#include "plan/Model.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mixg;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

namespace {

// Те же правила, что применяет /api/slot/move: снимок → сдвиг → восстановление.
struct Snap {
    std::string type, pluginId;
    uint8_t bypass = 0, valueCount = 0;
    float values[kMaxKernelParams]{};
};

Snap snap(const SlotModel& s) {
    Snap x;
    x.type = s.type;
    x.pluginId = s.pluginId;
    x.bypass = s.bypass.load();
    x.valueCount = s.valueCount.load();
    for (int i = 0; i < x.valueCount; ++i) x.values[i] = s.values[i].value.load();
    return x;
}

void put(SlotModel& s, const Snap& x) {
    s.type = x.type;
    s.pluginId = x.pluginId;
    s.bypass.store(x.bypass);
    for (int i = 0; i < x.valueCount; ++i) s.values[i].value.store(x.values[i]);
    s.valueCount.store(x.valueCount);
}

void move(ModelArray<SlotModel, kMaxSlots>& sl, int from, int to) {
    const Snap tmp = snap(sl[from]);
    if (from < to) {
        for (int i = from; i < to; ++i) put(sl[i], snap(sl[i + 1]));
    } else {
        for (int i = from; i > to; --i) put(sl[i], snap(sl[i - 1]));
    }
    put(sl[to], tmp);
}

void setup(SlotModel& a, SlotModel& b, SlotModel& c) {
    a.type = "gate";  a.valueCount.store(2);
    a.values[0].value.store(-40.0f); a.values[1].value.store(120.0f);
    b.type = "comp";  b.valueCount.store(1);
    b.values[0].value.store(-18.0f);
    c.type = "clap:/x.clap:com.x"; c.pluginId = "com.x"; c.bypass.store(1);
    c.valueCount.store(0);
}

} // namespace

int main() {
    // 1) Перестановка вправо: типы и параметры едут вместе.
    {
        EngineModel m;
        auto& sl = m.strips[0].slots;
        setup(sl[0], sl[1], sl[2]);

        move(sl, 0, 2);
        // Сдвиг влево: остальные подтягиваются, перемещаемый встаёт в конец.
        CHECK(sl[0].type == "comp", "right move: first becomes comp");
        CHECK(sl[1].type == "clap:/x.clap:com.x", "right move: middle becomes clap");
        CHECK(sl[2].type == "gate", "right move: gate reaches the end");
        CHECK(std::fabs(sl[2].values[0].value.load() + 40.0f) < 1e-4f,
              "right move: gate parameter travelled with slot");
        CHECK(std::fabs(sl[0].values[0].value.load() + 18.0f) < 1e-4f,
              "right move: comp parameter travelled with slot");
    }

    // 2) Перестановка влево.
    {
        EngineModel m;
        auto& sl = m.strips[0].slots;
        setup(sl[0], sl[1], sl[2]);

        move(sl, 2, 0);
        CHECK(sl[0].type.find("clap:") == 0, "left move: clap reaches front");
        CHECK(sl[0].pluginId == "com.x", "left move: plugin id kept");
        CHECK(sl[0].bypass.load() == 1, "left move: bypass flag kept");
        CHECK(sl[1].type == "gate" && sl[2].type == "comp", "left move: others shifted");
    }

    // 3) Перестановка на себя — без изменений.
    {
        EngineModel m;
        auto& sl = m.strips[0].slots;
        setup(sl[0], sl[1], sl[2]);
        move(sl, 1, 1);
        CHECK(sl[0].type == "gate" && sl[1].type == "comp" && sl[2].type.find("clap:") == 0,
              "self move is a no-op");
    }

    // 4) Соседняя перестановка (самый частый случай в UI).
    {
        EngineModel m;
        auto& sl = m.strips[0].slots;
        setup(sl[0], sl[1], sl[2]);
        move(sl, 0, 1);
        CHECK(sl[0].type == "comp" && sl[1].type == "gate", "adjacent swap");
        move(sl, 1, 0);
        CHECK(sl[0].type == "gate" && sl[1].type == "comp", "adjacent swap back is identity");
    }

    if (failures == 0) std::printf("SlotMove: all tests passed\n");
    else std::printf("SlotMove: %d failures\n", failures);
    return failures ? 1 : 0;
}
