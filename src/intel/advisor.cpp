#include "disktree/intel/advisor.hpp"
#include "disktree/core/snapshot.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <map>
#include <unordered_set>

namespace disktree::intel {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string hex_id(std::string_view s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string ago(int64_t days) {
    if (days >= 730) return std::to_string(days / 365) + " years";
    if (days >= 365) return "a year";
    if (days >= 60)  return std::to_string(days / 30) + " months";
    if (days >= 2)   return std::to_string(days) + " days";
    return "a day";
}

bool is_installer(const std::string& ext) {
    static const std::unordered_set<std::string> s = {
        ".exe", ".msi", ".msix", ".msixbundle", ".appx", ".appxbundle"};
    return s.contains(ext);
}
bool is_archive(const std::string& ext) {
    static const std::unordered_set<std::string> s = {
        ".zip", ".rar", ".7z", ".tar", ".gz", ".tgz", ".bz2", ".xz", ".zst", ".iso", ".img", ".dmg"};
    return s.contains(ext);
}

} // namespace

bool is_removed(const std::string& path, const std::unordered_set<std::string>& removed) {
    if (removed.empty()) return false;
    if (removed.contains(path)) return true;
    for (size_t i = path.size(); i-- > 3;)
        if (path[i] == '\\' && removed.contains(path.substr(0, i))) return true;
    return false;
}

const std::vector<GroupInfo>& advice_groups() {
    static const std::vector<GroupInfo> g = {
        {"caches", "Temporary files and caches",
         "Apps and Windows recreate these when they need them."},
        {"dev", "Developer junk",
         "Build output and package caches your tools can rebuild or download again."},
        {"downloads", "Old downloads",
         "Installers and archives in Downloads that you got a while ago."},
        {"duplicates", "Duplicate files", "The same file stored more than once."},
        {"large", "Large and untouched", "Big files that haven't changed in a long time."},
        {"leftovers", "Leftovers", "Folders of programs that are no longer installed."},
        {"trash", "Recycle Bin", "Files you already deleted."},
        {"elsewhere", "Freed with Windows or other tools",
         "Space DiskTree won't touch itself. Each item says how to free it safely."},
    };
    return g;
}

Advice advise(const ScanResult& result, const Classification& cls,
              const platform::KnownDirs& dirs, const AdvisorOptions& o) {
    using namespace std::chrono;
    const int64_t now = o.now ? o.now
                              : duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    auto days_since = [&](int64_t t) -> int64_t { return t > 0 ? std::max<int64_t>(0, (now - t) / 86400) : 99999; };

    std::map<std::string, std::vector<Suggestion>> groups;
    std::unordered_set<const DirNode*> suggested;   // folders already offered whole

    auto add = [&](const std::string& group, Suggestion s) {
        std::string norm = normalise_scan_path(s.path);
        if (is_removed(norm, o.removed)) return;
        s.group = group;
        s.id    = hex_id(group + "|" + norm);
        groups[group].push_back(std::move(s));
    };
    auto from_dir = [](const DirNode* d, const Label& l) {
        Suggestion s;
        s.path = d->path; s.name = std::string(d->name); s.is_dir = true;
        s.size = d->size; s.files = d->file_count; s.modified = d->newest_mtime;
        s.risk = l.risk; s.fix = l.fix; s.confidence = l.confidence;
        s.rule = l.rule; s.owner = l.owner; s.reason = l.reason;
        return s;
    };
    auto inside_suggested = [&](const DirNode* d) {
        for (const DirNode* p = d->parent; p; p = p->parent)
            if (suggested.contains(p)) return true;
        return false;
    };

    // Regions, outermost first, so a cache inside a leftover isn't offered twice
    std::vector<const Region*> regions;
    for (const auto& r : cls.regions) regions.push_back(&r);
    auto depth_of = [](const Region* r) { return r->dir ? r->dir->depth : uint32_t(-1); };
    std::stable_sort(regions.begin(), regions.end(),
                     [&](const Region* a, const Region* b) { return depth_of(a) < depth_of(b); });

    for (const Region* r : regions) {
        const Label& l = r->label;
        if (r->file) {
            // pagefile / hiberfil: explained only
            if (r->file->size >= o.min_size && (l.fix == Fix::Info || l.fix == Fix::Settings)) {
                Suggestion s;
                s.path = r->file->path; s.name = std::string(r->file->name); s.is_dir = false;
                s.size = r->file->size; s.files = 1; s.modified = r->file->modified;
                s.risk = l.risk; s.fix = l.fix; s.confidence = l.confidence;
                s.rule = l.rule; s.owner = l.owner; s.reason = l.reason;
                add("elsewhere", std::move(s));
            }
            continue;
        }
        const DirNode* d = r->dir;
        if (d->size < o.min_size || inside_suggested(d)) continue;

        std::string group;
        if (l.fix == Fix::Settings || l.fix == Fix::Info) {
            static const std::unordered_set<std::string> skip = {"windows", "program-files"};
            if (skip.contains(l.rule) || d->size < (64ull << 20)) continue;
            group = "elsewhere";
        } else if (l.role == Role::Trash) {
            group = "trash";
        } else if (l.role == Role::Leftover) {
            group = "leftovers";
        } else if (l.role == Role::Regenerable ||
                   (l.role == Role::Cache && l.category == Category::Code)) {
            group = "dev";
        } else if (l.role == Role::Cache) {
            group = "caches";
        } else {
            continue;   // your files, apps and Windows are never offered for removal
        }

        Suggestion s = from_dir(d, l);
        if (r->project) {
            int64_t idle = days_since(r->project_modified);
            std::string project = std::string(r->project->name);
            if (idle >= o.project_idle_days) {
                if (s.risk == Risk::Review) s.risk = Risk::Safe;
                s.reason += " The project \"" + project + "\" hasn't changed for " + ago(idle) + ".";
            } else {
                s.risk = Risk::Review;
                s.reason += " You worked on \"" + project + "\" " + ago(idle) +
                            " ago, so you may still need it.";
            }
        }
        if (group != "elsewhere") suggested.insert(d);
        add(group, std::move(s));
    }

    // Files: old downloads and large untouched files, one walk over the tree
    const std::string downloads = dirs.downloads.empty() ? "" : normalise_scan_path(dirs.downloads);
    struct Item { const DirNode* d; bool in_downloads; };
    std::vector<Item> stack{{result.root, false}};
    while (!stack.empty()) {
        auto [d, in_dl] = stack.back();
        stack.pop_back();
        if (suggested.contains(d)) continue;
        if (!in_dl && !downloads.empty() && normalise_scan_path(d->path) == downloads) in_dl = true;
        const Label& dl = cls.label_of(d);
        bool personal = dl.role == Role::UserData || dl.role == Role::Unknown;

        for (const FileNode* f : d->child_files) {
            if (f->size < o.min_size || f->is_hardlink || !personal) continue;
            int64_t age = days_since(f->modified);
            std::string ext = lower(f->extension);
            Suggestion s;
            s.path = f->path; s.name = std::string(f->name); s.is_dir = false;
            s.size = f->size; s.files = 1; s.modified = f->modified;
            s.fix = Fix::Recycle; s.confidence = 80;
            if (in_dl && age >= o.download_age_days && (is_installer(ext) || is_archive(ext))) {
                s.rule   = is_installer(ext) ? "old-installer" : "old-archive";
                s.risk   = is_installer(ext) ? Risk::Safe : Risk::Review;
                s.reason = is_installer(ext)
                    ? "An installer you downloaded " + ago(age) + " ago. You can download it again if you ever need it."
                    : "An archive you downloaded " + ago(age) + " ago. Keep it if you haven't unpacked it somewhere.";
                add("downloads", std::move(s));
            } else if (in_dl && age >= o.large_age_days && f->size >= (100ull << 20)) {
                s.rule   = "old-download";
                s.risk   = Risk::Review;
                s.reason = "A large download from " + ago(age) + " ago.";
                add("downloads", std::move(s));
            } else if (!in_dl && f->size >= o.large_size && age >= o.large_age_days) {
                s.rule   = "large-stale";
                s.risk   = Risk::Careful;
                s.confidence = 60;
                s.reason = "A large file that hasn't changed for " + ago(age) +
                           ". Make sure you no longer need it, or move it to another drive.";
                add("large", std::move(s));
            }
        }
        for (const DirNode* c : d->child_dirs) stack.push_back({c, in_dl});
    }

    Advice a;
    for (const auto& g : advice_groups()) {
        auto it = groups.find(g.id);
        if (it == groups.end()) continue;
        auto& v = it->second;
        std::stable_sort(v.begin(), v.end(), [](const Suggestion& x, const Suggestion& y) { return x.size > y.size; });
        if (v.size() > o.max_per_group) v.resize(o.max_per_group);
        for (auto& s : v) a.items.push_back(std::move(s));
    }
    return a;
}

} // namespace disktree::intel
