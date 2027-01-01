#include "disktree/intel/classifier.hpp"
#include "disktree/intel/impact.hpp"
#include "disktree/core/scanner.hpp"
#include "disktree/core/snapshot.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <unordered_set>

namespace disktree::intel {

// ── Names ────────────────────────────────────────────────────────

const char* category_id(Category c) {
    static const char* ids[] = {"video", "image", "audio", "doc", "archive", "code",
                                "app", "game", "system", "other"};
    return ids[size_t(c)];
}
const char* category_label(Category c) {
    static const char* labels[] = {"Videos", "Photos", "Music & audio", "Documents",
                                   "Archives & disk images", "Code & data", "Apps",
                                   "Games", "System", "Other"};
    return labels[size_t(c)];
}
const char* role_id(Role r) {
    static const char* ids[] = {"user", "app", "regenerable", "cache", "leftover",
                                "system", "trash", "unknown"};
    return ids[size_t(r)];
}
const char* role_label(Role r) {
    static const char* labels[] = {"Your files", "Installed apps", "Rebuildable",
                                   "Cache & temporary", "Leftovers", "Windows & system",
                                   "Recycle Bin", "Not classified"};
    return labels[size_t(r)];
}
const char* risk_id(Risk r) {
    static const char* ids[] = {"safe", "review", "careful"};
    return ids[size_t(r)];
}
const char* fix_id(Fix f) {
    static const char* ids[] = {"none", "recycle", "settings", "empty-bin", "uninstall", "info"};
    return ids[size_t(f)];
}

std::string fold_key(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c)))
            out += char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

Category category_of_ext(std::string_view ext) {
    static const auto table = [] {
        std::unordered_map<std::string, Category> m;
        auto add = [&](Category c, std::string_view list) {
            size_t i = 0;
            while (i < list.size()) {
                size_t j = list.find(' ', i);
                if (j == std::string_view::npos) j = list.size();
                m.emplace(std::string(list.substr(i, j - i)), c);
                i = j + 1;
            }
        };
        add(Category::Video, "mp4 mkv avi mov wmv webm m4v flv mpg mpeg ts m2ts 3gp mts vob");
        add(Category::Image, "jpg jpeg png gif bmp webp heic heif tif tiff raw cr2 cr3 nef arw dng "
                             "svg ico psd xcf kra avif");
        add(Category::Audio, "mp3 flac wav aac ogg m4a wma opus aiff mid midi alac");
        add(Category::Document, "pdf doc docx xls xlsx ppt pptx odt ods odp txt rtf md csv epub "
                                "one pages key numbers mobi");
        add(Category::Archive, "zip rar 7z tar gz tgz bz2 xz zst iso img vhd vhdx vmdk wim esd "
                               "cab dmg qcow2 vdi");
        add(Category::Code, "js mjs cjs ts tsx jsx py ipynb java kt c cc cpp h hpp cs go rs rb php "
                            "json xml yml yaml toml sql db sqlite sqlite3 log html htm css scss "
                            "sh ps1 bat lua swift dart r m pyc class jar wasm map");
        add(Category::App, "exe dll msi sys lib a so pdb obj msix appx msixbundle appxbundle "
                           "node ocx mui drv efi");
        add(Category::Game, "pak vpk bsa ba2 upk uasset umap forge bundle assets ucas utoc "
                            "gcf rpf big wad esm esp");
        return m;
    }();
    std::string key;
    key.reserve(ext.size());
    for (char c : ext)
        if (c != '.') key += char(std::tolower(static_cast<unsigned char>(c)));
    auto it = table.find(key);
    return it == table.end() ? Category::Other : it->second;
}

// ── Rule table ───────────────────────────────────────────────────

enum class BaseId : uint8_t {
    Windows, ProgramFiles, ProgramData, Profile, AppData, LocalAppData, Temp,
    Desktop, Documents, Downloads, Pictures, Videos, Music, DriveRoot,
};

struct Classifier::KnownRule {
    BaseId      base;
    const char* pattern;     // '\'-separated, lower case; '*' matches within a segment
    Role        role;
    Category    category;
    bool        force_category;
    Risk        risk;
    Fix         fix;
    uint8_t     confidence;
    const char* id;
    const char* owner;       // nullptr: take the owner from segment `owner_seg`
    int         owner_seg;
    const char* reason;
};

namespace {

using R  = Role;
using C  = Category;
using Rk = Risk;
using F  = Fix;
using KR = Classifier::KnownRule;

#define BROWSER(base, prefix, owner)                                                          \
    KR{base, prefix "\\cache", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 95,             \
       "browser-cache", owner,  -1, "Web page cache. The browser downloads pages again as needed. Close the browser first."}, \
    KR{base, prefix "\\code cache", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 95,        \
       "browser-cache", owner,  -1, "Compiled script cache. The browser rebuilds it as needed. Close the browser first."}, \
    KR{base, prefix "\\gpucache", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 95,          \
       "browser-cache", owner,  -1, "Graphics cache. The browser rebuilds it as needed."},  \
    KR{base, prefix "\\service worker\\cachestorage", R::Cache, C::Other, true, Rk::Review,    \
       F::Recycle, 85, "browser-cache", owner, -1,                                              \
       "Offline copies saved by websites. Sites that work offline download them again."}

#define ELECTRON(prefix, owner)                                                                \
    KR{BaseId::AppData, prefix "\\cache", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 90,   \
       "app-cache", owner, -1, "This app's web cache. It downloads what it needs again. Close the app first."}, \
    KR{BaseId::AppData, prefix "\\code cache", R::Cache, C::Other, true, Rk::Safe, F::Recycle,  \
       90, "app-cache", owner, -1, "This app's compiled script cache. It is rebuilt automatically."}, \
    KR{BaseId::AppData, prefix "\\gpucache", R::Cache, C::Other, true, Rk::Safe, F::Recycle,    \
       90, "app-cache", owner, -1, "This app's graphics cache. It is rebuilt automatically."}

#define SHADER(base, pattern, owner)                                                           \
    KR{base, pattern, R::Cache, C::Other, true, Rk::Safe, F::Recycle, 90, "shader-cache",       \
       owner, -1, "Shader cache. Games rebuild it, which can make their next launch slower."}

#define PKG(base, pattern, owner, reason)                                                      \
    KR{base, pattern, R::Regenerable, C::Code, true, Rk::Review, F::Recycle, 90,                \
       "package-cache", owner, -1, reason}

const KR kRules[] = {
    // ── Windows ──
    {BaseId::Windows, "", R::System, C::System, true, Rk::Careful, F::Info, 99, "windows",
     "Windows", -1, "Windows itself. Never delete files from here by hand."},
    {BaseId::Windows, "softwaredistribution\\download", R::Cache, C::System, true, Rk::Safe,
     F::Settings, 90, "windows-update-cache", "Windows Update", -1,
     "Update files Windows has already installed. Remove them in Storage settings: "
     "Temporary files, then Windows Update Cleanup."},
    {BaseId::Windows, "temp", R::Cache, C::System, true, Rk::Safe, F::Settings, 90,
     "windows-temp", "Windows", -1,
     "Windows' own temporary files. Remove them in Storage settings: Temporary files."},
    {BaseId::Windows, "minidump", R::Cache, C::System, true, Rk::Safe, F::Settings, 85,
     "crash-dumps", "Windows", -1, "Small memory dumps from past crashes, only useful for debugging them."},
    {BaseId::Windows, "winsxs", R::System, C::System, true, Rk::Careful, F::Info, 99,
     "component-store", "Windows", -1,
     "The Windows component store. Much of its size is shared with the rest of Windows through "
     "hard links. Clean it with Disk Cleanup, never by hand."},
    {BaseId::Windows, "installer", R::System, C::System, true, Rk::Careful, F::Info, 95,
     "installer-store", "Windows Installer", -1,
     "Repair and uninstall data for installed programs. Deleting it breaks uninstalling."},

    // ── Temp ──
    {BaseId::Temp, "", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 95, "user-temp",
     "Windows", -1,
     "Temporary files apps leave behind. Files still in use are skipped automatically."},

    // ── Local app data ──
    {BaseId::LocalAppData, "temp", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 95,
     "user-temp", "Windows", -1,
     "Temporary files apps leave behind. Files still in use are skipped automatically."},
    {BaseId::LocalAppData, "crashdumps", R::Cache, C::Other, true, Rk::Safe, F::Recycle, 90,
     "crash-dumps", "Windows", -1, "Memory dumps saved when apps crashed, only useful for debugging those crashes."},
    {BaseId::LocalAppData, "microsoft\\windows\\wer", R::Cache, C::Other, true, Rk::Safe,
     F::Recycle, 90, "error-reports", "Windows Error Reporting", -1,
     "Error reports Windows has collected. They are not needed once sent."},
    {BaseId::LocalAppData, "microsoft\\windows\\inetcache", R::Cache, C::Other, true, Rk::Safe,
     F::Recycle, 85, "inet-cache", "Windows", -1, "Web cache used by Windows and older apps."},
    {BaseId::LocalAppData, "microsoft\\windows\\explorer", R::Cache, C::Other, true, Rk::Review,
     F::Recycle, 70, "thumbnail-cache", "File Explorer", -1,
     "Thumbnail cache. Explorer rebuilds thumbnails as you browse, so folders open slower at first."},
    SHADER(BaseId::LocalAppData, "d3dscache", "DirectX"),
    SHADER(BaseId::LocalAppData, "nvidia\\dxcache", "NVIDIA"),
    SHADER(BaseId::LocalAppData, "nvidia\\glcache", "NVIDIA"),
    SHADER(BaseId::LocalAppData, "amd\\dxcache", "AMD"),
    SHADER(BaseId::LocalAppData, "amd\\glcache", "AMD"),
    BROWSER(BaseId::LocalAppData, "google\\chrome\\user data\\*", "Google Chrome"),
    BROWSER(BaseId::LocalAppData, "microsoft\\edge\\user data\\*", "Microsoft Edge"),
    BROWSER(BaseId::LocalAppData, "bravesoftware\\brave-browser\\user data\\*", "Brave"),
    BROWSER(BaseId::LocalAppData, "vivaldi\\user data\\*", "Vivaldi"),
    {BaseId::LocalAppData, "mozilla\\firefox\\profiles\\*\\cache2", R::Cache, C::Other, true,
     Rk::Safe, F::Recycle, 95, "browser-cache", "Firefox", -1,
     "Web page cache. Firefox downloads pages again as needed. Close Firefox first."},
    {BaseId::LocalAppData, "spotify\\data", R::Cache, C::Audio, true, Rk::Review, F::Recycle, 85,
     "app-cache", "Spotify", -1,
     "Spotify's song cache. Songs you saved for offline listening download again."},
    {BaseId::LocalAppData, "microsoft\\vscode-cpptools\\ipch", R::Cache, C::Code, true, Rk::Safe,
     F::Recycle, 90, "app-cache", "VS Code C/C++", -1, "IntelliSense cache. It is rebuilt as you open projects."},
    {BaseId::LocalAppData, "jetbrains\\*\\caches", R::Cache, C::Code, true, Rk::Safe, F::Recycle,
     85, "app-cache", "JetBrains IDE", -1, "IDE index cache. It is rebuilt when you open projects."},
    {BaseId::LocalAppData, "packages\\*\\localcache", R::Cache, C::Other, true, Rk::Review,
     F::Recycle, 60, "app-cache", "Microsoft Store app", -1, "Cache of a Microsoft Store app."},
    PKG(BaseId::LocalAppData, "npm-cache", "npm", "npm's download cache. npm downloads packages again when needed."),
    PKG(BaseId::LocalAppData, "pip\\cache", "pip", "pip's download cache. pip downloads packages again when needed."),
    PKG(BaseId::LocalAppData, "yarn\\cache", "Yarn", "Yarn's package cache. Yarn downloads packages again when needed."),
    PKG(BaseId::LocalAppData, "pnpm\\store", "pnpm", "pnpm's package store. Projects using pnpm need `pnpm install` again."),
    PKG(BaseId::LocalAppData, "nuget\\v3-cache", "NuGet", "NuGet's HTTP cache. It is downloaded again when needed."),
    PKG(BaseId::LocalAppData, "go-build", "Go", "Go's build cache. `go build` recreates it."),
    PKG(BaseId::LocalAppData, "ms-playwright", "Playwright",
        "Browsers downloaded for Playwright tests. `npx playwright install` downloads them again."),
    {BaseId::LocalAppData, "programs\\*", R::App, C::App, true, Rk::Careful, F::Uninstall, 75,
     "user-app", nullptr, 1, "A program installed for your account only. Remove it in Installed apps."},
    {BaseId::LocalAppData, "docker\\wsl", R::App, C::App, true, Rk::Careful, F::Info, 90,
     "docker-disk", "Docker Desktop", -1,
     "Docker Desktop's virtual disk. Free space inside it with `docker system prune`, never by "
     "deleting the file."},
    {BaseId::LocalAppData, "wsl\\*", R::App, C::App, true, Rk::Careful, F::Info, 85,
     "wsl-disk", "WSL", -1,
     "The virtual disk of a Linux distribution in WSL. Deleting it deletes everything inside Linux; "
     "remove distributions with `wsl --unregister`."},
    {BaseId::LocalAppData, "packages\\canonicalgroup*\\localstate", R::App, C::App, true,
     Rk::Careful, F::Info, 90, "wsl-disk", "WSL (Ubuntu)", -1,
     "The virtual disk of a Linux distribution in WSL. Deleting it deletes everything inside Linux."},

    // ── Roaming app data ──
    ELECTRON("code", "Visual Studio Code"),
    {BaseId::AppData, "code\\cacheddata", R::Cache, C::Code, true, Rk::Safe, F::Recycle, 90,
     "app-cache", "Visual Studio Code", -1, "Cached data from older VS Code versions."},
    {BaseId::AppData, "code\\cachedextensionvsixs", R::Cache, C::Code, true, Rk::Safe,
     F::Recycle, 90, "app-cache", "Visual Studio Code", -1, "Downloaded extension installers VS Code has already installed."},
    ELECTRON("discord", "Discord"),
    ELECTRON("slack", "Slack"),
    ELECTRON("microsoft\\teams", "Microsoft Teams (classic)"),
    PKG(BaseId::AppData, "npm-cache", "npm", "npm's download cache. npm downloads packages again when needed."),

    // ── User profile ──
    {BaseId::Profile, ".cache", R::Cache, C::Other, true, Rk::Review, F::Recycle, 70,
     "tool-cache", "Developer tools", -1,
     "Cache used by command-line tools such as pip and Hugging Face. Large models in it download again."},
    PKG(BaseId::Profile, ".npm\\_cacache", "npm", "npm's download cache. npm downloads packages again when needed."),
    PKG(BaseId::Profile, ".gradle\\caches", "Gradle", "Gradle's dependency cache. Builds download dependencies again."),
    PKG(BaseId::Profile, ".m2\\repository", "Maven", "Maven's local repository. Builds download dependencies again."),
    PKG(BaseId::Profile, ".cargo\\registry", "Cargo", "Cargo's crate cache. `cargo build` downloads crates again."),
    PKG(BaseId::Profile, ".nuget\\packages", "NuGet", "NuGet's package folder. `dotnet restore` downloads packages again."),
    PKG(BaseId::Profile, "scoop\\cache", "Scoop", "Installers Scoop has downloaded. Installed apps don't need them."),
    PKG(BaseId::Profile, "anaconda3\\pkgs", "Conda", "Conda's package cache. `conda clean --all` removes it the same way."),
    PKG(BaseId::Profile, "miniconda3\\pkgs", "Conda", "Conda's package cache. `conda clean --all` removes it the same way."),
    {BaseId::Profile, ".vscode\\extensions", R::App, C::App, true, Rk::Careful, F::Info, 90,
     "editor-extensions", "Visual Studio Code", -1, "Installed VS Code extensions. Remove them from VS Code's Extensions view."},
    {BaseId::Profile, ".vscode-insiders\\extensions", R::App, C::App, true, Rk::Careful, F::Info, 90,
     "editor-extensions", "VS Code Insiders", -1, "Installed VS Code extensions. Remove them from the Extensions view."},
    {BaseId::Profile, ".cursor\\extensions", R::App, C::App, true, Rk::Careful, F::Info, 90,
     "editor-extensions", "Cursor", -1, "Installed editor extensions. Remove them from the Extensions view."},
    {BaseId::Profile, ".android\\avd", R::App, C::App, true, Rk::Careful, F::Info, 85,
     "android-emulator", "Android emulator", -1,
     "Android emulator disks. Delete emulators you don't use from Android Studio's Device Manager."},

    // ── Your folders ──
    {BaseId::Desktop, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90, "user-folder",
     "You", -1, "Your Desktop."},
    {BaseId::Documents, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90,
     "user-folder", "You", -1, "Your Documents folder."},
    {BaseId::Downloads, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90,
     "downloads", "You", -1, "Your Downloads folder."},
    {BaseId::Pictures, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90,
     "user-folder", "You", -1, "Your Pictures folder."},
    {BaseId::Videos, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90,
     "user-folder", "You", -1, "Your Videos folder."},
    {BaseId::Music, "", R::UserData, C::Other, false, Rk::Careful, F::None, 90,
     "user-folder", "You", -1, "Your Music folder."},

    // ── Program Files ──
    {BaseId::ProgramFiles, "", R::App, C::App, true, Rk::Careful, F::Uninstall, 90,
     "program-files", "Installed programs", -1, "Where programs are installed."},
    {BaseId::ProgramFiles, "*", R::App, C::App, true, Rk::Careful, F::Uninstall, 80,
     "program-files-app", nullptr, 0, "An installed program. Remove it in Installed apps."},
    {BaseId::ProgramFiles, "windowsapps", R::App, C::App, true, Rk::Careful, F::Uninstall, 95,
     "store-apps", "Microsoft Store apps", -1, "Apps from the Microsoft Store. Remove them in Installed apps."},
    {BaseId::ProgramFiles, "steam\\steamapps\\common", R::App, C::Game, true, Rk::Careful,
     F::Uninstall, 95, "steam-games", "Steam", -1, "Steam games. Uninstall games from your Steam library."},
    SHADER(BaseId::ProgramFiles, "steam\\steamapps\\shadercache", "Steam"),
    {BaseId::ProgramFiles, "epic games\\*", R::App, C::Game, true, Rk::Careful, F::Uninstall, 90,
     "epic-games", nullptr, 1, "A game from the Epic Games launcher. Uninstall it from the launcher."},

    // ── ProgramData ──
    {BaseId::ProgramData, "microsoft\\windows\\wer", R::Cache, C::Other, true, Rk::Safe,
     F::Settings, 90, "error-reports", "Windows Error Reporting", -1,
     "Error reports for all users. Remove them in Storage settings: Temporary files."},
    {BaseId::ProgramData, "package cache", R::App, C::App, true, Rk::Careful, F::Info, 90,
     "installer-cache", "Installers", -1,
     "Installer cache used to repair and uninstall programs such as Visual Studio. Deleting it "
     "can break uninstalling."},
    {BaseId::ProgramData, "nvidia corporation\\downloader", R::Cache, C::App, true, Rk::Safe,
     F::Recycle, 85, "driver-downloads", "NVIDIA", -1, "Driver installers NVIDIA has already used."},
    {BaseId::ProgramData, "nvidia corporation\\nvidia app\\updateframework\\ota-artifacts", R::Cache,
     C::App, true, Rk::Review, F::Recycle, 80, "driver-downloads", "NVIDIA app", -1,
     "Driver installers the NVIDIA app downloaded. It downloads them again if it needs them."},
    {BaseId::ProgramData, "docker", R::App, C::App, true, Rk::Careful, F::Info, 85,
     "docker-data", "Docker", -1, "Docker's data. Free space with `docker system prune`."},

    // ── Drive roots ──
    {BaseId::DriveRoot, "$recycle.bin", R::Trash, C::Other, true, Rk::Review, F::EmptyBin, 99,
     "recycle-bin", "Recycle Bin", -1,
     "Files you deleted. Emptying the Recycle Bin removes them for good."},
    {BaseId::DriveRoot, "system volume information", R::System, C::System, true, Rk::Careful,
     F::Settings, 95, "restore-points", "System Restore", -1,
     "Restore points and shadow copies. Limit their space in System Protection settings."},
    {BaseId::DriveRoot, "windows.old", R::Leftover, C::System, true, Rk::Review, F::Settings, 95,
     "windows-old", "Windows", -1,
     "Your previous Windows installation, kept so you can go back after an upgrade. Remove it in "
     "Storage settings: Temporary files, then Previous Windows installation(s)."},
    {BaseId::DriveRoot, "$windows.~bt", R::Leftover, C::System, true, Rk::Review, F::Settings, 90,
     "windows-upgrade-files", "Windows", -1,
     "Files left from a Windows upgrade. Remove them in Storage settings: Temporary files."},
    {BaseId::DriveRoot, "$windows.~ws", R::Leftover, C::System, true, Rk::Review, F::Settings, 90,
     "windows-upgrade-files", "Windows", -1,
     "Files left from a Windows upgrade. Remove them in Storage settings: Temporary files."},
    {BaseId::DriveRoot, "nvidia", R::Leftover, C::App, true, Rk::Review, F::Recycle, 75,
     "driver-extract", "NVIDIA", -1,
     "Unpacked NVIDIA driver installers. Not needed once the driver is installed."},
    {BaseId::DriveRoot, "amd", R::Leftover, C::App, true, Rk::Review, F::Recycle, 75,
     "driver-extract", "AMD", -1,
     "Unpacked AMD driver installers. Not needed once the driver is installed."},
    {BaseId::DriveRoot, "xboxgames", R::App, C::Game, true, Rk::Careful, F::Uninstall, 90,
     "xbox-games", "Xbox app", -1, "Games installed by the Xbox app. Uninstall them from the Xbox app."},
    {BaseId::DriveRoot, "msocache", R::App, C::App, true, Rk::Careful, F::Info, 85,
     "office-cache", "Microsoft Office", -1, "Office's local installation source, used for repairs."},
};

#undef BROWSER
#undef ELECTRON
#undef SHADER
#undef PKG

std::vector<std::string> split(std::string_view s) {
    std::vector<std::string> out;
    if (s.empty()) return out;
    size_t i = 0;
    while (true) {
        size_t j = s.find('\\', i);
        out.emplace_back(s.substr(i, j == std::string_view::npos ? std::string_view::npos : j - i));
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    return out;
}

bool is_drive_root(std::string_view p) {
    return p.size() == 3 && p[1] == ':' && p[2] == '\\';
}

// "c:\users\me" is inside "c:\users"; "c:\" contains everything on c:
bool under(std::string_view path, std::string_view base) {
    if (base.empty() || path.size() < base.size()) return false;
    if (path.compare(0, base.size(), base) != 0) return false;
    return path.size() == base.size() || base.back() == '\\' || path[base.size()] == '\\';
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const Label& unknown_label() {
    static const Label l{};
    return l;
}

bool has_file(const DirNode* d, std::string_view name) {
    if (!d) return false;
    for (const FileNode* f : d->child_files)
        if (f->name.size() == name.size() && lower(f->name) == name) return true;
    return false;
}

bool has_ext(const DirNode* d, std::initializer_list<std::string_view> exts) {
    if (!d) return false;
    for (const FileNode* f : d->child_files) {
        std::string e = lower(f->extension);
        for (auto x : exts) if (e == x) return true;
    }
    return false;
}

bool has_dir(const DirNode* d, std::string_view name) {
    if (!d) return false;
    for (const DirNode* c : d->child_dirs)
        if (lower(c->name) == name) return true;
    return false;
}

// Folders that are themselves generated, ignored when judging how recently
// a project was worked on
bool generated_name(std::string_view n) {
    static const std::unordered_set<std::string_view> names = {
        "node_modules", "target", "bin", "obj", "build", "dist", "out", ".next", ".nuxt",
        ".turbo", ".parcel-cache", ".angular", ".svelte-kit", "__pycache__", ".pytest_cache",
        ".mypy_cache", ".ruff_cache", ".gradle", ".venv", "venv", ".vs", ".git", "cmakefiles"};
    return names.contains(n);
}

int64_t project_mtime(const DirNode* project) {
    int64_t t = 0;
    for (const FileNode* f : project->child_files) t = std::max(t, f->modified);
    for (const DirNode* d : project->child_dirs)
        if (!generated_name(lower(d->name))) t = std::max(t, d->newest_mtime);
    return t;
}

Label make(Role role, Category cat, bool force, Risk risk, Fix fix, uint8_t conf,
           std::string rule, std::string owner, std::string reason) {
    Label l;
    l.role = role; l.category = cat; l.force_category = force; l.risk = risk; l.fix = fix;
    l.confidence = conf; l.rule = std::move(rule); l.owner = std::move(owner);
    l.reason = std::move(reason);
    return l;
}

// Names under AppData / ProgramData / Program Files that are never leftovers
bool never_leftover(const std::string& key) {
    static const std::unordered_set<std::string> keys = {
        "packages", "programs", "temp", "comms", "connecteddevicesplatform", "crashdumps",
        "d3dscache", "virtualstore", "publishers", "placeholdertilelogofolder", "history",
        "npm", "npmcache", "pip", "nuget", "yarn", "pnpm", "msplaywright", "gobuild", "nvidia",
        "nvidiacorporation", "amd", "intel", "commonfiles", "internetexplorer", "windowsapps",
        "modifiablewindowsapps", "referenceassemblies", "msbuild", "dotnet",
        "uninstallinformation", "desktop", "documents", "startmenu", "templates",
        "packagecache", "usoshared", "usoprivate", "softwaredistribution", "ssh", "regid",
        "applicationdata", "mozilla", "google", "adobe", "apple", "java", "oracle", "sun",
        "identities", "fonts", "default", "defaultuser", "public", "sysinternals", "ubuntu",
        "docker", "jetbrains", "github", "githubdesktop", "nodejs", "python", "git", "cmake",
        "llvm", "vcpkg", "rustup", "cargo", "spotify", "discord", "slack", "zoom", "steam",
        "epicgames", "riotgames", "battlenet", "chocolatey", "scoop", "winget", "cache",
        "logs", "updates", "tencent"};
    if (keys.contains(key)) return true;
    return key.starts_with("microsoft") || key.starts_with("windows") ||
           key.starts_with("regid");
}

} // namespace

// ── Environment ──────────────────────────────────────────────────

Environment Environment::detect() {
    return {platform::known_dirs(), platform::installed_apps(), path_dirs_from_env()};
}

// ── Classification lookups ───────────────────────────────────────

int Classification::region_at(const DirNode* d) const {
    auto it = index.find(d);
    return it == index.end() ? -1 : int(it->second);
}

const Label& Classification::label_of(const DirNode* d) const {
    for (const DirNode* p = d; p; p = p->parent) {
        auto it = index.find(p);
        if (it != index.end()) return regions[it->second].label;
    }
    return inherited_root;
}

const Label& Classification::label_of(const FileNode* f, const DirNode* parent) const {
    auto it = index.find(f);
    if (it != index.end()) return regions[it->second].label;
    return label_of(parent);
}

Category Classification::category_of(const FileNode* f, const DirNode* parent) const {
    const Label& l = label_of(f, parent);
    return l.force_category ? l.category : category_of_ext(f->extension);
}

// ── Classifier ───────────────────────────────────────────────────

Classifier::Classifier(Environment env) : _env(std::move(env)) {
    auto& k = _env.dirs;
    for (auto* s : {&k.windows, &k.program_files, &k.program_files_x86, &k.program_data,
                    &k.profile, &k.appdata, &k.local_appdata, &k.temp, &k.desktop,
                    &k.documents, &k.downloads, &k.pictures, &k.videos, &k.music})
        if (!s->empty()) *s = normalise_scan_path(*s);

    auto base_paths = [&](BaseId b) -> std::vector<std::string> {
        switch (b) {
            case BaseId::Windows:      return {k.windows};
            case BaseId::ProgramFiles: return {k.program_files, k.program_files_x86};
            case BaseId::ProgramData:  return {k.program_data};
            case BaseId::Profile:      return {k.profile};
            case BaseId::AppData:      return {k.appdata};
            case BaseId::LocalAppData: return {k.local_appdata};
            case BaseId::Temp:         return {k.temp};
            case BaseId::Desktop:      return {k.desktop};
            case BaseId::Documents:    return {k.documents};
            case BaseId::Downloads:    return {k.downloads};
            case BaseId::Pictures:     return {k.pictures};
            case BaseId::Videos:       return {k.videos};
            case BaseId::Music:        return {k.music};
            case BaseId::DriveRoot:    return {"*"};
        }
        return {};
    };
    for (const KR& r : kRules) {
        for (const auto& p : base_paths(r.base)) {
            if (p.empty()) continue;
            auto it = std::find_if(_bases.begin(), _bases.end(),
                                   [&](const Base& b) { return b.path == p; });
            if (it == _bases.end()) { _bases.push_back({p, {}}); it = _bases.end() - 1; }
            it->rules.push_back({&r, split(r.pattern)});
        }
    }
    // Most specific base first, so %TEMP% wins over the profile folder it sits in
    std::stable_sort(_bases.begin(), _bases.end(), [](const Base& a, const Base& b) {
        if (a.path == "*") return false;
        if (b.path == "*") return true;
        return a.path.size() > b.path.size();
    });

    for (auto* s : {&k.appdata, &k.local_appdata, &k.program_data})
        if (!s->empty()) _leftover_bases.push_back(*s);
    for (auto* s : {&k.program_files, &k.program_files_x86})
        if (!s->empty()) _program_files.push_back(*s);

    for (const auto& a : _env.apps) {
        App app;
        app.name     = a.name;
        app.key      = fold_key(a.name);
        app.pub_key  = fold_key(a.publisher);
        app.location = a.location.empty() ? "" : normalise_scan_path(a.location);
        auto slash   = app.location.find_last_of('\\');
        app.loc_key  = fold_key(slash == std::string::npos ? app.location
                                                           : app.location.substr(slash + 1));
        const std::string& l = app.location;
        app.game = l.find("\\steamapps\\") != std::string::npos ||
                   l.find("\\epic games\\") != std::string::npos ||
                   l.find("\\xboxgames\\") != std::string::npos ||
                   l.find("\\riot games\\") != std::string::npos ||
                   l.find("\\gog galaxy\\games\\") != std::string::npos ||
                   l.find("\\games\\") != std::string::npos;
        _apps.push_back(std::move(app));
    }
    for (size_t i = 0; i < _apps.size(); ++i) {
        const auto& l = _apps[i].location;
        // A program "installed" at a drive root or straight into a shared folder
        // says nothing about that folder
        if (l.size() <= 3 || is_drive_root(l)) continue;
        bool shared = false;
        for (auto* s : {&k.windows, &k.program_files, &k.program_files_x86, &k.program_data,
                        &k.profile, &k.appdata, &k.local_appdata})
            if (!s->empty() && l == *s) shared = true;
        if (!shared) _app_by_location.emplace(l, i);
    }
}

Label Classifier::match_path(const std::string& path) const {
    for (const Base& b : _bases) {
        std::string_view rest;
        if (b.path == "*") {
            if (path.size() < 4 || path[1] != ':' || path[2] != '\\') continue;
            rest = std::string_view(path).substr(3);
        } else {
            if (!under(path, b.path)) continue;
            rest = path.size() == b.path.size() ? std::string_view()
                                                : std::string_view(path).substr(b.path.size() + 1);
        }
        const size_t count = rest.empty() ? 0 : size_t(std::count(rest.begin(), rest.end(), '\\')) + 1;
        std::vector<std::string> segs;
        bool split_done = false;
        for (const auto& [r, pat] : b.rules) {
            if (pat.size() != count) continue;
            if (!split_done) { segs = split(rest); split_done = true; }
            bool ok = true;
            for (size_t i = 0; ok && i < pat.size(); ++i)
                ok = pat[i].find('*') == std::string::npos ? pat[i] == segs[i]
                                                           : Scanner::matches_pattern(pat[i], segs[i]);
            if (!ok) continue;
            std::string owner = r->owner ? r->owner
                                         : (r->owner_seg >= 0 && size_t(r->owner_seg) < segs.size()
                                                ? segs[size_t(r->owner_seg)] : "");
            return make(r->role, r->category, r->force_category, r->risk, r->fix, r->confidence,
                        r->id, owner, r->reason);
        }
    }
    return {};
}

std::optional<Label> Classifier::match_installed(const std::string& path) const {
    auto it = _app_by_location.find(path);
    if (it == _app_by_location.end()) return std::nullopt;
    const App& a = _apps[it->second];
    return make(Role::App, a.game ? Category::Game : Category::App, true, Risk::Careful,
                Fix::Uninstall, 95, "installed-app", a.name,
                "Installed program \"" + a.name + "\". Remove it in Installed apps"
                + (a.game ? " or the launcher you installed it with." : "."));
}

bool Classifier::owned_by_installed_app(const DirNode* d, const std::string& path) const {
    std::string dk = fold_key(d->name);
    if (dk.size() < 3 || never_leftover(dk)) return true;
    for (const App& a : _apps) {
        if (!a.key.empty() && (a.key.find(dk) != std::string::npos ||
                               (a.key.size() >= 4 && dk.find(a.key) != std::string::npos)))
            return true;
        if (a.pub_key.size() >= 4 && (a.pub_key.find(dk) != std::string::npos ||
                                      dk.find(a.pub_key) != std::string::npos))
            return true;
        if (!a.loc_key.empty() && a.loc_key == dk) return true;
        if (!a.location.empty() && under(a.location, path)) return true;
    }
    return false;
}

std::optional<Label> Classifier::match_signature(const DirNode* d, const std::string& path,
                                                 const Label& ctx) const {
    if (ctx.role != Role::Unknown && ctx.role != Role::UserData) return std::nullopt;
    // Project signatures mean nothing inside app data: a node_modules there
    // belongs to an installed tool, not to a project of yours
    const auto& k = _env.dirs;
    for (const std::string* base : {&k.appdata, &k.local_appdata, &k.program_data, &k.program_files,
                                    &k.program_files_x86, &k.windows})
        if (!base->empty() && under(path, *base)) return std::nullopt;
    if (!k.profile.empty() && under(path, k.profile) && path.size() > k.profile.size() + 1 &&
        path[k.profile.size() + 1] == '.')
        return std::nullopt;   // ~/.vscode, ~/.rustup, ...: tools' own folders
    const std::string n = lower(d->name);
    const DirNode* parent = d->parent;
    auto out = [&](Role role, Category cat, Risk risk, uint8_t conf, const char* rule,
                   const char* owner, std::string reason, bool project) {
        Label l = make(role, cat, true, risk, Fix::Recycle, conf, rule, owner, std::move(reason));
        l.project_output = project && parent;
        return std::optional<Label>(std::move(l));
    };

    if (n == "node_modules")
        return out(Role::Regenerable, Category::Code, Risk::Review, has_file(parent, "package.json") ? 95 : 75,
                   "node-modules", "npm",
                   "Packages installed for a JavaScript project. `npm install` puts them back.", true);
    if (n == "target" && has_file(parent, "cargo.toml"))
        return out(Role::Regenerable, Category::Code, Risk::Review, 95, "rust-target", "Cargo",
                   "Build output of a Rust project. `cargo build` recreates it.", true);
    if ((n == "bin" || n == "obj") && has_ext(parent, {".csproj", ".fsproj", ".vbproj"}))
        return out(Role::Regenerable, Category::Code, Risk::Review, 90, "dotnet-build", ".NET",
                   "Build output of a .NET project. Building the project recreates it.", true);
    if (n == "build" && (has_file(parent, "build.gradle") || has_file(parent, "build.gradle.kts")))
        return out(Role::Regenerable, Category::Code, Risk::Review, 90, "gradle-build", "Gradle",
                   "Build output of a Gradle project. Building the project recreates it.", true);
    if (n == ".gradle" && (has_file(parent, "build.gradle") || has_file(parent, "build.gradle.kts") ||
                           has_file(parent, "settings.gradle") || has_file(parent, "settings.gradle.kts")))
        return out(Role::Cache, Category::Code, Risk::Safe, 90, "gradle-cache", "Gradle",
                   "Gradle's per-project cache. It is rebuilt on the next build.", true);
    if (n == "__pycache__" || n == ".pytest_cache" || n == ".mypy_cache" || n == ".ruff_cache")
        return out(Role::Regenerable, Category::Code, Risk::Safe, 95, "python-cache", "Python",
                   "Python's compiled-file and tool cache. It is recreated automatically.", false);
    if (has_file(d, "pyvenv.cfg"))
        return out(Role::Regenerable, Category::Code, Risk::Review, 90, "python-venv", "Python",
                   "A Python virtual environment. Recreate it with `python -m venv` and reinstall "
                   "the project's packages.", true);
    if ((n == ".next" || n == ".nuxt" || n == ".turbo" || n == ".parcel-cache" ||
         n == ".angular" || n == ".svelte-kit") && has_file(parent, "package.json"))
        return out(Role::Regenerable, Category::Code, Risk::Safe, 90, "js-build-cache", "JavaScript tools",
                   "Build cache of a JavaScript project. The next build recreates it.", true);
    if ((n == "dist" || n == "build" || n == "out") && has_file(parent, "package.json"))
        return out(Role::Regenerable, Category::Code, Risk::Review, 70, "js-build", "JavaScript tools",
                   "Build output of a JavaScript project. Building the project recreates it.", true);
    if (has_file(d, "cmakecache.txt"))
        return out(Role::Regenerable, Category::Code, Risk::Review, 90, "cmake-build", "CMake",
                   "A CMake build folder. Configuring and building the project recreates it.",
                   parent != nullptr);
    if (n == ".vs" && has_ext(parent, {".sln", ".slnx"}))
        return out(Role::Cache, Category::Code, Risk::Safe, 85, "vs-cache", "Visual Studio",
                   "Visual Studio's per-solution cache. It is rebuilt when you open the solution.", true);
    if ((n == "buildtrees" || n == "packages") &&
        (has_file(parent, ".vcpkg-root") || has_file(parent, "vcpkg.exe")))
        return out(Role::Regenerable, Category::Code, n == "buildtrees" ? Risk::Safe : Risk::Review, 90,
                   "vcpkg-build", "vcpkg",
                   n == "buildtrees" ? "vcpkg's build folders, only needed while a library is being built."
                                     : "Libraries vcpkg has built. Installing them again rebuilds them.",
                   false);
    if (n == ".git")
        return std::optional<Label>(make(Role::UserData, Category::Code, true, Risk::Careful, Fix::None,
                                         95, "git-repo", "Git",
                                         "The version history of a Git repository."));
    if (parent && lower(parent->name) == "steamapps") {
        if (n == "common")
            return std::optional<Label>(make(Role::App, Category::Game, true, Risk::Careful, Fix::Uninstall,
                                             95, "steam-games", "Steam",
                                             "Steam games. Uninstall games from your Steam library."));
        if (n == "shadercache")
            return out(Role::Cache, Category::Game, Risk::Safe, 90, "shader-cache", "Steam",
                       "Shader cache for Steam games. Games rebuild it on their next launch.", false);
    }
    return std::nullopt;
}

std::optional<Label> Classifier::match_dir(const DirNode* d, const std::string& path,
                                           const Label& ctx) const {
    Label known = match_path(path);
    const bool pf_app = known.rule == "program-files-app";
    if (!known.rule.empty() && !pf_app) return known;
    if (auto installed = match_installed(path)) return installed;
    if (known.rule.empty())
        if (auto sig = match_signature(d, path, ctx)) return sig;

    // Ordinary folders in your user folder (projects, OneDrive, anything you
    // made) are yours. Dot-folders there belong to tools, so they stay unknown.
    if (known.rule.empty() && ctx.role == Role::Unknown && !_env.dirs.profile.empty() &&
        d->name.size() > 0 && d->name[0] != '.') {
        auto slash = path.find_last_of('\\');
        if (slash != std::string::npos && path.compare(0, slash, _env.dirs.profile) == 0 &&
            slash == _env.dirs.profile.size()) {
            std::string n = lower(d->name);
            if (n != "appdata" && n.rfind("ntuser", 0) != 0) {
                if (n.rfind("onedrive", 0) == 0)
                    return make(Role::UserData, Category::Other, false, Risk::Careful, Fix::None, 85,
                                "onedrive", "You",
                                "Your OneDrive folder. Files here sync with the cloud, so deleting "
                                "one here deletes it everywhere.");
                return make(Role::UserData, Category::Other, false, Risk::Careful, Fix::None, 60,
                            "profile-folder", "You", "A folder in your user folder.");
            }
        }
    }

    // A folder in AppData / ProgramData / Program Files that no installed app
    // claims and that hasn't changed in months
    auto keep = [&]() -> std::optional<Label> {
        return pf_app ? std::optional<Label>(known) : std::nullopt;
    };
    if (_apps.empty() || (!pf_app && ctx.role != Role::Unknown)) return keep();
    auto slash = path.find_last_of('\\');
    if (slash == std::string::npos) return keep();
    std::string parent = path.substr(0, slash);
    bool in_base = std::find(_leftover_bases.begin(), _leftover_bases.end(), parent) != _leftover_bases.end() ||
                   std::find(_program_files.begin(), _program_files.end(), parent) != _program_files.end();
    if (!in_base || owned_by_installed_app(d, path)) return keep();

    using namespace std::chrono;
    int64_t now = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    int64_t age_days = d->newest_mtime > 0 ? (now - d->newest_mtime) / 86400 : 9999;
    if (age_days < 180) return keep();

    std::string months = age_days >= 9999 ? "a long time" : std::to_string(age_days / 30) + " months";
    return make(Role::Leftover, Category::Other, false, Risk::Review, Fix::Recycle, 50, "leftover",
                std::string(d->name),
                "No installed program matches this folder and nothing in it has changed for " +
                months + ". It is probably left over from a program you removed.");
}

std::optional<Label> Classifier::match_file(const FileNode* f, const std::string& parent) const {
    if (!is_drive_root(parent)) return std::nullopt;
    std::string n = lower(f->name);
    if (n == "pagefile.sys" || n == "swapfile.sys")
        return make(Role::System, Category::System, true, Risk::Careful, Fix::Info, 99, "page-file",
                    "Windows",
                    "Virtual memory. Windows sizes it automatically; change it in Advanced system "
                    "settings, Performance, Virtual memory.");
    if (n == "hiberfil.sys")
        return make(Role::System, Category::System, true, Risk::Review, Fix::Info, 99,
                    "hibernation-file", "Windows",
                    "Holds memory for hibernation and Fast Startup. If you never hibernate, running "
                    "`powercfg /h off` as administrator removes it.");
    return std::nullopt;
}

Classification Classifier::run(const ScanResult& result) const {
    Classification c;
    const DirNode* root = result.root;
    if (!root) return c;

    // What the scan root is inside of: scanning C:\Windows\System32 still
    // counts as Windows
    std::string root_path = normalise_scan_path(root->path);
    bool real_root = root_path.size() >= 2 && root_path[1] == ':';
    if (real_root) {
        for (size_t i = 3; i < root_path.size(); ++i) {
            if (root_path[i] != '\\') continue;
            std::string anc = root_path.substr(0, i);
            Label l = match_path(anc);
            if (l.rule.empty()) {
                if (auto inst = match_installed(anc)) l = *inst;
            }
            if (!l.rule.empty() && l.rule != "program-files") c.inherited_root = std::move(l);
        }
    }

    struct Item { const DirNode* d; int ctx; };
    std::vector<Item> stack{{root, -1}};
    while (!stack.empty()) {
        auto [d, ctx] = stack.back();
        stack.pop_back();
        const Label& ctx_label = ctx < 0 ? c.inherited_root : c.regions[size_t(ctx)].label;

        std::string path = normalise_scan_path(d->path);
        bool on_disk = path.size() >= 2 && path[1] == ':';
        if (on_disk && !is_drive_root(path)) {
            if (auto m = match_dir(d, path, ctx_label)) {
                Region r;
                r.dir = d;
                if (m->project_output && d->parent) {
                    r.project = d->parent;
                    r.project_modified = project_mtime(d->parent);
                }
                r.label = std::move(*m);
                c.index.emplace(d, uint32_t(c.regions.size()));
                c.regions.push_back(std::move(r));
                ctx = int(c.regions.size()) - 1;
            }
        }
        for (const FileNode* f : d->child_files) {
            // re-read every time: adding a file region may move the vector
            const Label* l = ctx < 0 ? &c.inherited_root : &c.regions[size_t(ctx)].label;
            if (on_disk) {
                if (auto m = match_file(f, path)) {
                    Region r;
                    r.file  = f;
                    r.label = std::move(*m);
                    c.index.emplace(f, uint32_t(c.regions.size()));
                    c.regions.push_back(std::move(r));
                    l = &c.regions.back().label;
                }
            }
            Category cat = l->force_category ? l->category : category_of_ext(f->extension);
            auto& ct = c.by_category[size_t(cat)];
            ct.bytes += f->size;
            ct.files += 1;
            auto& rt = c.by_role[size_t(l->role)];
            rt.bytes += f->size;
            rt.files += 1;
        }
        for (const DirNode* child : d->child_dirs) stack.push_back({child, ctx});
    }
    return c;
}

} // namespace disktree::intel
