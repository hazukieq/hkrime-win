#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "hkrime/core_c_api.h"

namespace hkrime::win {

inline constexpr size_t kFooterPluginMaxSuggestions = 5;

struct FooterPluginResult {
  uint64_t generation = 0;
  bool ok = false;
  std::string text;
  std::string badge;
  std::string commit_text;
  std::vector<std::string> suggestions;
};

// Launches an asynchronous RFC-0003 NDJSON-RPC 2.0 `footer.query` call over a
// Windows Named Pipe (`endpoint`, or `\\.\pipe\<endpoint>` when bare).
// Invokes `on_done` from a detached worker thread with `generation` preserved so
// the caller can discard stale results safely.
bool QueryFooterPluginAsync(const std::string& endpoint,
                            int timeout_ms,
                            uint64_t generation,
                            const HkCandidateContext& ctx,
                            std::function<void(FooterPluginResult)> on_done);

}  // namespace hkrime::win
