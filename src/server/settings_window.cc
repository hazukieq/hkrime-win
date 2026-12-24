#include "server/settings_window.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <thread>

#include "common/config.h"
#include "common/model_downloader.h"
#include "common/schema_meta.h"

namespace hkrime::win {
namespace {

constexpr wchar_t kSettingsWndClass[] = L"HkrimeSettingsWindow";
constexpr float kWinW = 860.0f;
constexpr float kWinH = 660.0f;
constexpr float kSidebarW = 194.0f;
constexpr float kContentX = 222.0f;
constexpr float kContentW = 612.0f;
constexpr float kFooterY = kWinH - 52.0f;
constexpr float kContentBottom = kWinH - 16.0f;

enum ControlId : int {
  kCtrlNone = 0,
  kCtrlNavBase = 1000,
  kCtrlMin = 1010,
  kCtrlClose = 1011,

  kCtrlSimp = 1100,
  kCtrlTrad = 1101,
  kCtrlEmoji = 1102,
  kCtrlKaomoji = 1103,
  kCtrlCustomPhrase = 1104,
  kCtrlOpenDir = 1105,
  kCtrlResourceSchemes = 1106,
  kCtrlResourceModels = 1107,

  kCtrlHoriz = 1200,
  kCtrlVert = 1201,
  kCtrlCommentAuto = 1202,
  kCtrlCommentOff = 1208,
  kCtrlCommentShow = 1209,
  kCtrlPageDec = 1203,
  kCtrlPageInc = 1204,
  kCtrlInline = 1205,
  kCtrlPreComp = 1206,
  kCtrlPrePrev = 1207,

  kCtrlModeAuto = 1300,
  kCtrlModeLight = 1301,
  kCtrlModeDark = 1302,
  kCtrlRefreshThemes = 1310,
  kCtrlOpenThemesDir = 1311,

  kCtrlRefreshSchemas = 1530,
  kCtrlBack = 1531,
  kCtrlDetailEnable = 1540,
  kCtrlDetailTableAutoSelect = 1541,
  kCtrlDetailTableCompletion = 1542,
  kCtrlDetailMaxLen = 1543,
  kCtrlDetailGrammar = 1544,
  kCtrlDetailUse = 1545,

  kCtrlDeploy = 1600,
  kCtrlOpenModelsDir = 1601,
  kCtrlObInstallSchemas = 1602,
  kCtrlObRegisterTsf = 1603,
  kCtrlObGotoThemes = 1604,
  kCtrlObDownloadAll = 1605,
  kCtrlObDownloadModelBase = 1610,
  kCtrlApply = 1700,

  kCtrlPopupBackdrop = 1800,
  kCtrlPopupClose = 1801,

  // Dynamic ranges: kept strictly non-overlapping (each range holds up to 200 items).
  kCtrlSchemaRowBase = 2000,
  kCtrlSchemaUseBase = 2200,
  kCtrlSchemaSwitchBase = 2400,
  kCtrlThemeBase = 2600,
};

constexpr UINT kWmOnboardingUpdate = WM_APP + 20;
constexpr UINT kWmOnboardingDone = WM_APP + 21;
constexpr UINT kWmExternalRefresh = WM_APP + 22;
constexpr UINT kWmDeployDone = WM_APP + 23;

D2D1_COLOR_F RgbColor(uint32_t rgb, float alpha = 1.0f) {
  return D2D1::ColorF(
      static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
      static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
      static_cast<float>(rgb & 0xFF) / 255.0f,
      alpha);
}

D2D1_ROUNDED_RECT RoundRect(float x, float y, float w, float h, float r) {
  return D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r);
}

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string UserDirUtf8(const SettingsCallbacks& cb) {
  if (!cb.get_user_dir_w) return {};
  return WideToUtf8(cb.get_user_dir_w());
}

std::vector<std::filesystem::path> ListModelPaths(const std::string& user_dir) {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::path(user_dir) / "models";
  if (!std::filesystem::exists(dir, ec)) return out;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::wstring name = entry.path().filename().wstring();
    if (name.size() >= 5 && name.compare(name.size() - 5, 5, L".part") == 0) continue;
    out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::wstring ModelDisplayName(const std::wstring& filename) {
  if (filename == L"hakka.klm") return L"客语文法模型";
  if (filename == L"zh-hans.klm") return L"通用汉语文法模型";
  if (filename == L"hakka_nlm.bin") return L"客语神经模型";
  if (filename == L"zh-hans_tlm.bin") return L"通用汉语神经模型";
  if (filename == L"hkhw.bin") return L"手写识别模型";
  return filename;
}

std::wstring FormatFileSize(uintmax_t bytes) {
  wchar_t buf[64];
  if (bytes >= 1024ull * 1024ull) {
    ::swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024ull) {
    ::swprintf_s(buf, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    ::swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
  }
  return buf;
}

bool HasEnabled(const AppConfig& cfg, const std::string& id) {
  return std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), id) !=
         cfg.enabled_schemas.end();
}

void SetEnabled(AppConfig& cfg, const std::string& id, bool enabled) {
  auto it = std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), id);
  if (enabled && it == cfg.enabled_schemas.end()) cfg.enabled_schemas.push_back(id);
  if (!enabled && it != cfg.enabled_schemas.end()) cfg.enabled_schemas.erase(it);
}

SchemaPrefs& EnsurePrefs(AppConfig& cfg, const std::string& id) {
  return cfg.schemas[id];
}

bool EffectiveTableAuto(const SchemaMeta& meta, const AppConfig& cfg, const std::string& id) {
  auto it = cfg.schemas.find(id);
  if (it != cfg.schemas.end() && it->second.auto_select.has_value()) return *it->second.auto_select;
  return meta.has_table ? meta.table_auto_select : false;
}

bool EffectiveTableCompletion(const SchemaMeta& meta, const AppConfig& cfg, const std::string& id) {
  auto it = cfg.schemas.find(id);
  if (it != cfg.schemas.end() && it->second.completion.has_value()) return *it->second.completion;
  return meta.has_table ? meta.table_completion : true;
}

int EffectiveMaxCodeLength(const SchemaMeta& meta, const AppConfig& cfg, const std::string& id) {
  auto it = cfg.schemas.find(id);
  if (it != cfg.schemas.end() && it->second.max_code_length.has_value()) {
    return *it->second.max_code_length;
  }
  return meta.has_table ? meta.table_max_code_length : 0;
}

bool EffectiveGrammar(const SchemaMeta& /*meta*/, const AppConfig& cfg, const std::string& id) {
  auto it = cfg.schemas.find(id);
  if (it != cfg.schemas.end() && it->second.grammar.has_value()) return *it->second.grammar;
  return cfg.grammar;
}

}  // namespace

SettingsWindow::~SettingsWindow() { Close(); }

void SettingsWindow::Show(HINSTANCE hinst, SettingsCallbacks cb, int initial_page) {
  hinst_ = hinst;
  cb_ = std::move(cb);
  if (initial_page >= 0 && initial_page < 5) {
    cur_page_ = initial_page;
    detail_schema_id_.clear();
    resource_popup_ = 0;
  }

  if (hwnd_ && ::IsWindow(hwnd_)) {
    if (!dirty_) ReloadFromCallbacks();
    ::ShowWindow(hwnd_, SW_RESTORE);
    ::SetForegroundWindow(hwnd_);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }

  if (!d2d_factory_) {
    if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_))) return;
  }
  if (!dw_factory_) {
    if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(&dw_factory_)))) {
      return;
    }
  }

  auto mk = [&](const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size,
                const wchar_t* locale, IDWriteTextFormat** out) {
    if (*out) return;
    if (SUCCEEDED(dw_factory_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                DWRITE_FONT_STRETCH_NORMAL, size, locale, out)) &&
        *out) {
      (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
  };
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 23.0f, L"zh-CN", &fmt_title_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 12.0f, L"zh-CN", &fmt_subtitle_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.5f, L"zh-CN", &fmt_section_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 13.5f, L"zh-CN", &fmt_body_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.5f, L"zh-CN", &fmt_body_bold_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 11.5f, L"zh-CN", &fmt_small_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 11.5f, L"zh-CN", &fmt_small_wrap_);
  if (fmt_small_wrap_) {
    fmt_small_wrap_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    fmt_small_wrap_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
  }
  mk(L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD, 17.0f, L"en-US", &fmt_brand_);
  mk(L"Segoe MDL2 Assets", DWRITE_FONT_WEIGHT_NORMAL, 13.0f, L"en-US", &fmt_icon_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 15.0f, L"zh-CN", &fmt_preview_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 11.5f, L"zh-CN", &fmt_preview_sm_);
  mk(L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, 21.0f, L"zh-CN", &fmt_large_);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
  wc.lpfnWndProc = &SettingsWindow::WndProc;
  wc.hInstance = hinst_;
  wc.hIcon = ::LoadIconW(hinst_, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kSettingsWndClass;
  ::RegisterClassExW(&wc);

  dpi_ = static_cast<int>(::GetDpiForSystem());
  if (dpi_ <= 0) dpi_ = 96;
  const int w_px = static_cast<int>(DipToPx(kWinW));
  const int h_px = static_cast<int>(DipToPx(kWinH));

  POINT cursor{};
  ::GetCursorPos(&cursor);
  HMONITOR mon = ::MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  RECT work{0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
  if (::GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
  const int wx = work.left + ((work.right - work.left) - w_px) / 2;
  const int wy = work.top + ((work.bottom - work.top) - h_px) / 2;

  hwnd_ = ::CreateWindowExW(
      WS_EX_APPWINDOW,
      kSettingsWndClass,
      L"HKRIME 设置",
      WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
      wx, wy, w_px, h_px,
      nullptr, nullptr, hinst_, this);
  if (!hwnd_) return;

  const UINT win_dpi = ::GetDpiForWindow(hwnd_);
  if (win_dpi > 0 && static_cast<int>(win_dpi) != dpi_) {
    dpi_ = static_cast<int>(win_dpi);
  }
  const int final_w = std::min<int>(static_cast<int>(DipToPx(kWinW)), work.right - work.left - 16);
  const int final_h = std::min<int>(static_cast<int>(DipToPx(kWinH)), work.bottom - work.top - 16);
  const int final_x = work.left + std::max<int>(0, ((work.right - work.left) - final_w) / 2);
  const int final_y = work.top + std::max<int>(0, ((work.bottom - work.top) - final_h) / 2);
  ::SetWindowPos(hwnd_, nullptr, final_x, final_y, final_w, final_h, SWP_NOZORDER | SWP_NOACTIVATE);

  DWORD pref = 2;
  ::DwmSetWindowAttribute(hwnd_, 33, &pref, sizeof(pref));

  dirty_ = false;
  ReloadFromCallbacks();
  ::ShowWindow(hwnd_, SW_SHOW);
  ::UpdateWindow(hwnd_);
  ::SetForegroundWindow(hwnd_);
}

void SettingsWindow::Close() {
  ob_cancel_.store(true);
  DiscardRenderTarget();
  if (fmt_large_) { fmt_large_->Release(); fmt_large_ = nullptr; }
  if (fmt_preview_sm_) { fmt_preview_sm_->Release(); fmt_preview_sm_ = nullptr; }
  if (fmt_preview_) { fmt_preview_->Release(); fmt_preview_ = nullptr; }
  if (fmt_icon_) { fmt_icon_->Release(); fmt_icon_ = nullptr; }
  if (fmt_brand_) { fmt_brand_->Release(); fmt_brand_ = nullptr; }
  if (fmt_small_wrap_) { fmt_small_wrap_->Release(); fmt_small_wrap_ = nullptr; }
  if (fmt_small_) { fmt_small_->Release(); fmt_small_ = nullptr; }
  if (fmt_body_bold_) { fmt_body_bold_->Release(); fmt_body_bold_ = nullptr; }
  if (fmt_body_) { fmt_body_->Release(); fmt_body_ = nullptr; }
  if (fmt_section_) { fmt_section_->Release(); fmt_section_ = nullptr; }
  if (fmt_subtitle_) { fmt_subtitle_->Release(); fmt_subtitle_ = nullptr; }
  if (fmt_title_) { fmt_title_->Release(); fmt_title_ = nullptr; }
  if (dw_factory_) { dw_factory_->Release(); dw_factory_ = nullptr; }
  if (d2d_factory_) { d2d_factory_->Release(); d2d_factory_ = nullptr; }
  if (hwnd_ && ::IsWindow(hwnd_)) ::DestroyWindow(hwnd_);
  hwnd_ = nullptr;
}

void SettingsWindow::RefreshFromConfig() {
  ReloadFromCallbacks();
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::PostRefresh() {
  if (hwnd_ && ::IsWindow(hwnd_)) {
    ::PostMessageW(hwnd_, kWmExternalRefresh, 0, 0);
  }
}

void SettingsWindow::ReloadFromCallbacks(bool reload_meta) {
  if (cb_.get_config) cfg_ = cb_.get_config();
  SyncSchemasFromCallbacks(reload_meta);
  RefreshCachedResources();
  if (!detail_schema_id_.empty()) {
    auto it = schema_metas_.find(detail_schema_id_);
    if (it != schema_metas_.end()) {
      detail_meta_ = it->second;
    } else {
      const std::string path =
          UserDirUtf8(cb_) + "/schemas/" + detail_schema_id_ + ".toml";
      detail_meta_ = LoadSchemaMeta(path);
    }
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::RefreshCachedResources() {
  cached_sys_dark_ = IsWindowsDarkMode();
  cached_tsf_ok_ = IsTsfRegistered();
  const std::string user_dir = UserDirUtf8(cb_);
  std::error_code ec;
  cached_schemas_ok_ =
      std::filesystem::is_regular_file(std::filesystem::path(user_dir) / "schemas" / "hakka.toml", ec) &&
      std::filesystem::is_regular_file(std::filesystem::path(user_dir) / "schemas" / "rime_ice.toml", ec);
  for (int i = 0; i < 2; ++i) {
    const std::filesystem::path mp =
        std::filesystem::path(user_dir) / "models" / kPublicModels[i].filename;
    cached_model_ok_[i] = std::filesystem::is_regular_file(mp, ec);
    cached_model_sz_[i] = cached_model_ok_[i] ? std::filesystem::file_size(mp, ec) : 0;
  }
  cached_model_paths_ = ListModelPaths(user_dir);
}

void SettingsWindow::SyncSchemasFromCallbacks(bool reload_meta) {
  if (!cb_.list_schemas) return;
  schemas_ = cb_.list_schemas();
  const std::string user_dir = UserDirUtf8(cb_);
  if (reload_meta) schema_metas_.clear();
  for (auto& s : schemas_) {
    s.enabled = HasEnabled(cfg_, s.id);
    s.active = (cfg_.active_schema == s.id);
    if (reload_meta || schema_metas_.find(s.id) == schema_metas_.end()) {
      schema_metas_[s.id] = LoadSchemaMeta(user_dir + "/schemas/" + s.id + ".toml");
    }
  }
  // Keep a stable order (supported first, then alphabetical by id) so toggling
  // enable/disable or switching active schema never makes rows jump under the cursor.
  std::sort(schemas_.begin(), schemas_.end(), [](const SchemaListEntry& a, const SchemaListEntry& b) {
    if ((a.support_level == 0) != (b.support_level == 0)) {
      return (a.support_level != 0) > (b.support_level != 0);
    }
    return a.id < b.id;
  });
}

void SettingsWindow::StartDeployAsync(bool full, const std::wstring& done_toast) {
  if (!cb_.trigger_deploy) {
    ReloadFromCallbacks(true);
    if (!done_toast.empty()) SetToast(done_toast);
    return;
  }
  if (deploy_busy_.exchange(true)) return;
  {
    std::lock_guard<std::mutex> lk(ob_mu_);
    deploy_done_toast_ = done_toast;
  }
  SetToast(full ? L"正在重新部署词典…" : L"正在刷新方案…");
  HWND target_hwnd = hwnd_;
  auto deploy_fn = cb_.trigger_deploy;
  std::thread([this, full, target_hwnd, deploy_fn = std::move(deploy_fn)]() {
    deploy_fn(full);
    deploy_busy_.store(false);
    if (target_hwnd && ::IsWindow(target_hwnd)) {
      ::PostMessageW(target_hwnd, kWmDeployDone, 0, 0);
    }
  }).detach();
}

void SettingsWindow::ApplyConfigChange() {
  if (cb_.apply_config) {
    cb_.apply_config(cfg_);
    dirty_ = false;
  } else {
    dirty_ = true;
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::ApplyThemeChange() {
  if (cb_.apply_theme) cb_.apply_theme(cfg_.color_scheme, cfg_.color_mode);
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::SetToast(const std::wstring& msg) {
  toast_text_ = msg;
  toast_until_ = ::GetTickCount64() + 2400;
  if (hwnd_) {
    ::SetTimer(hwnd_, 1, 150, nullptr);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
  }
}

void SettingsWindow::ShowSchemaDetail(const std::string& id) {
  detail_schema_id_ = id;
  detail_scroll_ = 0.0f;
  detail_max_scroll_ = 0.0f;
  const std::string path = UserDirUtf8(cb_) + "/schemas/" + id + ".toml";
  detail_meta_ = LoadSchemaMeta(path);
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

const SchemaMeta& SettingsWindow::CurrentSchemaMeta() const {
  return detail_meta_;
}

bool SettingsWindow::EnsureRenderTarget() {
  if (rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  ::GetClientRect(hwnd_, &rc);
  const D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                                     static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(),
          D2D1::HwndRenderTargetProperties(hwnd_, sz),
          &rt_))) {
    return false;
  }
  rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
  rt_->CreateSolidColorBrush(RgbColor(0x000000, 1.0f), &solid_brush_);
  LoadBrandIcon();
  return true;
}

void SettingsWindow::DiscardRenderTarget() {
  if (solid_brush_) {
    solid_brush_->Release();
    solid_brush_ = nullptr;
  }
  if (brand_icon_) {
    brand_icon_->Release();
    brand_icon_ = nullptr;
  }
  if (rt_) {
    rt_->Release();
    rt_ = nullptr;
  }
}

void SettingsWindow::LoadBrandIcon() {
  if (!rt_ || brand_icon_) return;
  HINSTANCE hi = hinst_ ? hinst_ : ::GetModuleHandleW(nullptr);
  UINT px = static_cast<UINT>(DipToPx(40.0f));
  if (px < 16) px = 40;
  HICON icon = static_cast<HICON>(
      ::LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, static_cast<int>(px),
                   static_cast<int>(px), LR_DEFAULTCOLOR));
  if (!icon) icon = ::LoadIconW(hi, MAKEINTRESOURCEW(1));
  if (!icon) return;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = static_cast<LONG>(px);
  bmi.bmiHeader.biHeight = -static_cast<LONG>(px);
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP hbmp = ::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!hbmp || !bits) {
    ::DestroyIcon(icon);
    return;
  }
  HDC hdc = ::CreateCompatibleDC(nullptr);
  HGDIOBJ old = ::SelectObject(hdc, hbmp);
  ::DrawIconEx(hdc, 0, 0, icon, static_cast<int>(px), static_cast<int>(px), 0, nullptr, DI_NORMAL);
  ::SelectObject(hdc, old);
  ::DeleteDC(hdc);
  ::DestroyIcon(icon);

  auto* p = static_cast<uint8_t*>(bits);
  bool any_alpha = false;
  for (UINT i = 0; i < px * px; ++i) {
    if (p[i * 4 + 3] != 0) {
      any_alpha = true;
      break;
    }
  }
  for (UINT i = 0; i < px * px; ++i) {
    uint8_t& a = p[i * 4 + 3];
    if (!any_alpha) a = 255;
    const uint32_t alpha = a;
    p[i * 4 + 0] = static_cast<uint8_t>((p[i * 4 + 0] * alpha) / 255u);
    p[i * 4 + 1] = static_cast<uint8_t>((p[i * 4 + 1] * alpha) / 255u);
    p[i * 4 + 2] = static_cast<uint8_t>((p[i * 4 + 2] * alpha) / 255u);
  }
  const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f);
  rt_->CreateBitmap(D2D1::SizeU(px, px), p, px * 4, &props, &brand_icon_);
  ::DeleteObject(hbmp);
}

void SettingsWindow::AddHit(int id, float x, float y, float w, float h) {
  hits_.push_back({id, D2D1::RectF(x, y, x + w, y + h)});
}

int SettingsWindow::HitTest(float dip_x, float dip_y) const {
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    const auto& r = it->rect;
    if (dip_x >= r.left && dip_x <= r.right && dip_y >= r.top && dip_y <= r.bottom) {
      return it->id;
    }
  }
  return kCtrlNone;
}

void SettingsWindow::FillRound(float x, float y, float w, float h, float radius,
                               uint32_t rgb, float alpha) {
  if (!rt_ || !solid_brush_ || w <= 0.0f || h <= 0.0f) return;
  solid_brush_->SetColor(RgbColor(rgb, alpha));
  rt_->FillRoundedRectangle(RoundRect(x, y, w, h, radius), solid_brush_);
}

void SettingsWindow::FillGradientRound(float x, float y, float w, float h, float radius,
                                       uint32_t rgb0, float alpha0,
                                       uint32_t rgb1, float alpha1, bool vertical) {
  if (!rt_ || w <= 0.0f || h <= 0.0f) return;
  D2D1_GRADIENT_STOP stops[2] = {
      {0.0f, RgbColor(rgb0, alpha0)},
      {1.0f, RgbColor(rgb1, alpha1)},
  };
  ID2D1GradientStopCollection* col = nullptr;
  if (FAILED(rt_->CreateGradientStopCollection(stops, 2, &col)) || !col) return;
  ID2D1LinearGradientBrush* br = nullptr;
  D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES props = D2D1::LinearGradientBrushProperties(
      D2D1::Point2F(x, y),
      vertical ? D2D1::Point2F(x, y + h) : D2D1::Point2F(x + w, y + h * 0.25f));
  if (SUCCEEDED(rt_->CreateLinearGradientBrush(props, col, &br)) && br) {
    rt_->FillRoundedRectangle(RoundRect(x, y, w, h, radius), br);
    br->Release();
  }
  col->Release();
}

void SettingsWindow::DrawBannerArt(float x, float y, float w, float h, int kind) {
  if (!rt_) return;
  rt_->PushAxisAlignedClip(D2D1::RectF(x, y, x + w, y + h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  if (kind == 1) {
    // Scheme banner art: tilted white "客" keycap + blue "拼" keycap + sparkles (matching ibus-setup-hkrime)
    const float kx = x + w - 168.0f;
    const float ky = y + 26.0f;
    D2D1::Matrix3x2F old_tf;
    rt_->GetTransform(&old_tf);
    FillRound(kx - 14.0f, ky + 6.0f, 10.0f, 10.0f, 5.0f, 0xF59E0Bu, 0.95f);
    FillRound(kx - 22.0f, ky + 56.0f, 7.0f, 7.0f, 3.5f, 0x559FF7u, 0.85f);
    FillRound(kx + 114.0f, ky + 66.0f, 9.0f, 9.0f, 4.5f, 0x22AD76u, 0.9f);
    rt_->SetTransform(D2D1::Matrix3x2F::Rotation(-9.0f, D2D1::Point2F(kx + 28.0f, ky + 38.0f)) * old_tf);
    FillRound(kx + 2.0f, ky + 16.0f, 56.0f, 56.0f, 13.0f, 0xCBD5E1u, 0.7f);
    FillRound(kx, ky + 12.0f, 56.0f, 56.0f, 13.0f, 0xFFFFFFu, 0.97f);
    DrawText(L"客", kx, ky + 12.0f, 56.0f, 56.0f, fmt_large_, 0x2563EBu,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->SetTransform(D2D1::Matrix3x2F::Rotation(8.0f, D2D1::Point2F(kx + 82.0f, ky + 34.0f)) * old_tf);
    FillRound(kx + 56.0f, ky + 10.0f, 56.0f, 56.0f, 13.0f, 0x1D4ED8u, 0.65f);
    FillGradientRound(kx + 54.0f, ky + 6.0f, 56.0f, 56.0f, 13.0f, 0x55B3FFu, 1.0f, 0x1876E6u, 1.0f, true);
    DrawText(L"拼", kx + 54.0f, ky + 6.0f, 56.0f, 56.0f, fmt_large_, 0xFFFFFFu,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->SetTransform(old_tf);
  } else if (kind == 0) {
    FillRound(x + w - 140.0f, y + 62.0f, 110.0f, 38.0f, 19.0f, 0xFFFFFFu, dark_ui_ ? 0.14f : 0.62f);
    FillRound(x + w - 95.0f, y + 36.0f, 62.0f, 34.0f, 17.0f, 0xFFFFFFu, dark_ui_ ? 0.18f : 0.72f);
    FillRound(x + w - 190.0f, y + 84.0f, 78.0f, 26.0f, 13.0f, 0xFFFFFFu, dark_ui_ ? 0.12f : 0.45f);
  } else if (kind == 3) {
    FillRound(x + w - 140.0f, y + 18.0f, 56.0f, 56.0f, 28.0f, 0xA28DFFu, 0.45f);
    FillRound(x + w - 102.0f, y + 46.0f, 54.0f, 54.0f, 27.0f, 0xFF92B1u, 0.50f);
    FillRound(x + w - 64.0f, y + 20.0f, 44.0f, 44.0f, 22.0f, 0x55B3FFu, 0.45f);
  } else if (kind == 4) {
    FillRound(x + w - 130.0f, y + 16.0f, 64.0f, 64.0f, 32.0f, 0x2CCDA5u, 0.30f);
    FillRound(x + w - 82.0f, y + 44.0f, 52.0f, 52.0f, 26.0f, 0x509DFFu, 0.30f);
  }
  rt_->PopAxisAlignedClip();
}

void SettingsWindow::StrokeRound(float x, float y, float w, float h, float radius,
                                 uint32_t rgb, float width, float alpha) {
  if (!rt_ || !solid_brush_ || w <= 0.0f || h <= 0.0f) return;
  solid_brush_->SetColor(RgbColor(rgb, alpha));
  rt_->DrawRoundedRectangle(RoundRect(x, y, w, h, radius), solid_brush_, width);
}

void SettingsWindow::DrawCard(float x, float y, float w, float h) {
  FillRound(x, y, w, h, 12.0f, c_card_, 1.0f);
  StrokeRound(x, y, w, h, 12.0f, c_border_, 1.0f, 1.0f);
}

void SettingsWindow::DrawText(const std::wstring& text, float x, float y, float w, float h,
                              IDWriteTextFormat* fmt, uint32_t rgb,
                              DWRITE_TEXT_ALIGNMENT align,
                              DWRITE_PARAGRAPH_ALIGNMENT valign, float alpha) {
  if (!rt_ || !dw_factory_ || !fmt || text.empty() || w <= 0.0f || h <= 0.0f) return;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                           fmt, w, h, &layout)) ||
      !layout) {
    return;
  }
  layout->SetTextAlignment(align);
  layout->SetParagraphAlignment(valign);
  DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
  IDWriteInlineObject* ellipsis = nullptr;
  if (SUCCEEDED(dw_factory_->CreateEllipsisTrimmingSign(fmt, &ellipsis)) && ellipsis) {
    layout->SetTrimming(&trimming, ellipsis);
  }
  if (solid_brush_) {
    solid_brush_->SetColor(RgbColor(rgb, alpha));
    rt_->DrawTextLayout(
        D2D1::Point2F(x, y), layout, solid_brush_,
        D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  }
  if (ellipsis) ellipsis->Release();
  layout->Release();
}

float SettingsWindow::MeasureTextHeight(const std::wstring& text, float width,
                                        IDWriteTextFormat* fmt) const {
  if (text.empty() || width <= 0.0f || !dw_factory_ || !fmt) return 0.0f;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                           width, 10000.0f, &layout)) ||
      !layout) {
    return 0.0f;
  }
  DWRITE_TEXT_METRICS metrics{};
  layout->GetMetrics(&metrics);
  layout->Release();
  return std::ceil(metrics.height);
}

void SettingsWindow::DrawToggle(float x, float y, bool on) {
  const float w = 44.0f;
  const float h = 24.0f;
  FillRound(x, y, w, h, 12.0f, on ? c_accent_ : c_toggle_off_, 1.0f);
  const float cx = on ? (x + w - 12.0f) : (x + 12.0f);
  const float cy = y + h / 2.0f;
  if (rt_ && solid_brush_) {
    solid_brush_->SetColor(RgbColor(0xFFFFFF, 1.0f));
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.5f, 8.5f), solid_brush_);
  }
}

void SettingsWindow::DrawSegmented(float x, float y, float w, float h,
                                   const std::vector<std::wstring>& opts, int selected,
                                   const std::vector<int>& hit_ids, bool disabled) {
  if (opts.empty()) return;
  FillRound(x, y, w, h, h / 2.0f, c_control_, disabled ? 0.45f : 1.0f);
  const float segw = w / static_cast<float>(opts.size());
  for (size_t i = 0; i < opts.size(); ++i) {
    const float sx = x + static_cast<float>(i) * segw;
    const bool cur = (static_cast<int>(i) == selected);
    if (cur) {
      FillRound(sx + 2.0f, y + 2.0f, segw - 4.0f, h - 4.0f, (h - 4.0f) / 2.0f,
                c_accent_, disabled ? 0.35f : 1.0f);
    }
    DrawText(opts[i], sx, y, segw, h, cur ? fmt_body_bold_ : fmt_body_,
             cur ? 0xFFFFFFu : c_text2_, DWRITE_TEXT_ALIGNMENT_CENTER,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER, disabled ? 0.5f : 1.0f);
    if (!disabled && i < hit_ids.size() && hit_ids[i] != 0) {
      AddHit(hit_ids[i], sx, y, segw, h);
    }
  }
}

void SettingsWindow::DrawStepper(float x, float y, int value, int dec_id, int inc_id) {
  const float bw = 32.0f;
  const float bh = 32.0f;
  FillRound(x, y, bw, bh, 8.0f, c_control_, 1.0f);
  DrawText(L"\uE738", x, y, bw, bh, fmt_icon_, c_text_, DWRITE_TEXT_ALIGNMENT_CENTER,
           DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(dec_id, x, y, bw, bh);
  DrawText(std::to_wstring(value), x + bw, y, 40.0f, bh, fmt_body_bold_, c_text_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  const float px = x + bw + 40.0f;
  FillRound(px, y, bw, bh, 8.0f, c_control_, 1.0f);
  DrawText(L"\uE710", px, y, bw, bh, fmt_icon_, c_text_, DWRITE_TEXT_ALIGNMENT_CENTER,
           DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(inc_id, px, y, bw, bh);
}

void SettingsWindow::DrawBadge(float x, float y, float w, float h, const std::wstring& glyph,
                               uint32_t bg, uint32_t fg, float radius) {
  uint32_t top = bg, bot = fg;
  if (bg == 0x007AFFu) { top = 0x55B3FFu; bot = 0x1876E6u; }
  else if (bg == 0x8B5CF6u) { top = 0xB48BFAu; bot = 0x8058DDu; }
  else if (bg == 0x2E9E6Bu) { top = 0x41CFA4u; bot = 0x129577u; }
  else if (bg == 0xE05A47u) { top = 0xFF967Du; bot = 0xF05666u; }
  else if (bg == 0xD97706u) { top = 0xFFC451u; bot = 0xF78C0Cu; }
  FillGradientRound(x, y, w, h, radius, top, 1.0f, bot, 1.0f, true);
  DrawText(glyph, x, y, w, h, fmt_body_bold_, 0xFFFFFFu, DWRITE_TEXT_ALIGNMENT_CENTER,
           DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}

void SettingsWindow::DrawMiniCandidate(float x, float y, float w, float h, const ThemePalette& pal,
                                       bool horizontal, const std::string& comment_mode,
                                       int page_size, bool preview_style, float scale) {
  FillRound(x, y, w, h, 8.0f * scale, pal.bg, 1.0f);
  StrokeRound(x, y, w, h, 8.0f * scale, pal.border, 1.0f, 1.0f);
  const float pad = 10.0f * scale;
  const float py = y + 5.0f * scale;
  const std::wstring pre = preview_style ? L"你好" : L"ni hao";
  DrawText(pre, x + pad, py, w - 2.0f * pad, 18.0f * scale, fmt_preview_sm_, pal.preedit,
           DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  const float row_y = y + 26.0f * scale;
  FillRound(x + pad, row_y - 2.0f * scale, w - 2.0f * pad, 1.0f, 0.0f, pal.divider, 0.65f);

  static const wchar_t* kTexts[] = {L"你好", L"拟好", L"霓号", L"你", L"尼", L"拟", L"泥", L"逆", L"妮"};
  static const wchar_t* kCmts[] = {L"ni hao", L"ni hao", L"ni hao", L"ni", L"ni", L"ni", L"ni", L"ni", L"ni"};
  const int count = std::clamp(page_size, 1, 9);
  const bool comments_off = (comment_mode == "off");
  const bool comments_auto = (comment_mode != "off" && comment_mode != "show");

  if (horizontal) {
    float cx = x + pad;
    for (int i = 0; i < count; ++i) {
      const bool sel = (i == 0);
      const bool has_cmt = (i < 3);
      const float item_w = (has_cmt ? 64.0f : 38.0f) * scale + (comments_off ? 0.0f : 28.0f * scale);
      if (cx + item_w > x + w - pad + 1.0f) break;
      if (sel) FillRound(cx, row_y, item_w, 22.0f * scale, 5.0f, pal.selected_bg, 1.0f);
      DrawText(std::to_wstring(i + 1), cx + 4.0f * scale, row_y, 14.0f * scale, 22.0f * scale,
               fmt_preview_sm_, sel ? pal.selected_index : pal.index_text,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      DrawText(kTexts[i], cx + 18.0f * scale, row_y, 46.0f * scale, 22.0f * scale,
               fmt_preview_sm_, sel ? pal.selected_text : pal.text,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      if (!comments_off && has_cmt && (!comments_auto || i < 2)) {
        DrawText(kCmts[i], cx + 46.0f * scale, row_y, 44.0f * scale, 22.0f * scale,
                 fmt_preview_sm_, sel ? pal.selected_index : pal.comment_text,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      }
      cx += item_w + 4.0f * scale;
    }
  } else {
    const int max_rows = std::max(1, static_cast<int>((h - (row_y - y) - 4.0f * scale) /
                                                      (23.0f * scale)));
    const int show_n = std::min(count, std::min(max_rows, 5));
    for (int i = 0; i < show_n; ++i) {
      const float ry = row_y + static_cast<float>(i) * 23.0f * scale;
      const bool sel = (i == 0);
      if (sel) FillRound(x + 6.0f * scale, ry, w - 12.0f * scale, 21.0f * scale, 5.0f, pal.selected_bg, 1.0f);
      DrawText(std::to_wstring(i + 1), x + 13.0f * scale, ry, 18.0f * scale, 21.0f * scale,
               fmt_preview_sm_, sel ? pal.selected_index : pal.index_text,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      DrawText(kTexts[i], x + 30.0f * scale, ry, 80.0f * scale, 21.0f * scale,
               fmt_preview_sm_, sel ? pal.selected_text : pal.text,
               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      if (!comments_off && (!comments_auto || i < 3)) {
        DrawText(kCmts[i], x + 108.0f * scale, ry, 120.0f * scale, 21.0f * scale,
                 fmt_preview_sm_, sel ? pal.selected_index : pal.comment_text,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      }
    }
  }
}

void SettingsWindow::PaintSidebar() {
  FillRound(0.0f, 0.0f, kSidebarW, kWinH, 0.0f, c_sidebar_, 1.0f);
  FillRound(kSidebarW - 1.0f, 0.0f, 1.0f, kWinH, 0.0f, c_border_, 0.85f);

  if (brand_icon_ && rt_) {
    rt_->DrawBitmap(brand_icon_, D2D1::RectF(18.0f, 20.0f, 56.0f, 58.0f), 1.0f,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  } else {
    FillRound(18.0f, 20.0f, 38.0f, 38.0f, 10.0f, c_accent_, 1.0f);
    DrawText(L"客", 18.0f, 20.0f, 38.0f, 38.0f, fmt_large_, 0xFFFFFFu,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  }
  DrawText(L"hkrime", 66.0f, 20.0f, 114.0f, 38.0f, fmt_brand_, c_text_,
           DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

  const wchar_t* nav_names[5] = {L"常规", L"方案", L"候选窗", L"主题", L"引导"};
  const wchar_t* nav_icons[5] = {L"\uE765", L"\uE713", L"\uE8A9", L"\uE790", L"\uE7BE"};
  const uint32_t nav_colors[5] = {0x728094u, 0xF68A2Du, 0x1385F7u, 0xA356DEu, 0x22AD76u};
  for (int i = 0; i < 5; ++i) {
    const int id = kCtrlNavBase + i;
    const float ny = 76.0f + static_cast<float>(i) * 42.0f;
    const bool cur = (i == cur_page_);
    if (cur) {
      FillRound(10.0f, ny, kSidebarW - 20.0f, 36.0f, 7.0f, 0x0675ECu, 1.0f);
    } else if (hovered_id_ == id) {
      FillRound(10.0f, ny, kSidebarW - 20.0f, 36.0f, 7.0f, c_hover_, 0.85f);
    }
    FillRound(20.0f, ny + 6.0f, 24.0f, 24.0f, 6.0f, nav_colors[i], 1.0f);
    DrawText(nav_icons[i], 20.0f, ny + 6.0f, 24.0f, 24.0f, fmt_icon_, 0xFFFFFFu,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(nav_names[i], 54.0f, ny, 118.0f, 36.0f, cur ? fmt_body_bold_ : fmt_body_,
             cur ? 0xFFFFFFu : c_text_,
             DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(id, 10.0f, ny, kSidebarW - 20.0f, 36.0f);
  }
}

void SettingsWindow::PaintTitleBarControls() {
  const float bx1 = kWinW - 88.0f;
  const float bx2 = kWinW - 44.0f;
  if (hovered_id_ == kCtrlMin) FillRound(bx1, 10.0f, 36.0f, 30.0f, 8.0f, c_hover_, 0.9f);
  if (hovered_id_ == kCtrlClose) FillRound(bx2, 10.0f, 36.0f, 30.0f, 8.0f, 0xE81123u, 0.9f);
  DrawText(L"\uE921", bx1, 10.0f, 36.0f, 30.0f, fmt_icon_,
           hovered_id_ == kCtrlMin ? c_text_ : c_text2_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  DrawText(L"\uE8BB", bx2, 10.0f, 36.0f, 30.0f, fmt_icon_,
           hovered_id_ == kCtrlClose ? 0xFFFFFFu : c_text2_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(kCtrlMin, bx1, 10.0f, 36.0f, 30.0f);
  AddHit(kCtrlClose, bx2, 10.0f, 36.0f, 30.0f);
}

void SettingsWindow::PaintPageHeader(const std::wstring& title, const std::wstring& /*subtitle*/) {
  DrawText(title, kSidebarW, 12.0f, kWinW - kSidebarW, 30.0f, fmt_section_, c_text_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}

void SettingsWindow::PaintFooter() {
  if (!dirty_) return;
  FillRound(kSidebarW, kFooterY, kWinW - kSidebarW, kWinH - kFooterY, 0.0f, c_card_, 0.98f);
  FillRound(kSidebarW, kFooterY, kWinW - kSidebarW, 1.0f, 0.0f, c_border_, 0.9f);
  DrawText(L"有未应用的输入设置",
           kContentX, kFooterY + 14.0f, 380.0f, 24.0f, fmt_small_, c_accent_);
  const float bw = 152.0f;
  const float bh = 32.0f;
  const float bx = kContentX + kContentW - bw;
  const float by = kFooterY + 10.0f;
  FillRound(bx, by, bw, bh, 8.0f, c_accent_, 1.0f);
  DrawText(L"应用并重新部署", bx, by, bw, bh, fmt_body_bold_,
           0xFFFFFFu, DWRITE_TEXT_ALIGNMENT_CENTER,
           DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(kCtrlApply, bx, by, bw, bh);
}

void SettingsWindow::PaintGeneralPage() {
  const float x = kContentX;
  const float w = kContentW;
  PaintPageHeader(L"常规", L"");

  float y = 54.0f;
  FillGradientRound(x, y, w, 124.0f, 17.0f, 0x559FF7u, dark_ui_ ? 0.22f : 0.14f,
                    0x69B2FFu, dark_ui_ ? 0.42f : 0.55f, false);
  DrawBannerArt(x, y, w, 124.0f, 0);
  DrawText(cfg_.traditional ? L"山間雲起時" : L"山间云起时",
           x + 24.0f, y + 22.0f, 300.0f, 34.0f, fmt_title_, c_text_);
  DrawSegmented(x + 24.0f, y + 68.0f, 148.0f, 32.0f,
                {L"简体", L"繁體"}, cfg_.traditional ? 1 : 0, {kCtrlSimp, kCtrlTrad});

  y = 196.0f;
  DrawText(L"输入辅助", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  y += 28.0f;
  DrawCard(x, y, w, 168.0f);
  struct FeatureRow { const wchar_t* title; const wchar_t* glyph; uint32_t badge_rgb; const wchar_t* example; const wchar_t* desc; };
  const FeatureRow features[3] = {
      {L"Emoji 联想", L"☺", 0xD97706u, L"😊  🎉", L"在候选中显示匹配的表情符号"},
      {L"颜文字联想", L"ツ", 0xE05A47u, L"(´・ω・`)", L"在候选中显示颜文字"},
      {L"自定义短语", L"短", 0x007AFFu, L"custom_phrase.tsv", L"按自定义编码输入固定短语"},
  };
  const bool* feature_vals[3] = {&cfg_.emoji, &cfg_.kaomoji, &cfg_.custom_phrase};
  const int feature_ids[3] = {kCtrlEmoji, kCtrlKaomoji, kCtrlCustomPhrase};
  for (int i = 0; i < 3; ++i) {
    const float ry = y + 6.0f + i * 52.0f;
    if (i > 0) FillRound(x + 16.0f, ry - 2.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);
    if (hovered_id_ == feature_ids[i]) FillRound(x + 8.0f, ry + 2.0f, w - 16.0f, 46.0f, 8.0f, c_hover_, 0.65f);
    DrawBadge(x + 18.0f, ry + 9.0f, 32.0f, 32.0f, features[i].glyph,
              features[i].badge_rgb, features[i].badge_rgb, 9.0f);
    DrawText(features[i].title, x + 62.0f, ry + 5.0f, 220.0f, 20.0f, fmt_body_, c_text_);
    DrawText(features[i].desc, x + 62.0f, ry + 26.0f, 290.0f, 16.0f, fmt_small_, c_text2_);
    DrawText(features[i].example, x + w - 236.0f, ry + 13.0f, 152.0f, 22.0f, fmt_small_, c_text2_,
             DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawToggle(x + w - 20.0f - 44.0f, ry + 13.0f, *feature_vals[i]);
    AddHit(feature_ids[i], x + 8.0f, ry + 2.0f, w - 16.0f, 46.0f);
  }

  y += 186.0f;
  DrawText(L"本地资源", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  y += 28.0f;
  DrawCard(x, y, w, 92.0f);
  const int schema_count = static_cast<int>(schemas_.size());
  const int model_count = static_cast<int>(cached_model_paths_.size());
  const float tile_w = (w - 32.0f - 20.0f) / 3.0f;
  const float tile_gap = 10.0f;
  auto inventory_item = [&](float ix, const wchar_t* title, const std::wstring& value, int hit_id) {
    if (hovered_id_ == hit_id) FillRound(ix, y + 14.0f, tile_w, 64.0f, 9.0f, c_hover_, 0.9f);
    else FillRound(ix, y + 14.0f, tile_w, 64.0f, 9.0f, c_control_, 0.7f);
    DrawText(value, ix + 8.0f, y + 20.0f, tile_w - 16.0f, 28.0f, fmt_large_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(title, ix + 8.0f, y + 52.0f, tile_w - 16.0f, 18.0f, fmt_small_, c_text2_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(hit_id, ix, y + 14.0f, tile_w, 64.0f);
  };
  inventory_item(x + 16.0f, L"输入方案", std::to_wstring(schema_count), kCtrlResourceSchemes);
  inventory_item(x + 16.0f + tile_w + tile_gap, L"模型", std::to_wstring(model_count), kCtrlResourceModels);
  {
    const float bx = x + 16.0f + 2.0f * (tile_w + tile_gap);
    if (hovered_id_ == kCtrlOpenDir) FillRound(bx, y + 14.0f, tile_w, 64.0f, 9.0f, c_hover_, 0.9f);
    else FillRound(bx, y + 14.0f, tile_w, 64.0f, 9.0f, c_control_, 0.7f);
    DrawText(L"配置目录", bx + 8.0f, y + 22.0f, tile_w - 16.0f, 22.0f, fmt_body_bold_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(L"%APPDATA%\\hkrime", bx + 10.0f, y + 50.0f, tile_w - 20.0f, 18.0f, fmt_small_, c_text2_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlOpenDir, bx, y + 14.0f, tile_w, 64.0f);
  }
}

void SettingsWindow::PaintSchemasPage() {
  const float x = kContentX;
  const float w = kContentW;
  PaintPageHeader(L"方案", L"");

  float y = 54.0f;
  FillGradientRound(x, y, w, 124.0f, 17.0f, 0x549FF7u, dark_ui_ ? 0.22f : 0.14f,
                    0x69B2FFu, dark_ui_ ? 0.36f : 0.26f, false);
  DrawBannerArt(x, y, w, 124.0f, 1);
  DrawText(L"正在使用", x + 24.0f, y + 18.0f, 140.0f, 18.0f, fmt_small_, c_text2_);
  std::wstring cur_name = L"未选择";
  int enabled_cnt = 0;
  for (const auto& s : schemas_) {
    if (s.enabled && s.support_level > 0) ++enabled_cnt;
    if (s.active) cur_name = s.name;
  }
  DrawText(cur_name, x + 24.0f, y + 40.0f, 360.0f, 34.0f, fmt_title_, c_text_);
  DrawText(L"已启用 " + std::to_wstring(enabled_cnt) + L" 个方案",
           x + 24.0f, y + 82.0f, 360.0f, 20.0f, fmt_small_, c_text2_);

  y = 194.0f;
  DrawText(L"输入方案", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  {
    const float rb_x = x + w - 32.0f;
    const float rb_y = y - 2.0f;
    if (hovered_id_ == kCtrlRefreshSchemas) FillRound(rb_x, rb_y, 28.0f, 26.0f, 6.0f, c_hover_, 1.0f);
    DrawText(L"\uE72C", rb_x, rb_y, 28.0f, 26.0f, fmt_icon_, c_text2_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlRefreshSchemas, rb_x, rb_y, 28.0f, 26.0f);
  }

  y += 28.0f;
  const float card_h = std::max(120.0f, (dirty_ ? kFooterY - 12.0f : kContentBottom) - y);
  DrawCard(x, y, w, card_h);
  const float vx = x + 8.0f;
  const float vy = y + 6.0f;
  const float vw = w - 16.0f;
  const float vh = std::max(100.0f, card_h - 12.0f);
  const float row_h = 54.0f;
  const float gap = 1.0f;
  const float total_h = static_cast<float>(schemas_.size()) * (row_h + gap);
  schema_max_scroll_ = std::max(0.0f, total_h - vh);
  schema_scroll_ = std::clamp(schema_scroll_, 0.0f, schema_max_scroll_);

  static const uint32_t kSchemaColors[5] = {0x007AFFu, 0x2E9E6Bu, 0x8B5CF6u, 0xE05A47u, 0xD97706u};
  rt_->PushAxisAlignedClip(D2D1::RectF(vx, vy, vx + vw, vy + vh), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  for (size_t i = 0; i < schemas_.size(); ++i) {
    const auto& s = schemas_[i];
    const float ry = vy + static_cast<float>(i) * (row_h + gap) - schema_scroll_;
    if (ry + row_h < vy || ry > vy + vh) continue;
    if (i > 0) FillRound(vx + 8.0f, ry, vw - 16.0f, 1.0f, 0.0f, c_border_, 0.55f);
    const int row_id = kCtrlSchemaRowBase + static_cast<int>(i);
    const int use_id = kCtrlSchemaUseBase + static_cast<int>(i);
    const int sw_id = kCtrlSchemaSwitchBase + static_cast<int>(i);
    const bool unsupported = s.support_level == 0;
    if (hovered_id_ == row_id || hovered_id_ == use_id || hovered_id_ == sw_id) {
      FillRound(vx + 2.0f, ry + 2.0f, vw - 4.0f, row_h - 4.0f, 8.0f, c_hover_, 0.65f);
    }
    auto meta_it = schema_metas_.find(s.id);
    const std::wstring kind_label =
        (meta_it != schema_metas_.end()) ? meta_it->second.kind_label : std::wstring();
    std::wstring subtitle = !kind_label.empty() ? kind_label : Utf8ToWide(s.id);
    if (unsupported) subtitle += L" · 桌面端不支持";
    else if (s.support_level == 1) subtitle += L" · 兼容性受限";

    const float sw_x = vx + vw - 70.0f;
    const float sw_y = ry + 15.0f;
    const float use_w = 56.0f;
    const float use_h = 26.0f;
    const float use_x = sw_x - 10.0f - use_w;
    const float use_y = ry + 14.0f;
    const float text_max_w = std::max(120.0f, use_x - (vx + 56.0f) - 8.0f);
    const std::wstring glyph = s.name.empty() ? L"方" : s.name.substr(0, 1);
    const uint32_t bcol = kSchemaColors[i % 5];
    DrawBadge(vx + 12.0f, ry + 11.0f, 32.0f, 32.0f, glyph, bcol, bcol, 9.0f);
    DrawText(s.name, vx + 56.0f, ry + 7.0f, text_max_w, 20.0f, fmt_body_,
             unsupported ? c_muted_ : c_text_);
    DrawText(subtitle, vx + 56.0f, ry + 28.0f, text_max_w, 18.0f, fmt_small_, c_text2_);

    if (s.enabled && !unsupported) {
      const bool active = s.active;
      DrawText(active ? L"使用中" : L"使用", use_x, use_y, use_w, use_h, fmt_body_bold_,
               active ? c_muted_ : c_text_, DWRITE_TEXT_ALIGNMENT_CENTER,
               DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      if (!active) AddHit(use_id, use_x, use_y, use_w, use_h);
    }
    DrawToggle(sw_x, sw_y, s.enabled && !unsupported);
    DrawText(L"\uE76C", sw_x + 48.0f, ry + 15.0f, 18.0f, 24.0f, fmt_icon_, c_muted_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    const float hy1 = std::max(ry, vy);
    const float hy2 = std::min(ry + row_h, vy + vh);
    if (hy2 > hy1) {
      AddHit(row_id, vx, hy1, use_x - vx - 4.0f, hy2 - hy1);
      if (!unsupported) AddHit(sw_id, sw_x - 4.0f, hy1, 52.0f, hy2 - hy1);
    }
  }
  rt_->PopAxisAlignedClip();
  if (schema_max_scroll_ > 0.0f) {
    const float tx = x + w + 6.0f;
    FillRound(tx, vy, 4.0f, vh, 2.0f, c_border_, 0.5f);
    const float th = std::max(28.0f, vh * vh / (vh + schema_max_scroll_));
    const float ty = vy + (vh - th) * (schema_scroll_ / schema_max_scroll_);
    FillRound(tx, ty, 4.0f, th, 2.0f, c_accent_, 0.75f);
  }
}

void SettingsWindow::PaintSchemaDetailPage() {
  const std::string id = detail_schema_id_;
  const SchemaMeta& meta = detail_meta_;
  const SchemaListEntry* entry = nullptr;
  for (const auto& s : schemas_) {
    if (s.id == id) { entry = &s; break; }
  }
  const int support = entry ? entry->support_level : 2;
  const bool unsupported = support == 0;

  // Custom header with back button.
  if (hovered_id_ == kCtrlBack) FillRound(kContentX, 20.0f, 34.0f, 34.0f, 8.0f, c_hover_, 1.0f);
  DrawText(L"\uE72B", kContentX, 20.0f, 34.0f, 34.0f, fmt_icon_, c_text_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(kCtrlBack, kContentX, 20.0f, 34.0f, 34.0f);
  DrawText(L"方案详情", kContentX + 46.0f, 24.0f, 420.0f, 32.0f, fmt_title_, c_text_);
  DrawText(entry ? entry->name : Utf8ToWide(id), kContentX + 46.0f, 60.0f, 480.0f, 20.0f,
           fmt_subtitle_, c_text2_);

  const float x = kContentX;
  const float w = kContentW;
  rt_->PushAxisAlignedClip(D2D1::RectF(kContentX - 4.0f, 92.0f, kContentX + kContentW + 4.0f,
                                        kContentBottom),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  float y = 96.0f - detail_scroll_;

  // Summary card
  const bool has_compat = support != 2;
  const float sum_h = has_compat ? 148.0f : 108.0f;
  DrawCard(x, y, w, sum_h);
  DrawText(entry ? entry->name : Utf8ToWide(id), x + 24.0f, y + 16.0f, 360.0f, 28.0f,
           fmt_large_, c_text_);
  std::wstring subtitle = meta.kind_label;
  if (!meta.version.empty()) subtitle += L" · v" + meta.version;
  DrawText(subtitle, x + 24.0f, y + 50.0f, 360.0f, 18.0f, fmt_small_, c_text2_);
  const bool enabled = HasEnabled(cfg_, id) && !unsupported;
  const bool active = (cfg_.active_schema == id);
  const float use_w = 74.0f;
  const float use_h = 30.0f;
  const float use_x = x + w - 24.0f - use_w;
  const float use_y = y + 20.0f;
  if (support > 0) {
    FillRound(use_x, use_y, use_w, use_h, 8.0f, active ? c_control_ : c_accent_, 1.0f);
    DrawText(active ? L"使用中" : L"使用", use_x, use_y, use_w, use_h, fmt_small_,
             active ? c_text2_ : 0xFFFFFFu, DWRITE_TEXT_ALIGNMENT_CENTER,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!active) AddHit(kCtrlDetailUse, use_x, use_y, use_w, use_h);
  }
  DrawText(L"启用方案", x + 24.0f, y + 78.0f, 200.0f, 20.0f, fmt_body_, c_text_);
  DrawToggle(x + w - 24.0f - 44.0f, y + 76.0f, enabled);
  if (!unsupported) AddHit(kCtrlDetailEnable, x + 16.0f, y + 70.0f, w - 32.0f, 38.0f);
  if (has_compat) {
    const wchar_t* note = support == 0
                              ? L"桌面端已强制禁用：需在 [schema].layouts 声明 qwerty 或 physic"
                              : L"桌面端兼容性评估：仅能在物理键映射下有限使用";
    DrawText(note, x + 24.0f, y + 112.0f, w - 48.0f, 20.0f, fmt_small_, c_text2_);
  }
  y += sum_h + 16.0f;

  // 码表输入
  if (meta.has_table && !unsupported) {
    const float card_h = 50.0f + 3.0f * 44.0f + 10.0f;
    DrawCard(x, y, w, card_h);
    DrawText(L"码表输入", x + 24.0f, y + 14.0f, 240.0f, 22.0f, fmt_section_, c_text_);
    auto toggle_row = [&](float ry, const wchar_t* title, const wchar_t* desc, bool on, int hit) {
      if (hovered_id_ == hit) FillRound(x + 16.0f, ry, w - 32.0f, 38.0f, 8.0f, c_hover_, 0.65f);
      DrawText(title, x + 24.0f, ry + 2.0f, 460.0f, 20.0f, fmt_body_, c_text_);
      DrawText(desc, x + 24.0f, ry + 21.0f, 540.0f, 16.0f, fmt_small_, c_text2_);
      DrawToggle(x + w - 24.0f - 44.0f, ry + 7.0f, on);
      AddHit(hit, x + 16.0f, ry, w - 32.0f, 38.0f);
    };
    toggle_row(y + 48.0f, L"满码自动上屏（顶功）", L"满码时自动提交唯一匹配的候选",
               EffectiveTableAuto(meta, cfg_, id), kCtrlDetailTableAutoSelect);
    toggle_row(y + 92.0f, L"编码补全提示", L"输入前几码即可显示含后续编码的候选",
               EffectiveTableCompletion(meta, cfg_, id), kCtrlDetailTableCompletion);
    const int cur_len = EffectiveMaxCodeLength(meta, cfg_, id);
    DrawText(L"最大码长", x + 24.0f, y + 140.0f, 240.0f, 20.0f, fmt_body_, c_text_);
    DrawText(L"满码后再输入下一码，会确认上一段首选", x + 24.0f, y + 160.0f, 400.0f, 16.0f,
             fmt_small_, c_text2_);
    std::wstring len_text = cur_len > 0 ? (std::to_wstring(cur_len) + L" 码") : L"不限";
    const float lx = x + w - 24.0f - 110.0f;
    if (hovered_id_ == kCtrlDetailMaxLen) FillRound(lx, y + 136.0f, 110.0f, 32.0f, 8.0f, c_hover_, 1.0f);
    else FillRound(lx, y + 136.0f, 110.0f, 32.0f, 8.0f, c_control_, 1.0f);
    DrawText(len_text, lx, y + 136.0f, 110.0f, 32.0f, fmt_body_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlDetailMaxLen, lx, y + 136.0f, 110.0f, 32.0f);
    y += card_h + 16.0f;
  }

  // 整句预测 (音码 / 双拼)
  if ((meta.kind == SchemaKind::kPhonetic || meta.kind == SchemaKind::kDoublePinyin) &&
      !unsupported) {
    const float card_h = 98.0f;
    DrawCard(x, y, w, card_h);
    DrawText(L"整句预测", x + 24.0f, y + 14.0f, 240.0f, 22.0f, fmt_section_, c_text_);
    const float ry = y + 48.0f;
    if (hovered_id_ == kCtrlDetailGrammar) FillRound(x + 16.0f, ry, w - 32.0f, 38.0f, 8.0f, c_hover_, 0.65f);
    DrawText(L"整句语法模型", x + 24.0f, ry + 2.0f, 460.0f, 20.0f, fmt_body_, c_text_);
    DrawText(L"使用跨词语法优化整句候选", x + 24.0f, ry + 21.0f, 540.0f, 16.0f, fmt_small_, c_text2_);
    DrawToggle(x + w - 24.0f - 44.0f, ry + 7.0f, EffectiveGrammar(meta, cfg_, id));
    AddHit(kCtrlDetailGrammar, x + 16.0f, ry, w - 32.0f, 38.0f);
    y += card_h + 16.0f;
  }

  // 方案信息
  std::vector<std::pair<std::wstring, std::wstring>> info_rows;
  info_rows.push_back({L"方案标识", Utf8ToWide(id)});
  if (!meta.author.empty()) info_rows.push_back({L"作者", meta.author});
  if (!meta.dictionary.empty()) info_rows.push_back({L"词库", meta.dictionary});
  if (!meta.layouts.empty()) info_rows.push_back({L"方案键盘", meta.layouts});
  const bool has_desc = !meta.description.empty();
  const float desc_h =
      has_desc ? std::max(18.0f, MeasureTextHeight(meta.description, w - 48.0f, fmt_small_wrap_) +
                                     2.0f)
               : 0.0f;
  const float info_h = 48.0f + static_cast<float>(info_rows.size()) * 28.0f +
                       (has_desc ? 22.0f + desc_h + 14.0f : 14.0f);
  DrawCard(x, y, w, info_h);
  DrawText(L"方案信息", x + 24.0f, y + 14.0f, 240.0f, 22.0f, fmt_section_, c_text_);
  float iy = y + 48.0f;
  for (const auto& [title, value] : info_rows) {
    DrawText(title, x + 24.0f, iy, 110.0f, 22.0f, fmt_small_, c_text2_);
    DrawText(value, x + 140.0f, iy, w - 164.0f, 22.0f, fmt_small_, c_text_,
             DWRITE_TEXT_ALIGNMENT_TRAILING);
    iy += 28.0f;
  }
  if (has_desc) {
    DrawText(L"简介", x + 24.0f, iy, 110.0f, 20.0f, fmt_small_, c_text2_);
    iy += 22.0f;
    DrawText(meta.description, x + 24.0f, iy, w - 48.0f, desc_h, fmt_small_wrap_, c_text_);
  }
  y += info_h + 16.0f;

  // 使用说明
  std::vector<std::pair<std::wstring, std::wstring>> guide_lines;
  if (meta.kind == SchemaKind::kTable) {
    std::wstring tokens;
    for (size_t i = 0; i < meta.table_guide_tokens.size(); ++i) {
      if (i) tokens += L"   ";
      tokens += meta.table_guide_tokens[i];
    }
    guide_lines.push_back({L"按编码输入，空格确认首选", tokens});
  } else if (meta.kind == SchemaKind::kDoublePinyin) {
    std::wstring tokens;
    for (size_t i = 0; i < meta.double_pinyin_initials.size(); ++i) {
      if (i) tokens += L"   ";
      tokens += meta.double_pinyin_initials[i];
    }
    guide_lines.push_back({L"先输入声母键，再输入韵母键", tokens});
  } else if (meta.kind == SchemaKind::kPhonetic) {
    auto join_vec = [](const std::vector<std::wstring>& v) {
      std::wstring out;
      for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += L" / ";
        out += v[i];
      }
      return out;
    };
    if (!meta.phonology_multigraph_initials.empty()) {
      guide_lines.push_back({L"组合声母", join_vec(meta.phonology_multigraph_initials)});
    }
    if (!meta.phonology_codas.empty()) {
      guide_lines.push_back({L"韵尾", join_vec(meta.phonology_codas)});
    }
    if (!meta.phonology_suffix_only.empty()) {
      guide_lines.push_back({L"后缀", join_vec(meta.phonology_suffix_only)});
    }
  }
  if (!guide_lines.empty()) {
    const float text_w = w - 48.0f;
    std::vector<float> sub_heights;
    sub_heights.reserve(guide_lines.size());
    float rows_h = 0.0f;
    for (size_t i = 0; i < guide_lines.size(); ++i) {
      const float sh =
          std::max(18.0f, MeasureTextHeight(guide_lines[i].second, text_w, fmt_small_wrap_) +
                              2.0f);
      sub_heights.push_back(sh);
      rows_h += 22.0f + sh;
      if (i + 1 < guide_lines.size()) rows_h += 12.0f;
    }
    const float guide_h = 48.0f + rows_h + 14.0f;
    DrawCard(x, y, w, guide_h);
    DrawText(L"使用说明", x + 24.0f, y + 14.0f, 240.0f, 22.0f, fmt_section_, c_text_);
    float gy = y + 48.0f;
    for (size_t i = 0; i < guide_lines.size(); ++i) {
      const auto& [title, sub] = guide_lines[i];
      DrawText(title, x + 24.0f, gy, text_w, 20.0f, fmt_body_, c_text_);
      DrawText(sub, x + 24.0f, gy + 22.0f, text_w, sub_heights[i], fmt_small_wrap_, c_text2_);
      if (i + 1 < guide_lines.size()) {
        ID2D1SolidColorBrush* sep = nullptr;
        if (SUCCEEDED(rt_->CreateSolidColorBrush(RgbColor(c_border_, 0.55f), &sep)) && sep) {
          const float sy = gy + 22.0f + sub_heights[i] + 5.0f;
          rt_->DrawLine(D2D1::Point2F(x + 24.0f, sy), D2D1::Point2F(x + w - 24.0f, sy), sep,
                        1.0f);
          sep->Release();
        }
      }
      gy += 22.0f + sub_heights[i] + 12.0f;
    }
    y += guide_h + 16.0f;
  }
  const float content_bottom_unscrolled = y + detail_scroll_;
  detail_max_scroll_ = std::max(0.0f, content_bottom_unscrolled - kContentBottom);
  if (detail_scroll_ > detail_max_scroll_) {
    detail_scroll_ = detail_max_scroll_;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
  }
  rt_->PopAxisAlignedClip();
  if (detail_max_scroll_ > 0.0f) {
    const float track_x = kContentX + kContentW + 8.0f;
    const float track_top = 96.0f;
    const float track_h = kContentBottom - track_top;
    FillRound(track_x, track_top, 4.0f, track_h, 2.0f, c_border_, 0.5f);
    const float content_h = track_h + detail_max_scroll_;
    const float thumb_h = std::max(30.0f, track_h * track_h / content_h);
    const float thumb_top =
        track_top + (track_h - thumb_h) * (detail_scroll_ / detail_max_scroll_);
    FillRound(track_x, thumb_top, 4.0f, thumb_h, 2.0f, c_accent_, 0.75f);
  }
}

void SettingsWindow::PaintCandidatePage() {
  const float x = kContentX;
  const float w = kContentW;
  PaintPageHeader(L"候选窗", L"");

  float y = 54.0f;
  const float banner_h = 152.0f;
  FillGradientRound(x, y, w, banner_h, 17.0f, 0x559FF7u, dark_ui_ ? 0.20f : 0.14f,
                    0x69B2FFu, dark_ui_ ? 0.36f : 0.42f, false);
  DrawText(L"输入预览", x + 22.0f, y + 14.0f, 120.0f, 18.0f, fmt_small_, c_text2_);
  {
    const std::wstring prefix = cfg_.traditional ? L"山間的" : L"山间的";
    const std::wstring inline_word =
        !cfg_.inline_preedit ? L""
                             : (cfg_.preedit_style == "preview"
                                    ? (cfg_.traditional ? L"雲" : L"云")
                                    : L"yun");
    const float tx = x + 22.0f;
    const float ty = y + 36.0f;
    DrawText(prefix, tx, ty, 78.0f, 30.0f, fmt_title_, c_text_);
    float caret_x = tx + 76.0f;
    if (!inline_word.empty()) {
      const float iw = (cfg_.preedit_style == "preview") ? 28.0f : 44.0f;
      DrawText(inline_word, caret_x, ty, iw, 30.0f, fmt_title_, c_text_);
      FillRound(caret_x, ty + 28.0f, iw - 4.0f, 2.0f, 1.0f, c_text_, 0.85f);
      caret_x += iw;
    }
    FillRound(caret_x + 2.0f, ty + 4.0f, 2.0f, 22.0f, 1.0f, 0x2684FAu, 1.0f);
  }
  const float menu_x = cfg_.horizontal ? (x + 22.0f) : (x + 220.0f);
  const float menu_y = cfg_.horizontal ? (y + 78.0f) : (y + 12.0f);
  const float menu_w = cfg_.horizontal ? (w - 44.0f) : (w - 242.0f);
  const float menu_h = cfg_.horizontal ? 60.0f : (banner_h - 24.0f);
  rt_->PushAxisAlignedClip(D2D1::RectF(menu_x, menu_y, menu_x + menu_w, menu_y + menu_h),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  DrawMiniCandidate(menu_x, menu_y, menu_w, menu_h, app_pal_,
                    cfg_.horizontal, cfg_.comment_mode, cfg_.page_size,
                    cfg_.preedit_style == "preview", 1.0f);
  rt_->PopAxisAlignedClip();

  y = 222.0f;
  DrawText(L"候选排列", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  y += 28.0f;
  DrawCard(x, y, w, 166.0f);

  DrawBadge(x + 18.0f, y + 12.0f, 32.0f, 32.0f, L"☷", 0x007AFFu, 0x007AFFu, 9.0f);
  DrawText(L"排列方向", x + 62.0f, y + 8.0f, 220.0f, 20.0f, fmt_body_, c_text_);
  DrawText(L"候选词横排或竖排展示", x + 62.0f, y + 29.0f, 280.0f, 16.0f, fmt_small_, c_text2_);
  DrawSegmented(x + w - 18.0f - 156.0f, y + 12.0f, 156.0f, 32.0f,
                {L"横排", L"竖排"}, cfg_.horizontal ? 0 : 1, {kCtrlHoriz, kCtrlVert});

  FillRound(x + 16.0f, y + 56.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);
  DrawBadge(x + 18.0f, y + 67.0f, 32.0f, 32.0f, L"注", 0xD97706u, 0xD97706u, 9.0f);
  DrawText(L"候选拼音提示", x + 62.0f, y + 63.0f, 220.0f, 20.0f, fmt_body_, c_text_);
  DrawText(L"自动超宽隐藏、关闭或始终显示", x + 62.0f, y + 84.0f, 290.0f, 16.0f,
           fmt_small_, c_text2_);
  int cmt_idx = 0;
  if (cfg_.comment_mode == "off") cmt_idx = 1;
  else if (cfg_.comment_mode == "show") cmt_idx = 2;
  DrawSegmented(x + w - 18.0f - 174.0f, y + 67.0f, 174.0f, 32.0f,
                {L"自动", L"关闭", L"始终"}, cmt_idx,
                {kCtrlCommentAuto, kCtrlCommentOff, kCtrlCommentShow});

  FillRound(x + 16.0f, y + 111.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);
  DrawBadge(x + 18.0f, y + 122.0f, 32.0f, 32.0f, L"＃", 0x2E9E6Bu, 0x2E9E6Bu, 9.0f);
  DrawText(L"每页候选词", x + 62.0f, y + 118.0f, 220.0f, 20.0f, fmt_body_, c_text_);
  DrawText(L"每页显示 3 至 9 个候选词", x + 62.0f, y + 139.0f, 280.0f, 16.0f, fmt_small_, c_text2_);
  DrawStepper(x + w - 18.0f - 104.0f, y + 122.0f, cfg_.page_size,
              kCtrlPageDec, kCtrlPageInc);

  y += 182.0f;
  DrawText(L"行内预编辑", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  y += 28.0f;
  DrawCard(x, y, w, 112.0f);
  if (hovered_id_ == kCtrlInline) FillRound(x + 8.0f, y + 6.0f, w - 16.0f, 46.0f, 8.0f, c_hover_, 0.65f);
  DrawBadge(x + 18.0f, y + 12.0f, 32.0f, 32.0f, L"文", 0x8B5CF6u, 0x8B5CF6u, 9.0f);
  DrawText(L"在输入框中预览", x + 62.0f, y + 8.0f, 280.0f, 20.0f, fmt_body_, c_text_);
  DrawText(L"输入编码直接显示在输入框中", x + 62.0f, y + 29.0f, 340.0f, 16.0f, fmt_small_, c_text2_);
  DrawToggle(x + w - 20.0f - 44.0f, y + 16.0f, cfg_.inline_preedit);
  AddHit(kCtrlInline, x + 8.0f, y + 6.0f, w - 16.0f, 46.0f);

  FillRound(x + 16.0f, y + 56.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);
  const bool inline_on = cfg_.inline_preedit;
  DrawBadge(x + 18.0f, y + 67.0f, 32.0f, 32.0f, L"字", 0xE05A47u, 0xE05A47u, 9.0f);
  DrawText(L"预览内容", x + 62.0f, y + 63.0f, 220.0f, 20.0f, fmt_body_,
           inline_on ? c_text_ : c_muted_);
  DrawText(L"输入编码还是首选词", x + 62.0f, y + 84.0f, 260.0f, 16.0f, fmt_small_,
           inline_on ? c_text2_ : c_muted_);
  DrawSegmented(x + w - 18.0f - 156.0f, y + 67.0f, 156.0f, 32.0f,
                {L"输入编码", L"首选词"},
                cfg_.preedit_style == "preview" ? 1 : 0,
                {kCtrlPreComp, kCtrlPrePrev}, !inline_on);
}

void SettingsWindow::PaintThemesPage() {
  const float x = kContentX;
  const float w = kContentW;
  PaintPageHeader(L"主题", L"");

  float y = 54.0f;
  FillGradientRound(x, y, w, 108.0f, 17.0f, 0xA28DFFu, dark_ui_ ? 0.24f : 0.18f,
                    0xFF92B1u, dark_ui_ ? 0.26f : 0.22f, false);
  DrawBannerArt(x, y, w, 108.0f, 3);
  std::wstring theme_title = app_pal_.display_name ? app_pal_.display_name : L"默认";
  for (const auto& o : GetAllThemeOptions()) {
    if (o.id == cfg_.color_scheme) { theme_title = o.name; break; }
  }
  DrawText(theme_title, x + 24.0f, y + 16.0f, 280.0f, 28.0f, fmt_title_, c_text_);
  FillRound(x + 24.0f, y + 54.0f, 198.0f, 36.0f, 10.0f, app_pal_.bg, 0.98f);
  StrokeRound(x + 24.0f, y + 54.0f, 198.0f, 36.0f, 10.0f, app_pal_.border, 1.0f, 0.9f);
  FillRound(x + 30.0f, y + 60.0f, 52.0f, 24.0f, 6.0f, app_pal_.accent, 1.0f);
  DrawText(L"1 云", x + 30.0f, y + 60.0f, 52.0f, 24.0f, fmt_preview_sm_, app_pal_.selected_text,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  DrawText(L"2 运", x + 88.0f, y + 60.0f, 52.0f, 24.0f, fmt_preview_sm_, app_pal_.text,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  DrawText(L"3 韵", x + 146.0f, y + 60.0f, 52.0f, 24.0f, fmt_preview_sm_, app_pal_.text,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

  y = 176.0f;
  DrawCard(x, y, w, 58.0f);
  DrawBadge(x + 18.0f, y + 13.0f, 32.0f, 32.0f, L"◐", 0x8B5CF6u, 0x8B5CF6u, 9.0f);
  DrawText(L"外观", x + 62.0f, y + 13.0f, 180.0f, 32.0f, fmt_body_, c_text_,
           DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  int mode_idx = 0;
  if (cfg_.color_mode == "light") mode_idx = 1;
  else if (cfg_.color_mode == "dark") mode_idx = 2;
  DrawSegmented(x + w - 18.0f - 174.0f, y + 13.0f, 174.0f, 32.0f,
                {L"自动", L"浅色", L"深色"}, mode_idx,
                {kCtrlModeAuto, kCtrlModeLight, kCtrlModeDark});

  y = 248.0f;
  DrawText(L"候选窗配色", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  {
    const float btn_y = y - 3.0f;
    const float open_x = x + w - 82.0f;
    const float ref_x = open_x - 8.0f - 58.0f;
    FillRound(ref_x, btn_y, 58.0f, 26.0f, 7.0f,
              hovered_id_ == kCtrlRefreshThemes ? c_hover_ : c_control_, 1.0f);
    DrawText(L"刷新", ref_x, btn_y, 58.0f, 26.0f, fmt_small_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlRefreshThemes, ref_x, btn_y, 58.0f, 26.0f);

    FillRound(open_x, btn_y, 82.0f, 26.0f, 7.0f,
              hovered_id_ == kCtrlOpenThemesDir ? c_hover_ : c_control_, 1.0f);
    DrawText(L"主题目录", open_x, btn_y, 82.0f, 26.0f, fmt_small_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlOpenThemesDir, open_x, btn_y, 82.0f, 26.0f);
  }

  const auto opts = GetAllThemeOptions();
  const float gx = x;
  const float gy = y + 32.0f;
  const float gv_h = std::max(100.0f, (dirty_ ? kFooterY - 10.0f : kContentBottom) - gy);
  const float gap = 10.0f;
  const float cw = (w - 2.0f * gap) / 3.0f;
  const float ch = 92.0f;
  const int total_rows = static_cast<int>((opts.size() + 2) / 3);
  const float total_h = total_rows > 0 ? (static_cast<float>(total_rows) * ch +
                                          static_cast<float>(total_rows - 1) * gap) : 0.0f;
  theme_max_scroll_ = std::max(0.0f, total_h - gv_h);
  theme_scroll_ = std::clamp(theme_scroll_, 0.0f, theme_max_scroll_);

  rt_->PushAxisAlignedClip(D2D1::RectF(gx - 2.0f, gy - 2.0f, x + w + 2.0f, gy + gv_h),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  for (size_t i = 0; i < opts.size(); ++i) {
    const int col = static_cast<int>(i) % 3;
    const int row = static_cast<int>(i) / 3;
    const float bx = gx + static_cast<float>(col) * (cw + gap);
    const float by = gy + static_cast<float>(row) * (ch + gap) - theme_scroll_;
    if (by + ch < gy || by > gy + gv_h) continue;
    const ThemePalette tp = ResolveThemePalette(opts[i].id, cfg_.color_mode);
    const bool sel = (cfg_.color_scheme == opts[i].id);
    const bool hov = (hovered_id_ == kCtrlThemeBase + static_cast<int>(i));

    FillRound(bx, by, cw, ch, 12.0f, c_card_, 1.0f);
    StrokeRound(bx, by, cw, ch, 12.0f,
                sel ? 0x1681FAu : (hov ? 0x1681FAu : c_border_),
                sel ? 2.0f : 1.0f, sel ? 1.0f : (hov ? 0.55f : 0.85f));
    if (sel) FillRound(bx, by, cw, ch, 12.0f, 0x1681FAu, 0.06f);

    const float sx = bx + 14.0f;
    const float sy = by + 12.0f;
    const float sw = cw - 28.0f;
    FillRound(sx, sy, sw, 36.0f, 8.0f, tp.bg, 1.0f);
    StrokeRound(sx, sy, sw, 36.0f, 8.0f, tp.border, 1.0f, 0.9f);
    FillRound(sx + 6.0f, sy + 6.0f, 44.0f, 24.0f, 5.0f, tp.accent, 1.0f);
    DrawText(L"云", sx + 6.0f, sy + 6.0f, 44.0f, 24.0f, fmt_preview_sm_, tp.selected_text,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(L"运", sx + 54.0f, sy + 6.0f, 44.0f, 24.0f, fmt_preview_sm_, tp.text,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(L"韵", sx + 102.0f, sy + 6.0f, 44.0f, 24.0f, fmt_preview_sm_, tp.text,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    DrawText(opts[i].name, bx + 12.0f, by + 58.0f, cw - 36.0f, 24.0f, fmt_body_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (sel) {
      DrawText(L"\uE73E", bx + cw - 28.0f, by + 58.0f, 20.0f, 24.0f, fmt_icon_, 0x1681FAu,
               DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    const float hy1 = std::max(by, gy);
    const float hy2 = std::min(by + ch, gy + gv_h);
    if (hy2 > hy1) AddHit(kCtrlThemeBase + static_cast<int>(i), bx, hy1, cw, hy2 - hy1);
  }
  rt_->PopAxisAlignedClip();
  if (theme_max_scroll_ > 0.0f) {
    const float tx = x + w + 6.0f;
    FillRound(tx, gy, 4.0f, gv_h, 2.0f, c_border_, 0.5f);
    const float th = std::max(28.0f, gv_h * gv_h / (gv_h + theme_max_scroll_));
    const float ty = gy + (gv_h - th) * (theme_scroll_ / theme_max_scroll_);
    FillRound(tx, ty, 4.0f, th, 2.0f, c_accent_, 0.75f);
  }
}

void SettingsWindow::StartSchemaInstall() {
  if (ob_busy_.exchange(true)) return;
  ob_cancel_.store(false);
  ob_progress_.store(0.25f);
  {
    std::lock_guard<std::mutex> lk(ob_mu_);
    ob_status_ = L"正在安装内置输入方案与词典…";
    ob_done_toast_.clear();
    ob_done_need_deploy_ = false;
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);

  const std::string user_dir = UserDirUtf8(cb_);
  HWND target_hwnd = hwnd_;
  std::thread([this, user_dir, target_hwnd]() {
    std::wstring err;
    const bool ok = InstallBundledDataToUserDir(user_dir, &err);
    ob_progress_.store(1.0f);
    {
      std::lock_guard<std::mutex> lk(ob_mu_);
      ob_status_.clear();
      ob_done_need_deploy_ = ok;
      ob_done_toast_ = ok ? L"输入方案已安装并重新部署"
                          : (err.empty() ? L"安装方案失败" : err);
    }
    ob_busy_.store(false);
    if (target_hwnd && ::IsWindow(target_hwnd)) {
      ::PostMessageW(target_hwnd, kWmOnboardingDone, 0, 0);
    }
  }).detach();
}

void SettingsWindow::StartTsfRegister() {
  if (ob_busy_.load()) return;
  wchar_t exe_buf[MAX_PATH] = {};
  if (::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) == 0) return;
  const std::filesystem::path dll_path =
      std::filesystem::path(exe_buf).parent_path() / L"HkrimeTsf.dll";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(dll_path, ec)) {
    SetToast(L"未找到 HkrimeTsf.dll");
    return;
  }
  const std::wstring params = L"/s \"" + dll_path.wstring() + L"\"";
  SHELLEXECUTEINFOW sei{};
  sei.cbSize = sizeof(sei);
  sei.fMask = SEE_MASK_NOCLOSEPROCESS;
  sei.hwnd = hwnd_;
  sei.lpVerb = L"runas";
  sei.lpFile = L"regsvr32.exe";
  sei.lpParameters = params.c_str();
  sei.nShow = SW_HIDE;
  if (::ShellExecuteExW(&sei)) {
    if (sei.hProcess) {
      ::WaitForSingleObject(sei.hProcess, 8000);
      ::CloseHandle(sei.hProcess);
    }
    cached_tsf_ok_ = IsTsfRegistered();
    SetToast(cached_tsf_ok_ ? L"TSF 输入法服务已注册" : L"TSF 注册未完成");
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
  } else {
    SetToast(L"已取消管理员授权");
  }
}

void SettingsWindow::StartModelDownload(int model_index) {
  if (ob_busy_.exchange(true)) return;
  ob_cancel_.store(false);
  ob_progress_.store(0.0f);

  const std::string user_dir = UserDirUtf8(cb_);
  std::vector<int> targets;
  if (model_index >= 0 && model_index < 2) {
    targets.push_back(model_index);
  } else {
    std::error_code ec;
    for (int i = 0; i < 2; ++i) {
      const std::filesystem::path p =
          std::filesystem::path(user_dir) / "models" / kPublicModels[i].filename;
      if (!std::filesystem::is_regular_file(p, ec)) targets.push_back(i);
    }
    if (targets.empty()) {
      targets.push_back(0);
      targets.push_back(1);
    }
  }

  {
    std::lock_guard<std::mutex> lk(ob_mu_);
    ob_status_ = L"正在准备下载语言模型…";
    ob_done_toast_.clear();
    ob_done_need_deploy_ = false;
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);

  HWND target_hwnd = hwnd_;
  std::thread([this, user_dir, targets = std::move(targets), target_hwnd]() {
    bool all_ok = true;
    int ok_count = 0;
    std::wstring last_err;
    const size_t total_n = targets.size();

    for (size_t k = 0; k < total_n; ++k) {
      if (ob_cancel_.load()) {
        all_ok = false;
        last_err = L"下载已取消";
        break;
      }
      const auto& spec = kPublicModels[targets[k]];
      const std::filesystem::path dest =
          std::filesystem::path(user_dir) / "models" / spec.filename;
      {
        std::lock_guard<std::mutex> lk(ob_mu_);
        ob_status_ = std::wstring(L"正在下载 ") + spec.title + L" (" + spec.size_label + L")…";
      }
      if (target_hwnd && ::IsWindow(target_hwnd)) {
        ::PostMessageW(target_hwnd, kWmOnboardingUpdate, 0, 0);
      }

      ULONGLONG last_tick = 0;
      const auto res = DownloadAndVerifyFile(
          spec.url, dest.wstring(), spec.sha256,
          [this, k, total_n, &spec, target_hwnd, &last_tick](
              float frac, uint64_t received, uint64_t total) {
            const float overall =
                (static_cast<float>(k) + frac) / static_cast<float>(std::max<size_t>(1, total_n));
            ob_progress_.store(overall);
            const ULONGLONG now = ::GetTickCount64();
            if (now - last_tick >= 120 || frac >= 0.999f) {
              last_tick = now;
              std::wstring st = std::wstring(L"正在下载 ") + spec.title + L" · ";
              if (total > 0) {
                st += FormatFileSize(received) + L" / " + FormatFileSize(total);
              } else {
                st += FormatFileSize(received);
              }
              {
                std::lock_guard<std::mutex> lk(ob_mu_);
                ob_status_ = std::move(st);
              }
              if (target_hwnd && ::IsWindow(target_hwnd)) {
                ::PostMessageW(target_hwnd, kWmOnboardingUpdate, 0, 0);
              }
            }
          },
          &ob_cancel_);

      if (res.ok) {
        ++ok_count;
      } else {
        all_ok = false;
        last_err = res.error;
        break;
      }
    }

    {
      std::lock_guard<std::mutex> lk(ob_mu_);
      ob_status_.clear();
      ob_done_need_deploy_ = (ok_count > 0);
      if (all_ok) {
        ob_done_toast_ = L"模型下载并校验完成，已自动部署";
      } else if (ok_count > 0) {
        ob_done_toast_ = L"部分模型已安装：" + last_err;
      } else {
        ob_done_toast_ = last_err.empty() ? L"模型下载失败" : last_err;
      }
    }
    ob_busy_.store(false);
    if (target_hwnd && ::IsWindow(target_hwnd)) {
      ::PostMessageW(target_hwnd, kWmOnboardingDone, 0, 0);
    }
  }).detach();
}

void SettingsWindow::PaintResourcesPage() {
  const float x = kContentX;
  const float w = kContentW;
  PaintPageHeader(L"引导", L"");

  const std::string user_dir = UserDirUtf8(cb_);
  const bool schemas_ok = cached_schemas_ok_;
  const bool tsf_ok = cached_tsf_ok_;
  const bool* model_ok = cached_model_ok_;
  const uintmax_t* model_sz = cached_model_sz_;
  const int done_steps = (schemas_ok ? 1 : 0) + (tsf_ok ? 1 : 0) +
                         (model_ok[0] ? 1 : 0) + (model_ok[1] ? 1 : 0);
  const bool busy = ob_busy_.load();
  std::wstring busy_status;
  {
    std::lock_guard<std::mutex> lk(ob_mu_);
    busy_status = ob_status_;
  }

  // Welcome & real progress banner (matches ibus-setup-hkrime onboarding page)
  float y = 54.0f;
  FillGradientRound(x, y, w, 114.0f, 17.0f, 0x2CCDA5u, dark_ui_ ? 0.20f : 0.15f,
                    0x509DFFu, dark_ui_ ? 0.22f : 0.16f, false);
  DrawBannerArt(x, y, w, 114.0f, 4);
  const wchar_t* banner_title =
      busy ? L"正在配置" : (done_steps == 4 ? L"一切就绪" : L"设置 hkrime");
  std::wstring banner_sub;
  if (busy && !busy_status.empty()) {
    banner_sub = busy_status;
  } else if (done_steps == 4) {
    banner_sub = L"已完成 4 / 4 项 · 按 Win+Space 切换至 HKRIME 开始输入";
  } else {
    banner_sub = L"已完成 " + std::to_wstring(done_steps) +
                 L" / 4 项 · 按下方步骤补齐方案、输入法服务与预测模型";
  }
  DrawText(banner_title, x + 24.0f, y + 18.0f, 260.0f, 28.0f, fmt_title_, c_text_);
  DrawText(banner_sub, x + 24.0f, y + 54.0f, 490.0f, 20.0f, fmt_small_, c_text2_);
  const float pb_x = x + 24.0f;
  const float pb_y = y + 84.0f;
  const float pb_w = w - 48.0f;
  const float frac = busy ? std::clamp(ob_progress_.load(), 0.05f, 1.0f)
                          : static_cast<float>(done_steps) / 4.0f;
  FillRound(pb_x, pb_y, pb_w, 6.0f, 3.0f, c_control_, 1.0f);
  if (frac > 0.0f) {
    FillRound(pb_x, pb_y, std::max(8.0f, pb_w * frac), 6.0f, 3.0f,
              busy ? c_accent_ : 0x16AA80u, 0.95f);
  }

  // Section 1: 输入与外观
  y = 184.0f;
  DrawText(L"输入与外观", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  y += 28.0f;
  DrawCard(x, y, w, 120.0f);

  // Row 1: Bundled schemas + deploy
  {
    const float ry = y + 6.0f;
    DrawBadge(x + 18.0f, ry + 11.0f, 32.0f, 32.0f, L"字", 0x007AFFu, 0x007AFFu, 9.0f);
    DrawText(L"高峰客语 · 雾凇拼音", x + 62.0f, ry + 7.0f, 320.0f, 20.0f, fmt_body_, c_text_);
    const std::wstring sub =
        schemas_ok
            ? (L"已就绪（共 " + std::to_wstring(schemas_.size()) + L" 个方案），保留用户词库")
            : L"尚未安装内置方案与词典，点击右侧一键安装";
    DrawText(sub, x + 62.0f, ry + 28.0f, 390.0f, 16.0f, fmt_small_,
             schemas_ok ? 0x16AA80u : c_text2_);
    const float bw = 96.0f;
    const float bx = x + w - 20.0f - bw;
    const float by = ry + 11.0f;
    const bool primary = !schemas_ok;
    const uint32_t bg = busy ? c_control_
                             : (primary ? c_accent_
                                        : (hovered_id_ == kCtrlObInstallSchemas ? c_hover_ : c_control_));
    FillRound(bx, by, bw, 32.0f, 8.0f, bg,
              (!busy && primary && hovered_id_ != kCtrlObInstallSchemas) ? 0.92f : 1.0f);
    DrawText(schemas_ok ? L"重新部署" : L"安装方案", bx, by, bw, 32.0f, fmt_small_,
             (primary && !busy) ? 0xFFFFFFu : (busy ? c_muted_ : c_text_),
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!busy) AddHit(kCtrlObInstallSchemas, bx, by, bw, 32.0f);
  }

  FillRound(x + 16.0f, y + 60.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);

  // Row 2: Windows TSF service & Theme shortcut
  {
    const float ry = y + 62.0f;
    DrawBadge(x + 18.0f, ry + 11.0f, 32.0f, 32.0f, L"✦", 0x8B5CF6u, 0x8B5CF6u, 9.0f);
    DrawText(L"Windows TSF 输入法服务", x + 62.0f, ry + 7.0f, 320.0f, 20.0f, fmt_body_, c_text_);
    DrawText(tsf_ok ? L"已注册启用 · 按 Win+Space 切换输入法"
                    : L"未注册系统输入法服务，点击右侧授权注册",
             x + 62.0f, ry + 28.0f, 390.0f, 16.0f, fmt_small_,
             tsf_ok ? 0x16AA80u : 0xE05A47u);
    const float bw = 96.0f;
    const float bx = x + w - 20.0f - bw;
    const float by = ry + 11.0f;
    const int hit_id = tsf_ok ? kCtrlObGotoThemes : kCtrlObRegisterTsf;
    const bool primary = !tsf_ok;
    const uint32_t bg = busy ? c_control_
                             : (primary ? c_accent_
                                        : (hovered_id_ == hit_id ? c_hover_ : c_control_));
    FillRound(bx, by, bw, 32.0f, 8.0f, bg,
              (!busy && primary && hovered_id_ != hit_id) ? 0.92f : 1.0f);
    DrawText(tsf_ok ? L"选主题" : L"立即注册", bx, by, bw, 32.0f, fmt_small_,
             (primary && !busy) ? 0xFFFFFFu : (busy ? c_muted_ : c_text_),
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!busy) AddHit(hit_id, bx, by, bw, 32.0f);
  }

  // Section 2: 整句预测模型 (real WinHTTP + SHA-256 downloader)
  y += 136.0f;
  DrawText(L"整句预测模型", x + 4.0f, y, 200.0f, 22.0f, fmt_section_, c_text_);
  {
    const bool all_models_ok = model_ok[0] && model_ok[1];
    const float dir_w = 82.0f;
    const float dir_x = x + w - dir_w;
    const float dl_w = 84.0f;
    const float dl_x = dir_x - 8.0f - dl_w;
    const float btn_y = y - 3.0f;

    const bool dl_primary = !all_models_ok && !busy;
    FillRound(dl_x, btn_y, dl_w, 26.0f, 7.0f,
              dl_primary ? c_accent_
                         : (hovered_id_ == kCtrlObDownloadAll && !busy ? c_hover_ : c_control_),
              1.0f);
    DrawText(all_models_ok ? L"全部更新" : L"全部下载", dl_x, btn_y, dl_w, 26.0f, fmt_small_,
             dl_primary ? 0xFFFFFFu : (busy ? c_muted_ : c_text_),
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!busy) AddHit(kCtrlObDownloadAll, dl_x, btn_y, dl_w, 26.0f);

    FillRound(dir_x, btn_y, dir_w, 26.0f, 7.0f,
              hovered_id_ == kCtrlOpenModelsDir ? c_hover_ : c_control_, 1.0f);
    DrawText(L"模型目录", dir_x, btn_y, dir_w, 26.0f, fmt_small_, c_text_,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    AddHit(kCtrlOpenModelsDir, dir_x, btn_y, dir_w, 26.0f);
  }

  y += 28.0f;
  DrawCard(x, y, w, 120.0f);
  for (int i = 0; i < 2; ++i) {
    const auto& spec = kPublicModels[i];
    const float ry = y + 6.0f + i * 56.0f;
    if (i > 0) FillRound(x + 16.0f, ry - 2.0f, w - 32.0f, 1.0f, 0.0f, c_border_, 0.65f);
    DrawBadge(x + 18.0f, ry + 11.0f, 32.0f, 32.0f, spec.badge, spec.badge_rgb, spec.badge_rgb, 9.0f);
    const std::wstring title = std::wstring(spec.title) + L"  ·  " + spec.size_label;
    DrawText(title, x + 62.0f, ry + 7.0f, 320.0f, 20.0f, fmt_body_, c_text_);
    const std::wstring status =
        model_ok[i]
            ? (L"已安装（" + FormatFileSize(model_sz[i]) + L"，SHA-256 校验通过）")
            : L"未安装 · 下载后自动启用整句预测";
    DrawText(status, x + 62.0f, ry + 28.0f, 390.0f, 16.0f, fmt_small_,
             model_ok[i] ? 0x16AA80u : c_text2_);

    const int hit_id = kCtrlObDownloadModelBase + i;
    const float bw = 96.0f;
    const float bx = x + w - 20.0f - bw;
    const float by = ry + 11.0f;
    const bool primary = !model_ok[i];
    const uint32_t bg = busy ? c_control_
                             : (primary ? c_accent_
                                        : (hovered_id_ == hit_id ? c_hover_ : c_control_));
    FillRound(bx, by, bw, 32.0f, 8.0f, bg,
              (!busy && primary && hovered_id_ != hit_id) ? 0.92f : 1.0f);
    DrawText(model_ok[i] ? L"重新下载" : L"下载模型", bx, by, bw, 32.0f, fmt_small_,
             (primary && !busy) ? 0xFFFFFFu : (busy ? c_muted_ : c_text_),
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!busy) AddHit(hit_id, bx, by, bw, 32.0f);
  }

  // Subtle bottom config dir footer
  y += 130.0f;
  if (y + 22.0f <= kContentBottom) {
    DrawText(L"数据目录：" + Utf8ToWide(user_dir), x + 4.0f, y, w - 8.0f, 20.0f,
             fmt_small_, c_muted_);
  }
}

void SettingsWindow::PaintResourcePopup() {
  if (resource_popup_ == 0) return;
  FillRound(0.0f, 0.0f, kWinW, kWinH, 0.0f, 0x000000u, 0.35f);
  AddHit(kCtrlPopupBackdrop, 0.0f, 0.0f, kWinW, kWinH);
  const float px = 290.0f;
  const float py = 180.0f;
  const float pw = 420.0f;
  const float ph = 400.0f;
  FillRound(px, py, pw, ph, 14.0f, c_card_, 1.0f);
  StrokeRound(px, py, pw, ph, 14.0f, c_border_, 1.0f, 1.0f);
  const std::string user_dir = UserDirUtf8(cb_);
  const wchar_t* title = resource_popup_ == 1 ? L"已安装的输入方案" : L"已安装的模型";
  DrawText(title, px + 24.0f, py + 20.0f, 280.0f, 26.0f, fmt_section_, c_text_);
  const float cbx = px + pw - 24.0f - 26.0f;
  if (hovered_id_ == kCtrlPopupClose) FillRound(cbx, py + 18.0f, 26.0f, 26.0f, 6.0f, c_hover_, 1.0f);
  DrawText(L"\uE8BB", cbx, py + 18.0f, 26.0f, 26.0f, fmt_icon_, c_text2_,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  AddHit(kCtrlPopupClose, cbx, py + 18.0f, 26.0f, 26.0f);
  float ly = py + 66.0f;
  if (resource_popup_ == 1) {
    for (const auto& s : schemas_) {
      if (ly + 30.0f > py + ph - 16.0f) break;
      DrawText(s.name, px + 24.0f, ly, 220.0f, 22.0f, fmt_body_, c_text_);
      DrawText(Utf8ToWide(s.id), px + 250.0f, ly + 2.0f, pw - 274.0f, 18.0f, fmt_small_,
               c_text2_, DWRITE_TEXT_ALIGNMENT_TRAILING);
      ly += 30.0f;
    }
  } else {
    const auto& models = cached_model_paths_;
    if (models.empty()) {
      DrawText(L"暂无模型文件", px + 24.0f, ly, pw - 48.0f, 22.0f, fmt_small_, c_text2_);
    } else {
      for (const auto& m : models) {
        if (ly + 30.0f > py + ph - 16.0f) break;
        std::error_code ec;
        const uintmax_t sz = std::filesystem::file_size(m, ec);
        DrawText(ModelDisplayName(m.filename().wstring()), px + 24.0f, ly, 240.0f, 22.0f, fmt_body_, c_text_);
        DrawText(FormatFileSize(sz), px + 270.0f, ly + 2.0f, pw - 294.0f, 18.0f, fmt_small_,
                 c_text2_, DWRITE_TEXT_ALIGNMENT_TRAILING);
        ly += 30.0f;
      }
    }
  }
}

void SettingsWindow::PaintToast() {
  if (toast_text_.empty() || ::GetTickCount64() >= toast_until_) return;
  float measured = 220.0f;
  if (dw_factory_ && fmt_small_) {
    IDWriteTextLayout* layout = nullptr;
    if (SUCCEEDED(dw_factory_->CreateTextLayout(toast_text_.c_str(),
                                                static_cast<UINT32>(toast_text_.size()),
                                                fmt_small_, 480.0f, 36.0f, &layout)) &&
        layout) {
      DWRITE_TEXT_METRICS m{};
      layout->GetMetrics(&m);
      measured = std::ceil(m.widthIncludingTrailingWhitespace);
      layout->Release();
    }
  }
  const float tw = std::clamp(measured + 40.0f, 180.0f, 440.0f);
  const float tx = kContentX + (kContentW - tw) / 2.0f;
  const float ty = kContentBottom - 44.0f;
  FillRound(tx, ty, tw, 36.0f, 18.0f, c_accent_, 0.95f);
  DrawText(toast_text_, tx + 16.0f, ty, tw - 32.0f, 36.0f, fmt_small_, 0xFFFFFFu,
           DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}

void SettingsWindow::Paint() {
  if (!EnsureRenderTarget()) return;

  app_pal_ = ResolveThemePalette(cfg_.color_scheme, cfg_.color_mode);
  dark_ui_ = (cfg_.color_mode == "dark") ||
             (cfg_.color_mode == "auto" && cached_sys_dark_);
  if (dark_ui_) {
    c_bg_ = 0x1E1E22;
    c_sidebar_ = 0x18181B;
    c_card_ = 0x26262B;
    c_border_ = 0x36363D;
    c_text_ = 0xF3F4F6;
    c_text2_ = 0xA1A7B3;
    c_muted_ = 0x717682;
    c_hover_ = 0x303037;
    c_control_ = 0x303037;
    c_toggle_off_ = 0x4B505C;
    c_accent_ = 0x3584E4;
  } else {
    c_bg_ = 0xFAFAFB;
    c_sidebar_ = 0xF2F3F5;
    c_card_ = 0xFFFFFF;
    c_border_ = 0xE5E7EB;
    c_text_ = 0x1D1D1F;
    c_text2_ = 0x6B7280;
    c_muted_ = 0x9CA3AF;
    c_hover_ = 0xE9EBEF;
    c_control_ = 0xECEEF2;
    c_toggle_off_ = 0xC7CCD6;
    c_accent_ = 0x0675EC;
  }

  hits_.clear();
  rt_->BeginDraw();
  rt_->Clear(RgbColor(c_bg_, 1.0f));

  PaintSidebar();
  switch (cur_page_) {
    case 0: PaintGeneralPage(); break;
    case 1:
      if (detail_schema_id_.empty()) PaintSchemasPage();
      else PaintSchemaDetailPage();
      break;
    case 2: PaintCandidatePage(); break;
    case 3: PaintThemesPage(); break;
    case 4: PaintResourcesPage(); break;
    default: break;
  }
  PaintFooter();
  PaintTitleBarControls();
  PaintResourcePopup();
  PaintToast();

  if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
    DiscardRenderTarget();
  }
}

void SettingsWindow::OnClick(int id) {
  if (id >= kCtrlNavBase && id < kCtrlNavBase + 5) {
    cur_page_ = id - kCtrlNavBase;
    detail_schema_id_.clear();
    detail_scroll_ = 0.0f;
    schema_scroll_ = 0.0f;
    hovered_id_ = 0;
    resource_popup_ = 0;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlMin) { if (hwnd_) ::ShowWindow(hwnd_, SW_MINIMIZE); return; }
  if (id == kCtrlClose) { if (hwnd_) ::ShowWindow(hwnd_, SW_HIDE); return; }
  if (id == kCtrlPopupBackdrop || id == kCtrlPopupClose) {
    resource_popup_ = 0;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }

  if (id == kCtrlSimp) { cfg_.traditional = false; ApplyConfigChange(); return; }
  if (id == kCtrlTrad) { cfg_.traditional = true; ApplyConfigChange(); return; }
  if (id == kCtrlEmoji) { cfg_.emoji = !cfg_.emoji; ApplyConfigChange(); return; }
  if (id == kCtrlKaomoji) { cfg_.kaomoji = !cfg_.kaomoji; ApplyConfigChange(); return; }
  if (id == kCtrlCustomPhrase) { cfg_.custom_phrase = !cfg_.custom_phrase; ApplyConfigChange(); return; }

  if (id == kCtrlOpenDir) {
    if (cb_.get_user_dir_w) {
      const std::wstring dir = cb_.get_user_dir_w();
      ::ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    return;
  }
  if (id == kCtrlResourceSchemes) {
    resource_popup_ = 1;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlResourceModels) {
    resource_popup_ = 2;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlDeploy || id == kCtrlObInstallSchemas) {
    StartSchemaInstall();
    return;
  }
  if (id == kCtrlObRegisterTsf) {
    StartTsfRegister();
    return;
  }
  if (id == kCtrlObGotoThemes) {
    cur_page_ = 3;
    detail_schema_id_.clear();
    hovered_id_ = 0;
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlObDownloadAll) {
    StartModelDownload(-1);
    return;
  }
  if (id >= kCtrlObDownloadModelBase && id < kCtrlObDownloadModelBase + 2) {
    StartModelDownload(id - kCtrlObDownloadModelBase);
    return;
  }
  if (id == kCtrlOpenModelsDir) {
    const std::filesystem::path dir = std::filesystem::path(UserDirUtf8(cb_)) / "models";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ::ShellExecuteW(hwnd_, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return;
  }

  if (id == kCtrlHoriz) { cfg_.horizontal = true; ApplyConfigChange(); return; }
  if (id == kCtrlVert) { cfg_.horizontal = false; ApplyConfigChange(); return; }
  if (id == kCtrlCommentAuto) { cfg_.comment_mode = "auto"; ApplyConfigChange(); return; }
  if (id == kCtrlCommentOff) { cfg_.comment_mode = "off"; ApplyConfigChange(); return; }
  if (id == kCtrlCommentShow) { cfg_.comment_mode = "show"; ApplyConfigChange(); return; }
  if (id == kCtrlPageDec) {
    cfg_.page_size = std::clamp(cfg_.page_size - 1, 3, 9);
    ApplyConfigChange();
    return;
  }
  if (id == kCtrlPageInc) {
    cfg_.page_size = std::clamp(cfg_.page_size + 1, 3, 9);
    ApplyConfigChange();
    return;
  }
  if (id == kCtrlInline) { cfg_.inline_preedit = !cfg_.inline_preedit; ApplyConfigChange(); return; }
  if (id == kCtrlPreComp) { if (cfg_.inline_preedit) { cfg_.preedit_style = "composition"; ApplyConfigChange(); } return; }
  if (id == kCtrlPrePrev) { if (cfg_.inline_preedit) { cfg_.preedit_style = "preview"; ApplyConfigChange(); } return; }

  if (id == kCtrlModeAuto) { cfg_.color_mode = "auto"; ApplyThemeChange(); return; }
  if (id == kCtrlModeLight) { cfg_.color_mode = "light"; ApplyThemeChange(); return; }
  if (id == kCtrlModeDark) { cfg_.color_mode = "dark"; ApplyThemeChange(); return; }
  if (id == kCtrlRefreshThemes) {
    ReloadUserThemes(UserDirUtf8(cb_));
    app_pal_ = ResolveThemePalette(cfg_.color_scheme, cfg_.color_mode);
    SetToast(L"主题列表已刷新");
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlOpenThemesDir) {
    const std::string dir = UserDirUtf8(cb_);
    if (!dir.empty()) {
      const std::filesystem::path themes_dir = std::filesystem::path(dir) / "themes";
      std::error_code ec;
      std::filesystem::create_directories(themes_dir, ec);
      ::ShellExecuteW(nullptr, L"open", themes_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    return;
  }
  {
    const auto opts = GetAllThemeOptions();
    if (id >= kCtrlThemeBase && id < kCtrlThemeBase + static_cast<int>(opts.size())) {
      cfg_.color_scheme = opts[id - kCtrlThemeBase].id;
      ApplyThemeChange();
      return;
    }
  }

  if (id == kCtrlRefreshSchemas) {
    StartDeployAsync(false, L"方案列表已刷新");
    return;
  }
  if (id == kCtrlBack) {
    detail_schema_id_.clear();
    detail_scroll_ = 0.0f;
    SyncSchemasFromCallbacks(false);
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id == kCtrlDetailUse && !detail_schema_id_.empty()) {
    if (!HasEnabled(cfg_, detail_schema_id_)) {
      SetEnabled(cfg_, detail_schema_id_, true);
    }
    cfg_.active_schema = detail_schema_id_;
    ApplyConfigChange();
    if (cb_.select_active_schema) cb_.select_active_schema(detail_schema_id_);
    for (auto& s : schemas_) {
      s.enabled = HasEnabled(cfg_, s.id);
      s.active = (cfg_.active_schema == s.id);
    }
    SetToast(L"已切换当前方案");
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (id >= kCtrlSchemaRowBase && id < kCtrlSchemaRowBase + 200) {
    const int idx = id - kCtrlSchemaRowBase;
    if (idx >= 0 && idx < static_cast<int>(schemas_.size())) {
      ShowSchemaDetail(schemas_[idx].id);
    }
    return;
  }
  if (id >= kCtrlSchemaUseBase && id < kCtrlSchemaUseBase + 200) {
    const int idx = id - kCtrlSchemaUseBase;
    if (idx >= 0 && idx < static_cast<int>(schemas_.size())) {
      const std::string sid = schemas_[idx].id;
      const std::wstring sname = schemas_[idx].name;
      if (schemas_[idx].support_level == 0) return;
      if (!HasEnabled(cfg_, sid)) SetEnabled(cfg_, sid, true);
      cfg_.active_schema = sid;
      ApplyConfigChange();
      if (cb_.select_active_schema) cb_.select_active_schema(sid);
      for (auto& s : schemas_) {
        s.enabled = HasEnabled(cfg_, s.id);
        s.active = (cfg_.active_schema == s.id);
      }
      SetToast(L"已切换至 " + sname);
      if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return;
  }
  if (id >= kCtrlSchemaSwitchBase && id < kCtrlSchemaSwitchBase + 200) {
    const int idx = id - kCtrlSchemaSwitchBase;
    if (idx >= 0 && idx < static_cast<int>(schemas_.size())) {
      const std::string sid = schemas_[idx].id;
      const std::wstring sname = schemas_[idx].name;
      if (schemas_[idx].support_level == 0) return;
      const bool enable = !HasEnabled(cfg_, sid);
      if (!enable && cfg_.enabled_schemas.size() <= 1) {
        SetToast(L"至少保留一个启用的输入方案");
        return;
      }
      SetEnabled(cfg_, sid, enable);
      if (!enable && cfg_.active_schema == sid && !cfg_.enabled_schemas.empty()) {
        cfg_.active_schema = cfg_.enabled_schemas.front();
      }
      ApplyConfigChange();
      for (auto& s : schemas_) {
        s.enabled = HasEnabled(cfg_, s.id);
        s.active = (cfg_.active_schema == s.id);
      }
      SetToast(enable ? (L"已启用 " + sname) : (L"已停用 " + sname));
      if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return;
  }

  if (!detail_schema_id_.empty()) {
    const std::string sid = detail_schema_id_;
    if (id == kCtrlDetailEnable) {
      const bool enable = !HasEnabled(cfg_, sid);
      if (!enable && cfg_.enabled_schemas.size() <= 1) {
        SetToast(L"至少保留一个启用的输入方案");
        return;
      }
      SetEnabled(cfg_, sid, enable);
      if (!enable && cfg_.active_schema == sid && !cfg_.enabled_schemas.empty()) {
        cfg_.active_schema = cfg_.enabled_schemas.front();
      }
      for (auto& s : schemas_) {
        s.enabled = HasEnabled(cfg_, s.id);
        s.active = (cfg_.active_schema == s.id);
      }
      ApplyConfigChange();
      return;
    }
    if (id == kCtrlDetailTableAutoSelect) {
      auto& sp = EnsurePrefs(cfg_, sid);
      sp.auto_select = !EffectiveTableAuto(detail_meta_, cfg_, sid);
      ApplyConfigChange();
      return;
    }
    if (id == kCtrlDetailTableCompletion) {
      auto& sp = EnsurePrefs(cfg_, sid);
      sp.completion = !EffectiveTableCompletion(detail_meta_, cfg_, sid);
      ApplyConfigChange();
      return;
    }
    if (id == kCtrlDetailMaxLen) {
      std::vector<int> lengths = {0, 2, 3, 4, 5, 6};
      const int cur = EffectiveMaxCodeLength(detail_meta_, cfg_, sid);
      if (std::find(lengths.begin(), lengths.end(), cur) == lengths.end()) lengths.push_back(cur);
      std::sort(lengths.begin(), lengths.end());
      auto it = std::find(lengths.begin(), lengths.end(), cur);
      const int next = lengths[(static_cast<size_t>(it - lengths.begin()) + 1) % lengths.size()];
      EnsurePrefs(cfg_, sid).max_code_length = next;
      ApplyConfigChange();
      return;
    }
    if (id == kCtrlDetailGrammar) {
      auto& sp = EnsurePrefs(cfg_, sid);
      sp.grammar = !EffectiveGrammar(detail_meta_, cfg_, sid);
      ApplyConfigChange();
      return;
    }
  }

  if (id == kCtrlApply) {
    if (!dirty_) return;
    if (cb_.apply_config) cb_.apply_config(cfg_);
    dirty_ = false;
    SyncSchemasFromCallbacks();
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
}

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  SettingsWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<SettingsWindow*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
    return TRUE;
  }
  self = reinterpret_cast<SettingsWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  return self ? self->HandleMessage(msg, wp, lp) : ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SettingsWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_NCHITTEST: {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ::ScreenToClient(hwnd_, &pt);
      const float dx = PxToDip(pt.x);
      const float dy = PxToDip(pt.y);
      const bool in_win_buttons = (dx >= kWinW - 96.0f && dy < 48.0f && dy >= 0.0f);
      const bool in_detail_back =
          !detail_schema_id_.empty() && dx >= kContentX && dx <= kContentX + 34.0f &&
          dy >= 20.0f && dy <= 54.0f;
      if (!in_win_buttons && !in_detail_back && dy >= 0.0f && dy < 92.0f &&
          dx >= 0.0f && dx <= kWinW) {
        return HTCAPTION;
      }
      return HTCLIENT;
    }
    case WM_SIZE: {
      if (rt_) {
        rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, LOWORD(lp))),
                                static_cast<UINT32>(std::max<LONG>(1, HIWORD(lp)))));
      }
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    case WM_DPICHANGED: {
      dpi_ = static_cast<int>(HIWORD(wp));
      if (dpi_ <= 0) dpi_ = 96;
      const RECT* prc = reinterpret_cast<const RECT*>(lp);
      if (prc) {
        ::SetWindowPos(hwnd_, nullptr, prc->left, prc->top,
                       prc->right - prc->left, prc->bottom - prc->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
      }
      DiscardRenderTarget();
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!mouse_tracking_) {
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd_;
        ::TrackMouseEvent(&tme);
        mouse_tracking_ = true;
      }
      const int id = HitTest(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
      if (id != hovered_id_) {
        hovered_id_ = id;
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }
    case WM_MOUSELEAVE:
      mouse_tracking_ = false;
      if (hovered_id_ != 0) {
        hovered_id_ = 0;
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        ::SetCursor(::LoadCursorW(nullptr, hovered_id_ != 0 ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_LBUTTONDOWN: {
      const int id = HitTest(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
      if (id != 0) OnClick(id);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      const int delta = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
      if (cur_page_ == 1) {
        if (!detail_schema_id_.empty()) {
          detail_scroll_ = std::clamp(detail_scroll_ - static_cast<float>(delta) * 60.0f,
                                      0.0f, detail_max_scroll_);
        } else {
          schema_scroll_ = std::clamp(schema_scroll_ - static_cast<float>(delta) * 55.0f,
                                      0.0f, schema_max_scroll_);
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      } else if (cur_page_ == 3 && theme_max_scroll_ > 0.0f) {
        theme_scroll_ = std::clamp(theme_scroll_ - static_cast<float>(delta) * 55.0f,
                                   0.0f, theme_max_scroll_);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) {
        if (resource_popup_ != 0) {
          resource_popup_ = 0;
          ::InvalidateRect(hwnd_, nullptr, FALSE);
        } else if (!detail_schema_id_.empty()) {
          detail_schema_id_.clear();
          detail_scroll_ = 0.0f;
          ReloadFromCallbacks();
        } else {
          ::ShowWindow(hwnd_, SW_HIDE);
        }
        return 0;
      }
      break;
    case kWmOnboardingUpdate:
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    case kWmExternalRefresh:
      ReloadFromCallbacks(false);
      return 0;
    case kWmDeployDone: {
      std::wstring toast;
      {
        std::lock_guard<std::mutex> lk(ob_mu_);
        toast = deploy_done_toast_;
        deploy_done_toast_.clear();
      }
      dirty_ = false;
      ReloadFromCallbacks(true);
      if (!toast.empty()) SetToast(toast);
      return 0;
    }
    case WM_SETTINGCHANGE:
      cached_sys_dark_ = IsWindowsDarkMode();
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    case kWmOnboardingDone: {
      std::wstring toast;
      bool need_deploy = false;
      {
        std::lock_guard<std::mutex> lk(ob_mu_);
        toast = ob_done_toast_;
        need_deploy = ob_done_need_deploy_;
      }
      if (need_deploy) {
        StartDeployAsync(false, toast);
      } else {
        dirty_ = false;
        ReloadFromCallbacks(true);
        if (!toast.empty()) SetToast(toast);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }
    case WM_TIMER:
      if (wp == 1) {
        if (toast_text_.empty() || ::GetTickCount64() >= toast_until_) {
          ::KillTimer(hwnd_, 1);
          toast_text_.clear();
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE && cb_.get_config && !dirty_) {
        ReloadFromCallbacks(false);
      }
      break;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      ::BeginPaint(hwnd_, &ps);
      Paint();
      ::EndPaint(hwnd_, &ps);
      return 0;
    }
    case WM_CLOSE:
      ::ShowWindow(hwnd_, SW_HIDE);
      return 0;
    case WM_DESTROY:
      hwnd_ = nullptr;
      return 0;
    default:
      break;
  }
  return ::DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace hkrime::win
