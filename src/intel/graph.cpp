#include "disktree/intel/graph.hpp"
#include "disktree/core/snapshot.hpp"

#include <algorithm>
#include <utility>

namespace disktree::intel {

const char* node_kind_id(NodeKind k) {
    switch (k) {
        case NodeKind::Owner:    return "owner";
        case NodeKind::Project:  return "project";
        case NodeKind::Folder:   return "folder";
        case NodeKind::Category: return "category";
        case NodeKind::Role:     return "role";
    }
    return "folder";
}

const GraphNode* Graph::find(const std::string& id) const {
    auto it = by_id.find(id);
    return it == by_id.end() ? nullptr : &nodes[it->second];
}

namespace {

struct Builder {
    Graph& g;

    uint32_t add(GraphNode n) {
        if (auto it = g.by_id.find(n.id); it != g.by_id.end()) return it->second;
        auto i = uint32_t(g.nodes.size());
        g.by_id.emplace(n.id, i);
        g.nodes.push_back(std::move(n));
        return i;
    }
    void link(uint32_t from, uint32_t to, const char* rel) {
        g.edges.push_back({from, to, rel});
    }
    uint32_t owner(const std::string& name, bool installed) {
        std::string key = "owner:" + fold_key(name);
        if (auto it = g.by_id.find(key); it != g.by_id.end()) {
            g.nodes[it->second].installed |= installed;
            return it->second;
        }
        GraphNode n;
        n.id = std::move(key);
        n.kind = NodeKind::Owner;
        n.name = name;
        n.installed = installed;
        return add(std::move(n));
    }
};

} // namespace

Graph build_graph(const ScanResult& result, const Classification& cls,
                  const Environment& env, const GraphOptions& o) {
    Graph g;
    Builder b{g};

    // Whole-scan totals per role and category
    for (size_t i = 0; i < size_t(Role::Count); ++i) {
        const auto& t = cls.by_role[i];
        if (!t.bytes && !t.files) continue;
        GraphNode n;
        n.kind = NodeKind::Role;
        n.role = Role(i);
        n.id = std::string("role:") + role_id(n.role);
        n.name = role_label(n.role);
        n.size = t.bytes;
        n.files = t.files;
        b.add(std::move(n));
    }
    for (size_t i = 0; i < size_t(Category::Count); ++i) {
        const auto& t = cls.by_category[i];
        if (!t.bytes && !t.files) continue;
        GraphNode n;
        n.kind = NodeKind::Category;
        n.category = Category(i);
        n.has_category = true;
        n.id = std::string("category:") + category_id(n.category);
        n.name = category_label(n.category);
        n.size = t.bytes;
        n.files = t.files;
        b.add(std::move(n));
    }
    // Installed apps are owners even when the scan saw none of their folders
    for (const auto& a : env.apps)
        if (!a.name.empty()) b.owner(a.name, true);

    if (!result.root) return g;

    // Walk the tree, remembering the nearest folder node above each folder
    std::vector<int> parent_of(g.nodes.size(), -1);   // folder node -> folder node above it
    struct Item { const DirNode* d; int parent_node; };
    std::vector<Item> stack{{result.root, -1}};
    while (!stack.empty()) {
        auto [d, parent_node] = stack.back();
        stack.pop_back();

        int here = parent_node;
        int r = cls.region_at(d);
        bool labelled = r >= 0 && d->size >= o.min_size;
        bool near_top = d->depth <= o.top_depth && d->size >= o.min_size;
        if ((labelled || near_top) && g.nodes.size() < o.max_nodes) {
            const Label& l = cls.label_of(d);
            GraphNode n;
            n.kind = NodeKind::Folder;
            n.path = d->path;
            n.id = "folder:" + normalise_scan_path(d->path);
            n.name = d->name.empty() ? d->path : std::string(d->name);
            n.size = d->size;
            n.files = d->file_count;
            n.modified = d->newest_mtime;
            n.role = l.role;
            n.has_category = l.force_category;
            n.category = l.category;
            n.risk = l.risk;
            n.rule = l.rule;
            n.owner = l.owner;
            n.reason = l.reason;
            uint32_t idx = b.add(std::move(n));
            here = int(idx);
            parent_of.resize(g.nodes.size(), -1);
            parent_of[idx] = parent_node;

            if (parent_node >= 0) b.link(uint32_t(parent_node), idx, "inside");
            if (auto it = g.by_id.find(std::string("role:") + role_id(l.role)); it != g.by_id.end())
                b.link(idx, it->second, "has_role");
            if (l.force_category)
                if (auto it = g.by_id.find(std::string("category:") + category_id(l.category));
                    it != g.by_id.end())
                    b.link(idx, it->second, "in_category");

            // Owner: count the size once, at the outermost folder it owns
            if (!l.owner.empty()) {
                uint32_t on = b.owner(l.owner, false);
                b.link(on, idx, "owns");
                bool counted = false;
                for (int p = parent_node; p >= 0 && !counted; p = parent_of[size_t(p)])
                    counted = g.nodes[size_t(p)].owner == l.owner;
                if (!counted) {
                    g.nodes[on].size  += d->size;
                    g.nodes[on].files += d->file_count;
                    g.nodes[on].modified = std::max(g.nodes[on].modified, d->newest_mtime);
                }
            }

            // Build output: link it to its project
            if (r >= 0 && cls.regions[size_t(r)].project) {
                const Region& reg = cls.regions[size_t(r)];
                GraphNode p;
                p.kind = NodeKind::Project;
                p.path = reg.project->path;
                p.id = "project:" + normalise_scan_path(p.path);
                p.name = std::string(reg.project->name);
                p.modified = reg.project_modified;
                uint32_t pi = b.add(std::move(p));
                parent_of.resize(g.nodes.size(), -1);
                b.link(pi, idx, "builds");
                g.nodes[pi].size  += d->size;
                g.nodes[pi].files += d->file_count;
            }
        }
        for (const DirNode* c : d->child_dirs) stack.push_back({c, here});
    }

    g.out.assign(g.nodes.size(), {});
    g.in.assign(g.nodes.size(), {});
    for (uint32_t i = 0; i < g.edges.size(); ++i) {
        g.out[g.edges[i].from].push_back(i);
        g.in[g.edges[i].to].push_back(i);
    }
    return g;
}

} // namespace disktree::intel
