// MIX.G — фиксированный массив узлов плана, построенный на месте.
//
// Узлы плана содержат std::atomic и потому не копируемы/не мувабельны:
// std::vector с ними не компилируется. Этот контейнер выделяет память один раз
// по ёмкости и конструирует элементы вызовом emplace(). После публикации плана
// массив неизменяем — только атомарные поля узлов.
#pragma once

#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace mixg {

template <typename T>
class PlanArray final {
public:
    PlanArray() = default;
    explicit PlanArray(int capacity) { reserve(capacity); }

    PlanArray(const PlanArray&)            = delete;
    PlanArray& operator=(const PlanArray&) = delete;
    PlanArray(PlanArray&&)                 = delete;
    PlanArray& operator=(PlanArray&&)      = delete;

    ~PlanArray() { destroy(); }

    // Выделяет память под capacity элементов (только control-поток).
    void reserve(int capacity) {
        destroy();
        if (capacity <= 0) return;
        storage_ = static_cast<T*>(::operator new[](sizeof(T) * static_cast<size_t>(capacity)));
        cap_     = capacity;
        n_       = 0;
    }
    // Конструирует следующий элемент на месте. Возвращает ссылку на него.
    template <typename... Args>
    T& emplace(Args&&... args) {
        T* p = ::new (static_cast<void*>(&storage_[n_])) T(std::forward<Args>(args)...);
        ++n_;
        return *p;
    }

    int size() const noexcept { return n_; }
    bool empty() const noexcept { return n_ == 0; }

    T&       operator[](int i) noexcept       { return storage_[i]; }
    const T& operator[](int i) const noexcept { return storage_[i]; }

    T*       begin() noexcept       { return storage_; }
    T*       end() noexcept         { return storage_ + n_; }
    const T* begin() const noexcept { return storage_; }
    const T* end() const noexcept   { return storage_ + n_; }

private:
    void destroy() noexcept {
        for (int i = 0; i < n_; ++i) storage_[i].~T();
        n_ = 0;
        ::operator delete[](storage_);
        storage_ = nullptr;
        cap_     = 0;
    }

    T*  storage_ = nullptr;
    int cap_     = 0;
    int n_       = 0;
};

} // namespace mixg
