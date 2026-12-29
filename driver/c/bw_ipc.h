#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Sends a single JSON-RPC line to the Bloodwright daemon (TCP+token on Windows, AF_UNIX on Linux).
// If the daemon is not running and auto_start != 0, spawns daemon.js detached and waits until ready.
// Writes the raw JSON response line into internal storage; returns byte length >= 0 on success,
// -1 if unavailable (when auto_start == 0), or -2 on transport/spawn error.
int64_t bw_daemon_call(const uint8_t *daemon_dir, size_t dir_len,
                       const uint8_t *req_id, size_t id_len,
                       const uint8_t *method, size_t method_len,
                       const uint8_t *params_json, size_t params_len,
                       int32_t timeout_ms,
                       int32_t auto_start);

// Copies the last response bytes (or error message if last call returned < 0) into out_buf.
int64_t bw_last_response_copy(uint8_t *out_buf, size_t out_cap);

// Writes bytes directly to stdout/stderr without extra buffering overhead.
int32_t bw_write_stdout(const uint8_t *buf, size_t len);
int32_t bw_write_stderr(const uint8_t *buf, size_t len);

// Returns default daemon directory path into out_buf.
int32_t bw_default_daemon_dir(uint8_t *out_buf, size_t out_cap);

// Resolves a relative path to absolute path into out_buf.
int32_t bw_resolve_path(const uint8_t *in_path, size_t in_len, uint8_t *out_buf, size_t out_cap);

// Runs the Node cli.js passthrough for `mcp` or `test` subcommands, returning child exit code.
int32_t bw_exec_passthrough(const uint8_t *args_nul_sep, size_t args_len);

#ifdef __cplusplus
}
#endif
