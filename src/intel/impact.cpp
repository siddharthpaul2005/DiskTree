#include "disktree/intel/impact.hpp"
#include "disktree/core/snapshot.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace disktree::intel {

const char* severity_id(Severity s) {
    switch (s) {
        case Severity::None:   return "none";
        case Severity::Slow:   return "slow";
        case Severity::Breaks: return "breaks";
    }
    return "breaks";
}

namespace {

fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string S(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
// a is b or inside b (both any form)
bool under(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::string na = normalise_scan_path(a), nb = normalise_scan_path(b);
    if (na == nb) return true;
    if (!nb.empty() && nb.back() == '\\') return na.compare(0, nb.size(), nb) == 0;
    return na.size() > nb.size() && na.compare(0, nb.size(), nb) == 0 && na[nb.size()] == '\\';
}
bool path_exists(const fs::path& p) { std::error_code ec; return fs::exists(p, ec); }
bool path_is_dir(const fs::path& p) { std::error_code ec; return fs::is_directory(p, ec); }

// Names in a folder, at most `limit`
std::vector<fs::directory_entry> list(const fs::path& dir, size_t limit = 2000) {
    std::vector<fs::directory_entry> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && out.size() < limit; it.increment(ec))
        out.push_back(*it);
    return out;
}
bool has_any(const fs::path& dir, std::initializer_list<const char*> names) {
    for (const char* n : names) if (path_exists(dir / n)) return true;
    return false;
}
std::string read_head(const fs::path& p, size_t max = 4096) {
    std::ifstream f(p, std::ios::binary);
    std::string s(max, '\0');
    f.read(s.data(), std::streamsize(max));
    s.resize(size_t(f.gcount()));
    return s;
}
std::string join(const std::vector<std::string>& v, size_t max = 8) {
    std::string out;
    for (size_t i = 0; i < v.size() && i < max; ++i) out += (i ? ", " : "") + v[i];
    if (v.size() > max) out += " and " + std::to_string(v.size() - max) + " more";
    return out;
}
bool is_program_ext(const std::string& ext) {
    static const std::set<std::string> s = {".exe", ".cmd", ".bat", ".ps1", ".com"};
    return s.contains(ext);
}

// Command names a folder on PATH provides
std::vector<std::string> commands_in(const fs::path& dir) {
    std::set<std::string> names;
    for (const auto& e : list(dir)) {
        std::error_code ec;
        if (!e.is_regular_file(ec)) continue;
        std::string ext = lower(S(e.path().extension()));
        if (is_program_ext(ext)) names.insert(S(e.path().stem()));
    }
    return {names.begin(), names.end()};
}

// npm's command shims beside a global node_modules: name.cmd -> node_modules\...
std::vector<std::string> npm_shims(const fs::path& prefix) {
    std::set<std::string> names;
    for (const auto& e : list(prefix)) {
        std::error_code ec;
        if (!e.is_regular_file(ec)) continue;
        std::string ext = lower(S(e.path().extension()));
        if (ext != ".cmd" && ext != ".ps1" && !e.path().extension().empty()) continue;
        std::string head = lower(read_head(e.path(), 2048));
        if (head.find("node_modules") != std::string::npos) names.insert(S(e.path().stem()));
    }
    return {names.begin(), names.end()};
}

// Top-level packages in a node_modules folder ("@scope/name" included)
std::vector<std::string> npm_packages(const fs::path& nm) {
    std::vector<std::string> out;
    for (const auto& e : list(nm, 500)) {
        if (!path_is_dir(e.path())) continue;
        std::string n = S(e.path().filename());
        if (n.empty() || n[0] == '.') continue;
        if (n[0] == '@') {
            for (const auto& s : list(e.path(), 100))
                if (path_is_dir(s.path())) out.push_back(n + "/" + S(s.path().filename()));
        } else {
            out.push_back(n);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Programs directly in a folder or one level down
std::vector<std::string> programs_in(const fs::path& dir) {
    std::vector<std::string> out;
    auto scan = [&](const fs::path& d) {
        for (const auto& e : list(d, 500)) {
            std::error_code ec;
            if (e.is_regular_file(ec) && lower(S(e.path().extension())) == ".exe")
                out.push_back(S(e.path().filename()));
        }
    };
    scan(dir);
    for (const auto& e : list(dir, 200))
        if (path_is_dir(e.path())) scan(e.path());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void worst(Impact& im, Severity s) { if (int(s) > int(im.severity)) im.severity = s; }

} // namespace

std::vector<std::string> path_dirs_from_env() {
    std::vector<std::string> out;
#ifdef _WIN32
    const wchar_t* w = _wgetenv(L"PATH");
    if (!w) return out;
    std::wstring all(w);
    std::wstringstream ss(all);
    std::wstring part;
    while (std::getline(ss, part, L';')) {
        if (part.empty()) continue;
        out.push_back(S(fs::path(part)));
    }
#else
    if (const char* p = std::getenv("PATH")) {
        std::stringstream ss(p);
        std::string part;
        while (std::getline(ss, part, ':')) if (!part.empty()) out.push_back(part);
    }
#endif
    return out;
}

Impact assess_impact(const std::string& path, const Label* label, const ImpactContext& ctx,
                     const std::string& duplicate_of) {
    Impact im;
    const fs::path p = P(path);
    const bool dir = path_is_dir(p);
    const std::string name = lower(S(p.filename()));
    const fs::path parent = p.parent_path();
    const Role role = label ? label->role : Role::Unknown;

    // 1. Folders on PATH: their commands stop working everywhere
    std::vector<std::string> on_path;
    for (const auto& d : ctx.path_dirs)
        if (under(d, path)) on_path.push_back(d);
    if (!on_path.empty()) {
        worst(im, Severity::Breaks);
        for (const auto& d : on_path) {
            auto cmds = commands_in(P(d));
            im.commands.insert(im.commands.end(), cmds.begin(), cmds.end());
        }
        im.details.push_back((on_path.size() == 1 && normalise_scan_path(on_path[0]) == normalise_scan_path(path)
                                  ? std::string("This folder is on your PATH")
                                  : "It holds " + join(on_path, 3) + ", which is on your PATH") +
                             ", so the commands in it stop working in every terminal and script.");
    }

    // 2. node_modules: a project's packages, or a global install of command-line tools
    if (dir && name == "node_modules") {
        auto shims = npm_shims(parent);
        bool project = has_any(parent, {"package.json"});
        if (!shims.empty() || !project) {
            auto pkgs = npm_packages(p);
            worst(im, Severity::Breaks);
            if (!shims.empty()) {
                im.commands.insert(im.commands.end(), shims.begin(), shims.end());
                im.details.push_back("This is where npm keeps globally installed tools. The commands " +
                                     join(shims) + " run from here and stop working.");
            } else {
                im.details.push_back("There is no package.json next to it, so it isn't a project's "
                                     "packages and DiskTree can't tell what uses it.");
            }
            if (!pkgs.empty())
                im.details.push_back("It holds " + std::to_string(pkgs.size()) + " packages: " + join(pkgs) + ".");
            if (!pkgs.empty() && !shims.empty())
                im.recover = "Reinstall them with: npm install -g " + join(pkgs, 20);
        } else {
            worst(im, Severity::Slow);
            std::string proj = S(parent.filename());
            im.details.push_back("The project \"" + proj + "\" won't run or build until you run "
                                 "`npm install` in it again, which downloads the packages.");
            if (!has_any(parent, {"package-lock.json", "pnpm-lock.yaml", "yarn.lock", "bun.lockb", "bun.lock"}))
                im.details.push_back("There's no lock file, so a reinstall may pick newer package versions "
                                     "than the ones that work today.");
            im.recover = "Run `npm install` in " + S(parent);
        }
    }

    // 3. Python virtual environments
    if (dir && path_exists(p / "pyvenv.cfg")) {
        fs::path scripts = path_exists(p / "Scripts") ? p / "Scripts" : p / "bin";
        std::vector<std::string> cmds;
        static const std::set<std::string> plumbing = {"python", "pythonw", "pip", "pip3", "activate",
                                                       "deactivate", "activate.bat", "deactivate.bat"};
        for (const auto& c : commands_in(scripts)) {
            std::string lc = lower(c);
            if (plumbing.contains(lc) || lc.rfind("pip3.", 0) == 0 || lc.rfind("python3", 0) == 0) continue;
            cmds.push_back(c);
        }
        bool reqs = has_any(parent, {"requirements.txt", "pyproject.toml", "Pipfile", "poetry.lock",
                                     "uv.lock", "environment.yml", "setup.py"});
        if (reqs) {
            worst(im, Severity::Slow);
            im.details.push_back("Code in \"" + S(parent.filename()) + "\" that uses this environment "
                                 "won't run until you recreate it and reinstall its packages.");
            im.recover = "Run `python -m venv " + S(p.filename()) + "`, then reinstall from the "
                         "requirements file in " + S(parent);
        } else {
            worst(im, Severity::Breaks);
            im.details.push_back("There's no requirements.txt or pyproject.toml next to it, so there is no "
                                 "list of its packages: you'd have to remember and reinstall each one.");
        }
        if (!cmds.empty()) {
            im.commands.insert(im.commands.end(), cmds.begin(), cmds.end());
            im.details.push_back("Commands installed in it stop working: " + join(cmds) + ".");
        }
    }

    // 4. Build output (also recognised without a scan label: target beside Cargo.toml, ...)
    const bool build_output =
        (label && label->role == Role::Regenerable) ||
        (name == "target" && path_exists(parent / "Cargo.toml")) ||
        ((name == "bin" || name == "obj") && !list(parent, 200).empty() &&
         std::any_of(list(parent, 200).begin(), list(parent, 200).end(), [](const fs::directory_entry& e) {
             std::string x = lower(S(e.path().extension()));
             return x == ".csproj" || x == ".fsproj" || x == ".vbproj";
         })) ||
        path_exists(p / "CMakeCache.txt");
    if (dir && build_output && name != "node_modules" && !path_exists(p / "pyvenv.cfg")) {
        worst(im, Severity::Slow);
        im.details.push_back("The next build starts from scratch, which can take a while.");
        auto progs = programs_in(p);
        if (!progs.empty())
            im.details.push_back("It holds the built programs (" + join(progs, 5) + "). Shortcuts or "
                                 "scripts that start them stop working until you build again.");
    }

    // 5. Leftovers and anything else holding programs
    // (venvs and node_modules hold programs too, but their own checks above decide)
    if (dir && (role == Role::Leftover || role == Role::Unknown || role == Role::App) && !build_output &&
        name != "node_modules" && !path_exists(p / "pyvenv.cfg")) {
        auto progs = programs_in(p);
        if (!progs.empty()) {
            worst(im, Severity::Breaks);
            im.details.push_back("It contains programs (" + join(progs, 5) + "). If anything still uses "
                                 "them, for example a portable copy or a shortcut, it stops working.");
        }
    }

    // 6. Single files
    if (!dir) {
        std::string ext = lower(S(p.extension()));
        // a copy that is part of a program or package breaks it, even with another copy elsewhere
        std::string part_of;
        for (fs::path a = parent; !a.empty() && a != a.root_path(); a = a.parent_path()) {
            std::string an = lower(S(a.filename()));
            if (an == "node_modules" || an == "site-packages" || an == ".venv" || an == "venv") { part_of = S(a); break; }
            if (path_exists(a / "package.json") || path_exists(a / "pyvenv.cfg")) { part_of = S(a); break; }
        }
        if (part_of.empty())
            for (const auto* base : {&ctx.dirs.program_files, &ctx.dirs.program_files_x86, &ctx.dirs.windows,
                                     &ctx.dirs.appdata, &ctx.dirs.local_appdata, &ctx.dirs.program_data})
                if (!base->empty() && under(path, *base)) { part_of = S(parent); break; }
        if (!part_of.empty()) {
            worst(im, Severity::Breaks);
            im.details.push_back("This file is part of " + part_of + ". Programs look for it at this exact "
                                 "place, so removing it can break them even if a copy exists elsewhere.");
        } else if (!duplicate_of.empty()) {
            im.details.push_back("An identical copy stays at " + duplicate_of + ". Anything that opens the "
                                 "file at this location (shortcuts, playlists, project files) won't find it.");
        } else if (role == Role::UserData || role == Role::Unknown) {
            bool installer = ext == ".exe" || ext == ".msi" || ext == ".msix" || ext == ".appx";
            bool archive = ext == ".zip" || ext == ".7z" || ext == ".rar" || ext == ".iso" || ext == ".tar" || ext == ".gz";
            if (installer) {
                im.details.push_back("You'd have to download this installer again if you need it.");
            } else if (archive) {
                worst(im, Severity::Slow);
                im.details.push_back("If you never unpacked it somewhere, its contents go with it.");
            } else {
                worst(im, Severity::Breaks);
                im.details.push_back("This looks like your own file and may be the only copy. Once the "
                                     "Recycle Bin is emptied it's gone.");
            }
        }
    }

    // 7. Caches and temp
    if (dir && role == Role::Cache && im.details.empty())
        im.details.push_back((label && !label->owner.empty() ? label->owner : std::string("The app")) +
                             " rebuilds it when needed. Things may load a little slower the first time.");
    if (dir && role == Role::Trash && im.details.empty()) {
        worst(im, Severity::Breaks);
        im.details.push_back("Files in the Recycle Bin are deleted for good and can't be restored.");
    }

    if (im.details.empty())
        im.details.push_back(role == Role::Unknown
            ? "DiskTree doesn't know what uses this. Check it before removing it."
            : "Nothing DiskTree knows of depends on it.");
    if (role == Role::Unknown && dir && im.severity == Severity::None) worst(im, Severity::Slow);

    std::sort(im.commands.begin(), im.commands.end());
    im.commands.erase(std::unique(im.commands.begin(), im.commands.end()), im.commands.end());
    im.headline = im.severity == Severity::Breaks && !im.commands.empty()
        ? "These commands stop working: " + join(im.commands) + "."
        : im.details.front();
    return im;
}

} // namespace disktree::intel
