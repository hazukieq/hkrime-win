#pragma once

#include <windows.h>

#include <string>

#include "common/ipc_protocol.h"

namespace hkrime::win {

struct IpcReply {
  bool ok = false;
  bool handled = false;
  bool composing = false;
  bool panel_open = false;
  std::string commit_text;
  std::string preedit;
};

class PipeClient {
 public:
  PipeClient() = default;
  ~PipeClient() { Disconnect(); }

  void SetDllModule(HINSTANCE hinst) { hinst_ = hinst; }

  bool EnsureConnected() {
    if (pipe_ != INVALID_HANDLE_VALUE) return true;
    const std::wstring name = BuildPipeName();
    for (int attempt = 0; attempt < 3; ++attempt) {
      pipe_ = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, 0, nullptr);
      if (pipe_ != INVALID_HANDLE_VALUE) return true;
      const DWORD err = ::GetLastError();
      if (err == ERROR_PIPE_BUSY) {
        ::WaitNamedPipeW(name.c_str(), 150);
        continue;
      }
      if (err == ERROR_FILE_NOT_FOUND) {
        const ULONGLONG now = ::GetTickCount64();
        if (last_launch_ms_ == 0 || now - last_launch_ms_ >= 3000) {
          last_launch_ms_ = now;
          TryLaunchServer();
        }
        for (int i = 0; i < 30 && pipe_ == INVALID_HANDLE_VALUE; ++i) {
          ::Sleep(50);
          pipe_ = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, 0, nullptr);
          if (pipe_ == INVALID_HANDLE_VALUE && ::GetLastError() == ERROR_PIPE_BUSY) {
            ::WaitNamedPipeW(name.c_str(), 100);
          }
        }
        return pipe_ != INVALID_HANDLE_VALUE;
      }
      break;
    }
    return pipe_ != INVALID_HANDLE_VALUE;
  }

  void Disconnect() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
      ::CloseHandle(pipe_);
      pipe_ = INVALID_HANDLE_VALUE;
    }
  }

  IpcReply Call(OpCode op, uint32_t arg0 = 0, uint32_t arg1 = 0,
                uint32_t arg2 = 0, uint32_t arg3 = 0,
                const std::string& payload = {}) {
    IpcReply out;
    const bool had_pipe = (pipe_ != INVALID_HANDLE_VALUE);
    if (!EnsureConnected()) return out;

    RequestHeader req{};
    req.opcode = static_cast<uint16_t>(op);
    req.client_id = static_cast<uint64_t>(::GetCurrentProcessId());
    req.arg0 = arg0;
    req.arg1 = arg1;
    req.arg2 = arg2;
    req.arg3 = arg3;
    req.payload_bytes = static_cast<uint32_t>(payload.size());

    if (!WriteExact(&req, sizeof(req)) ||
        (!payload.empty() && !WriteExact(payload.data(), req.payload_bytes))) {
      Disconnect();
      if (had_pipe && EnsureConnected()) {
        if (!WriteExact(&req, sizeof(req)) ||
            (!payload.empty() && !WriteExact(payload.data(), req.payload_bytes))) {
          Disconnect();
          return out;
        }
      } else {
        return out;
      }
    }

    ResponseHeader resp{};
    if (!ReadExact(&resp, sizeof(resp)) || resp.magic != kIpcMagic) {
      Disconnect();
      return out;
    }
    if (resp.commit_bytes > 0) {
      out.commit_text.resize(resp.commit_bytes);
      if (!ReadExact(out.commit_text.data(), resp.commit_bytes)) {
        Disconnect();
        return out;
      }
    }
    if (resp.preedit_bytes > 0) {
      out.preedit.resize(resp.preedit_bytes);
      if (!ReadExact(out.preedit.data(), resp.preedit_bytes)) {
        Disconnect();
        return out;
      }
    }
    out.ok = true;
    out.handled = (resp.flags & kRespHandled) != 0;
    out.composing = (resp.flags & kRespComposing) != 0;
    out.panel_open = (resp.flags & kRespPanelOpen) != 0;
    return out;
  }

 private:
  static std::wstring BuildPipeName() {
    DWORD sid = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
    return std::wstring(kPipeNamePrefix) + std::to_wstring(sid);
  }

  void TryLaunchServer() {
    if (!hinst_) return;
    wchar_t path[MAX_PATH] = {};
    if (::GetModuleFileNameW(hinst_, path, MAX_PATH) == 0) return;
    std::wstring dir(path);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    const std::wstring exe = dir.substr(0, slash + 1) + L"HkrimeServer.exe";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE,
                         DETACHED_PROCESS | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
      ::CloseHandle(pi.hThread);
      ::CloseHandle(pi.hProcess);
    }
  }

  bool ReadExact(void* dst, DWORD bytes) {
    auto* p = static_cast<uint8_t*>(dst);
    DWORD rem = bytes;
    while (rem > 0) {
      DWORD got = 0;
      if (!::ReadFile(pipe_, p, rem, &got, nullptr) || got == 0) return false;
      p += got;
      rem -= got;
    }
    return true;
  }

  bool WriteExact(const void* src, DWORD bytes) {
    const auto* p = static_cast<const uint8_t*>(src);
    DWORD rem = bytes;
    while (rem > 0) {
      DWORD sent = 0;
      if (!::WriteFile(pipe_, p, rem, &sent, nullptr) || sent == 0) return false;
      p += sent;
      rem -= sent;
    }
    return true;
  }

  HINSTANCE hinst_ = nullptr;
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  ULONGLONG last_launch_ms_ = 0;
};

}  // namespace hkrime::win
