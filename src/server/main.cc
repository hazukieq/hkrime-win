#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "common/ipc_protocol.h"
#include "hkrime/core_c_api.h"
#include "server/pipe_security.h"

namespace {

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

void HandleClient(HANDLE pipe, HkSession* sess) {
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

    const auto op = static_cast<hkrime::win::OpCode>(req.opcode);
    if (op == hkrime::win::OpCode::kPing) {
      handled = true;
    } else if (sess) {
      switch (op) {
        case hkrime::win::OpCode::kKeyEvent:
          handled = hk_session_key_event(sess, req.arg0, req.arg1);
          break;
        case hkrime::win::OpCode::kSelectCandidate:
          handled = hk_session_select_candidate(sess, req.arg0);
          break;
        case hkrime::win::OpCode::kSwitchSchema:
          handled = hk_session_select_schema(sess, payload.c_str());
          break;
        case hkrime::win::OpCode::kFocusOut:
          hk_session_clear(sess);
          handled = true;
          break;
        default:
          handled = true;
          break;
      }
      if (const HkSnapshot* snap = hk_session_snapshot(sess, 10)) {
        if (snap->commit_text) commit_text = snap->commit_text;
        if (snap->preedit) preedit = snap->preedit;
        if (!preedit.empty() || snap->num_candidates > 0) {
          resp.flags |= hkrime::win::kRespComposing;
        }
        resp.candidate_count = snap->num_candidates;
      }
    }

    if (handled) resp.flags |= hkrime::win::kRespHandled;
    resp.commit_bytes = static_cast<uint32_t>(commit_text.size());
    resp.preedit_bytes = static_cast<uint32_t>(preedit.size());

    if (!WriteExact(pipe, &resp, sizeof(resp))) break;
    if (!commit_text.empty() && !WriteExact(pipe, commit_text.data(), resp.commit_bytes)) break;
    if (!preedit.empty() && !WriteExact(pipe, preedit.data(), resp.preedit_bytes)) break;
  }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  const std::string user_dir = ResolveUserDir();
  HkEngine* engine = hk_engine_create(user_dir.c_str(), user_dir.c_str());
  if (!engine) return 1;
  hk_engine_deploy(engine, false);
  HkSession* sess = hk_session_create(engine, nullptr);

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
      HandleClient(pipe, sess);
    }
    ::FlushFileBuffers(pipe);
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
  }

  if (sess) hk_session_destroy(sess);
  hk_engine_flush(engine);
  hk_engine_destroy(engine);
  return 0;
}
