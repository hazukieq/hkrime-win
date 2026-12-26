#include "server/candidate_window.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

#include "common/candidate_policy.h"

namespace hkrime::win {
namespace {

constexpr wchar_t kCandidateWndClass[] = L"HkrimeCandidatePopup";
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwcpRound = 2;

constexpr float kMaxVertCardW = 380.0f;
constexpr float kMinVertCardW = 188.0f;
constexpr float kMaxHorizCardW = 640.0f;
constexpr float kHorizMaxItemTextW = 180.0f;
constexpr float kCommentGap = 8.0f;
constexpr float kListRowH = 30.0f;
constexpr float kPadX = 12.0f;
constexpr float kHeaderH = 34.0f;
constexpr float kTabsH = 30.0f;
constexpr float kFooterH = 24.0f;
constexpr float kCardRadius = 10.0f;
constexpr float kRowRadius = 6.0f;
constexpr D2D1_DRAW_TEXT_OPTIONS kTextOpts =
    D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT;

D2D1_COLOR_F RgbColor(uint32_t rgb, float alpha = 1.0f) {
  return D2D1::ColorF(
      static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
      static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
      static_cast<float>(rgb & 0xFF) / 255.0f,
      alpha);
}

}  // namespace

CandidateWindow::~CandidateWindow() { Destroy(); }

bool CandidateWindow::Create(HINSTANCE hinst) {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
  wc.lpfnWndProc = &CandidateWindow::WndProc;
  wc.hInstance = hinst;
  wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kCandidateWndClass;
  ::RegisterClassExW(&wc);

  hwnd_ = ::CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
      kCandidateWndClass,
      L"HKRIME Candidates",
      WS_POPUP,
      0, 0, win_w_, win_h_,
      nullptr, nullptr, hinst, this);
  if (!hwnd_) return false;

  if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                 nullptr, reinterpret_cast<void**>(&d2d_factory_)))) {
    return false;
  }
  if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dw_factory_)))) {
    return false;
  }

  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                13.0f, L"zh-CN", &fmt_preedit_);
  dw_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                11.0f, L"en-US", &fmt_page_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                15.0f, L"zh-CN", &fmt_cand_);
  dw_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.0f, L"en-US", &fmt_index_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                11.0f, L"zh-CN", &fmt_comment_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                10.5f, L"zh-CN", &fmt_hint_);
  dw_factory_->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                15.0f, L"zh-CN", &fmt_emoji_);
  dw_factory_->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                11.5f, L"zh-CN", &fmt_emoji_small_);

  for (auto* f : {fmt_preedit_, fmt_page_, fmt_cand_, fmt_index_, fmt_comment_, fmt_hint_,
                  fmt_emoji_, fmt_emoji_small_}) {
    if (f) {
      f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
  }
  if (fmt_page_) fmt_page_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
  if (fmt_index_) fmt_index_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  for (auto* f : {fmt_preedit_, fmt_cand_, fmt_comment_, fmt_hint_}) {
    if (!f) continue;
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    IDWriteInlineObject* ellipsis = nullptr;
    if (SUCCEEDED(dw_factory_->CreateEllipsisTrimmingSign(f, &ellipsis)) && ellipsis) {
      f->SetTrimming(&trim, ellipsis);
      ellipsis->Release();
    }
  }
  return true;
}

void CandidateWindow::Destroy() {
  StopMarquee();
  DiscardResources();
  if (fmt_emoji_small_) { fmt_emoji_small_->Release(); fmt_emoji_small_ = nullptr; }
  if (fmt_emoji_) { fmt_emoji_->Release(); fmt_emoji_ = nullptr; }
  if (fmt_hint_) { fmt_hint_->Release(); fmt_hint_ = nullptr; }
  if (fmt_comment_) { fmt_comment_->Release(); fmt_comment_ = nullptr; }
  if (fmt_index_) { fmt_index_->Release(); fmt_index_ = nullptr; }
  if (fmt_cand_) { fmt_cand_->Release(); fmt_cand_ = nullptr; }
  if (fmt_page_) { fmt_page_->Release(); fmt_page_ = nullptr; }
  if (fmt_preedit_) { fmt_preedit_->Release(); fmt_preedit_ = nullptr; }
  if (dw_factory_) { dw_factory_->Release(); dw_factory_ = nullptr; }
  if (d2d_factory_) { d2d_factory_->Release(); d2d_factory_ = nullptr; }
  if (hwnd_) {
    ::DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

int CandidateWindow::SymbolColumns() const {
  size_t max_len = 0;
  // Android HardwareSymbolOverlay computes spanCount from items.take(24) only.
  const size_t sample = std::min<size_t>(state_.items.size(), 24u);
  for (size_t i = 0; i < sample; ++i) {
    max_len = std::max(max_len, state_.items[i].text.size());
  }
  if (max_len >= 5) return 3;
  if (max_len >= 3) return 4;
  return 7;
}

int CandidateWindow::VisiblePanelRows() const {
  if (state_.panel == PanelKind::kSymbols) {
    const int cols = std::max(1, symbol_cols_);
    const int total_rows = static_cast<int>((state_.items.size() + cols - 1) / cols);
    return std::min(total_rows, 5);
  }
  return std::min(static_cast<int>(state_.items.size()), 8);
}

float CandidateWindow::MeasureTextWidth(const std::wstring& s, IDWriteTextFormat* fmt) const {
  if (s.empty() || !dw_factory_ || !fmt) return 0.0f;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory_->CreateTextLayout(
          s.c_str(), static_cast<UINT32>(s.size()), fmt, 4000.0f, 40.0f, &layout)) ||
      !layout) {
    return static_cast<float>(s.size()) * 14.0f;
  }
  DWRITE_TEXT_METRICS m{};
  layout->GetMetrics(&m);
  layout->Release();
  return std::ceil(m.widthIncludingTrailingWhitespace);
}

std::wstring CandidateWindow::FitTailWithEllipsis(const std::wstring& s, IDWriteTextFormat* fmt,
                                                  float max_w) const {
  if (s.empty() || max_w <= 12.0f) return {};
  if (MeasureTextWidth(s, fmt) <= max_w) return s;
  // Binary search the longest suffix that fits with a leading ellipsis so long
  // preedit strings always show the active tail the user is currently typing.
  size_t lo = 1;
  size_t hi = s.size();
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const std::wstring cand = L"\u2026" + s.substr(mid);
    if (MeasureTextWidth(cand, fmt) <= max_w) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  if (lo >= s.size()) return L"\u2026";
  return L"\u2026" + s.substr(lo);
}

constexpr UINT_PTR kMarqueeDelayTimerId = 1;
constexpr UINT_PTR kMarqueeTickTimerId = 2;
constexpr UINT kMarqueeInitialDelayMs = 650;
constexpr UINT kMarqueeLoopPauseMs = 900;
constexpr UINT kMarqueeTickMs = 16;
constexpr float kMarqueeSpeedPxPerSec = 36.0f;
constexpr float kMarqueeGapPx = 32.0f;

void CandidateWindow::DrawClippedText(const std::wstring& text, IDWriteTextFormat* fmt,
                                      const D2D1_RECT_F& rc, uint32_t rgb, float alpha) {
  if (!rt_ || !solid_brush_ || !fmt || text.empty() || rc.right <= rc.left || rc.bottom <= rc.top) {
    return;
  }
  solid_brush_->SetColor(RgbColor(rgb, alpha));
  rt_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, rc, solid_brush_, kTextOpts);
}

void CandidateWindow::DrawMarqueeText(const std::wstring& text, IDWriteTextFormat* fmt,
                                      const D2D1_RECT_F& rc, float full_w,
                                      uint32_t rgb, float alpha) {
  if (!rt_ || !solid_brush_ || !fmt || text.empty() || rc.right <= rc.left || rc.bottom <= rc.top) {
    return;
  }
  const float avail_w = rc.right - rc.left;
  if (!marquee_running_ || full_w <= avail_w + 1.0f) {
    DrawClippedText(text, fmt, rc, rgb, alpha);
    return;
  }
  const float cycle_dist = full_w + kMarqueeGapPx;
  const ULONGLONG scroll_ms = std::max<ULONGLONG>(
      1, static_cast<ULONGLONG>((cycle_dist / kMarqueeSpeedPxPerSec) * 1000.0f));
  const ULONGLONG loop_ms = scroll_ms + kMarqueeLoopPauseMs;
  const ULONGLONG now = ::GetTickCount64();
  const ULONGLONG elapsed = (now >= marquee_start_ms_) ? ((now - marquee_start_ms_) % loop_ms) : 0;
  const float offset = (elapsed < scroll_ms)
                           ? (static_cast<float>(elapsed) / 1000.0f) * kMarqueeSpeedPxPerSec
                           : 0.0f;
  solid_brush_->SetColor(RgbColor(rgb, alpha));
  rt_->PushAxisAlignedClip(rc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  const D2D1_RECT_F r1 = D2D1::RectF(rc.left - offset, rc.top, rc.left - offset + full_w + 12.0f, rc.bottom);
  rt_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, r1, solid_brush_,
                 D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  if (offset > 0.0f && rc.left - offset + cycle_dist < rc.right) {
    const D2D1_RECT_F r2 = D2D1::RectF(rc.left - offset + cycle_dist, rc.top,
                                       rc.left - offset + cycle_dist + full_w + 12.0f, rc.bottom);
    rt_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, r2, solid_brush_,
                   D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  }
  rt_->PopAxisAlignedClip();
}

void CandidateWindow::StopMarquee() {
  if (hwnd_) {
    if (marquee_delay_pending_) ::KillTimer(hwnd_, kMarqueeDelayTimerId);
    if (marquee_running_) ::KillTimer(hwnd_, kMarqueeTickTimerId);
  }
  marquee_delay_pending_ = false;
  marquee_running_ = false;
  marquee_start_ms_ = 0;
}

void CandidateWindow::SyncMarqueeState() {
  if (!hwnd_ || !state_.visible || !has_any_overflow_ || state_.panel != PanelKind::kNone) {
    StopMarquee();
    marquee_sig_.clear();
    return;
  }
  std::wstring sig = state_.horizontal ? L"H|" : L"V|";
  sig += state_.page_label;
  for (const auto& it : state_.items) {
    sig.push_back(L'\x1F');
    sig += it.text;
  }
  if (sig != marquee_sig_) {
    StopMarquee();
    marquee_sig_ = std::move(sig);
    marquee_delay_pending_ = true;
    ::SetTimer(hwnd_, kMarqueeDelayTimerId, kMarqueeInitialDelayMs, nullptr);
  } else if (!marquee_running_ && !marquee_delay_pending_) {
    marquee_delay_pending_ = true;
    ::SetTimer(hwnd_, kMarqueeDelayTimerId, kMarqueeInitialDelayMs, nullptr);
  }
}

void CandidateWindow::ApplyState(const CandidateUiState& state) {
  state_ = state;
  if (!hwnd_) return;
  ::KillTimer(hwnd_, 3u /* kModeToastTimerId */);
  const bool is_toast = !state_.mode_toast.empty();
  if (!state_.visible || (!is_toast && state_.preedit.empty() && state_.page_label.empty() &&
                          state_.items.empty() && state_.tabs.empty())) {
    StopMarquee();
    marquee_sig_.clear();
    ::ShowWindow(hwnd_, SW_HIDE);
    return;
  }
  RebuildLayout();
  ResizeAndPosition();
  SyncMarqueeState();
  if (is_toast) {
    ::SetTimer(hwnd_, 3u /* kModeToastTimerId */, 950u, nullptr);
  }
  if (!::IsWindowVisible(hwnd_)) {
    ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  }
  ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::RebuildLayout() {
  effective_comments_.assign(state_.items.size(), std::wstring());
  horiz_item_widths_.assign(state_.items.size(), 0.0f);
  has_any_overflow_ = false;
  tabs_total_width_ = 0.0f;
  for (const auto& t : state_.tabs) {
    tabs_total_width_ += MeasureTextWidth(t, fmt_comment_) + 20.0f;
  }

  if (state_.panel == PanelKind::kNone) {
    const bool horizontal = state_.horizontal;
    const std::string& mode = state_.comment_mode;
    const float max_inner_w = (horizontal ? kMaxHorizCardW : kMaxVertCardW) - 20.0f;
    const float max_row_content_w = std::max(40.0f, max_inner_w - 22.0f);
    float total_with_comments = 0.0f;
    std::vector<float> raw_comment_widths(state_.items.size(), 0.0f);
    for (size_t i = 0; i < state_.items.size(); ++i) {
      const auto& it = state_.items[i];
      const float text_w = MeasureTextWidth(it.text, fmt_cand_);
      const float raw_cmt_w = it.comment.empty()
                                  ? 0.0f
                                  : kCommentGap + MeasureTextWidth(it.comment, fmt_comment_);
      raw_comment_widths[i] = raw_cmt_w;
      const bool allowed = !it.comment.empty() &&
          policy::CommentAllowed(mode, text_w, raw_cmt_w,
                                 horizontal ? kHorizMaxItemTextW : max_row_content_w);
      if (allowed) effective_comments_[i] = it.comment;
      if (horizontal) {
        const float fixed = 28.0f + (allowed ? raw_cmt_w : 0.0f);
        total_with_comments += fixed + text_w;
      }
    }
    if (horizontal) {
      total_with_comments += std::max(0, static_cast<int>(state_.items.size()) - 1) * 6.0f + 12.0f;
      if (policy::HidePageCommentsInAuto(mode, total_with_comments, max_inner_w)) {
        for (auto& c : effective_comments_) c.clear();
      }
    }

    if (horizontal) {
      for (size_t i = 0; i < state_.items.size(); ++i) {
        const auto& it = state_.items[i];
        const float full_w = MeasureTextWidth(it.text, fmt_cand_);
        if (full_w > kHorizMaxItemTextW + 1.0f) has_any_overflow_ = true;
        float text_w = std::min(full_w, kHorizMaxItemTextW);
        float w = 24.0f + text_w + 14.0f;
        if (!effective_comments_[i].empty()) w += raw_comment_widths[i] + 2.0f;
        w = std::max(w, 44.0f);
        horiz_item_widths_[i] = w;
      }
    } else {
      for (size_t i = 0; i < state_.items.size(); ++i) {
        const auto& it = state_.items[i];
        const float full_w = MeasureTextWidth(it.text, fmt_cand_);
        const float cmt_w = effective_comments_[i].empty() ? 0.0f : raw_comment_widths[i];
        const float max_avail = std::max(30.0f, kMaxVertCardW - kPadX - 32.0f - cmt_w);
        if (full_w > max_avail + 1.0f) has_any_overflow_ = true;
      }
    }
  } else {
    if (state_.panel == PanelKind::kSymbols) {
      symbol_cols_ = SymbolColumns();
    }
    if (prev_active_tab_ != state_.active_tab) {
      scroll_top_row_ = 0;
      prev_active_tab_ = state_.active_tab;
    }
    const int cols = (state_.panel == PanelKind::kSymbols) ? std::max(1, symbol_cols_) : 1;
    const int total_rows = static_cast<int>((state_.items.size() + cols - 1) / cols);
    const int visible_rows = std::max(1, VisiblePanelRows());
    const int max_scroll = std::max(0, total_rows - visible_rows);
    const int highlighted_row = state_.items.empty() ? 0 : (state_.highlighted / cols);
    if (highlighted_row < scroll_top_row_) scroll_top_row_ = highlighted_row;
    if (highlighted_row >= scroll_top_row_ + visible_rows) {
      scroll_top_row_ = highlighted_row - visible_rows + 1;
    }
    scroll_top_row_ = std::clamp(scroll_top_row_, 0, max_scroll);
  }
}

bool CandidateWindow::EnsureResources() {
  if (rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  ::GetClientRect(hwnd_, &rc);
  const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
  const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
  const UINT dpi = ::GetDpiForWindow(hwnd_);
  const float fdpi = static_cast<float>(dpi ? dpi : 96);

  // Try modern Direct3D11 + Direct2D DeviceContext + DirectComposition for crisp
  // per-pixel anti-aliased rounded corners on both Windows 10 and Windows 11.
  auto init_dcomp = [&]() -> bool {
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                     nullptr, 0, D3D11_SDK_VERSION, &d3d_device_, nullptr, nullptr);
    if (FAILED(hr)) {
      hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               nullptr, 0, D3D11_SDK_VERSION, &d3d_device_, nullptr, nullptr);
    }
    if (FAILED(hr) || !d3d_device_) return false;
    if (FAILED(d3d_device_->QueryInterface(__uuidof(IDXGIDevice),
                                           reinterpret_cast<void**>(&dxgi_device_))) || !dxgi_device_) {
      return false;
    }
    IDXGIFactory2* dxgi_factory = nullptr;
    IDXGIAdapter* adapter = nullptr;
    if (FAILED(dxgi_device_->GetAdapter(&adapter)) || !adapter) return false;
    hr = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&dxgi_factory));
    adapter->Release();
    if (FAILED(hr) || !dxgi_factory) return false;

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = w;
    scd.Height = h;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    hr = dxgi_factory->CreateSwapChainForComposition(dxgi_device_, &scd, nullptr, &swap_chain_);
    dxgi_factory->Release();
    if (FAILED(hr) || !swap_chain_) return false;

    if (FAILED(d2d_factory_->CreateDevice(dxgi_device_, &d2d_device_)) || !d2d_device_) return false;
    if (FAILED(d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_ctx_)) || !d2d_ctx_) {
      return false;
    }

    IDXGISurface* surf = nullptr;
    if (FAILED(swap_chain_->GetBuffer(0, __uuidof(IDXGISurface), reinterpret_cast<void**>(&surf))) || !surf) {
      return false;
    }
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        fdpi, fdpi);
    ID2D1Bitmap1* target_bmp = nullptr;
    hr = d2d_ctx_->CreateBitmapFromDxgiSurface(surf, &bp, &target_bmp);
    surf->Release();
    if (FAILED(hr) || !target_bmp) return false;
    d2d_ctx_->SetTarget(target_bmp);
    target_bmp->Release();
    d2d_ctx_->SetDpi(fdpi, fdpi);

    if (FAILED(::DCompositionCreateDevice(dxgi_device_, __uuidof(IDCompositionDevice),
                                          reinterpret_cast<void**>(&dcomp_device_))) || !dcomp_device_) {
      return false;
    }
    if (FAILED(dcomp_device_->CreateTargetForHwnd(hwnd_, TRUE, &dcomp_target_)) || !dcomp_target_) {
      return false;
    }
    if (FAILED(dcomp_device_->CreateVisual(&dcomp_visual_)) || !dcomp_visual_) return false;
    if (FAILED(dcomp_visual_->SetContent(swap_chain_))) return false;
    if (FAILED(dcomp_target_->SetRoot(dcomp_visual_))) return false;
    if (FAILED(dcomp_device_->Commit())) return false;

    rt_ = d2d_ctx_;
    use_dcomp_ = true;
    rt_->CreateSolidColorBrush(RgbColor(0x000000, 1.0f), &solid_brush_);
    return true;
  };

  if (init_dcomp()) return true;

  // Fallback to classic HwndRenderTarget if DirectComposition is unavailable (e.g. Session 0).
  DiscardResources();
  LONG_PTR ex = ::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
  if (ex & WS_EX_NOREDIRECTIONBITMAP) {
    ::SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex & ~WS_EX_NOREDIRECTIONBITMAP);
  }
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(),
          D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(w, h)),
          &hwnd_rt_)) || !hwnd_rt_) {
    return false;
  }
  hwnd_rt_->SetDpi(fdpi, fdpi);
  rt_ = hwnd_rt_;
  use_dcomp_ = false;
  rt_->CreateSolidColorBrush(RgbColor(0x000000, 1.0f), &solid_brush_);
  return true;
}

void CandidateWindow::DiscardResources() {
  if (solid_brush_) { solid_brush_->Release(); solid_brush_ = nullptr; }
  if (dcomp_visual_) { dcomp_visual_->Release(); dcomp_visual_ = nullptr; }
  if (dcomp_target_) { dcomp_target_->Release(); dcomp_target_ = nullptr; }
  if (dcomp_device_) { dcomp_device_->Release(); dcomp_device_ = nullptr; }
  if (d2d_ctx_) { d2d_ctx_->SetTarget(nullptr); d2d_ctx_->Release(); d2d_ctx_ = nullptr; }
  if (d2d_device_) { d2d_device_->Release(); d2d_device_ = nullptr; }
  if (swap_chain_) { swap_chain_->Release(); swap_chain_ = nullptr; }
  if (dxgi_device_) { dxgi_device_->Release(); dxgi_device_ = nullptr; }
  if (d3d_device_) { d3d_device_->Release(); d3d_device_ = nullptr; }
  if (hwnd_rt_) { hwnd_rt_->Release(); hwnd_rt_ = nullptr; }
  rt_ = nullptr;
  use_dcomp_ = false;
}

void CandidateWindow::ResizeAndPosition() {
  POINT caret_pt{state_.caret_rect.left, state_.caret_rect.bottom};
  HMONITOR mon = ::MonitorFromPoint(caret_pt, MONITOR_DEFAULTTONEAREST);
  UINT dpi = 0;
  if (mon) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const GetDpiForMonitorFn kGetDpiForMonitor = []() -> GetDpiForMonitorFn {
      HMODULE shcore = ::LoadLibraryW(L"shcore.dll");
      return shcore ? reinterpret_cast<GetDpiForMonitorFn>(
                          ::GetProcAddress(shcore, "GetDpiForMonitor"))
                    : nullptr;
    }();
    UINT dx = 0, dy = 0;
    if (kGetDpiForMonitor &&
        SUCCEEDED(kGetDpiForMonitor(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
      dpi = dx;
    }
  }
  if (dpi == 0) dpi = ::GetDpiForWindow(hwnd_);
  if (dpi == 0) dpi = 96;
  const float scale = static_cast<float>(dpi) / 96.0f;

  const bool is_toast = !state_.mode_toast.empty();
  const bool is_panel = (!is_toast && state_.panel != PanelKind::kNone);
  const bool is_symbols = (!is_toast && state_.panel == PanelKind::kSymbols);
  const bool is_horiz = (!is_toast && !is_panel && state_.horizontal);

  const float header_h = (state_.preedit.empty() && state_.page_label.empty()) ? 6.0f : kHeaderH;
  const float tabs_h = state_.tabs.empty() ? 0.0f : kTabsH;
  const float footer_h = state_.footer_hint.empty() ? 0.0f : kFooterH;

  float total_w = kMinVertCardW;
  float total_h = 60.0f;

  int visible_rows = 0;
  if (is_toast) {
    const float tw = MeasureTextWidth(state_.mode_toast, fmt_preedit_);
    total_w = std::clamp(tw + 26.0f, 44.0f, 120.0f);
    total_h = 26.0f;
  } else {
  const float preedit_w = MeasureTextWidth(state_.preedit, fmt_preedit_) + kPadX * 2.0f +
                          (state_.page_label.empty()
                               ? 0.0f
                               : MeasureTextWidth(state_.page_label, fmt_page_) + 18.0f);
  const float footer_w = MeasureTextWidth(state_.footer_hint, fmt_hint_) + kPadX * 2.0f;
  total_w = std::max({total_w, preedit_w, footer_w, tabs_total_width_ + 24.0f});

  if (is_symbols) {
    const int cols = std::max(1, symbol_cols_);
    const float cell_w = cols >= 7 ? 52.0f : (cols >= 4 ? 84.0f : 148.0f);
    total_w = std::max(total_w, cols * cell_w + 20.0f);
    total_w = std::min(total_w, 540.0f);
    visible_rows = std::max(1, VisiblePanelRows());
    total_h = header_h + tabs_h + visible_rows * 34.0f + footer_h + 10.0f;
  } else if (is_panel) {
    float max_row_w = 290.0f;
    for (const auto& it : state_.items) {
      float w = 44.0f + MeasureTextWidth(it.text, fmt_cand_) + 22.0f;
      if (!it.badge.empty()) w += MeasureTextWidth(it.badge, fmt_comment_) + 24.0f;
      max_row_w = std::max(max_row_w, w);
    }
    total_w = std::min(std::max(total_w, max_row_w), 480.0f);
    visible_rows = std::max(1, VisiblePanelRows());
    total_h = header_h + tabs_h + visible_rows * kListRowH + footer_h + 10.0f;
  } else if (is_horiz) {
    float row_sum = 14.0f;
    for (size_t i = 0; i < state_.items.size(); ++i) {
      row_sum += horiz_item_widths_[i] + 4.0f;
    }
    total_w = std::clamp(std::max(total_w, row_sum + 4.0f), 120.0f, kMaxHorizCardW);
    total_h = header_h + (state_.items.empty() ? 6.0f : 34.0f) + footer_h + 6.0f;
  } else {
    float max_row_w = kMinVertCardW;
    for (size_t i = 0; i < state_.items.size(); ++i) {
      const auto& it = state_.items[i];
      float w = 36.0f + std::min(MeasureTextWidth(it.text, fmt_cand_), kMaxVertCardW - 60.0f) + 18.0f;
      if (!effective_comments_[i].empty()) {
        w += kCommentGap + MeasureTextWidth(effective_comments_[i], fmt_comment_) + 4.0f;
      }
      max_row_w = std::max(max_row_w, w);
    }
    total_w = std::clamp(std::max(total_w, max_row_w), kMinVertCardW, kMaxVertCardW);
    total_h = header_h + static_cast<float>(state_.items.size()) * kListRowH + footer_h + 6.0f;
  }
  }

  // Store viewport geometry (DIPs) for clipping in Paint.
  const float viewport_top = 6.0f + (header_h > 6.0f ? (header_h - 6.0f) : 0.0f) + tabs_h;
  const float viewport_h = is_symbols
                               ? static_cast<float>(std::max(1, visible_rows)) * 34.0f
                               : (is_panel ? static_cast<float>(std::max(1, visible_rows)) * kListRowH
                                           : std::max(0.0f, total_h - viewport_top - footer_h - 6.0f));
  panel_viewport_ = D2D1::RectF(8.0f, viewport_top, total_w - 8.0f, viewport_top + viewport_h);
  row_height_ = (is_panel && !is_symbols) ? kListRowH : 30.0f;

  const int new_w = static_cast<int>(std::ceil(total_w * scale));
  const int new_h = static_cast<int>(std::ceil(total_h * scale));

  int x = state_.caret_rect.left;
  int y = state_.caret_rect.bottom + static_cast<int>(4.0f * scale);

  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (mon && ::GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (x + new_w > wa.right) x = wa.right - new_w - 8;
    if (x < wa.left) x = wa.left + 8;
    if (y + new_h > wa.bottom) {
      y = state_.caret_rect.top - new_h - static_cast<int>(4.0f * scale);
    }
    if (y < wa.top) y = wa.top + 8;
  }

  const bool size_changed = (new_w != win_w_ || new_h != win_h_ || dpi != last_dpi_);
  const bool pos_changed = (x != win_x_ || y != win_y_);
  win_x_ = x;
  win_y_ = y;
  win_w_ = new_w;
  win_h_ = new_h;
  last_dpi_ = dpi;

  if (size_changed || pos_changed) {
    UINT swp_flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (!size_changed) swp_flags |= SWP_NOSIZE;
    if (!pos_changed) swp_flags |= SWP_NOMOVE;
    ::SetWindowPos(hwnd_, HWND_TOPMOST, x, y, win_w_, win_h_, swp_flags);
  }
  if (size_changed) {
    const float fdpi = static_cast<float>(dpi ? dpi : 96);
    if (use_dcomp_ && d2d_ctx_ && swap_chain_) {
      d2d_ctx_->SetTarget(nullptr);
      if (SUCCEEDED(swap_chain_->ResizeBuffers(0, static_cast<UINT>(std::max(1, win_w_)),
                                               static_cast<UINT>(std::max(1, win_h_)),
                                               DXGI_FORMAT_UNKNOWN, 0))) {
        IDXGISurface* surf = nullptr;
        if (SUCCEEDED(swap_chain_->GetBuffer(0, __uuidof(IDXGISurface),
                                             reinterpret_cast<void**>(&surf))) && surf) {
          D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
              D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
              fdpi, fdpi);
          ID2D1Bitmap1* bmp = nullptr;
          if (SUCCEEDED(d2d_ctx_->CreateBitmapFromDxgiSurface(surf, &bp, &bmp)) && bmp) {
            d2d_ctx_->SetTarget(bmp);
            bmp->Release();
          }
          surf->Release();
        }
        d2d_ctx_->SetDpi(fdpi, fdpi);
      } else {
        DiscardResources();
      }
    } else if (hwnd_rt_) {
      const float radius_dip = state_.mode_toast.empty() ? kCardRadius : (total_h * 0.5f);
      const int r_px = std::max(2, static_cast<int>(std::lround(radius_dip * scale)));
      HRGN rgn = ::CreateRoundRectRgn(0, 0, win_w_ + 1, win_h_ + 1, r_px * 2, r_px * 2);
      if (rgn && ::SetWindowRgn(hwnd_, rgn, TRUE) == 0) ::DeleteObject(rgn);
      hwnd_rt_->SetDpi(fdpi, fdpi);
      hwnd_rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, win_w_)),
                                   static_cast<UINT32>(std::max(1, win_h_))));
    }
  }
}

void CandidateWindow::Paint() {
  if (!EnsureResources() || !solid_brush_) return;

  const ThemePalette& pal = state_.palette;
  const D2D1_SIZE_F sz = rt_->GetSize();
  rt_->BeginDraw();
  if (use_dcomp_) {
    rt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
  } else {
    rt_->Clear(RgbColor(pal.bg));
  }

  auto fill_rr = [&](const D2D1_RECT_F& rc, float r, uint32_t rgb, float alpha = 1.0f) {
    solid_brush_->SetColor(RgbColor(rgb, alpha));
    rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, r, r), solid_brush_);
  };
  auto draw_line = [&](float x1, float y1, float x2, float y2, uint32_t rgb, float alpha, float w) {
    solid_brush_->SetColor(RgbColor(rgb, alpha));
    rt_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), solid_brush_, w);
  };

  // macOS-style single full-pill capsule for 中/英 mode switch (no outer card double border).
  if (!state_.mode_toast.empty()) {
    const float pill_r = sz.height * 0.5f;
    const uint32_t pill_bg = state_.mode_toast_ascii
                                 ? (pal.is_dark ? 0x2C2C2Eu : 0xFFFFFFu)
                                 : pal.selected_bg;
    const uint32_t pill_border = state_.mode_toast_ascii
                                     ? (pal.is_dark ? 0x52555Cu : 0xC8CDD5u)
                                     : pal.selected_bg;
    const uint32_t pill_fg = state_.mode_toast_ascii
                                 ? (pal.is_dark ? 0xF5F5F7u : 0x1D1D1Fu)
                                 : pal.selected_text;
    const D2D1_RECT_F prc = D2D1::RectF(0.75f, 0.75f, sz.width - 0.75f, sz.height - 0.75f);
    fill_rr(prc, pill_r - 0.75f, pill_bg, 0.96f);
    solid_brush_->SetColor(RgbColor(pill_border, state_.mode_toast_ascii ? 0.90f : 0.35f));
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(prc, pill_r - 0.75f, pill_r - 0.75f),
                              solid_brush_, 0.9f);
    if (fmt_preedit_) {
      fmt_preedit_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
      fmt_preedit_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      DrawClippedText(state_.mode_toast, fmt_preedit_,
                      D2D1::RectF(4.0f, 0.0f, sz.width - 4.0f, sz.height), pill_fg);
      fmt_preedit_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
      fmt_preedit_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    const HRESULT end_hr = rt_->EndDraw();
    if (end_hr == D2DERR_RECREATE_TARGET) {
      DiscardResources();
    } else if (use_dcomp_ && swap_chain_) {
      const HRESULT phr = swap_chain_->Present(0, 0);
      if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
        DiscardResources();
      }
    }
    return;
  }

  if (use_dcomp_) {
    fill_rr(D2D1::RectF(0.5f, 0.5f, sz.width - 0.5f, sz.height - 0.5f), kCardRadius, pal.bg, 0.98f);
  }
  solid_brush_->SetColor(RgbColor(pal.border));
  rt_->DrawRoundedRectangle(
      D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, sz.width - 0.5f, sz.height - 0.5f),
                        kCardRadius, kCardRadius),
      solid_brush_, 1.0f);

  float y = 5.0f;
  if (!state_.preedit.empty() || !state_.page_label.empty()) {
    const float page_w = state_.page_label.empty()
                             ? 0.0f
                             : MeasureTextWidth(state_.page_label, fmt_page_) + 4.0f;
    const float page_gap = state_.page_label.empty() ? 0.0f : 12.0f;
    const float preedit_right = std::max(kPadX + 12.0f, sz.width - kPadX - page_w - page_gap);
    if (!state_.preedit.empty() && fmt_preedit_) {
      const std::wstring fitted =
          FitTailWithEllipsis(state_.preedit, fmt_preedit_, preedit_right - kPadX);
      DrawClippedText(fitted, fmt_preedit_,
                      D2D1::RectF(kPadX, y, preedit_right, y + 24.0f), pal.preedit);
    }
    if (!state_.page_label.empty() && fmt_page_) {
      DrawClippedText(state_.page_label, fmt_page_,
                      D2D1::RectF(sz.width - kPadX - page_w, y, sz.width - kPadX, y + 24.0f),
                      pal.comment_text);
    }
    y += 26.0f;
    draw_line(10.0f, y - 1.0f, sz.width - 10.0f, y - 1.0f, pal.divider, 0.70f, 0.75f);
    y += 3.0f;
  }

  if (!state_.tabs.empty() && fmt_comment_) {
    rt_->PushAxisAlignedClip(D2D1::RectF(8.0f, y, sz.width - 8.0f, y + 24.0f),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float tx = 10.0f;
    for (size_t ti = 0; ti < state_.tabs.size(); ++ti) {
      const bool cur = (static_cast<int>(ti) == state_.active_tab);
      const float tw = MeasureTextWidth(state_.tabs[ti], fmt_comment_) + 14.0f;
      D2D1_RECT_F trc = D2D1::RectF(tx, y, tx + tw, y + 22.0f);
      fill_rr(trc, 5.0f, cur ? pal.selected_bg : pal.tab_bg);
      DrawClippedText(state_.tabs[ti], fmt_comment_,
                      D2D1::RectF(tx + 7.0f, y, tx + tw - 5.0f, y + 22.0f),
                      cur ? pal.selected_text : pal.text);
      tx += tw + 5.0f;
    }
    rt_->PopAxisAlignedClip();
    y += 27.0f;
  }

  const bool is_panel = (state_.panel != PanelKind::kNone);
  const bool is_symbols = (state_.panel == PanelKind::kSymbols);
  const bool is_horiz = (!is_panel && state_.horizontal);

  if (is_symbols) {
    const int cols = std::max(1, symbol_cols_);
    const float cell_w = cols >= 7 ? 52.0f : (cols >= 4 ? 84.0f : 148.0f);
    const float grid_w = std::min(sz.width - 16.0f, cell_w * cols);
    const float grid_x = (sz.width - grid_w) / 2.0f;
    rt_->PushAxisAlignedClip(D2D1::RectF(8.0f, y, sz.width - 8.0f, y + VisiblePanelRows() * 34.0f),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const int start_index = scroll_top_row_ * cols;
    const int visible_count = VisiblePanelRows() * cols;
    for (int vi = 0; vi < visible_count; ++vi) {
      const int idx = start_index + vi;
      if (idx < 0 || idx >= static_cast<int>(state_.items.size())) break;
      const int row = vi / cols;
      const int col = vi % cols;
      const bool active = (idx == state_.highlighted);
      const float cx = grid_x + static_cast<float>(col) * cell_w;
      const float cy = y + static_cast<float>(row) * 34.0f;
      D2D1_RECT_F crc = D2D1::RectF(cx + 2.0f, cy, cx + cell_w - 2.0f, cy + 32.0f);
      if (active) fill_rr(crc, kRowRadius, pal.selected_bg);
      const auto& it = state_.items[idx];
      const bool small_font = it.text.size() >= 4;
      IDWriteTextFormat* symbol_fmt =
          small_font ? (fmt_emoji_small_ ? fmt_emoji_small_ : fmt_comment_)
                     : (fmt_emoji_ ? fmt_emoji_ : fmt_cand_);
      if (symbol_fmt && dw_factory_) {
        const float tw = cell_w - 6.0f;
        IDWriteTextLayout* layout = nullptr;
        if (SUCCEEDED(dw_factory_->CreateTextLayout(
                it.text.c_str(), static_cast<UINT32>(it.text.size()), symbol_fmt,
                tw, 32.0f, &layout)) &&
            layout) {
          layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
          layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
          solid_brush_->SetColor(RgbColor(active ? pal.selected_text : pal.text));
          rt_->DrawTextLayout(D2D1::Point2F(cx + 3.0f, cy), layout, solid_brush_, kTextOpts);
          layout->Release();
        }
      }
    }
    rt_->PopAxisAlignedClip();
    y = panel_viewport_.bottom + 2.0f;
  } else if (is_panel) {
    const int visible_rows = std::max(1, VisiblePanelRows());
    const float view_h = static_cast<float>(visible_rows) * kListRowH;
    rt_->PushAxisAlignedClip(D2D1::RectF(4.0f, y, sz.width - 4.0f, y + view_h),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const int start = scroll_top_row_;
    for (int vi = 0; vi < visible_rows; ++vi) {
      const int idx = start + vi;
      if (idx < 0 || idx >= static_cast<int>(state_.items.size())) break;
      const auto& it = state_.items[idx];
      const bool active = (idx == state_.highlighted);
      const float ry = y + static_cast<float>(vi) * kListRowH;
      const D2D1_RECT_F row_rc = D2D1::RectF(6.0f, ry + 1.0f, sz.width - 6.0f, ry + kListRowH - 1.0f);
      if (active) fill_rr(row_rc, kRowRadius, pal.selected_bg);
      const std::wstring idx_str = std::to_wstring(idx + 1) + L".";
      DrawClippedText(idx_str, fmt_index_,
                      D2D1::RectF(10.0f, ry, 34.0f, ry + kListRowH),
                      active ? pal.selected_index : pal.index_text, active ? 0.85f : 1.0f);
      float right_limit = sz.width - kPadX;
      if (!it.badge.empty() && fmt_comment_) {
        const float bw = MeasureTextWidth(it.badge, fmt_comment_) + 14.0f;
        if (state_.menu_badge_pill) {
          const D2D1_RECT_F brc = D2D1::RectF(right_limit - bw, ry + 5.0f,
                                              right_limit, ry + kListRowH - 5.0f);
          fill_rr(brc, 6.0f, active ? pal.selected_text : pal.accent, active ? 0.18f : 0.12f);
        }
        DrawClippedText(it.badge, fmt_comment_,
                        D2D1::RectF(right_limit - bw + 7.0f, ry, right_limit - 5.0f, ry + kListRowH),
                        active ? pal.selected_index : pal.comment_text, active ? 0.90f : 1.0f);
        right_limit -= (bw + 8.0f);
      }
      const uint32_t title_rgb = active ? pal.selected_text
                                        : (it.muted ? pal.index_text : pal.text);
      DrawClippedText(it.text, fmt_cand_,
                      D2D1::RectF(36.0f, ry, std::max(44.0f, right_limit), ry + kListRowH),
                      title_rgb);
    }
    rt_->PopAxisAlignedClip();
    y += view_h + 2.0f;
  } else if (is_horiz) {
    float x = 7.0f;
    const float row_h = 30.0f;
    for (size_t i = 0; i < state_.items.size(); ++i) {
      const bool active = (static_cast<int>(i) == state_.highlighted);
      const float iw = (i < horiz_item_widths_.size()) ? horiz_item_widths_[i] : 72.0f;
      if (x + iw > sz.width - 5.0f && i > 0) break;
      const float clamped_right = std::min(x + iw, sz.width - 6.0f);
      D2D1_RECT_F irc = D2D1::RectF(x, y, clamped_right, y + row_h);
      if (active) fill_rr(irc, kRowRadius, pal.selected_bg);
      const std::wstring idx_s = std::to_wstring(i + 1);
      DrawClippedText(idx_s, fmt_index_, D2D1::RectF(x + 4.0f, y, x + 20.0f, y + row_h),
                      active ? pal.selected_index : pal.index_text, active ? 0.85f : 1.0f);
      const auto& it = state_.items[i];
      const bool has_cmt = (i < effective_comments_.size() && !effective_comments_[i].empty());
      const float cmt_w = has_cmt
                              ? MeasureTextWidth(effective_comments_[i], fmt_comment_) + 6.0f
                              : 0.0f;
      const float text_max_right = std::max(x + 24.0f, clamped_right - 6.0f - cmt_w);
      const float full_text_w = MeasureTextWidth(it.text, fmt_cand_);
      const float avail_w = std::min(kHorizMaxItemTextW, text_max_right - (x + 21.0f));
      const float text_w = std::min(full_text_w, avail_w);
      DrawMarqueeText(it.text, fmt_cand_,
                      D2D1::RectF(x + 21.0f, y, x + 21.0f + std::max(8.0f, text_w) + 2.0f, y + row_h),
                      full_text_w, active ? pal.selected_text : pal.text);
      if (has_cmt && fmt_comment_) {
        const float cx = x + 21.0f + text_w + 5.0f;
        if (cx + 10.0f < clamped_right - 4.0f) {
          DrawClippedText(effective_comments_[i], fmt_comment_,
                          D2D1::RectF(cx, y, clamped_right - 4.0f, y + row_h),
                          active ? pal.selected_index : pal.comment_text, active ? 0.85f : 1.0f);
        }
      }
      x += iw + 4.0f;
    }
    y += 34.0f;
  } else {
    const float row_h = 28.0f;
    for (size_t i = 0; i < state_.items.size(); ++i) {
      const bool active = (static_cast<int>(i) == state_.highlighted);
      const D2D1_RECT_F row_rc = D2D1::RectF(6.0f, y, sz.width - 6.0f, y + row_h);
      if (active) fill_rr(row_rc, kRowRadius, pal.selected_bg);
      const std::wstring idx_str = std::to_wstring(i + 1);
      DrawClippedText(idx_str, fmt_index_, D2D1::RectF(10.0f, y, 28.0f, y + row_h),
                      active ? pal.selected_index : pal.index_text, active ? 0.85f : 1.0f);
      const auto& it = state_.items[i];
      const bool has_cmt = (i < effective_comments_.size() && !effective_comments_[i].empty());
      const float right_limit = sz.width - kPadX;
      const float cmt_w = has_cmt
                              ? kCommentGap + MeasureTextWidth(effective_comments_[i], fmt_comment_)
                              : 0.0f;
      const float avail_text_w = std::max(30.0f, right_limit - 32.0f - cmt_w);
      const float full_w = MeasureTextWidth(it.text, fmt_cand_);
      const float draw_w = std::min(full_w, avail_text_w);
      DrawMarqueeText(it.text, fmt_cand_,
                      D2D1::RectF(32.0f, y, 32.0f + draw_w + 2.0f, y + row_h),
                      full_w, active ? pal.selected_text : pal.text);
      if (has_cmt && fmt_comment_) {
        const float cx = 32.0f + draw_w + kCommentGap;
        if (cx + 8.0f < right_limit) {
          DrawClippedText(effective_comments_[i], fmt_comment_,
                          D2D1::RectF(cx, y, right_limit, y + row_h),
                          active ? pal.selected_index : pal.comment_text, active ? 0.85f : 1.0f);
        }
      }
      y += kListRowH;
    }
  }

  if (!state_.footer_hint.empty() && fmt_hint_) {
    draw_line(10.0f, sz.height - kFooterH, sz.width - 10.0f, sz.height - kFooterH,
              pal.divider, 0.70f, 0.75f);
    DrawClippedText(state_.footer_hint, fmt_hint_,
                    D2D1::RectF(kPadX, sz.height - kFooterH + 1.0f, sz.width - kPadX, sz.height - 3.0f),
                    pal.comment_text);
  }

  const HRESULT end_hr = rt_->EndDraw();
  if (end_hr == D2DERR_RECREATE_TARGET) {
    DiscardResources();
  } else if (use_dcomp_ && swap_chain_) {
    const HRESULT phr = swap_chain_->Present(0, 0);
    if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
      DiscardResources();
    }
  }
}

LRESULT CALLBACK CandidateWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  CandidateWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<CandidateWindow*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  } else {
    self = reinterpret_cast<CandidateWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  return self ? self->HandleMessage(msg, wp, lp) : ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CandidateWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:
      if (wp == 3u /* kModeToastTimerId */) {
        ::KillTimer(hwnd_, 3u);
        if (!state_.mode_toast.empty()) {
          state_.visible = false;
          state_.mode_toast.clear();
          ::ShowWindow(hwnd_, SW_HIDE);
        }
        return 0;
      }
      if (wp == kMarqueeDelayTimerId) {
        ::KillTimer(hwnd_, kMarqueeDelayTimerId);
        marquee_delay_pending_ = false;
        if (state_.visible && has_any_overflow_ && state_.panel == PanelKind::kNone) {
          marquee_running_ = true;
          marquee_start_ms_ = ::GetTickCount64();
          ::SetTimer(hwnd_, kMarqueeTickTimerId, kMarqueeTickMs, nullptr);
          Paint();
        }
        return 0;
      }
      if (wp == kMarqueeTickTimerId) {
        if (!marquee_running_ || !state_.visible || !has_any_overflow_ ||
            state_.panel != PanelKind::kNone) {
          StopMarquee();
        } else {
          Paint();
        }
        return 0;
      }
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      ::BeginPaint(hwnd_, &ps);
      Paint();
      ::EndPaint(hwnd_, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    default:
      return ::DefWindowProcW(hwnd_, msg, wp, lp);
  }
}

}  // namespace hkrime::win
