#pragma once

#include "disktree/intel/classifier.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace disktree::intel {

// ════════════════════════════════════════════════════════════════
// Knowledge graph (Phase 3)
// Connects what the classifier found into one structure the assistant
// can walk: which app owns which folders, which project produced which
// build output, how much of each category and role there is.
//
// Nodes
//   owner    an app or tool ("Google Chrome", "npm"), installed or not
//   project  a code project that has build output or package caches
//   folder   a labelled folder (a classifier region) or a big folder
//            near the top of the scan
//   category Videos, Photos, ... (whole-scan totals)
//   role     your data, app, cache, ... (whole-scan totals)
//
// Edges (from -> to)
//   owns         owner   -> folder   the folder belongs to the app
//   builds       project -> folder   build output / packages of the project
//   inside       folder  -> folder   nearest folder node above it
//   has_role     folder  -> role
//   in_category  folder  -> category (only when the folder has one)
//
// Built once per scan from the scan tree and its classification; it only
// points at data it copies, so it outlives nothing.
// ════════════════════════════════════════════════════════════════

enum class NodeKind : uint8_t { Owner, Project, Folder, Category, Role };
const char* node_kind_id(NodeKind k);

struct GraphNode {
    std::string id;          // "owner:googlechrome", "folder:c:\\...", "role:cache", ...
    NodeKind    kind = NodeKind::Folder;
    std::string name;        // for display
    std::string path;        // folder and project nodes
    uint64_t    size  = 0;   // folder: its size; owner: what it owns; project: its output
    uint64_t    files = 0;
    int64_t     modified = 0;   // newest change below the folder; project: its own files
    // folder nodes: the label
    Role        role     = Role::Unknown;
    bool        has_category = false;
    Category    category = Category::Other;
    Risk        risk     = Risk::Careful;
    std::string rule, owner, reason;
    // owner nodes
    bool        installed = false;
};

struct GraphEdge {
    uint32_t    from = 0, to = 0;
    std::string rel;
};

struct GraphOptions {
    uint64_t min_size  = 1ull << 20;   // smaller labelled folders are left out
    uint32_t top_depth = 2;            // unlabelled folders this close to the root are nodes
    size_t   max_nodes = 5000;
};

struct Graph {
    std::vector<GraphNode>                    nodes;
    std::vector<GraphEdge>                    edges;
    std::unordered_map<std::string, uint32_t> by_id;
    std::vector<std::vector<uint32_t>>        out, in;   // edge indexes per node

    const GraphNode* find(const std::string& id) const;
};

Graph build_graph(const ScanResult& result, const Classification& cls,
                  const Environment& env, const GraphOptions& o = {});

} // namespace disktree::intel
