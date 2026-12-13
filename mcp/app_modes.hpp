#pragma once

namespace ktm::mcp {

// Handles headless `--mcp` (non-HTTP stdio MCP server) and CLI flags
// (`--help`, `--summary`, `--top-processes`, `--performance`, `--services`,
// `--startup`, `--connections`, `--find-lock`, `--kill`, `--json`) inside
// the single KTaskManager.exe binary.
// Returns true if a headless mode ran and the process should exit with `exit_code_out`.
bool try_handle_headless_args(int argc, char** argv, int& exit_code_out);

} // namespace ktm::mcp
