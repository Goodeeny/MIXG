// MIX.G — фиксированный массив моделей (control-сторона).
//
// Модели содержат std::atomic (не копируются, у агрегатов с атомиками нет
// неявного конструктора по умолчанию). std::array<T, N> в такой ситуации
// инициализируется мусором под оптимизацией. Этот контейнер конструирует
// каждый элемент вызовом конструктора T().
#pragma once

#include <cstddef>
#include <new>
#include <utility>

namespace mixg {

template <typename T, int N>
class ModelArray final {
public:
    ModelArray() {
        T* p = reinterpret_cast<T*>(storage_);
        for (int i = 0; i < N; ++i) ::new (static_cast<void*>(p + i)) T();
    }

    ModelArray(const ModelArray&)            = delete;
    ModelArray& operator=(const ModelArray&) = delete;

    ~ModelArray() {
        T* p = reinterpret_cast<T*>(storage_);
        for (int i = 0; i < N; ++i) p[i].~T();
    }

    static constexpr int size() noexcept { return N; }

    T&       operator[](int i) noexcept {
        return *std::launder(reinterpret_cast<T*>(storage_) + i);
    }
    const T& operator[](int i) const noexcept {
        return *std::launder(reinterpret_cast<const T*>(storage_) + i);
    }

private:
    alignas(T) unsigned char storage_[sizeof(T) * static_cast<size_t>(N)];
};

} // namespace mixg
