// MIX.G — отложенное освобождение объектов, снятых с публикации.
// RT-поток больше не держит указатель, но может держать его до конца
// текущего блока. Поэтому удаление выполняет control-поток с задержкой
// в несколько блоков, а не RT.
#pragma once

#include <chrono>
#include <mutex>
#include <vector>

namespace mixg {

class DeferredFree {
public:
    using Clock = std::chrono::steady_clock;

    // Зарегистрировать объект на удаление через graceBlocks блоков.
    // Потокобезопасно; вызывается из control-потока.
    template <typename T>
    void schedule(T* p, int blocksAtPeriod, int period, int sampleRate) {
        if (!p) return;
        const auto grace = graceDuration(blocksAtPeriod, period, sampleRate);
        std::lock_guard<std::mutex> lk(mtx_);
        entries_.push_back({ reinterpret_cast<void*>(p), Clock::now() + grace,
                             [](void* q) { delete static_cast<T*>(q); } });
    }

    // Удалить всё, чей срок дошёл. Возвращает число удалённых.
    int collect();

    // Удалить всё немедленно (только когда RT уже остановлен).
    void flush();

    size_t pending() const;

private:
    struct Entry {
        void*                    ptr;
        Clock::time_point        due;
        void (*deleter)(void*);
    };

    static Clock::duration graceDuration(int blocks, int period, int sampleRate) {
        const int safeBlocks = blocks < 4 ? 4 : blocks;
        const double seconds = 2.0 * safeBlocks * double(period) / double(sampleRate);
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    }

    mutable std::mutex mtx_;
    std::vector<Entry> entries_;
};

} // namespace mixg
