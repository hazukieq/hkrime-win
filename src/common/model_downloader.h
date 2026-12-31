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
  bool is_zip_pack = false;
  const char* installed_marker = nullptr;  // Relative to user_dir when is_zip_pack == true
};

// Same public models & SHA-256 checksums as hkrime-setup (hosted in hazukieq/hkrime-model).
inline constexpr PublicModelSpec kPublicModels[4] = {
    {
        "zh-hans.klm",
        L"通用汉语文法模型",
        L"汉",
        0xE05A47u,
        L"18.2 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/zh-hans.klm",
        "ad5888f183c862b535016408a8359fb035ce612f178d4c55649e3c993be34a07",
        false,
        nullptr,
    },
    {
        "zh-hans_tlm.bin",
        L"通用汉语神经模型",
        L"汉",
        0x3B82F6u,
        L"7.6 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/zh-hans_tlm.bin",
        "6cb577e9dae7e91ff0ebb3be026f78962ac35016f36dfb415d3fd9618fd4219a",
        false,
        nullptr,
    },
    {
        "hkhw.bin",
        L"手写识别模型",
        L"写",
        0xF59E0Bu,
        L"6.1 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/hkhw.bin",
        "1650f745c6cb446520caff63a2864118ee0f8e290a59d77505b0f00beddaae10",
        false,
        nullptr,
    },
    {
        "ja-schema-pack.zip",
        L"日语完整方案包（Mozc 词典 + 语法矩阵）",
        L"日",
        0x10B981u,
        L"20.1 MB",
        L"https://github.com/hazukieq/hkrime-model/releases/latest/download/ja-schema-pack.zip",
        "dfb8e3c00b0ba43df353dc0d5c8f7c4738a2851ed53c91e2b590f512132cf17c",
        true,
        "models/ja_conn.hkconn",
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
