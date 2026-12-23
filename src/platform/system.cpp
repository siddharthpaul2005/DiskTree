#include "disktree/platform/system.hpp"

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <knownfolders.h>
#else
#include <cstdlib>
#endif

#include <algorithm>
#include <cctype>
#include <set>

namespace disktree::platform {

#ifdef _WIN32

namespace {

std::string narrow(const wchar_t* w, int len = -1) {
    if (!w || (len < 0 && !*w) || len == 0) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, len, out.data(), n, nullptr, nullptr);
    if (len < 0 && !out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

std::string known_folder(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::string out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) out = narrow(p);
    CoTaskMemFree(p);
    return out;
}

std::string reg_string(HKEY key, const wchar_t* name) {
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) return {};
    if ((type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) return {};
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, nullptr, reinterpret_cast<LPBYTE>(buf.data()),
                         &bytes) != ERROR_SUCCESS)
        return {};
    buf.resize(wcsnlen(buf.c_str(), buf.size()));
    if (type == REG_EXPAND_SZ) {
        wchar_t out[MAX_PATH * 2] = {};
        if (ExpandEnvironmentStringsW(buf.c_str(), out, DWORD(std::size(out)))) buf = out;
    }
    return narrow(buf.c_str());
}

std::string trim_path(std::string s) {
    // Installers write all sorts: quotes, trailing slashes, ",0" icon indexes
    while (!s.empty() && (s.front() == '"' || s.front() == ' ')) s.erase(s.begin());
    while (!s.empty() && (s.back() == '"' || s.back() == ' ' || s.back() == '\\' || s.back() == '/'))
        s.pop_back();
    return s;
}

// The folder of a DisplayIcon value such as "C:\Program Files\Foo\foo.exe",0
std::string folder_of_icon(std::string icon) {
    auto comma = icon.rfind(',');
    if (comma != std::string::npos && icon.find(".exe", 0) != std::string::npos &&
        comma > icon.rfind(".exe"))
        icon.resize(comma);
    icon = trim_path(icon);
    auto slash = icon.find_last_of("\\/");
    if (slash == std::string::npos) return {};
    std::string dir = icon.substr(0, slash);
    std::string low = dir;
    for (auto& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    // Uninstallers often live in shared system folders, which say nothing about the app
    if (low.find("\\windows\\") != std::string::npos || low.ends_with("\\windows") ||
        low.find("\\installer") != std::string::npos ||
        low.find("\\package cache") != std::string::npos)
        return {};
    return dir;
}

void read_uninstall_key(HKEY hive, REGSAM view, std::vector<InstalledApp>& out) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(hive, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
                      KEY_READ | view, &root) != ERROR_SUCCESS)
        return;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = DWORD(std::size(name));
        LONG rc = RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        HKEY sub = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | view, &sub) != ERROR_SUCCESS) continue;
        InstalledApp app;
        app.name      = reg_string(sub, L"DisplayName");
        app.publisher = reg_string(sub, L"Publisher");
        app.location  = trim_path(reg_string(sub, L"InstallLocation"));
        if (app.location.empty()) app.location = folder_of_icon(reg_string(sub, L"DisplayIcon"));
        RegCloseKey(sub);
        if (!app.name.empty()) out.push_back(std::move(app));
    }
    RegCloseKey(root);
}

} // namespace

std::vector<InstalledApp> installed_apps() {
    std::vector<InstalledApp> all;
    read_uninstall_key(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, all);
    read_uninstall_key(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, all);
    read_uninstall_key(HKEY_CURRENT_USER, 0, all);

    // The same program is often listed in both views; keep the entry that knows its folder
    std::sort(all.begin(), all.end(), [](const InstalledApp& a, const InstalledApp& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.location.size() > b.location.size();
    });
    std::vector<InstalledApp> out;
    std::set<std::pair<std::string, std::string>> seen;
    for (auto& a : all)
        if (seen.insert({a.name, a.location}).second) out.push_back(std::move(a));
    return out;
}

KnownDirs known_dirs() {
    KnownDirs k;
    k.windows           = known_folder(FOLDERID_Windows);
    k.program_files     = known_folder(FOLDERID_ProgramFiles);
    k.program_files_x86 = known_folder(FOLDERID_ProgramFilesX86);
    k.program_data      = known_folder(FOLDERID_ProgramData);
    k.profile           = known_folder(FOLDERID_Profile);
    k.appdata           = known_folder(FOLDERID_RoamingAppData);
    k.local_appdata     = known_folder(FOLDERID_LocalAppData);
    k.desktop           = known_folder(FOLDERID_Desktop);
    k.documents         = known_folder(FOLDERID_Documents);
    k.downloads         = known_folder(FOLDERID_Downloads);
    k.pictures          = known_folder(FOLDERID_Pictures);
    k.videos            = known_folder(FOLDERID_Videos);
    k.music             = known_folder(FOLDERID_Music);

    wchar_t tmp[MAX_PATH + 1] = {};
    if (GetTempPathW(MAX_PATH, tmp)) {
        // %TEMP% is often the 8.3 form (C:\Users\PAULS~1\...), which no listing shows
        wchar_t full[MAX_PATH * 2] = {};
        DWORD n = GetLongPathNameW(tmp, full, DWORD(std::size(full)));
        k.temp = trim_path(narrow(n ? full : tmp));
    }
    return k;
}

std::string current_user_sid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    std::string out;
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> buf(bytes);
    if (bytes && GetTokenInformation(token, TokenUser, buf.data(), bytes, &bytes)) {
        auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR s = nullptr;
        if (ConvertSidToStringSidW(user->User.Sid, &s)) {
            out = narrow(s);
            LocalFree(s);
        }
    }
    CloseHandle(token);
    return out;
}

#else

std::vector<InstalledApp> installed_apps() { return {}; }

KnownDirs known_dirs() {
    KnownDirs k;
    if (const char* h = std::getenv("HOME")) {
        k.profile   = h;
        k.desktop   = k.profile + "/Desktop";
        k.documents = k.profile + "/Documents";
        k.downloads = k.profile + "/Downloads";
        k.pictures  = k.profile + "/Pictures";
        k.videos    = k.profile + "/Videos";
        k.music     = k.profile + "/Music";
    }
    k.temp = "/tmp";
    return k;
}

std::string current_user_sid() { return {}; }

#endif

} // namespace disktree::platform
