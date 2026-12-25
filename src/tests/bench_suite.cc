#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

#include "common/config.h"
#include "common/ipc_protocol.h"
#include "hkrime/core_c_api.h"

namespace {

using Clock = std::chrono::steady_clock;

double ElapsedMs(Clock::time_point t0, Clock::time_point t1) {
  return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

struct LatencyStats {
  double min_ms = 0.0;
  double p50_ms = 0.0;
  double p95_ms = 0.0;
  double p99_ms = 0.0;
  double max_ms = 0.0;
  double mean_ms = 0.0;
  size_t count = 0;
};

LatencyStats ComputeStats(std::vector<double> samples) {
  LatencyStats st;
  st.count = samples.size();
  if (samples.empty()) return st;
  std::sort(samples.begin(), samples.end());
  auto pct = [&](double p) -> double {
    const double idx = p * static_cast<double>(samples.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = std::min(samples.size() - 1, lo + 1);
    const double frac = idx - static_cast<double>(lo);
    return samples[lo] * (1.0 - frac) + samples[hi] * frac;
  };
  st.min_ms = samples.front();
  st.p50_ms = pct(0.50);
  st.p95_ms = pct(0.95);
  st.p99_ms = pct(0.99);
  st.max_ms = samples.back();
  st.mean_ms = std::accumulate(samples.begin(), samples.end(), 0.0) /
               static_cast<double>(samples.size());
  return st;
}

void PrintStats(const char* label, const LatencyStats& st) {
  std::printf("  %-34s n=%-4zu min=%6.3fms p50=%6.3fms p95=%6.3fms p99=%6.3fms max=%6.3fms\n",
              label, st.count, st.min_ms, st.p50_ms, st.p95_ms, st.p99_ms, st.max_ms);
}

std::string ResolveUserDir() {
  char buf[MAX_PATH] = {};
  DWORD n = ::GetEnvironmentVariableA("APPDATA", buf, MAX_PATH);
  if (n > 0 && n < MAX_PATH) return std::string(buf) + "\\hkrime";
  return ".";
}

bool WriteExact(HANDLE h, const void* src, DWORD bytes) {
  const auto* p = static_cast<const uint8_t*>(src);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD sent = 0;
    if (!::WriteFile(h, p, rem, &sent, nullptr) || sent == 0) return false;
    p += sent;
    rem -= sent;
  }
  return true;
}

bool ReadExact(HANDLE h, void* dst, DWORD bytes) {
  auto* p = static_cast<uint8_t*>(dst);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD got = 0;
    if (!::ReadFile(h, p, rem, &got, nullptr) || got == 0) return false;
    p += got;
    rem -= got;
  }
  return true;
}

struct PipeConn {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~PipeConn() {
    if (h != INVALID_HANDLE_VALUE) ::CloseHandle(h);
  }
  bool Connect() {
    DWORD sid = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
    std::wstring name = std::wstring(hkrime::win::kPipeNamePrefix) + std::to_wstring(sid);
    h = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                      nullptr);
    return h != INVALID_HANDLE_VALUE;
  }
  bool Call(hkrime::win::OpCode op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
            double* out_ms, uint16_t* out_flags = nullptr, uint32_t* out_cands = nullptr) {
    hkrime::win::RequestHeader req{};
    req.opcode = static_cast<uint16_t>(op);
    req.client_id = static_cast<uint64_t>(::GetCurrentProcessId());
    req.arg0 = a0;
    req.arg1 = a1;
    req.arg2 = a2;
    req.arg3 = a3;
    req.payload_bytes = 0;
    const auto t0 = Clock::now();
    if (!WriteExact(h, &req, sizeof(req))) return false;
    hkrime::win::ResponseHeader resp{};
    if (!ReadExact(h, &resp, sizeof(resp)) || resp.magic != hkrime::win::kIpcMagic) return false;
    const uint32_t extra = resp.commit_bytes + resp.preedit_bytes;
    if (extra > 0) {
      std::string skip(extra, '\0');
      if (!ReadExact(h, skip.data(), extra)) return false;
    }
    const auto t1 = Clock::now();
    if (out_ms) *out_ms = ElapsedMs(t0, t1);
    if (out_flags) *out_flags = resp.flags;
    if (out_cands) *out_cands = resp.candidate_count;
    return true;
  }
};

// Benchmark 1: Pure hkrime-core direct engine latency (baseline without IPC/UI).
bool RunEngineBaseline(const std::string& data_dir, LatencyStats* out_key_stats) {
  std::printf("[Suite 1] Direct hkrime-core Engine Baseline (%s)\n", data_dir.c_str());
  const auto t0 = Clock::now();
  HkEngine* eng = hk_engine_create(data_dir.c_str(), data_dir.c_str());
  if (!eng) {
    std::fprintf(stderr, "FAIL: hk_engine_create failed\n");
    return false;
  }
  const bool deployed = hk_engine_deploy(eng, false);
  const double deploy_ms = ElapsedMs(t0, Clock::now());
  std::printf("  Incremental deploy: ok=%d elapsed=%.2fms schemas=%u\n",
              deployed ? 1 : 0, deploy_ms, hk_engine_schema_count(eng));

  const auto cfg = hkrime::win::LoadAppConfig(data_dir, eng);
  HkSession* sess = hk_session_create(eng, cfg.active_schema.empty() ? "hakka"
                                                                     : cfg.active_schema.c_str());
  if (!sess) sess = hk_session_create(eng, nullptr);
  if (!sess) {
    std::fprintf(stderr, "FAIL: hk_session_create failed\n");
    hk_engine_destroy(eng);
    return false;
  }
  hkrime::win::ApplyConfigToSession(sess, cfg, cfg.active_schema, false);
  std::printf("  Active schema: %s (grammar=%d neural_lm=%d)\n",
              cfg.active_schema.c_str(), cfg.grammar ? 1 : 0, cfg.neural_lm ? 1 : 0);

  const std::vector<std::string> sequences = {
      "ngaidenhar",
      "gauqatgamnziuk",
      "fuifuk",
      "hakkafa",
      "kkkkkkkkkkkkkkkkkkkkkkkkkk",
  };
  std::vector<double> key_samples;
  key_samples.reserve(256);

  // Warm up 1 sequence.
  for (char c : sequences[0]) {
    hk_session_key_event(sess, static_cast<uint32_t>(c), 0);
    (void)hk_session_snapshot(sess, 64);
  }
  hk_session_reset(sess);

  for (int rep = 0; rep < 3; ++rep) {
    for (const auto& seq : sequences) {
      hk_session_reset(sess);
      for (char c : seq) {
        const auto ks = Clock::now();
        hk_session_key_event(sess, static_cast<uint32_t>(c), 0);
        const HkSnapshot* snap = hk_session_snapshot(sess, 64);
        const double ms = ElapsedMs(ks, Clock::now());
        if (snap) key_samples.push_back(ms);
      }
      hk_session_key_event(sess, ' ', 0);
    }
  }

  // Schema switch latency.
  std::vector<double> switch_samples;
  for (int i = 0; i < 10; ++i) {
    const char* target = (i % 2 == 0) ? "rime_ice" : "hakka";
    const auto ts = Clock::now();
    hk_session_select_schema(sess, target);
    switch_samples.push_back(ElapsedMs(ts, Clock::now()));
  }

  *out_key_stats = ComputeStats(key_samples);
  const auto sw_stats = ComputeStats(switch_samples);
  PrintStats("Direct engine key+snapshot(64)", *out_key_stats);
  PrintStats("Direct engine schema switch", sw_stats);

  hk_session_destroy(sess);
  hk_engine_destroy(eng);

  const bool pass = (out_key_stats->p95_ms < 25.0);
  std::printf("  Gate (direct P95 < 25ms): %s\n\n", pass ? "PASS" : "FAIL");
  return pass;
}

// Benchmark 2: Config persistence + dark-mode cache + theme resolution throughput.
bool RunConfigAndThemeBench() {
  std::printf("[Suite 2] Config Round-Trip & Theme/Registry Cache\n");
  const std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / "hkrime_win_bench_cfg";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  hkrime::win::AppConfig cfg;
  cfg.traditional = true;
  cfg.emoji = false;
  cfg.horizontal = true;
  cfg.page_size = 7;
  cfg.color_scheme = "sakura";
  cfg.color_mode = "auto";
  cfg.enabled_schemas = {"hakka", "rime_ice", "wubi86"};
  cfg.active_schema = "rime_ice";
  cfg.schemas["wubi86"].auto_select = true;
  cfg.schemas["wubi86"].max_code_length = 4;
  cfg.schemas["hakka"].grammar = false;

  std::vector<double> save_samples;
  for (int i = 0; i < 10; ++i) {
    const auto t0 = Clock::now();
    const bool ok = hkrime::win::SaveAppConfig(tmp_dir.string(), cfg) &&
                    hkrime::win::SaveActiveSchema(tmp_dir.string(), cfg.active_schema);
    save_samples.push_back(ElapsedMs(t0, Clock::now()));
    if (!ok) {
      std::fprintf(stderr, "FAIL: SaveAppConfig failed\n");
      std::filesystem::remove_all(tmp_dir, ec);
      return false;
    }
  }
  const auto loaded = hkrime::win::LoadAppConfig(tmp_dir.string(), nullptr);
  std::filesystem::remove_all(tmp_dir, ec);

  const bool roundtrip_ok =
      loaded.traditional == cfg.traditional && loaded.emoji == cfg.emoji &&
      loaded.horizontal == cfg.horizontal && loaded.page_size == cfg.page_size &&
      loaded.color_scheme == cfg.color_scheme && loaded.active_schema == cfg.active_schema &&
      loaded.enabled_schemas == cfg.enabled_schemas &&
      loaded.schemas.count("wubi86") == 1 &&
      loaded.schemas.at("wubi86").max_code_length.value_or(0) == 4 &&
      loaded.schemas.at("wubi86").auto_select.value_or(false) == true &&
      loaded.schemas.count("hakka") == 1 &&
      loaded.schemas.at("hakka").grammar.value_or(true) == false;

  // Theme resolution (auto mode) 1000x: verifies IsWindowsDarkMode registry cache.
  const auto td0 = Clock::now();
  uint32_t sink = 0;
  for (int i = 0; i < 1000; ++i) {
    const auto pal = hkrime::win::ResolveThemePalette("sakura", "auto");
    sink ^= pal.bg;
  }
  const double theme_1000_ms = ElapsedMs(td0, Clock::now());

  const auto save_stats = ComputeStats(save_samples);
  PrintStats("SaveAppConfig + SaveActiveSchema", save_stats);
  std::printf("  1000x ResolveThemePalette(auto): %.3fms (sink=0x%x)\n", theme_1000_ms, sink);
  const bool pass = roundtrip_ok && (theme_1000_ms < 25.0) && (save_stats.p95_ms < 30.0);
  std::printf("  Gate (roundtrip=%d, 1000x theme < 25ms, save P95 < 30ms): %s\n\n",
              roundtrip_ok ? 1 : 0, pass ? "PASS" : "FAIL");
  return pass;
}

// Benchmark 3: Live HkrimeServer.exe Named Pipe IPC End-to-End Benchmark.
bool RunLiveIpcBench(const LatencyStats& direct_key_stats) {
  std::printf("[Suite 3] Live HkrimeServer.exe Named Pipe E2E Benchmark\n");
  PipeConn conn;
  if (!conn.Connect()) {
    std::fprintf(stderr, "FAIL: Cannot connect to HkrimeServer Named Pipe\n");
    return false;
  }

  double ms = 0.0;
  uint16_t flags = 0;
  uint32_t cands = 0;
  conn.Call(hkrime::win::OpCode::kFocusIn, 0, 0, 0, 0, &ms);

  // 3a. Ping transport overhead.
  std::vector<double> ping_samples;
  for (int i = 0; i < 50; ++i) {
    if (!conn.Call(hkrime::win::OpCode::kPing, 0, 0, 0, 0, &ms)) return false;
    ping_samples.push_back(ms);
  }
  const auto ping_stats = ComputeStats(ping_samples);
  PrintStats("IPC kPing round-trip", ping_stats);

  // 3b. Caret update overhead (identical + moving).
  std::vector<double> caret_samples;
  for (int i = 0; i < 50; ++i) {
    const uint32_t x = (i < 25) ? 500u : static_cast<uint32_t>(500 + (i - 25) * 4);
    if (!conn.Call(hkrime::win::OpCode::kUpdateCaret, x, 300, 2, 24, &ms)) return false;
    caret_samples.push_back(ms);
  }
  const auto caret_stats = ComputeStats(caret_samples);
  PrintStats("IPC kUpdateCaret (dedup + move)", caret_stats);

  // 3c. Full keystroke pipeline (Hakka + long 26-char + pagination + Esc).
  const std::vector<std::string> sequences = {
      "ngaidenhar",
      "gauqatgamnziuk",
      "fuifuk",
      "hakkafa",
      "kkkkkkkkkkkkkkkkkkkkkkkkkk",
  };
  std::vector<double> key_samples;
  key_samples.reserve(256);
  for (int rep = 0; rep < 3; ++rep) {
    for (const auto& seq : sequences) {
      conn.Call(hkrime::win::OpCode::kKeyEvent, 0xFF1Bu, 0, 0, 0, &ms);  // Esc clear
      for (char c : seq) {
        if (!conn.Call(hkrime::win::OpCode::kKeyEvent, static_cast<uint32_t>(c), 0, 0, 0, &ms,
                       &flags, &cands)) {
          return false;
        }
        key_samples.push_back(ms);
      }
      // Next page & prev page.
      conn.Call(hkrime::win::OpCode::kKeyEvent, '=', 0, 0, 0, &ms);
      key_samples.push_back(ms);
      conn.Call(hkrime::win::OpCode::kKeyEvent, '-', 0, 0, 0, &ms);
      key_samples.push_back(ms);
      conn.Call(hkrime::win::OpCode::kKeyEvent, 0xFF1Bu, 0, 0, 0, &ms);  // Esc clear
    }
  }
  const auto ipc_key_stats = ComputeStats(key_samples);
  PrintStats("IPC kKeyEvent E2E (Engine+UI)", ipc_key_stats);

  // 3d. QuickMenu (Ctrl+Shift+/) open + schema toggle latency (toggle off & back on).
  std::vector<double> qm_samples;
  conn.Call(hkrime::win::OpCode::kOpenPanel,
            static_cast<uint32_t>(hkrime::win::PanelKind::kQuickMenu), 0, 0, 0, &ms);
  qm_samples.push_back(ms);
  conn.Call(hkrime::win::OpCode::kKeyEvent, 0xFF54u, 0, 0, 0, &ms);  // Down to row 1
  for (int i = 0; i < 4; ++i) {
    conn.Call(hkrime::win::OpCode::kKeyEvent, ' ', 0, 0, 0, &ms);    // Space toggle
    qm_samples.push_back(ms);
  }
  conn.Call(hkrime::win::OpCode::kKeyEvent, 0xFF1Bu, 0, 0, 0, &ms);  // Esc close
  conn.Call(hkrime::win::OpCode::kFocusOut, 0, 0, 0, 0, &ms);
  const auto qm_stats = ComputeStats(qm_samples);
  PrintStats("QuickMenu open & Space toggle", qm_stats);

  const double overhead_p50 = ipc_key_stats.p50_ms - direct_key_stats.p50_ms;
  const double overhead_p95 = ipc_key_stats.p95_ms - direct_key_stats.p95_ms;
  std::printf("  Frontend IPC+UI overhead: P50 delta=%+.3fms  P95 delta=%+.3fms\n",
              overhead_p50, overhead_p95);

  const bool pass = (ping_stats.p95_ms < 2.0) &&
                    (caret_stats.p95_ms < 2.0) &&
                    (ipc_key_stats.p95_ms < 30.0) &&
                    (qm_stats.max_ms < 25.0);
  std::printf("  Gates (ping P95<2ms, caret P95<2ms, key P95<30ms, QuickMenu max<25ms): %s\n\n",
              pass ? "PASS" : "FAIL");
  return pass;
}

}  // namespace

int main(int argc, char** argv) {
  bool live_ipc = false;
  std::string data_dir = ResolveUserDir();
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--live-ipc") == 0) {
      live_ipc = true;
    } else if (std::strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
      data_dir = argv[++i];
    }
  }

  std::printf("============================================================\n");
  std::printf(" HKRIME-WIN Performance & Regression Benchmark Suite\n");
  std::printf("============================================================\n\n");

  LatencyStats direct_key_stats;
  bool ok = true;
  ok = RunEngineBaseline(data_dir, &direct_key_stats) && ok;
  ok = RunConfigAndThemeBench() && ok;
  if (live_ipc) {
    ok = RunLiveIpcBench(direct_key_stats) && ok;
  }

  std::printf("============================================================\n");
  std::printf(" OVERALL RESULT: %s\n", ok ? "ALL PASS" : "FAILED");
  std::printf("============================================================\n");
  return ok ? 0 : 1;
}
