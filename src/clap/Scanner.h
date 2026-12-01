// MIX.G — обнаружение CLAP-плагинов (control-поток).
//
// CLAP-плагин — это разделяемая библиотека (.so) с точкой входа `clap_entry`.
// Пути поиска по стандарту CLAP:
//   $CLAP_PATH (через двоеточие), ~/.clap, /usr/lib/clap, /usr/local/lib/clap
// плюс явные пути из конфигурации.
//
// Сканирование НЕ загружает библиотеку в RT-поток и не оставляет её
// загруженной: после чтения метаданных библиотека выгружается.
#pragma once

#include <string>
#include <vector>

namespace mixg::clap {

struct PluginInfo {
    std::string path;        // путь к .clap
    std::string id;          // универсальный ID
    std::string name;
    std::string vendor;
    std::string version;
};

// Стандартные каталоги поиска плагинов.
std::vector<std::string> defaultSearchPaths();

// Прочитать метаданные всех плагинов в файле .clap или каталоге (рекурсивно).
// Ошибки не фатальны: неподходящие файлы пропускаются.
std::vector<PluginInfo> scanPath(const std::string& path);

// Сканировать все стандартные пути (с дедупликацией по ID).
std::vector<PluginInfo> scanDefault();

} // namespace mixg::clap
