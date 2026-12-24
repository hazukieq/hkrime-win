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

constexpr float kMaxVertCardW = 280.0f;
constexpr float kMaxHorizCardW = 560.0f;
constexpr float kHorizMaxItemTextW = 156.0f;
constexpr float kCommentGap = 8.0f;
constexpr float kListRowH = 30.0f;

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
      WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
      kCandidateWndClass,
      L"HKRIME Candidates",
      WS_POPUP,
      0, 0, win_w_, win_h_,
      nullptr, nullptr, hinst, this);
  if (!hwnd_) return false;

  DWORD pref = kDwmwcpRound;
  ::DwmSetWindowAttribute(hwnd_, kDwmwaWindowCornerPreference, &pref, sizeof(pref));

  if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_))) {
    return false;
  }
  if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dw_factory_)))) {
    return false;
  }

  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                13.0f, L"zh-CN", &fmt_preedit_);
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

  for (auto* f : {fmt_preedit_, fmt_cand_, fmt_index_, fmt_comment_, fmt_hint_,
                  fmt_emoji_, fmt_emoji_small_}) {
    if (f) {
      f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
  }
  if (fmt_cand_) {
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    IDWriteInlineObject* ellipsis = nullptr;
    if (SUCCEEDED(dw_factory_->CreateEllipsisTrimmingSign(fmt_cand_, &ellipsis)) && ellipsis) {
      fmt_cand_->SetTrimming(&trim, ellipsis);
      ellipsis->Release();
    }
  }
  return true;
}

void CandidateWindow::Destroy() {
  DiscardResources();
  if (fmt_emoji_small_) { fmt_emoji_small_->Release(); fmt_emoji_small_ = nullptr; }
  if (fmt_emoji_) { fmt_emoji_->Release(); fmt_emoji_ = nullptr; }
  if (fmt_hint_) { fmt_hint_->Release(); fmt_hint_ = nullptr; }
  if (fmt_comment_) { fmt_comment_->Release(); fmt_comment_ = nullptr; }
  if (fmt_index_) { fmt_index_->Release(); fmt_index_ = nullptr; }
  if (fmt_cand_) { fmt_cand_->Release(); fmt_cand_ = nullptr; }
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
          s.c_str(), static_cast<UINT32>(s.size()), fmt, 2000.0f, 40.0f, &layout)) ||
      !layout) {
    return static_cast<float>(s.size()) * 14.0f;
  }
  DWRITE_TEXT_METRICS m{};
  layout->GetMetrics(&m);
  layout->Release();
  return m.widthIncludingTrailingWhitespace;
}

void CandidateWindow::ApplyState(const CandidateUiState& state) {
  state_ = state;
  if (!hwnd_) return;
  if (!state_.visible || (state_.preedit.empty() && state_.page_label.empty() &&
                          state_.items.empty() && state_.tabs.empty())) {
    ::ShowWindow(hwnd_, SW_HIDE);
    return;
  }
  RebuildLayout();
  ResizeAndPosition();
  ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  ::InvalidateRect(hwnd_, nullptr, FALSE);
  ::UpdateWindow(hwnd_);
}

void CandidateWindow::RebuildLayout() {
  effective_comments_.assign(state_.items.size(), std::wstring());
  horiz_item_widths_.assign(state_.items.size(), 0.0f);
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
        float text_w = std::min(MeasureTextWidth(it.text, fmt_cand_), kHorizMaxItemTextW);
        float w = 24.0f + text_w + 14.0f;
        if (!effective_comments_[i].empty()) w += raw_comment_widths[i] + 2.0f;
        w = std::max(w, 44.0f);
        horiz_item_widths_[i] = w;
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
  D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                               static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(),
          D2D1::HwndRenderTargetProperties(hwnd_, sz),
          &rt_))) {
    return false;
  }
  const UINT dpi = ::GetDpiForWindow(hwnd_);
  const float fdpi = static_cast<float>(dpi ? dpi : 96);
  rt_->SetDpi(fdpi, fdpi);
  return true;
}

void CandidateWindow::DiscardResources() {
  if (rt_) {
    rt_->Release();
    rt_ = nullptr;
  }
}

void CandidateWindow::ResizeAndPosition() {
  const UINT dpi = ::GetDpiForWindow(hwnd_);
  const float scale = static_cast<float>(dpi ? dpi : 96) / 96.0f;

  const bool is_panel = (state_.panel != PanelKind::kNone);
  const bool is_symbols = (state_.panel == PanelKind::kSymbols);
  const bool is_horiz = (!is_panel && state_.horizontal);

  const float header_h = (state_.preedit.empty() && state_.page_label.empty()) ? 6.0f : 34.0f;
  const float tabs_h = state_.tabs.empty() ? 0.0f : 30.0f;
  const float footer_h = state_.footer_hint.empty() ? 0.0f : 24.0f;

  float total_w = 180.0f;
  float total_h = 60.0f;

  const float preedit_w = MeasureTextWidth(state_.preedit, fmt_preedit_) + 28.0f +
                          (state_.page_label.empty()
                               ? 0.0f
                               : MeasureTextWidth(state_.page_label, fmt_comment_) + 16.0f);
  const float footer_w = MeasureTextWidth(state_.footer_hint, fmt_hint_) + 28.0f;
  total_w = std::max({total_w, preedit_w, footer_w, tabs_total_width_ + 24.0f});

  int visible_rows = 0;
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
    float max_row_w = 176.0f;
    for (size_t i = 0; i < state_.items.size(); ++i) {
      const auto& it = state_.items[i];
      float w = 34.0f + std::min(MeasureTextWidth(it.text, fmt_cand_), 200.0f) + 18.0f;
      if (!effective_comments_[i].empty()) {
        w += kCommentGap + MeasureTextWidth(effective_comments_[i], fmt_comment_) + 4.0f;
      }
      max_row_w = std::max(max_row_w, w);
    }
    total_w = std::clamp(std::max(total_w, max_row_w), 176.0f, kMaxVertCardW);
    total_h = header_h + static_cast<float>(state_.items.size()) * kListRowH + footer_h + 5.0f;
  }

  // Store viewport geometry (DIPs) for clipping in Paint.
  const float viewport_top = 6.0f + (header_h > 6.0f ? (header_h - 6.0f) : 0.0f) + tabs_h;
  const float viewport_h = is_symbols
                               ? static_cast<float>(std::max(1, visible_rows)) * 34.0f
                               : (is_panel ? static_cast<float>(std::max(1, visible_rows)) * kListRowH
                                           : std::max(0.0f, total_h - viewport_top - footer_h - 6.0f));
  panel_viewport_ = D2D1::RectF(8.0f, viewport_top, total_w - 8.0f, viewport_top + viewport_h);
  row_height_ = (is_panel && !is_symbols) ? kListRowH : 30.0f;

  win_w_ = static_cast<int>(std::ceil(total_w * scale));
  win_h_ = static_cast<int>(std::ceil(total_h * scale));

  int x = state_.caret_rect.left;
  int y = state_.caret_rect.bottom + static_cast<int>(4.0f * scale);

  POINT pt{state_.caret_rect.left, state_.caret_rect.bottom};
  HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (::GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (x + win_w_ > wa.right) x = wa.right - win_w_ - 8;
    if (x < wa.left) x = wa.left + 8;
    if (y + win_h_ > wa.bottom) {
      y = state_.caret_rect.top - win_h_ - static_cast<int>(4.0f * scale);
    }
    if (y < wa.top) y = wa.top + 8;
  }

  ::SetWindowPos(hwnd_, HWND_TOPMOST, x, y, win_w_, win_h_,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  // Windows 10 ignores DWMWA_WINDOW_CORNER_PREFERENCE (Win11-only); apply an explicit
  // rounded window region so all 4 corners (including bottom-right) clip cleanly.
  const int r_px = std::max(2, static_cast<int>(std::lround(10.0f * scale)));
  HRGN rgn = ::CreateRoundRectRgn(0, 0, win_w_ + 1, win_h_ + 1, r_px * 2, r_px * 2);
  if (rgn) {
    if (::SetWindowRgn(hwnd_, rgn, TRUE) == 0) {
      ::DeleteObject(rgn);
    }
  }
  if (rt_) {
    const float fdpi = static_cast<float>(dpi ? dpi : 96);
    rt_->SetDpi(fdpi, fdpi);
    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, win_w_)),
                            static_cast<UINT32>(std::max(1, win_h_))));
  }
}

void CandidateWindow::Paint() {
  if (!EnsureResources()) return;

  const ThemePalette& pal = state_.palette;
  const D2D1_SIZE_F sz = rt_->GetSize();
  rt_->BeginDraw();
  rt_->Clear(RgbColor(pal.bg));

  ID2D1SolidColorBrush* br_border = nullptr;
  ID2D1SolidColorBrush* br_divider = nullptr;
  ID2D1SolidColorBrush* br_preedit = nullptr;
  ID2D1SolidColorBrush* br_text = nullptr;
  ID2D1SolidColorBrush* br_index = nullptr;
  ID2D1SolidColorBrush* br_comment = nullptr;
  ID2D1SolidColorBrush* br_sel_bg = nullptr;
  ID2D1SolidColorBrush* br_sel_text = nullptr;
  ID2D1SolidColorBrush* br_sel_idx = nullptr;
  ID2D1SolidColorBrush* br_tab_bg = nullptr;

  rt_->CreateSolidColorBrush(RgbColor(pal.border), &br_border);
  rt_->CreateSolidColorBrush(RgbColor(pal.divider, 0.70f), &br_divider);
  rt_->CreateSolidColorBrush(RgbColor(pal.preedit), &br_preedit);
  rt_->CreateSolidColorBrush(RgbColor(pal.text), &br_text);
  rt_->CreateSolidColorBrush(RgbColor(pal.index_text), &br_index);
  rt_->CreateSolidColorBrush(RgbColor(pal.comment_text), &br_comment);
  rt_->CreateSolidColorBrush(RgbColor(pal.selected_bg), &br_sel_bg);
  rt_->CreateSolidColorBrush(RgbColor(pal.selected_text), &br_sel_text);
  rt_->CreateSolidColorBrush(RgbColor(pal.selected_index, 0.85f), &br_sel_idx);
  rt_->CreateSolidColorBrush(RgbColor(pal.tab_bg), &br_tab_bg);

  D2D1_ROUNDED_RECT frame = D2D1::RoundedRect(
      D2D1::RectF(0.5f, 0.5f, sz.width - 0.5f, sz.height - 0.5f), 10.0f, 10.0f);
  if (br_border) rt_->DrawRoundedRectangle(frame, br_border, 1.0f);

  float y = 5.0f;
  if (!state_.preedit.empty() || !state_.page_label.empty()) {
    const float page_w = state_.page_label.empty()
                             ? 0.0f
                             : MeasureTextWidth(state_.page_label, fmt_comment_) + 10.0f;
    if (!state_.preedit.empty() && fmt_preedit_ && br_preedit) {
      rt_->DrawTextW(state_.preedit.c_str(), static_cast<UINT32>(state_.preedit.size()),
                     fmt_preedit_, D2D1::RectF(12.0f, y, sz.width - 12.0f - page_w, y + 23.0f),
                     br_preedit);
    }
    if (!state_.page_label.empty() && fmt_comment_ && br_comment) {
      rt_->DrawTextW(state_.page_label.c_str(), static_cast<UINT32>(state_.page_label.size()),
                     fmt_comment_, D2D1::RectF(sz.width - 8.0f - page_w, y,
                                               sz.width - 8.0f, y + 23.0f),
                     br_comment);
    }
    y += 26.0f;
    if (br_divider) {
      rt_->DrawLine(D2D1::Point2F(10.0f, y - 1.0f), D2D1::Point2F(sz.width - 10.0f, y - 1.0f),
                    br_divider, 0.75f);
    }
    y += 3.0f;
  }

  if (!state_.tabs.empty() && fmt_comment_) {
    float tx = 10.0f;
    for (size_t ti = 0; ti < state_.tabs.size(); ++ti) {
      const bool cur = (static_cast<int>(ti) == state_.active_tab);
      const float tw = MeasureTextWidth(state_.tabs[ti], fmt_comment_) + 14.0f;
      D2D1_RECT_F trc = D2D1::RectF(tx, y, tx + tw, y + 22.0f);
      if (cur && br_sel_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(trc, 5.0f, 5.0f), br_sel_bg);
      } else if (br_tab_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(trc, 5.0f, 5.0f), br_tab_bg);
      }
      rt_->DrawTextW(state_.tabs[ti].c_str(), static_cast<UINT32>(state_.tabs[ti].size()),
                     fmt_comment_, D2D1::RectF(tx + 7.0f, y, tx + tw - 5.0f, y + 22.0f),
                     cur ? br_sel_text : br_text);
      tx += tw + 5.0f;
    }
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
      if (active && br_sel_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(crc, 6.0f, 6.0f), br_sel_bg);
      }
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
          rt_->DrawTextLayout(D2D1::Point2F(cx + 3.0f, cy), layout,
                              active ? br_sel_text : br_text,
                              D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
          layout->Release();
        }
      }
    }
    rt_->PopAxisAlignedClip();
    y = panel_viewport_.bottom + 2.0f;
  } else if (is_panel) {
    // Menu / clipboard scrollable list.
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
      const D2D1_RECT_F row_rc = D2D1::RectF(6.0f, ry, sz.width - 6.0f, ry + kListRowH - 2.0f);
      if (active && br_sel_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(row_rc, 6.0f, 6.0f), br_sel_bg);
      }
      const std::wstring idx_str = std::to_wstring(idx + 1) + L".";
      if (fmt_index_) {
        rt_->DrawTextW(idx_str.c_str(), static_cast<UINT32>(idx_str.size()), fmt_index_,
                       D2D1::RectF(13.0f, ry, 34.0f, ry + kListRowH - 2.0f),
                       active ? br_sel_idx : br_index);
      }
      float right_limit = sz.width - 12.0f;
      if (!it.badge.empty() && fmt_comment_) {
        const float bw = MeasureTextWidth(it.badge, fmt_comment_) + 12.0f;
        if (state_.menu_badge_pill) {
          const D2D1_RECT_F brc = D2D1::RectF(right_limit - bw, ry + 4.0f,
                                               right_limit, ry + kListRowH - 8.0f);
          ID2D1SolidColorBrush* pill_br = nullptr;
          const uint32_t pill_rgb = active ? pal.selected_text : pal.accent;
          const float pill_alpha = active ? 0.18f : 0.12f;
          if (SUCCEEDED(rt_->CreateSolidColorBrush(RgbColor(pill_rgb, pill_alpha), &pill_br)) &&
              pill_br) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(brc, 6.0f, 6.0f), pill_br);
            pill_br->Release();
          }
        }
        rt_->DrawTextW(it.badge.c_str(), static_cast<UINT32>(it.badge.size()), fmt_comment_,
                       D2D1::RectF(right_limit - bw + 4.0f, ry, right_limit,
                                   ry + kListRowH - 2.0f),
                       active ? br_sel_idx : br_comment);
        right_limit -= (bw + 4.0f);
      }
      if (fmt_cand_) {
        ID2D1SolidColorBrush* title_br = active ? br_sel_text
                                                : (it.muted ? br_index : br_text);
        rt_->DrawTextW(it.text.c_str(), static_cast<UINT32>(it.text.size()), fmt_cand_,
                       D2D1::RectF(38.0f, ry, right_limit, ry + kListRowH - 2.0f), title_br);
      }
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
      D2D1_RECT_F irc = D2D1::RectF(x, y, x + iw, y + row_h);
      if (active && br_sel_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(irc, 6.0f, 6.0f), br_sel_bg);
      }
      const std::wstring idx_s = std::to_wstring(i + 1);
      if (fmt_index_) {
        rt_->DrawTextW(idx_s.c_str(), static_cast<UINT32>(idx_s.size()), fmt_index_,
                       D2D1::RectF(x + 6.0f, y, x + 20.0f, y + row_h),
                       active ? br_sel_idx : br_index);
      }
      const auto& it = state_.items[i];
      const float full_text_w = MeasureTextWidth(it.text, fmt_cand_);
      const float text_w = std::min(full_text_w, 156.0f);
      if (fmt_cand_) {
        rt_->DrawTextW(it.text.c_str(), static_cast<UINT32>(it.text.size()), fmt_cand_,
                       D2D1::RectF(x + 21.0f, y, x + 21.0f + text_w + 1.0f, y + row_h),
                       active ? br_sel_text : br_text);
      }
      if (i < effective_comments_.size() && !effective_comments_[i].empty() && fmt_comment_) {
        const float cx = x + 21.0f + text_w + 4.0f;
        if (cx + 10.0f < x + iw) {
          rt_->DrawTextW(effective_comments_[i].c_str(),
                         static_cast<UINT32>(effective_comments_[i].size()), fmt_comment_,
                         D2D1::RectF(cx, y, x + iw - 4.0f, y + row_h),
                         active ? br_sel_idx : br_comment);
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
      if (active && br_sel_bg) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(row_rc, 6.0f, 6.0f), br_sel_bg);
      }
      const std::wstring idx_str = std::to_wstring(i + 1);
      if (fmt_index_) {
        rt_->DrawTextW(idx_str.c_str(), static_cast<UINT32>(idx_str.size()),
                       fmt_index_, D2D1::RectF(12.0f, y, 28.0f, y + row_h),
                       active ? br_sel_idx : br_index);
      }
      const auto& it = state_.items[i];
      const bool has_cmt = (i < effective_comments_.size() && !effective_comments_[i].empty());
      float right_limit = sz.width - 12.0f;
      const float cmt_w = has_cmt
                              ? kCommentGap + MeasureTextWidth(effective_comments_[i], fmt_comment_)
                              : 0.0f;
      const float avail_text_w = std::max(30.0f, right_limit - 31.0f - cmt_w);
      const float full_w = MeasureTextWidth(it.text, fmt_cand_);
      const float draw_w = std::min(full_w, avail_text_w);
      if (fmt_cand_) {
        rt_->DrawTextW(it.text.c_str(), static_cast<UINT32>(it.text.size()),
                       fmt_cand_, D2D1::RectF(31.0f, y, 31.0f + draw_w + 1.0f, y + row_h),
                       active ? br_sel_text : br_text);
      }
      if (has_cmt && fmt_comment_) {
        const float cx = 31.0f + draw_w + kCommentGap;
        rt_->DrawTextW(effective_comments_[i].c_str(),
                       static_cast<UINT32>(effective_comments_[i].size()), fmt_comment_,
                       D2D1::RectF(cx, y, right_limit, y + row_h),
                       active ? br_sel_idx : br_comment);
      }
      y += 30.0f;
    }
  }

  if (!state_.footer_hint.empty() && fmt_hint_ && br_comment) {
    if (br_divider) {
      rt_->DrawLine(D2D1::Point2F(10.0f, sz.height - 24.0f),
                    D2D1::Point2F(sz.width - 10.0f, sz.height - 24.0f), br_divider, 0.75f);
    }
    rt_->DrawTextW(state_.footer_hint.c_str(), static_cast<UINT32>(state_.footer_hint.size()),
                   fmt_hint_, D2D1::RectF(12.0f, sz.height - 23.0f, sz.width - 12.0f, sz.height - 3.0f),
                   br_comment);
  }

  for (auto* b : {br_tab_bg, br_sel_idx, br_sel_text, br_sel_bg, br_comment,
                  br_index, br_text, br_preedit, br_divider, br_border}) {
    if (b) b->Release();
  }

  if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
    DiscardResources();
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
