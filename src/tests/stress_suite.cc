// System-level live stress & fuzz suite for HkrimeServer.exe (Windows Named Pipe + Direct2D/DComp UI).
// Exercises:
//   1. Multi-client concurrent Named Pipe storm (6 parallel threads hammering kPing/kKeyEvent/kUpdateCaret/kFocusOut)
//   2. Adversarial & malformed IPC packet fuzzing (bad magic, truncated writes, unknown opcodes, mid-flight drops)
//   3. Rapid UI / 60fps Marquee / Tool Panel churn (48-key overflow bursts + panel toggles + kReloadConfig)
//   4. Post-stress liveness & P99 latency gate

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "common/ipc_protocol.h"

namespace {

std::wstring GetPipeName() {
  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  return std::wstring(hkrime::win::kPipeNamePrefix) + std::to_wstring(sid);
}

bool SendReq(const std::wstring& pipe_name, const hkrime::win::RequestHeader& req,
             hkrime::win::ResponseHeader* out_resp = nullptr, double* out_ms = nullptr) {
  auto t0 = std::chrono::steady_clock::now();
  HANDLE h = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt < 25; ++attempt) {
    h = ::CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                      OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) break;
    if (::GetLastError() == ERROR_PIPE_BUSY) {
      ::WaitNamedPipeW(pipe_name.c_str(), 100);
    } else {
      ::Sleep(5);
    }
  }
  if (h == INVALID_HANDLE_VALUE) return false;

  DWORD written = 0;
  bool ok = ::WriteFile(h, &req, sizeof(req), &written, nullptr) && written == sizeof(req);
  if (ok) {
    hkrime::win::ResponseHeader resp{};
    DWORD got = 0;
    ok = ::ReadFile(h, &resp, sizeof(resp), &got, nullptr) && got == sizeof(resp);
    if (ok) {
      const DWORD extra = resp.commit_bytes + resp.preedit_bytes;
      if (extra > 0 && extra < 65536) {
        std::vector<char> sink(extra);
        DWORD drained = 0;
        ::ReadFile(h, sink.data(), extra, &drained, nullptr);
      }
      if (out_resp) *out_resp = resp;
    }
  }
  ::CloseHandle(h);
  if (out_ms) {
    auto t1 = std::chrono::steady_clock::now();
    *out_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  }
  return ok;
}

double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  size_t idx = static_cast<size_t>((p / 100.0) * static_cast<double>(v.size() - 1));
  return v[std::min(idx, v.size() - 1)];
}

}  // namespace

int main() {
  const std::wstring pipe = GetPipeName();
  printf("[win-stress] target pipe=%ls\n", pipe.c_str());

  // Pre-check server alive
  {
    hkrime::win::RequestHeader ping{};
    ping.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kPing);
    ping.client_id = 1;
    if (!SendReq(pipe, ping)) {
      fprintf(stderr, "FAIL: HkrimeServer.exe not reachable on pipe\n");
      return 1;
    }
  }

  // Stage 1: Multi-client concurrent Named Pipe storm (6 threads)
  printf("[win-stress] Stage 1: 6-thread concurrent IPC storm...\n");
  std::atomic<int> s1_ok{0}, s1_fail{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < 6; ++t) {
    workers.emplace_back([&, t]() {
      const uint64_t cid = 1000u + static_cast<uint64_t>(t);
      for (int i = 0; i < 120; ++i) {
        hkrime::win::RequestHeader req{};
        req.client_id = cid;
        int m = (i + t) % 6;
        if (m == 0) {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kPing);
        } else if (m == 1) {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kUpdateCaret);
          req.arg0 = 200 + (i % 500);
          req.arg1 = 200 + (i % 300);
          req.arg2 = 2;
          req.arg3 = 22;
        } else if (m == 2) {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kFocusIn);
        } else if (m == 3) {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kKeyEvent);
          req.arg0 = 'a' + ((i + t) % 26);
        } else if (m == 4) {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kFocusOut);
        } else {
          req.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kPollPendingPanel);
        }
        if (SendReq(pipe, req)) ++s1_ok;
        else ++s1_fail;
      }
    });
  }
  for (auto& w : workers) w.join();
  printf("  Stage 1 done: ok=%d fail=%d\n", s1_ok.load(), s1_fail.load());
  if (s1_ok.load() < 600) {
    fprintf(stderr, "FAIL: too many IPC failures in Stage 1 (%d)\n", s1_fail.load());
    return 2;
  }

  // Stage 2: Adversarial & malformed IPC packet fuzzing (server must survive cleanly!)
  printf("[win-stress] Stage 2: Malformed & adversarial IPC fuzzing...\n");
  for (int i = 0; i < 60; ++i) {
    HANDLE h = ::CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      ::WaitNamedPipeW(pipe.c_str(), 100);
      continue;
    }
    DWORD w = 0;
    if (i % 4 == 0) {
      // Truncated 5-byte garbage
      const char junk[5] = {'B', 'A', 'D', '!', '\x01'};
      ::WriteFile(h, junk, sizeof(junk), &w, nullptr);
    } else if (i % 4 == 1) {
      // Bad magic + huge payload_bytes
      hkrime::win::RequestHeader bad{};
      bad.magic = 0xDEADBEEFu;
      bad.opcode = 0xFFFFu;
      bad.payload_bytes = 0x7FFFFFFFu;
      ::WriteFile(h, &bad, sizeof(bad), &w, nullptr);
    } else if (i % 4 == 2) {
      // Valid magic, unknown opcode, extreme caret coords
      hkrime::win::RequestHeader bad{};
      bad.opcode = 9999u;
      bad.arg0 = 0xFFFFFFFFu;
      bad.arg1 = 0x80000000u;
      ::WriteFile(h, &bad, sizeof(bad), &w, nullptr);
    }
    // i % 4 == 3: immediate connect & drop without writing anything
    ::CloseHandle(h);
  }
  ::Sleep(50);

  // Stage 3: Rapid 48-key overflow marquee + panel + kReloadConfig UI churn
  printf("[win-stress] Stage 3: 48-key marquee + panel + config reload UI churn...\n");
  std::vector<double> key_ms;
  key_ms.reserve(1500);
  const uint64_t ui_cid = 7777u;
  hkrime::win::RequestHeader fi{};
  fi.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kFocusIn);
  fi.client_id = ui_cid;
  SendReq(pipe, fi);

  for (int cycle = 0; cycle < 25; ++cycle) {
    const char* seq = (cycle % 2 == 0)
        ? "cccccccccccccccccccccccccccccccccccccccccccccccc"
        : "nikonkonjinkinthojiupuingakden";
    for (const char* p = seq; *p; ++p) {
      hkrime::win::RequestHeader ke{};
      ke.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kKeyEvent);
      ke.client_id = ui_cid;
      ke.arg0 = static_cast<uint32_t>(static_cast<unsigned char>(*p));
      double ms = 0.0;
      if (!SendReq(pipe, ke, nullptr, &ms)) {
        fprintf(stderr, "FAIL: server dropped during Stage 3 cycle=%d\n", cycle);
        return 3;
      }
      key_ms.push_back(ms);
    }
    // Let marquee timer tick briefly on first 2 cycles, then tear down rapidly
    if (cycle < 2) ::Sleep(720);

    // Toggle panels & hot-reload config mid-composition
    hkrime::win::RequestHeader op{};
    op.client_id = ui_cid;
    op.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kOpenPanel);
    op.arg0 = static_cast<uint32_t>((cycle % 3) + 1);  // Symbols / Clipboard / QuickMenu
    SendReq(pipe, op);

    hkrime::win::RequestHeader rl{};
    rl.client_id = ui_cid;
    rl.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kReloadConfig);
    SendReq(pipe, rl);

    hkrime::win::RequestHeader fo{};
    fo.client_id = ui_cid;
    fo.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kFocusOut);
    SendReq(pipe, fo);
    SendReq(pipe, fi);
  }
  hkrime::win::RequestHeader fo_end{};
  fo_end.client_id = ui_cid;
  fo_end.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kFocusOut);
  SendReq(pipe, fo_end);

  // Stage 4: Post-stress ping liveness & latency check
  std::vector<double> ping_ms;
  for (int i = 0; i < 50; ++i) {
    hkrime::win::RequestHeader ping{};
    ping.opcode = static_cast<uint16_t>(hkrime::win::OpCode::kPing);
    ping.client_id = 9999u;
    double ms = 0.0;
    if (!SendReq(pipe, ping, nullptr, &ms)) {
      fprintf(stderr, "FAIL: post-stress kPing failed\n");
      return 4;
    }
    ping_ms.push_back(ms);
  }

  printf("[win-stress] Key IPC: n=%zu P50=%.2fms P95=%.2fms P99=%.2fms Max=%.2fms\n",
         key_ms.size(), Percentile(key_ms, 50), Percentile(key_ms, 95),
         Percentile(key_ms, 99), Percentile(key_ms, 100));
  printf("[win-stress] Post-stress Ping: P50=%.3fms P99=%.3fms\n",
         Percentile(ping_ms, 50), Percentile(ping_ms, 99));

  if (Percentile(ping_ms, 99) > 10.0) {
    fprintf(stderr, "FAIL: post-stress kPing P99 > 10ms\n");
    return 5;
  }
  printf("[win-stress] PASS\n");
  return 0;
}
