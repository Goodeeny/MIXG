#include "clap/Scanner.h"

#include <clap/clap.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <set>

#include <dlfcn.h>
#include <unistd.h>
#include <pwd.h>

namespace fs = std::filesystem;

namespace mixg::clap {
namespace {

// Загрузить библиотеку и прочитать дескрипторы плагинов.
// Библиотека выгружается до возврата — сканирование не держит DSO.
void scanLibrary(const std::string& path, std::vector<PluginInfo>& out) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) return;

    struct Guard {
        void* h;
        ~Guard() { if (h) dlclose(h); }
    } guard{ handle };

    auto entry = reinterpret_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
    if (!entry || !clap_version_is_compatible(entry->clap_version)) return;
    if (!entry->init(path.c_str())) return;

    struct Deinit {
        const clap_plugin_entry_t* e;
        ~Deinit() { if (e) e->deinit(); }
    } deinit{ entry };

    const void* raw = entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    auto factory = static_cast<const clap_plugin_factory_t*>(raw);
    if (!factory) return;

    const uint32_t count = factory->get_plugin_count(factory);
    for (uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* d = factory->get_plugin_descriptor(factory, i);
        if (!d) continue;
        PluginInfo info;
        info.path    = path;
        info.id      = d->id ? d->id : "";
        info.name    = d->name ? d->name : "";
        info.vendor  = d->vendor ? d->vendor : "";
        info.version = d->version ? d->version : "";
        if (!info.id.empty()) out.push_back(std::move(info));
    }
}

void appendEnvPaths(std::vector<std::string>& paths, const char* var) {
    const char* value = std::getenv(var);
    if (!value || !*value) return;
    std::string list(value);
    size_t start = 0;
    while (start <= list.size()) {
        const size_t end = list.find(':', start);
        const std::string part = list.substr(start, end == std::string::npos ? std::string::npos
                                                                             : end - start);
        if (!part.empty()) paths.push_back(part);
        if (end == std::string::npos) break;
        start = end + 1;
    }
}

} // namespace

std::vector<std::string> defaultSearchPaths() {
    std::vector<std::string> paths;
    appendEnvPaths(paths, "CLAP_PATH");

    if (const char* home = std::getenv("HOME"); home && *home) {
        paths.push_back(std::string(home) + "/.clap");
    }
    paths.push_back("/usr/lib/clap");
    paths.push_back("/usr/local/lib/clap");
    return paths;
}

std::vector<PluginInfo> scanPath(const std::string& path) {
    std::vector<PluginInfo> out;
    std::error_code ec;

    if (fs::is_regular_file(path, ec)) {
        if (path.size() > 5 && path.compare(path.size() - 5, 5, ".clap") == 0) {
            scanLibrary(path, out);
        }
        return out;
    }

    if (!fs::is_directory(path, ec)) return out;

    // Рекурсивный обход: CLAP разрешает вложенность каталогов.
    for (const auto& entry : fs::recursive_directory_iterator(path, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string file = entry.path().string();
        if (file.size() > 5 && file.compare(file.size() - 5, 5, ".clap") == 0) {
            scanLibrary(file, out);
        }
    }
    return out;
}

std::vector<PluginInfo> scanDefault() {
    std::vector<PluginInfo> all;
    std::set<std::string> seen;   // дедупликация по ID (плюс путь для уникальности)

    for (const std::string& dir : defaultSearchPaths()) {
        for (PluginInfo& info : scanPath(dir)) {
            const std::string key = info.id + "|" + info.path;
            if (seen.insert(key).second) all.push_back(std::move(info));
        }
    }
    return all;
}

} // namespace mixg::clap
