// MIX.G — сохранение/загрузка сессии (control-поток).
//
// Формат — JSON с полем "proto". По образцу PresetManager из livemixer:
//   * proto  — версия формата; при загрузке несовпадение = отказ, а не тихая порча;
//   * sampleRate/bufferSize — запоминаются, но при загрузке подчиняются железу;
//   * активные объекты пишутся только те, что реально слышны (без «мусорных»
//     слотов), но при загрузке индексы восстанавливаются на исходные места.
//
// Всё, что касается звука, сериализуется как человекочитаемые значения
// (дБ, панорама, мс), а не как внутренние линейные коэффициенты: файл должен
// читаться и правиться руками.
#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace mixg {

class Session;

class SessionStore {
public:
    explicit SessionStore(Session& session);

    // Записать сессию в файл. false — ошибка (текст в error).
    // layout — непрозрачный для движка документ раскладки UI; хранится рядом
    // с аудио-состоянием, чтобы «сессия» = звук + вид. nullptr — не трогать
    // уже лежащую в файле раскладку.
    bool save(const std::string& path, std::string& error,
              const nlohmann::json* layout = nullptr) const;

    // Прочитать и применить. Автобэкап текущей раскладки в <path>.bak.
    bool load(const std::string& path, std::string& error);

    // Прочитать только раскладку UI из файла сессии.
    bool readLayout(const std::string& path, nlohmann::json& out,
                    std::string& error) const;

    // Каталог сессий по умолчанию (~/.config/mixg или MIXG_SESSIONS).
    static std::string defaultDir();

    // Список имён файлов сессий в каталоге (без .json).
    static std::vector<std::string> list(const std::string& dir);

private:
    Session& session_;

    // Ожидающие применения CLAP-состояния (появляются с планом).
    struct PendingState {
        std::string kind;
        int entity = -1;
        int slot   = -1;
        std::string b64;
    };
    std::vector<PendingState> pendingStates_;
    void applyPendingPluginStates();
};

} // namespace mixg
