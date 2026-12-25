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

// Same public models & SHA-256 checksums as hkrime-setup (hosted in hazukieq/hkrime-model).
inline constexpr PublicModelSpec kPublicModels[4] = {
    {
        "hakka.klm",
        L"客语文法模型",
        L"客",
        0x2E9E6Bu,
        L"1.2 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/hakka.klm",
        "d68d88f5ef47d7b680efdb3dc445bd359e6479aa9610433a45a42cf5e5d2dc5a",
    },
    {
        "zh-hans.klm",
        L"通用汉语文法模型",
        L"汉",
        0xE05A47u,
        L"14 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/zh-hans.klm",
        "d5705a8f8efa41733f75ec4a61ee76331ca634150ff01ff5c3c5892a2b84ffbf",
    },
    {
        "zh-hans_tlm.bin",
        L"通用汉语神经模型",
        L"汉",
        0x3B82F6u,
        L"7.6 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/zh-hans_tlm.bin",
        "7897296ff99223eb3bd5524262eb129de7037739cc9004284d741b772ec457ec",
    },
    {
        "hkhw.bin",
        L"手写识别模型",
        L"写",
        0xF59E0Bu,
        L"6.1 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/hkhw.bin",
        "1650f745c6cb446520caff63a2864118ee0f8e290a59d77505b0f00beddaae10",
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
