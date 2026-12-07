// MIX.G — определение изолированных ядер (isolcpus=) из /proc/cmdline.
//
// Общий хелпер для main.cpp (автозапуск) и ApiEngine (старт через UI/API),
// чтобы RT-поток всегда прибивался к изолированным ядрам — иначе он делит
// ядро с IRQ и уходит в underrun (на XR18 это даёт «звук → тишина»).
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

namespace mixg {

// Вернуть список изолированных ядер как для --rt-cpus ("0,1"). Пусто — если
// isolcpus не задан. Диапазоны a-b разворачиваются.
inline std::string detectIsolatedCpus() {
    std::FILE* f = std::fopen("/proc/cmdline", "r");
    if (!f) return {};
    char buf[4096] = {0};
    std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    std::string line(buf);
    const std::string key = "isolcpus=";
    std::size_t p = line.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    std::size_t e = line.find(' ', p);
    std::string spec = line.substr(p, e == std::string::npos ? e : e - p);
    // "0,1" или "0-3" или "0-1,3" → "0,1,..."
    std::string out;
    std::size_t i = 0;
    while (i < spec.size()) {
        std::size_t j = spec.find(',', i);
        if (j == std::string::npos) j = spec.size();
        std::string tok = spec.substr(i, j - i);
        i = j + 1;
        if (tok.empty()) continue;
        std::size_t dash = tok.find('-');
        auto append = [&](int c) {
            if (!out.empty()) out += ',';
            out += std::to_string(c);
        };
        if (dash == std::string::npos) {
            append(std::atoi(tok.c_str()));
        } else {
            int a = std::atoi(tok.substr(0, dash).c_str());
            int b = std::atoi(tok.substr(dash + 1).c_str());
            for (int c = a; c <= b; ++c) append(c);
        }
    }
    return out;
}

} // namespace mixg
