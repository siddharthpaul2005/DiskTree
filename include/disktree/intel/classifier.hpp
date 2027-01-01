#pragma once

#include "disktree/core/models.hpp"
#include "disktree/platform/system.hpp"

#include <array>
#include <optional>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Classifier
// Labels every folder and file of a finished scan with
//   - a category: what it is (videos, photos, games, apps, ...)
//   - a role:     what part it plays, which decides whether it is safe
//                 to remove (your data, an installed app, a cache, ...)
//
// Labels come from three kinds of evidence, strongest first:
//   1. Known locations: a built-in rule table of paths such as Chrome's
//      cache or the Windows Update download folder.
//   2. Installed apps: the folders recorded by installers in the registry.
//   3. Signatures: what a folder contains or sits next to, e.g.
//      node_modules beside package.json, or a folder holding pyvenv.cfg.
// Folders of apps that are no longer installed are flagged as leftovers.
//
// A label applies to a whole subtree: once a folder is a cache, everything
// inside it is cache. These labelled subtrees are "regions". Every label
// carries the rule that decided it, a confidence and a plain reason, so the
// app can always say why it calls something safe.
// ════════════════════════════════════════════════════════════════

enum class Category : uint8_t {
    Video, Image, Audio, Document, Archive, Code, App, Game, System, Other, Count
};
enum class Role : uint8_t {
    UserData,     // only exists because you made or saved it
    App,          // installed program: reinstallable, remove by uninstalling
    Regenerable,  // rebuilt automatically (build output, package caches)
    Cache,        // apps recreate it when needed
    Leftover,     // belongs to something no longer there
    System,       // Windows needs it
    Trash,        // the Recycle Bin
    Unknown,      // no evidence either way
    Count
};
enum class Risk : uint8_t { Safe, Review, Careful };

// How the app should offer to free a region's space
enum class Fix : uint8_t {
    None,       // nothing to do (your data, system)
    Recycle,    // move to the Recycle Bin (undoable)
    Settings,   // Windows does it: open Storage settings
    EmptyBin,   // empty the Recycle Bin
    Uninstall,  // remove through Installed apps
    Info,       // explain only
};

const char* category_id(Category c);
const char* category_label(Category c);
const char* role_id(Role r);
const char* role_label(Role r);
const char* risk_id(Risk r);
const char* fix_id(Fix f);

// Category of a file from its extension alone (".mp4" -> Video)
Category category_of_ext(std::string_view ext);

// Lower-case alphanumerics only: "Google LLC" -> "googlellc"
std::string fold_key(std::string_view s);

struct Label {
    Role        role       = Role::Unknown;
    Category    category   = Category::Other;
    bool        force_category = false;   // else files use their extension
    Risk        risk       = Risk::Careful;
    Fix         fix        = Fix::None;
    uint8_t     confidence = 0;            // 0-100
    std::string rule;                      // e.g. "browser-cache"
    std::string owner;                     // app or tool it belongs to
    std::string reason;                    // plain-language explanation
    bool        project_output = false;    // build output of the project in the parent folder
};

struct Region {
    const DirNode*  dir  = nullptr;   // the labelled folder, or
    const FileNode* file = nullptr;   // a labelled single file
    Label           label;
    // Regenerable build output: the project it belongs to and when that
    // project's own files last changed (0 if unknown)
    const DirNode*  project = nullptr;
    int64_t         project_modified = 0;
};

struct Totals { uint64_t bytes = 0, files = 0; };

struct Classification {
    std::vector<Region>                        regions;
    std::array<Totals, size_t(Category::Count)> by_category{};
    std::array<Totals, size_t(Role::Count)>     by_role{};

    // Label of a folder: its own region, else the nearest labelled
    // ancestor's, else Unknown
    const Label& label_of(const DirNode* d) const;
    // Label of a file (its own region, else its folder's) and its category
    const Label& label_of(const FileNode* f, const DirNode* parent) const;
    Category     category_of(const FileNode* f, const DirNode* parent) const;
    // Region index of the folder itself, or -1
    int          region_at(const DirNode* d) const;

    // filled by Classifier
    std::unordered_map<const void*, uint32_t>  index;   // dir/file -> regions[i]
    Label                                      inherited_root;   // context above the scan root
};

// Paths the rules refer to, normalised (see normalise_scan_path)
struct Environment {
    platform::KnownDirs                 dirs;
    std::vector<platform::InstalledApp> apps;
    std::vector<std::string>            path_dirs;   // folders on PATH

    // Reads the real machine: known folders, installed apps and PATH
    static Environment detect();
};

class Classifier {
public:
    explicit Classifier(Environment env);

    Classification run(const ScanResult& result) const;

    // Label from path rules alone (no folder contents needed); used for
    // folders above the scan root. Empty rule = nothing matched.
    Label match_path(const std::string& normalised_path) const;

    struct KnownRule;
private:
    struct App { std::string name, key, pub_key, loc_key, location; bool game = false; };

    std::optional<Label> match_dir(const DirNode* d, const std::string& path,
                                   const Label& context) const;
    std::optional<Label> match_installed(const std::string& path) const;
    std::optional<Label> match_signature(const DirNode* d, const std::string& path,
                                         const Label& context) const;
    bool                 owned_by_installed_app(const DirNode* d, const std::string& path) const;
    std::optional<Label> match_file(const FileNode* f, const std::string& parent_path) const;

    Environment                                   _env;
    std::vector<App>                              _apps;
    std::unordered_map<std::string, size_t>       _app_by_location;
    // rules grouped by the base folder they hang off
    struct Base {
        std::string path;   // "*" = any drive root
        std::vector<std::pair<const KnownRule*, std::vector<std::string>>> rules;   // with split pattern
    };
    std::vector<Base>                             _bases;
    std::vector<std::string>                      _leftover_bases;   // AppData, ProgramData, ...
    std::vector<std::string>                      _program_files;
};

} // namespace disktree::intel
