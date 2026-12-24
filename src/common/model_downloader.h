#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace hkrime::win {

struct PublicModelSpec {
  const char* filename;
  const wchar_t* title;
  const wchar_t* badge;
  uint32_t badge_rgb;
  const wchar_t* size_label;
  const wchar_t* url;
  const char* sha256;
};

// Same public KenLM models & SHA-256 checksums as ibus-setup-hkrime.
inline constexpr PublicModelSpec kPublicModels[2] = {
    {
        "hakka.klm",
        L"客语文法模型",
        L"客",
        0x2E9E6Bu,
        L"1.2 MB",
        L"https://github.com/hazukieq/hkrime-ibus/releases/download/v1.6.0/hakka.klm",
        "d68d88f5ef47d7b680efdb3dc445bd359e6479aa9610433a45a42cf5e5d2dc5a",
    },
    {
        "zh-hans.klm",
        L"通用汉语文法模型",
        L"汉",
        0xE05A47u,
        L"14 MB",
        L"https://github.com/hazukieq/hkrime-ibus/releases/download/v1.6.0/zh-hans.klm",
        "d5705a8f8efa41733f75ec4a61ee76331ca634150ff01ff5c3c5892a2b84ffbf",
    },
};

struct DownloadResult {
  bool ok = false;
  std::wstring error;
};

// Downloads `url` to `dest_path` atomically (via `.part`), verifies SHA-256
// using Windows BCrypt, and reports progress (0.0..1.0) on the worker thread.
DownloadResult DownloadAndVerifyFile(
    const std::wstring& url,
    const std::wstring& dest_path,
    const std::string& expected_sha256,
    const std::function<void(float fraction, uint64_t received, uint64_t total)>& on_progress,
    const std::atomic<bool>* cancel = nullptr);

// Copies bundled `data/` (schemas, dicts, conv) next to HkrimeServer.exe into
// `user_dir`, preserving existing userdb/config files.
bool InstallBundledDataToUserDir(const std::string& user_dir, std::wstring* out_error = nullptr);

// Checks whether HkrimeTsf.dll COM CLSID is registered in the Windows registry.
bool IsTsfRegistered();

}  // namespace hkrime::win
