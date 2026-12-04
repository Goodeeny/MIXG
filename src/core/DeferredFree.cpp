#include "core/DeferredFree.h"

namespace mixg {

int DeferredFree::collect() {
    int removed = 0;
    const auto now = Clock::now();
    std::lock_guard<std::mutex> lk(mtx_);

    for (size_t i = 0; i < entries_.size(); ) {
        if (entries_[i].due <= now) {
            entries_[i].deleter(entries_[i].ptr);
            entries_[i] = entries_.back();
            entries_.pop_back();
            ++removed;
        } else {
            ++i;
        }
    }
    return removed;
}

void DeferredFree::flush() {
    std::vector<Entry> local;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        local.swap(entries_);
    }
    for (auto& e : local) e.deleter(e.ptr);
}

size_t DeferredFree::pending() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return entries_.size();
}

} // namespace mixg
