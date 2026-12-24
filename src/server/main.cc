#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/ipc_protocol.h"
#include "hkrime/core_c_api.h"
#include "server/candidate_window.h"
#include "server/pipe_security.h"

namespace {

constexpr uint32_t kPageSize = 5;

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::wstring BuildSessionPipeName() {
  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  return std::wstring(hkrime::win::kPipeNamePrefix) + std::to_wstring(sid);
}

std::string ResolveUserDir() {
  char buf[MAX_PATH] = {};
  DWORD n = ::GetEnvironmentVariableA("APPDATA", buf, MAX_PATH);
  std::filesystem::path base = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf)
                                                        : std::filesystem::current_path();
  std::filesystem::path dir = base / "hkrime";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir.string();
}

bool ReadExact(HANDLE pipe, void* dst, DWORD bytes) {
  auto* p = static_cast<uint8_t*>(dst);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD got = 0;
    if (!::ReadFile(pipe, p, rem, &got, nullptr) || got == 0) return false;
    p += got;
    rem -= got;
  }
  return true;
}

bool WriteExact(HANDLE pipe, const void* src, DWORD bytes) {
  const auto* p = static_cast<const uint8_t*>(src);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD sent = 0;
    if (!::WriteFile(pipe, p, rem, &sent, nullptr) || sent == 0) return false;
    p += sent;
    rem -= sent;
  }
  return true;
}

struct ServerState {
  std::mutex mu;
  HkEngine* engine = nullptr;
  HkSession* sess = nullptr;
  uint32_t schema_idx = 0;
  uint32_t page = 0;
  uint32_t cursor_in_page = 0;
  RECT last_caret{200, 200, 202, 224};

  std::mutex ui_mu;
  hkrime::win::CandidateUiState pending_ui;
  HWND ui_hwnd = nullptr;
};

void PostUiUpdate(ServerState& st, const hkrime::win::CandidateUiState& ui) {
  {
    std::lock_guard<std::mutex> lk(st.ui_mu);
    st.pending_ui = ui;
  }
  if (st.ui_hwnd) {
    ::PostMessageW(st.ui_hwnd, hkrime::win::kWmUpdateCandidateUi, 0, 0);
  }
}

void HandleClient(HANDLE pipe, ServerState& st) {
  hkrime::win::RequestHeader req{};
  while (ReadExact(pipe, &req, sizeof(req))) {
    if (req.magic != hkrime::win::kIpcMagic || req.version != hkrime::win::kIpcVersion) {
      break;
    }
    std::string payload;
    if (req.payload_bytes > 0) {
      if (req.payload_bytes > 65536u) break;
      payload.resize(req.payload_bytes);
      if (!ReadExact(pipe, payload.data(), req.payload_bytes)) break;
    }

    hkrime::win::ResponseHeader resp{};
    std::string commit_text;
    std::string preedit;
    bool handled = false;
    hkrime::win::CandidateUiState ui;

    {
      std::lock_guard<std::mutex> lk(st.mu);
      const auto op = static_cast<hkrime::win::OpCode>(req.opcode);
      if (op == hkrime::win::OpCode::kPing) {
        handled = true;
      } else if (op == hkrime::win::OpCode::kUpdateCaret) {
        st.last_caret.left = static_cast<LONG>(req.arg0);
        st.last_caret.top = static_cast<LONG>(req.arg1);
        st.last_caret.right = static_cast<LONG>(req.arg0 + req.arg2);
        st.last_caret.bottom = static_cast<LONG>(req.arg1 + req.arg3);
        {
          std::lock_guard<std::mutex> ulk(st.ui_mu);
          if (st.pending_ui.visible) {
            st.pending_ui.caret_rect = st.last_caret;
            if (st.ui_hwnd) {
              ::PostMessageW(st.ui_hwnd, hkrime::win::kWmUpdateCandidateUi, 0, 0);
            }
          }
        }
        handled = true;
      } else if (st.sess) {
        // Query current composing state before dispatching navigation keys.
        const HkSnapshot* cur = hk_session_snapshot(st.sess, 64);
        const bool composing = cur && ((cur->preedit && cur->preedit[0] != '\0') ||
                                       cur->num_candidates > 0);
        const uint32_t total_cands = cur ? cur->num_candidates : 0;

        if (op == hkrime::win::OpCode::kFocusOut) {
          hk_session_reset(st.sess);
          st.page = 0;
          st.cursor_in_page = 0;
          handled = true;
        } else if (op == hkrime::win::OpCode::kFocusIn) {
          handled = true;
        } else if (op == hkrime::win::OpCode::kSelectCandidate) {
          handled = hk_session_select_candidate(st.sess, req.arg0);
          st.page = 0;
          st.cursor_in_page = 0;
        } else if (op == hkrime::win::OpCode::kSwitchSchema) {
          if (!payload.empty()) {
            handled = hk_session_select_schema(st.sess, payload.c_str());
          } else if (st.engine) {
            const uint32_t n = hk_engine_schema_count(st.engine);
            if (n > 0) {
              st.schema_idx = (st.schema_idx + 1) % n;
              const char* sid = hk_engine_schema_id(st.engine, st.schema_idx);
              if (sid) handled = hk_session_select_schema(st.sess, sid);
            }
          }
          st.page = 0;
          st.cursor_in_page = 0;
        } else if (op == hkrime::win::OpCode::kKeyEvent) {
          const uint32_t kv = req.arg0;
          const uint32_t mods = req.arg1;
          // Navigation keys when composing: Up/Down highlight, -/=/PgUp/PgDn page, Space/1-5 select.
          if (composing && kv == 0xFF54u /* Down */) {
            const uint32_t page_start = st.page * kPageSize;
            const uint32_t page_len = (total_cands > page_start)
                                          ? std::min(kPageSize, total_cands - page_start)
                                          : 0;
            if (page_len > 0) st.cursor_in_page = (st.cursor_in_page + 1) % page_len;
            handled = true;
          } else if (composing && kv == 0xFF52u /* Up */) {
            const uint32_t page_start = st.page * kPageSize;
            const uint32_t page_len = (total_cands > page_start)
                                          ? std::min(kPageSize, total_cands - page_start)
                                          : 0;
            if (page_len > 0) {
              st.cursor_in_page = (st.cursor_in_page + page_len - 1) % page_len;
            }
            handled = true;
          } else if (composing && (kv == '=' || kv == 0xFF56u /* PgDn */)) {
            if ((st.page + 1) * kPageSize < total_cands) {
              ++st.page;
              st.cursor_in_page = 0;
            }
            handled = true;
          } else if (composing && (kv == '-' || kv == 0xFF55u /* PgUp */)) {
            if (st.page > 0) {
              --st.page;
              st.cursor_in_page = 0;
            }
            handled = true;
          } else if (composing && kv == ' ') {
            const uint32_t pick = st.page * kPageSize + st.cursor_in_page;
            handled = hk_session_select_candidate(st.sess, pick);
            st.page = 0;
            st.cursor_in_page = 0;
          } else if (composing && kv >= '1' && kv <= '0' + kPageSize && mods == 0) {
            const uint32_t pick = st.page * kPageSize + (kv - '1');
            if (pick < total_cands) {
              handled = hk_session_select_candidate(st.sess, pick);
              st.page = 0;
              st.cursor_in_page = 0;
            } else {
              handled = true;
            }
          } else {
            handled = hk_session_key_event(st.sess, kv, mods);
            st.page = 0;
            st.cursor_in_page = 0;
          }
        }

        if (const HkSnapshot* snap = hk_session_snapshot(st.sess, 64)) {
          if (snap->commit_text) commit_text = snap->commit_text;
          if (snap->preedit) preedit = snap->preedit;
          const bool now_composing = !preedit.empty() || snap->num_candidates > 0;
          if (now_composing) resp.flags |= hkrime::win::kRespComposing;
          resp.candidate_count = snap->num_candidates;

          ui.visible = now_composing;
          ui.preedit = Utf8ToWide(preedit);
          ui.caret_rect = st.last_caret;
          const uint32_t start = st.page * kPageSize;
          const uint32_t end = std::min(snap->num_candidates, start + kPageSize);
          for (uint32_t i = start; i < end; ++i) {
            hkrime::win::CandidateDisplayItem item;
            if (snap->candidates[i].display_text) {
              item.text = Utf8ToWide(snap->candidates[i].display_text);
            }
            if (snap->candidates[i].comment) {
              item.comment = Utf8ToWide(snap->candidates[i].comment);
            }
            ui.items.push_back(std::move(item));
          }
          ui.highlighted = static_cast<int>(
              std::min<uint32_t>(st.cursor_in_page, ui.items.empty() ? 0u : static_cast<uint32_t>(ui.items.size() - 1)));
        }
      }
    }

    if (static_cast<hkrime::win::OpCode>(req.opcode) != hkrime::win::OpCode::kPing &&
        static_cast<hkrime::win::OpCode>(req.opcode) != hkrime::win::OpCode::kUpdateCaret) {
      PostUiUpdate(st, ui);
    }

    if (handled) resp.flags |= hkrime::win::kRespHandled;
    resp.commit_bytes = static_cast<uint32_t>(commit_text.size());
    resp.preedit_bytes = static_cast<uint32_t>(preedit.size());

    if (!WriteExact(pipe, &resp, sizeof(resp))) break;
    if (!commit_text.empty() && !WriteExact(pipe, commit_text.data(), resp.commit_bytes)) break;
    if (!preedit.empty() && !WriteExact(pipe, preedit.data(), resp.preedit_bytes)) break;
  }
}

void PipeServerThread(ServerState* st) {
  hkrime::win::AppContainerPipeSecurity sec;
  const std::wstring pipe_name = BuildSessionPipeName();

  for (;;) {
    HANDLE pipe = ::CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        65536,
        65536,
        0,
        sec.get());
    if (pipe == INVALID_HANDLE_VALUE) {
      ::Sleep(200);
      continue;
    }
    const BOOL connected =
        ::ConnectNamedPipe(pipe, nullptr) || ::GetLastError() == ERROR_PIPE_CONNECTED;
    if (connected) {
      // Spawn per-client thread so multiple apps (Notepad, Edge, VS Code) can stay connected.
      std::thread([pipe, st]() {
        HandleClient(pipe, *st);
        ::FlushFileBuffers(pipe);
        ::DisconnectNamedPipe(pipe);
        ::CloseHandle(pipe);
      }).detach();
    } else {
      ::CloseHandle(pipe);
    }
  }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
  // Single-instance mutex per Windows session.
  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  const std::wstring mtx_name = L"Local\\HkrimeServer-s" + std::to_wstring(sid);
  HANDLE mtx = ::CreateMutexW(nullptr, TRUE, mtx_name.c_str());
  if (!mtx || ::GetLastError() == ERROR_ALREADY_EXISTS) {
    if (mtx) ::CloseHandle(mtx);
    return 0;
  }

  ServerState st;
  const std::string user_dir = ResolveUserDir();
  st.engine = hk_engine_create(user_dir.c_str(), user_dir.c_str());
  if (!st.engine) {
    ::CloseHandle(mtx);
    return 1;
  }
  hk_engine_deploy(st.engine, false);
  st.sess = hk_session_create(st.engine, "hakka");
  if (!st.sess) st.sess = hk_session_create(st.engine, nullptr);

  hkrime::win::CandidateWindow cand_win;
  cand_win.Create(hinst);
  st.ui_hwnd = cand_win.hwnd();

  std::thread pipe_thread(PipeServerThread, &st);
  pipe_thread.detach();

  MSG msg{};
  while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == hkrime::win::kWmUpdateCandidateUi) {
      hkrime::win::CandidateUiState snapshot;
      {
        std::lock_guard<std::mutex> lk(st.ui_mu);
        snapshot = st.pending_ui;
      }
      cand_win.ApplyState(snapshot);
      continue;
    }
    ::TranslateMessage(&msg);
    ::DispatchMessageW(&msg);
  }

  cand_win.Destroy();
  if (st.sess) hk_session_destroy(st.sess);
  hk_engine_flush(st.engine);
  hk_engine_destroy(st.engine);
  ::CloseHandle(mtx);
  return 0;
}
