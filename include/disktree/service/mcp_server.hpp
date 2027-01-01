#pragma once
// ════════════════════════════════════════════════════════════════
// MCP server
// `disktree mcp` lets an AI app the user already has (Claude Desktop,
// Claude Code, or any other app that runs local MCP servers) look at the
// user's storage through DiskTree. It speaks JSON-RPC 2.0 over stdin and
// stdout, one message per line, as the Model Context Protocol's stdio
// transport describes.
//
// Every tool is read-only. Removing or moving anything stays in the
// DiskTree app, where the person sees what breaks and confirms it.
// ════════════════════════════════════════════════════════════════

#include <chrono>
#include <iosfwd>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "disktree/service/engine.hpp"

namespace disktree::service {

class McpServer {
public:
    explicit McpServer(Engine& engine);

    // Handles one JSON-RPC message. Returns the response, or nothing for a
    // notification. Never throws: problems become JSON-RPC errors or tool
    // results with isError.
    std::optional<nlohmann::json> handle(const nlohmann::json& message);

    // The tools offered, as tools/list returns them
    static nlohmann::json tool_list();

    // How long scan and duplicates wait before answering "still working"
    std::chrono::milliseconds wait_budget{50'000};

private:
    nlohmann::json call_tool(const std::string& name, const nlohmann::json& args);
    Engine& _engine;
};

// Reads messages from `in` until it closes, writing responses to `out`.
int run_mcp_server(Engine& engine, std::istream& in, std::ostream& out);

/// Every physical disk's health, as the app, the widgets and the AI tools show it.
nlohmann::json disk_health_json();

}  // namespace disktree::service
