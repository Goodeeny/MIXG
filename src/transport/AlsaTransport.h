// MIX.G — ALSA-транспорт поверх готового AlsaEngine.
//
// Тонкая обёртка: AlsaEngine уже реализует весь RT-контракт (SCHED_FIFO,
// mlockall, mlock, mmap zero-copy, потеря/восстановление устройства,
// привязка к ядрам, статистика). Здесь — только адаптация интерфейса
// AlsaEngine::Callback/Config к AudioTransport.
#pragma once

#include "transport/AudioTransport.h"
#include "alsa/AlsaEngine.h"

#include <string>

namespace mixg {

class AlsaTransport : public AudioTransport {
public:
    struct Config {
        std::string pcmIn;
        std::string pcmOut;
        unsigned    rate    = 48000;
        unsigned    period  = 64;
        unsigned    periods = 3;
        int         inCh    = 2;
        int         outCh   = 2;
        bool        mlock   = true;
        bool        rtPrio  = true;
        int         rtNice  = 80;
        std::string rtCpus;
        std::string irqCpus;
        bool        direct  = true;
    };

    explicit AlsaTransport(const Config& c);
    ~AlsaTransport() override;

    bool open(std::string& err) override;
    void close() override;
    void start() override;
    void stop()  override;

    bool isRunning() const noexcept override;
    Stats stats() const noexcept override;
    const char* name() const noexcept override { return "alsa"; }

private:
    Config     cfg_;
    AlsaEngine engine_;
};

} // namespace mixg
