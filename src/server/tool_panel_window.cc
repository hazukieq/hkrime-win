#include "server/tool_panel_window.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace hkrime::win {
namespace {

constexpr wchar_t kToolPanelWndClass[] = L"HkrimeToolPanelWindow";
constexpr float kSymW = 560.0f;
constexpr float kSymH = 440.0f;
constexpr float kClipW = 460.0f;
constexpr float kClipH = 420.0f;
constexpr float kClipListTop = 34.0f;
constexpr float kClipRowH = 38.0f;
constexpr float kClipRowGap = 4.0f;

D2D1_COLOR_F RgbColor(uint32_t rgb, float alpha = 1.0f) {
  return D2D1::ColorF(
      static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
      static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
      static_cast<float>(rgb & 0xFF) / 255.0f, alpha);
}

void FillRound(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& rc,
               float radius, uint32_t rgb, float alpha = 1.0f) {
  if (!rt || !br) return;
  br->SetColor(RgbColor(rgb, alpha));
  rt->FillRoundedRectangle(D2D1::RoundedRect(rc, radius, radius), br);
}

void StrokeRound(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& rc,
                 float radius, uint32_t rgb, float alpha = 1.0f, float width = 1.0f) {
  if (!rt || !br) return;
  br->SetColor(RgbColor(rgb, alpha));
  rt->DrawRoundedRectangle(D2D1::RoundedRect(rc, radius, radius), br, width);
}

void DrawText(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteFactory* dw_factory,
              IDWriteTextFormat* fmt, const std::wstring& s, const D2D1_RECT_F& rc,
              uint32_t rgb, float alpha = 1.0f,
              DWRITE_TEXT_ALIGNMENT ha = DWRITE_TEXT_ALIGNMENT_LEADING,
              DWRITE_PARAGRAPH_ALIGNMENT va = DWRITE_PARAGRAPH_ALIGNMENT_NEAR) {
  if (!rt || !br || !dw_factory || !fmt || s.empty()) return;
  const float w = std::max(1.0f, rc.right - rc.left);
  const float h = std::max(1.0f, rc.bottom - rc.top);
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt,
                                          w, h, &layout)) || !layout) {
    return;
  }
  layout->SetTextAlignment(ha);
  layout->SetParagraphAlignment(va);
  DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
  IDWriteInlineObject* ellipsis = nullptr;
  if (SUCCEEDED(dw_factory->CreateEllipsisTrimmingSign(fmt, &ellipsis)) && ellipsis) {
    layout->SetTrimming(&trim, ellipsis);
  }
  br->SetColor(RgbColor(rgb, alpha));
  rt->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layout, br,
                     D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  if (ellipsis) ellipsis->Release();
  layout->Release();
}

std::wstring FlattenSingleLine(const std::wstring& s) {
  std::wstring out;
  out.reserve(std::min<size_t>(s.size(), 160));
  bool prev_space = false;
  for (wchar_t ch : s) {
    if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    if (ch == L' ') {
      if (out.empty() || prev_space) continue;
      prev_space = true;
    } else {
      prev_space = false;
    }
    out.push_back(ch);
    if (out.size() >= 160) break;
  }
  return out;
}

}  // namespace

ToolPanelWindow::~ToolPanelWindow() { Destroy(); }

bool ToolPanelWindow::Create(HINSTANCE hinst, const std::wstring& title) {
  hinst_ = hinst;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &ToolPanelWindow::WndProc;
  wc.hInstance = hinst;
  wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = ::LoadIconW(hinst, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.lpszClassName = kToolPanelWndClass;
  ::RegisterClassExW(&wc);

  hwnd_ = ::CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kToolPanelWndClass, title.c_str(),
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 0, 0,
      static_cast<int>(mode_ == ToolPanelMode::kSymbols ? kSymW : kClipW),
      static_cast<int>(mode_ == ToolPanelMode::kSymbols ? kSymH : kClipH),
      nullptr, nullptr, hinst, this);
  if (!hwnd_) return false;
  dpi_ = static_cast<int>(::GetDpiForWindow(hwnd_));
  if (dpi_ <= 0) dpi_ = 96;

  if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_))) {
    return false;
  }
  if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dw_factory_)))) {
    return false;
  }
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.5f, L"zh-CN", &fmt_body_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.5f, L"zh-CN", &fmt_body_bold_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                10.5f, L"zh-CN", &fmt_small_);
  dw_factory_->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                16.0f, L"zh-CN", &fmt_symbol_);
  dw_factory_->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                11.5f, L"zh-CN", &fmt_symbol_small_);
  for (IDWriteTextFormat** fp : {&fmt_body_, &fmt_body_bold_, &fmt_small_, &fmt_symbol_,
                                 &fmt_symbol_small_}) {
    if (*fp) {
      (*fp)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      (*fp)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
  }
  return true;
}

void ToolPanelWindow::Destroy() {
  if (hwnd_) {
    ::DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
  DiscardRenderTarget();
  for (IDWriteTextFormat** fp : {&fmt_body_, &fmt_body_bold_, &fmt_small_, &fmt_symbol_,
                                 &fmt_symbol_small_}) {
    if (*fp) {
      (*fp)->Release();
      *fp = nullptr;
    }
  }
  if (dw_factory_) {
    dw_factory_->Release();
    dw_factory_ = nullptr;
  }
  if (d2d_factory_) {
    d2d_factory_->Release();
    d2d_factory_ = nullptr;
  }
  visible_ = false;
  placed_ = false;
}

void ToolPanelWindow::DiscardRenderTarget() {
  if (solid_brush_) {
    solid_brush_->Release();
    solid_brush_ = nullptr;
  }
  if (rt_) {
    rt_->Release();
    rt_ = nullptr;
  }
}

void ToolPanelWindow::SetCallbacks(ToolPanelCallbacks cb) { cb_ = std::move(cb); }

bool ToolPanelWindow::EnsureRenderTarget() {
  if (rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  ::GetClientRect(hwnd_, &rc);
  const D2D1_SIZE_U sz =
      D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                  static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(hwnd_, sz), &rt_))) {
    return false;
  }
  rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
  rt_->CreateSolidColorBrush(RgbColor(0x000000, 1.0f), &solid_brush_);
  return true;
}

float ToolPanelWindow::PxToDip(int px) const {
  return static_cast<float>(px) * 96.0f / static_cast<float>(dpi_ > 0 ? dpi_ : 96);
}

int ToolPanelWindow::DipToPx(float dip) const {
  return static_cast<int>(dip * static_cast<float>(dpi_ > 0 ? dpi_ : 96) / 96.0f);
}

float ToolPanelWindow::MeasureTextWidth(const std::wstring& text,
                                        IDWriteTextFormat* fmt) const {
  if (text.empty() || !dw_factory_ || !fmt) return 0.0f;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                           fmt, 1000.0f, 100.0f, &layout)) ||
      !layout) {
    return 0.0f;
  }
  DWRITE_TEXT_METRICS m{};
  layout->GetMetrics(&m);
  layout->Release();
  return std::ceil(m.widthIncludingTrailingWhitespace);
}

void ToolPanelWindow::Show(const std::string& user_dir, const ThemePalette& palette,
                           bool dark) {
  palette_ = palette;
  dark_ = dark;
  user_dir_ = user_dir;
  if (!hwnd_) return;
  if (mode_ == ToolPanelMode::kSymbols) {
    if (symbols_.empty()) symbols_ = LoadSymbolCategories(user_dir_);
    if (symbols_.empty()) {
      sym_cat_ = 0;
    } else {
      sym_cat_ = std::clamp(sym_cat_, 0, static_cast<int>(symbols_.size()) - 1);
    }
  } else {
    RefreshClipboard();
  }
  visible_ = true;
  if (!placed_) {
    const float cw = mode_ == ToolPanelMode::kSymbols ? kSymW : kClipW;
    const float ch = mode_ == ToolPanelMode::kSymbols ? kSymH : kClipH;
    RECT frame{0, 0, DipToPx(cw), DipToPx(ch)};
    const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD ex_style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    ::AdjustWindowRectExForDpi(&frame, style, FALSE, ex_style, static_cast<UINT>(dpi_));
    const int w = frame.right - frame.left;
    const int h = frame.bottom - frame.top;
    int x = 0, y = 0;
    HMONITOR mon = ::MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(mon, &mi)) {
      const RECT& wa = mi.rcWork;
      x = wa.left + std::max<LONG>(0, (wa.right - wa.left - w) / 2);
      y = wa.top + std::max<LONG>(0, (wa.bottom - wa.top - h) / 2);
    }
    ::SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    placed_ = true;
  }
  ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  ::SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void ToolPanelWindow::Hide() {
  if (!hwnd_) return;
  visible_ = false;
  ::ShowWindow(hwnd_, SW_HIDE);
}

void ToolPanelWindow::CloseRequested() {
  Hide();
  if (cb_.closed) cb_.closed();
}

void ToolPanelWindow::RefreshClipboard() {
  if (mode_ != ToolPanelMode::kClipboard) return;
  if (cb_.clipboard_entries) clipboard_ = cb_.clipboard_entries();
  ClampSelection();
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void ToolPanelWindow::SetClipboardEntries(std::vector<ClipboardEntry> entries) {
  clipboard_ = std::move(entries);
  ClampSelection();
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void ToolPanelWindow::ClampSelection() {
  if (clipboard_.empty()) {
    clip_sel_ = 0;
    clip_scroll_ = 0;
    return;
  }
  clip_sel_ = std::clamp(clip_sel_, 0, static_cast<int>(clipboard_.size()) - 1);
  const int visible_rows =
      std::max(1, static_cast<int>((kClipH - kClipListTop - 10.0f + kClipRowGap) /
                                   (kClipRowH + kClipRowGap)));
  const int max_scroll = std::max(0, static_cast<int>(clipboard_.size()) - visible_rows);
  clip_scroll_ = std::clamp(clip_scroll_, 0, max_scroll);
  if (clip_sel_ < clip_scroll_) clip_scroll_ = clip_sel_;
  if (clip_sel_ >= clip_scroll_ + visible_rows) clip_scroll_ = clip_sel_ - visible_rows + 1;
  clip_scroll_ = std::clamp(clip_scroll_, 0, max_scroll);
}

int ToolPanelWindow::SymbolColumns() const {
  if (symbols_.empty()) return 8;
  const auto& items = symbols_[sym_cat_].items;
  const size_t sample = std::min<size_t>(items.size(), 24u);
  size_t max_len = 0;
  for (size_t i = 0; i < sample; ++i) max_len = std::max(max_len, items[i].text.size());
  if (max_len >= 5) return 3;
  if (max_len >= 3) return 4;
  return 8;
}

std::vector<D2D1_RECT_F> ToolPanelWindow::SymbolTabRects() const {
  std::vector<D2D1_RECT_F> rects;
  float x = 12.0f;
  for (const auto& cat : symbols_) {
    const float tw = MeasureTextWidth(cat.title, fmt_body_) + 22.0f;
    rects.push_back(D2D1::RectF(x, 10.0f, x + tw, 38.0f));
    x += tw + 4.0f;
  }
  return rects;
}

int ToolPanelWindow::SymbolVisibleRows() const {
  const float grid_h = kSymH - 48.0f - 10.0f;
  return std::max(1, static_cast<int>((grid_h + 6.0f) / 50.0f));
}

float ToolPanelWindow::SymbolCellWidth() const {
  const int cols = SymbolColumns();
  return (kSymW - 24.0f - static_cast<float>(cols - 1) * 6.0f) /
         static_cast<float>(std::max(1, cols));
}

void ToolPanelWindow::DrawGlyphCell(const std::wstring& text, IDWriteTextFormat* fmt,
                                    const D2D1_RECT_F& rc, uint32_t rgb) {
  if (!rt_ || !dw_factory_ || !fmt || text.empty()) return;
  IDWriteTextLayout* layout = nullptr;
  if (FAILED(dw_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                           fmt, rc.right - rc.left, rc.bottom - rc.top,
                                           &layout)) ||
      !layout) {
    return;
  }
  layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
  IDWriteInlineObject* ellipsis = nullptr;
  if (SUCCEEDED(dw_factory_->CreateEllipsisTrimmingSign(fmt, &ellipsis)) && ellipsis) {
    layout->SetTrimming(&trim, ellipsis);
  }
  if (solid_brush_) {
    solid_brush_->SetColor(RgbColor(rgb, 1.0f));
    rt_->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layout, solid_brush_,
                        D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  }
  if (ellipsis) ellipsis->Release();
  layout->Release();
}

void ToolPanelWindow::Paint() {
  if (!EnsureRenderTarget() || !solid_brush_) return;
  rt_->BeginDraw();
  rt_->Clear(RgbColor(palette_.bg, 1.0f));
  if (mode_ == ToolPanelMode::kSymbols) {
    PaintSymbols();
  } else {
    PaintClipboard();
  }
  if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardRenderTarget();
}

void ToolPanelWindow::PaintSymbols() {
  // Category pills (clipped strictly to window width).
  const auto tab_rects = SymbolTabRects();
  rt_->PushAxisAlignedClip(D2D1::RectF(10.0f, 8.0f, kSymW - 10.0f, 40.0f),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  for (size_t i = 0; i < tab_rects.size(); ++i) {
    const bool active = (static_cast<int>(i) == sym_cat_);
    const auto& r = tab_rects[i];
    FillRound(rt_, solid_brush_, r, 8.0f, active ? palette_.accent : palette_.tab_bg, 1.0f);
    DrawText(rt_, solid_brush_, dw_factory_, active ? fmt_body_bold_ : fmt_body_,
             symbols_[i].title, r, active ? palette_.selected_text : palette_.text, 1.0f,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  }
  rt_->PopAxisAlignedClip();

  if (symbols_.empty() || symbols_[sym_cat_].items.empty()) {
    DrawText(rt_, solid_brush_, dw_factory_, fmt_body_, L"暂无符号分类",
             D2D1::RectF(20.0f, 80.0f, kSymW - 20.0f, 140.0f), palette_.comment_text, 1.0f,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return;
  }

  const auto& items = symbols_[sym_cat_].items;
  const int cols = SymbolColumns();
  const int total = static_cast<int>(items.size());
  const int total_rows = (total + cols - 1) / cols;
  const int visible_rows = SymbolVisibleRows();
  const int max_scroll = std::max(0, total_rows - visible_rows);
  scroll_row_ = std::clamp(scroll_row_, 0, max_scroll);
  const float cell_w = SymbolCellWidth();
  const float grid_top = 48.0f;
  const float grid_bottom = kSymH - 10.0f;
  const int start = scroll_row_ * cols;

  rt_->PushAxisAlignedClip(D2D1::RectF(8.0f, grid_top - 2.0f, kSymW - 8.0f, grid_bottom),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  for (int row = 0; row < visible_rows; ++row) {
    for (int col = 0; col < cols; ++col) {
      const int idx = start + row * cols + col;
      if (idx >= total) break;
      const float cx = 12.0f + static_cast<float>(col) * (cell_w + 6.0f);
      const float cy = grid_top + static_cast<float>(row) * 50.0f;
      const D2D1_RECT_F cell = D2D1::RectF(cx, cy, cx + cell_w, cy + 44.0f);
      FillRound(rt_, solid_brush_, cell, 8.0f, palette_.tab_bg, 0.9f);
      const auto& text = items[idx].text;
      const bool small_font = text.size() >= 4;
      DrawGlyphCell(text, small_font ? fmt_symbol_small_ : fmt_symbol_,
                    D2D1::RectF(cell.left + 3.0f, cell.top, cell.right - 3.0f, cell.bottom),
                    palette_.text);
    }
  }
  rt_->PopAxisAlignedClip();

  if (max_scroll > 0) {
    const float track_x = kSymW - 8.0f;
    const float track_h = grid_bottom - grid_top;
    FillRound(rt_, solid_brush_, D2D1::RectF(track_x, grid_top, track_x + 3.0f, grid_bottom),
              1.5f, palette_.border, 0.6f);
    const float thumb_h = std::max(28.0f, track_h * static_cast<float>(visible_rows) /
                                              static_cast<float>(total_rows));
    const float thumb_y = grid_top + (track_h - thumb_h) *
                                          (static_cast<float>(scroll_row_) /
                                           static_cast<float>(max_scroll));
    FillRound(rt_, solid_brush_, D2D1::RectF(track_x, thumb_y, track_x + 3.0f, thumb_y + thumb_h),
              1.5f, palette_.accent, 0.8f);
  }
}

void ToolPanelWindow::PaintClipboard() {
  DrawText(rt_, solid_brush_, dw_factory_, fmt_small_,
           L"单击条目上屏 · ★ 置顶 · × 删除 · ↑↓ / Enter · P / Del · Esc 关闭",
           D2D1::RectF(12.0f, 10.0f, kClipW - 12.0f, 28.0f), palette_.comment_text, 1.0f);
  if (clipboard_.empty()) {
    DrawText(rt_, solid_brush_, dw_factory_, fmt_body_, L"暂无剪贴板历史",
             D2D1::RectF(20.0f, 100.0f, kClipW - 20.0f, 160.0f), palette_.comment_text, 1.0f,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return;
  }
  ClampSelection();
  const int visible_rows = std::max(
      1, static_cast<int>((kClipH - kClipListTop - 10.0f + kClipRowGap) /
                          (kClipRowH + kClipRowGap)));
  const float row_x = 12.0f;
  const float row_w = kClipW - 24.0f;
  for (int row = 0; row < visible_rows; ++row) {
    const int idx = clip_scroll_ + row;
    if (idx >= static_cast<int>(clipboard_.size())) break;
    const auto& entry = clipboard_[idx];
    const float ry = kClipListTop + static_cast<float>(row) * (kClipRowH + kClipRowGap);
    const D2D1_RECT_F rc = D2D1::RectF(row_x, ry, row_x + row_w, ry + kClipRowH);
    if (idx == clip_sel_) {
      FillRound(rt_, solid_brush_, rc, 8.0f, palette_.accent, 0.14f);
      StrokeRound(rt_, solid_brush_, rc, 8.0f, palette_.accent, 0.55f, 1.0f);
    } else {
      FillRound(rt_, solid_brush_, rc, 8.0f, palette_.tab_bg, 0.9f);
    }
    DrawText(rt_, solid_brush_, dw_factory_, fmt_body_, FlattenSingleLine(entry.text),
             D2D1::RectF(rc.left + 12.0f, rc.top, rc.right - 82.0f, rc.bottom),
             palette_.text, 1.0f, DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    const D2D1_RECT_F pin_rc =
        D2D1::RectF(rc.right - 74.0f, ry + 6.0f, rc.right - 46.0f, ry + 32.0f);
    const D2D1_RECT_F del_rc =
        D2D1::RectF(rc.right - 40.0f, ry + 6.0f, rc.right - 12.0f, ry + 32.0f);
    FillRound(rt_, solid_brush_, pin_rc, 6.0f, palette_.hover_bg, 0.65f);
    FillRound(rt_, solid_brush_, del_rc, 6.0f, palette_.border, 0.35f);
    DrawText(rt_, solid_brush_, dw_factory_, fmt_body_bold_, entry.pinned ? L"★" : L"☆", pin_rc,
             entry.pinned ? palette_.accent : palette_.comment_text, 1.0f,
             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DrawText(rt_, solid_brush_, dw_factory_, fmt_body_bold_, L"×", del_rc, palette_.comment_text,
             1.0f, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  }
  const int max_scroll =
      std::max(0, static_cast<int>(clipboard_.size()) - visible_rows);
  if (max_scroll > 0) {
    const float track_x = kClipW - 7.0f;
    const float track_top = kClipListTop;
    const float track_h = kClipH - kClipListTop - 10.0f;
    FillRound(rt_, solid_brush_, D2D1::RectF(track_x, track_top, track_x + 3.0f, track_top + track_h),
              1.5f, palette_.border, 0.6f);
    const float thumb_h =
        std::max(26.0f, track_h * static_cast<float>(visible_rows) /
                            static_cast<float>(clipboard_.size()));
    const float thumb_y =
        track_top + (track_h - thumb_h) *
                        (static_cast<float>(clip_scroll_) / static_cast<float>(max_scroll));
    FillRound(rt_, solid_brush_, D2D1::RectF(track_x, thumb_y, track_x + 3.0f, thumb_y + thumb_h),
              1.5f, palette_.accent, 0.8f);
  }
}

void ToolPanelWindow::OnSymbolClick(float x, float y) {
  if (symbols_.empty()) return;
  const auto tab_rects = SymbolTabRects();
  for (size_t i = 0; i < tab_rects.size(); ++i) {
    const auto& r = tab_rects[i];
    if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
      sym_cat_ = static_cast<int>(i);
      scroll_row_ = 0;
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return;
    }
  }
  if (y < 48.0f || y > kSymH - 10.0f) return;
  const int cols = SymbolColumns();
  const float cell_w = SymbolCellWidth();
  const int col = static_cast<int>((x - 12.0f) / (cell_w + 6.0f));
  const int row = static_cast<int>((y - 48.0f) / 50.0f);
  if (col < 0 || col >= cols || row < 0) return;
  const float cx = 12.0f + static_cast<float>(col) * (cell_w + 6.0f);
  const float cy = 48.0f + static_cast<float>(row) * 50.0f;
  if (x > cx + cell_w || y > cy + 44.0f) return;
  const auto& items = symbols_[sym_cat_].items;
  const int idx = (scroll_row_ + row) * cols + col;
  if (idx >= 0 && idx < static_cast<int>(items.size())) {
    if (cb_.commit) cb_.commit(items[idx].text);
  }
}

void ToolPanelWindow::OnClipboardClick(float x, float y) {
  if (clipboard_.empty()) return;
  ClampSelection();
  const int visible_rows = std::max(
      1, static_cast<int>((kClipH - kClipListTop - 10.0f + kClipRowGap) /
                          (kClipRowH + kClipRowGap)));
  if (y < kClipListTop) return;
  const int row = static_cast<int>((y - kClipListTop) / (kClipRowH + kClipRowGap));
  if (row < 0 || row >= visible_rows) return;
  const int idx = clip_scroll_ + row;
  if (idx >= static_cast<int>(clipboard_.size())) return;
  const float ry = kClipListTop + static_cast<float>(row) * (kClipRowH + kClipRowGap);
  if (y > ry + kClipRowH) return;
  const float row_x = 12.0f;
  const float row_right = kClipW - 12.0f;
  if (x < row_x || x > row_right) return;
  const int64_t id = clipboard_[idx].id;
  if (x >= row_right - 74.0f && x <= row_right - 46.0f && y >= ry + 6.0f && y <= ry + 32.0f) {
    if (cb_.clipboard_toggle_pin) cb_.clipboard_toggle_pin(id);
    RefreshClipboard();
    return;
  }
  if (x >= row_right - 40.0f && x <= row_right - 12.0f && y >= ry + 6.0f && y <= ry + 32.0f) {
    if (cb_.clipboard_remove) cb_.clipboard_remove(id);
    RefreshClipboard();
    return;
  }
  clip_sel_ = idx;
  if (cb_.commit) cb_.commit(clipboard_[idx].text);
  ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void ToolPanelWindow::OnWheel(int delta) {
  if (mode_ == ToolPanelMode::kSymbols) {
    if (symbols_.empty()) return;
    const int cols = SymbolColumns();
    const int total_rows =
        (static_cast<int>(symbols_[sym_cat_].items.size()) + cols - 1) / cols;
    const int max_scroll = std::max(0, total_rows - SymbolVisibleRows());
    scroll_row_ = std::clamp(scroll_row_ - delta, 0, max_scroll);
  } else {
    const int visible_rows = std::max(
        1, static_cast<int>((kClipH - kClipListTop - 10.0f + kClipRowGap) /
                            (kClipRowH + kClipRowGap)));
    const int max_scroll =
        std::max(0, static_cast<int>(clipboard_.size()) - visible_rows);
    clip_scroll_ = std::clamp(clip_scroll_ - delta, 0, max_scroll);
  }
  ::InvalidateRect(hwnd_, nullptr, FALSE);
}

LRESULT CALLBACK ToolPanelWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  ToolPanelWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<ToolPanelWindow*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    if (self) self->hwnd_ = hwnd;
    return ::DefWindowProcW(hwnd, msg, wp, lp);
  }
  self = reinterpret_cast<ToolPanelWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  return self ? self->HandleMessage(msg, wp, lp) : ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT ToolPanelWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      ::BeginPaint(hwnd_, &ps);
      Paint();
      ::EndPaint(hwnd_, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_SIZE:
      if (rt_) {
        rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, LOWORD(lp))),
                                static_cast<UINT32>(std::max<LONG>(1, HIWORD(lp)))));
      }
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    case WM_DPICHANGED: {
      const UINT dpi = HIWORD(wp);
      dpi_ = dpi ? static_cast<int>(dpi) : 96;
      const RECT* prc = reinterpret_cast<const RECT*>(lp);
      if (prc) {
        ::SetWindowPos(hwnd_, nullptr, prc->left, prc->top, prc->right - prc->left,
                       prc->bottom - prc->top, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      DiscardRenderTarget();
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      const float x = PxToDip(GET_X_LPARAM(lp));
      const float y = PxToDip(GET_Y_LPARAM(lp));
      if (mode_ == ToolPanelMode::kSymbols) {
        OnSymbolClick(x, y);
      } else {
        OnClipboardClick(x, y);
      }
      return 0;
    }
    case WM_MOUSEWHEEL: {
      OnWheel(GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
      return 0;
    }
    case WM_KEYDOWN: {
      if (wp == VK_ESCAPE) {
        CloseRequested();
        return 0;
      }
      if (mode_ == ToolPanelMode::kClipboard) {
        if (wp == VK_UP) {
          clip_sel_ = std::max(0, clip_sel_ - 1);
          ClampSelection();
          ::InvalidateRect(hwnd_, nullptr, FALSE);
          return 0;
        }
        if (wp == VK_DOWN) {
          clip_sel_ = std::min(static_cast<int>(clipboard_.size()) - 1, clip_sel_ + 1);
          ClampSelection();
          ::InvalidateRect(hwnd_, nullptr, FALSE);
          return 0;
        }
        if ((wp == VK_RETURN || wp == VK_SPACE) && !clipboard_.empty()) {
          ClampSelection();
          if (cb_.commit) cb_.commit(clipboard_[clip_sel_].text);
          ::InvalidateRect(hwnd_, nullptr, FALSE);
          return 0;
        }
        if (wp == 'P' && !clipboard_.empty()) {
          ClampSelection();
          if (cb_.clipboard_toggle_pin) cb_.clipboard_toggle_pin(clipboard_[clip_sel_].id);
          RefreshClipboard();
          return 0;
        }
        if ((wp == VK_DELETE || wp == VK_BACK) && !clipboard_.empty()) {
          ClampSelection();
          if (cb_.clipboard_remove) cb_.clipboard_remove(clipboard_[clip_sel_].id);
          RefreshClipboard();
          return 0;
        }
      } else if (wp == VK_PRIOR || wp == VK_NEXT) {
        const int dir = (wp == VK_PRIOR) ? -1 : 1;
        OnWheel(dir * SymbolVisibleRows());
        return 0;
      }
      return 0;
    }
    case WM_CLOSE:
      CloseRequested();
      return 0;
    default:
      return ::DefWindowProcW(hwnd_, msg, wp, lp);
  }
}

}  // namespace hkrime::win
