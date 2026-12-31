#include "common/model_downloader.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace hkrime::win {
namespace {

std::string BytesToHexLower(const uint8_t* data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0xF]);
    out.push_back(kHex[data[i] & 0xF]);
  }
  return out;
}

bool ComputeFileSha256(const std::filesystem::path& path, std::string* out_hex) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
    return false;
  }
  DWORD obj_len = 0, cb_data = 0;
  if (::BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
                          sizeof(obj_len), &cb_data, 0) != 0) {
    ::BCryptCloseAlgorithmProvider(alg, 0);
    return false;
  }
  std::vector<uint8_t> hash_obj(obj_len);
  if (::BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) != 0) {
    ::BCryptCloseAlgorithmProvider(alg, 0);
    return false;
  }

  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) {
    ::BCryptDestroyHash(hash);
    ::BCryptCloseAlgorithmProvider(alg, 0);
    return false;
  }
  std::vector<char> buf(65536);
  bool ok = true;
  while (ifs) {
    ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = ifs.gcount();
    if (got > 0) {
      if (::BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()),
                           static_cast<ULONG>(got), 0) != 0) {
        ok = false;
        break;
      }
    }
  }
  uint8_t digest[32]{};
  if (ok) {
    ok = (::BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0);
  }
  ::BCryptDestroyHash(hash);
  ::BCryptCloseAlgorithmProvider(alg, 0);
  if (ok && out_hex) *out_hex = BytesToHexLower(digest, sizeof(digest));
  return ok;
}

std::filesystem::path ExeDirectory() {
  wchar_t buf[MAX_PATH] = {};
  DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return std::filesystem::path(buf).parent_path();
}

}  // namespace

DownloadResult DownloadAndVerifyFile(
    const std::wstring& url,
    const std::wstring& dest_path,
    const std::string& expected_sha256,
    const std::function<void(float fraction, uint64_t received, uint64_t total)>& on_progress,
    const std::atomic<bool>* cancel) {
  DownloadResult res;

  URL_COMPONENTSW uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 1024;
  if (!::WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
    res.error = L"下载地址无效";
    return res;
  }

  HINTERNET session = ::WinHttpOpen(L"HKRIME-Win/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    res.error = L"无法初始化网络连接";
    return res;
  }
  ::WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);

  HINTERNET conn = ::WinHttpConnect(session, host, uc.nPort, 0);
  if (!conn) {
    ::WinHttpCloseHandle(session);
    res.error = L"无法连接下载服务器";
    return res;
  }

  const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET req = ::WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!req) {
    ::WinHttpCloseHandle(conn);
    ::WinHttpCloseHandle(session);
    res.error = L"创建下载请求失败";
    return res;
  }

  DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  ::WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy,
                     sizeof(redirect_policy));

  if (!::WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !::WinHttpReceiveResponse(req, nullptr)) {
    ::WinHttpCloseHandle(req);
    ::WinHttpCloseHandle(conn);
    ::WinHttpCloseHandle(session);
    res.error = L"网络请求失败，请检查网络连接";
    return res;
  }

  DWORD status = 0, status_sz = sizeof(status);
  ::WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz,
                        WINHTTP_NO_HEADER_INDEX);
  if (status < 200 || status >= 300) {
    ::WinHttpCloseHandle(req);
    ::WinHttpCloseHandle(conn);
    ::WinHttpCloseHandle(session);
    res.error = L"服务器返回 HTTP " + std::to_wstring(status);
    return res;
  }

  uint64_t total_bytes = 0;
  wchar_t len_buf[64] = {};
  DWORD len_sz = sizeof(len_buf);
  if (::WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH,
                            WINHTTP_HEADER_NAME_BY_INDEX, len_buf, &len_sz,
                            WINHTTP_NO_HEADER_INDEX)) {
    total_bytes = _wcstoui64(len_buf, nullptr, 10);
  }

  const std::filesystem::path target(dest_path);
  const std::filesystem::path part = std::filesystem::path(dest_path + L".part");
  std::error_code ec;
  std::filesystem::create_directories(target.parent_path(), ec);

  std::ofstream ofs(part, std::ios::binary | std::ios::trunc);
  if (!ofs) {
    ::WinHttpCloseHandle(req);
    ::WinHttpCloseHandle(conn);
    ::WinHttpCloseHandle(session);
    res.error = L"无法写入本地模型文件";
    return res;
  }

  std::vector<char> buf(65536);
  uint64_t received = 0;
  bool io_ok = true;
  for (;;) {
    if (cancel && cancel->load()) {
      io_ok = false;
      res.error = L"下载已取消";
      break;
    }
    DWORD avail = 0;
    if (!::WinHttpQueryDataAvailable(req, &avail)) {
      io_ok = false;
      res.error = L"下载中断";
      break;
    }
    if (avail == 0) break;
    DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
    DWORD got = 0;
    if (!::WinHttpReadData(req, buf.data(), to_read, &got)) {
      io_ok = false;
      res.error = L"读取网络数据失败";
      break;
    }
    if (got == 0) break;
    ofs.write(buf.data(), static_cast<std::streamsize>(got));
    if (!ofs.good()) {
      io_ok = false;
      res.error = L"磁盘写入失败";
      break;
    }
    received += got;
    if (on_progress) {
      float frac = total_bytes > 0
                       ? std::clamp(static_cast<float>(received) / static_cast<float>(total_bytes),
                                    0.0f, 1.0f)
                       : 0.0f;
      on_progress(frac, received, total_bytes);
    }
  }
  ofs.close();
  ::WinHttpCloseHandle(req);
  ::WinHttpCloseHandle(conn);
  ::WinHttpCloseHandle(session);

  if (!io_ok) {
    std::filesystem::remove(part, ec);
    return res;
  }

  if (!expected_sha256.empty()) {
    std::string actual;
    if (!ComputeFileSha256(part, &actual) || actual != expected_sha256) {
      std::filesystem::remove(part, ec);
      res.error = L"SHA-256 校验失败，文件可能已损坏";
      return res;
    }
  }

  if (!::MoveFileExW(part.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(part, ec);
    res.error = L"保存模型文件失败";
    return res;
  }

  res.ok = true;
  return res;
}

bool InstallBundledDataToUserDir(const std::string& user_dir, std::wstring* out_error) {
  std::error_code ec;
  const std::filesystem::path dst(user_dir);
  std::filesystem::create_directories(dst, ec);

  const std::filesystem::path exe_dir = ExeDirectory();
  const std::filesystem::path candidates[] = {
      exe_dir / "data",
      exe_dir.parent_path() / "data",
  };
  std::filesystem::path src;
  for (const auto& c : candidates) {
    if (std::filesystem::is_directory(c / "schemas", ec)) {
      src = c;
      break;
    }
  }
  if (src.empty()) {
    // No external bundle next to exe; if schemas already exist in user_dir, still allow redeploy.
    if (std::filesystem::is_directory(dst / "schemas", ec)) return true;
    if (out_error) *out_error = L"未找到内置方案包（data\\schemas）";
    return false;
  }

  for (const char* sub : {"schemas", "dicts", "conv", "assoc", "translit", "ja_dicts", "models"}) {
    const std::filesystem::path s = src / sub;
    if (!std::filesystem::is_directory(s, ec)) continue;
    std::filesystem::copy(s, dst / sub,
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing,
                          ec);
    if (ec) {
      if (out_error) *out_error = L"复制内置词典与方案失败";
      return false;
    }
  }
  const std::filesystem::path sp_src = src / "scoring_profile.toml";
  if (std::filesystem::is_regular_file(sp_src, ec)) {
    std::filesystem::copy_file(sp_src, dst / "scoring_profile.toml",
                               std::filesystem::copy_options::overwrite_existing, ec);
  }
  return true;
}

bool IsTsfRegistered() {
  HKEY key = nullptr;
  // kClsidString = {6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}
  const LONG rc = ::RegOpenKeyExW(
      HKEY_CLASSES_ROOT,
      L"CLSID\\{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}\\InprocServer32",
      0, KEY_READ, &key);
  if (rc == ERROR_SUCCESS && key) {
    ::RegCloseKey(key);
    return true;
  }
  return false;
}

}  // namespace hkrime::win
