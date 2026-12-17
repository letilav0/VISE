#pragma once
#include <windows.h>
#include <string>
#include <cstdio>
namespace vise_menu::art {
inline std::wstring env(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n || n > 32768) return {};
    std::wstring s(n, 0);
    const DWORD len = GetEnvironmentVariableW(name, s.data(), n);
    if (len >= n) return {};
    s.resize(len);
    return s;
}

// Vodka keeps the game in a separate directory. Read just the gameDir
// string from its local launcher settings. Never modify launcher settings.
inline std::wstring vodkaFolder() {
    const auto app = env(L"APPDATA");
    if (app.empty()) return {};
    FILE* f = nullptr;
    _wfopen_s(&f, (app + L"\\app.skuza.vodka\\launcher-config.json").c_str(), L"rb");
    if (!f) return {};
    std::string s(65536, 0);
    const size_t read = fread(s.data(), 1, s.size(), f);
    s.resize(read);
    fclose(f);
    auto pos = s.find("\"gameDir\"");
    if (pos == s.npos || (pos = s.find(':', pos + 9)) == s.npos) return {};
    pos = s.find_first_not_of(" \t\r\n",pos + 1);
    if (pos == s.npos || s[pos] != '"') return {};
    std::string path;
    for (++pos; pos < s.size() && s[pos] != '"'; ++pos) {
        if (s[pos] == '\\' && (++pos == s.size() || (s[pos] != '\\' && s[pos] != '/'))) return {};
        path += s[pos];
    }
    if (pos == s.size() || path.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), int(path.size()), nullptr, 0);
    if (!n) return {};
    std::wstring dir(n, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), int(path.size()), dir.data(), n);
    return dir;
}

inline std::wstring under(std::wstring dir) {
    for (int i = 0; i < 5 && !dir.empty(); ++i) {
        auto p = dir + L"\\data\\ttdb\\ui\\ttdb_ui.ttpf";
        DWORD attr = GetFileAttributesW(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) return p;
        auto at = dir.find_last_of(L"/\\");
        if (at == std::wstring::npos) break;
        dir.resize(at);
    }
    return {};
}

inline std::wstring storePath(const std::wstring& mods) {
    const auto overrideDir = env(L"VISE_GAME_DIR");
    if (!overrideDir.empty()) return under(overrideDir);
    if (auto p = under(mods); !p.empty()) return p;
    wchar_t buf[4096] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, 4096);
    if (n && n < 4096) {
        const std::wstring exe(buf, n);
        if (auto p = under(exe.substr(0, exe.find_last_of(L"/\\"))); !p.empty()) return p;
        if (exe.size() >= 9 && !_wcsicmp(exe.c_str() + exe.size() - 9, L"vodka.exe")) {
            if (auto p = under(vodkaFolder()); !p.empty()) return p;
        }
    }
    n = GetCurrentDirectoryW(4096, buf);
    return n && n < 4096 ? under(buf) : std::wstring{};
}

} // namespace vise_menu::art
