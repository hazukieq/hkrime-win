#include "server/handwriting_window.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace hkrime::win {
namespace {

constexpr wchar_t kHandwritingWndClass[] = L"HkrimeHandwritingPad";
constexpr UINT kMsgCandidates = WM_APP + 1;
constexpr UINT kMsgClear = WM_APP + 2;
constexpr UINT kMsgUndo = WM_APP + 3;
constexpr UINT_PTR kTimerDebounce = 1;
constexpr UINT kDebounceMs = 100;

constexpr float kWinW = 600.0f;
constexpr float kWinH = 372.0f;

constexpr float kCanvasX = 20.0f;
constexpr float kCanvasY = 52.0f;
constexpr float kCanvasW = 260.0f;
constexpr float kCanvasH = 260.0f;

constexpr float kUndoX = 20.0f;
constexpr float kUndoY = 324.0f;
constexpr float kBtnW = 126.0f;
constexpr float kBtnH = 30.0f;
constexpr float kClearX = 154.0f;

constexpr float kGridX = 302.0f;
constexpr float kGridY = 52.0f;
constexpr float kCellW = 88.0f;
constexpr float kCellH = 96.0f;
constexpr float kCellGap = 7.0f;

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

void DrawText(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt,
              const std::wstring& s, float x, float y, float w, float h, uint32_t rgb,
              float alpha = 1.0f,
              DWRITE_TEXT_ALIGNMENT ha = DWRITE_TEXT_ALIGNMENT_LEADING,
              DWRITE_PARAGRAPH_ALIGNMENT va = DWRITE_PARAGRAPH_ALIGNMENT_CENTER) {
  if (!rt || !br || !fmt || s.empty() || w <= 0.0f || h <= 0.0f) return;
  br->SetColor(RgbColor(rgb, alpha));
  fmt->SetTextAlignment(ha);
  fmt->SetParagraphAlignment(va);
  rt->DrawTextW(s.c_str(), static_cast<UINT32>(s.size()), fmt,
                D2D1::RectF(x, y, x + w, y + h), br,
                D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

}  // namespace

HandwritingWindow::~HandwritingWindow() { Destroy(); }

bool HandwritingWindow::Create(HINSTANCE hinst) {
  hinst_ = hinst;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &HandwritingWindow::WndProc;
  wc.hInstance = hinst;
  wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = ::LoadIconW(hinst, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.lpszClassName = kHandwritingWndClass;
  ::RegisterClassExW(&wc);

  hwnd_ = ::CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kHandwritingWndClass, L"手写输入",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 0, 0, 600, 380,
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
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                17.0f, L"zh-CN", &fmt_title_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                10.5f, L"zh-CN", &fmt_hint_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                24.0f, L"zh-CN", &fmt_cand_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                10.5f, L"zh-CN", &fmt_reading_);
  dw_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                10.0f, L"en-US", &fmt_index_);
  dw_factory_->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.0f, L"en-US", &fmt_icon_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.0f, L"zh-CN", &fmt_button_);
  for (IDWriteTextFormat** fp : {&fmt_title_, &fmt_hint_, &fmt_cand_, &fmt_reading_,
                                 &fmt_index_, &fmt_icon_, &fmt_button_}) {
    if (*fp) (*fp)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  for (IDWriteTextFormat* f : {fmt_cand_, fmt_reading_, fmt_hint_, fmt_button_}) {
    if (!f) continue;
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    IDWriteInlineObject* ellipsis = nullptr;
    if (SUCCEEDED(dw_factory_->CreateEllipsisTrimmingSign(f, &ellipsis)) && ellipsis) {
      f->SetTrimming(&trim, ellipsis);
      ellipsis->Release();
    }
  }
  D2D1_STROKE_STYLE_PROPERTIES sprops = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
      D2D1_LINE_JOIN_ROUND);
  d2d_factory_->CreateStrokeStyle(sprops, nullptr, 0, &stroke_style_);
  return true;
}

void HandwritingWindow::Destroy() {
  if (hwnd_) {
    ::KillTimer(hwnd_, kTimerDebounce);
    ::DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
  DiscardRenderTarget();
  for (IDWriteTextFormat** fp : {&fmt_title_, &fmt_hint_, &fmt_cand_, &fmt_reading_,
                                 &fmt_index_, &fmt_icon_, &fmt_button_}) {
    if (*fp) {
      (*fp)->Release();
      *fp = nullptr;
    }
  }
  if (stroke_style_) {
    stroke_style_->Release();
    stroke_style_ = nullptr;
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
  drawing_ = false;
  active_stroke_ = nullptr;
  debounce_active_ = false;
}

void HandwritingWindow::DiscardRenderTarget() {
  if (solid_brush_) {
    solid_brush_->Release();
    solid_brush_ = nullptr;
  }
  if (rt_) {
    rt_->Release();
    rt_ = nullptr;
  }
}

void HandwritingWindow::DiscardFactories() { Destroy(); }

void HandwritingWindow::SetCallbacks(HandwritingCallbacks cb) { cb_ = std::move(cb); }

bool HandwritingWindow::EnsureRenderTarget() {
  if (rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  ::GetClientRect(hwnd_, &rc);
  D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                               static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  if (FAILED(d2d_factory_->CreateHwndRenderTarget(
          D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(hwnd_, sz),
          &rt_))) {
    return false;
  }
  rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
  rt_->CreateSolidColorBrush(RgbColor(0x000000, 1.0f), &solid_brush_);
  return true;
}

float HandwritingWindow::PxToDip(int px) const {
  return static_cast<float>(px) * 96.0f / static_cast<float>(dpi_ > 0 ? dpi_ : 96);
}

int HandwritingWindow::DipToPx(float dip) const {
  return static_cast<int>(dip * static_cast<float>(dpi_ > 0 ? dpi_ : 96) / 96.0f);
}

void HandwritingWindow::ResizeAndPosition() {
  if (!hwnd_) return;
  const UINT dpi = ::GetDpiForWindow(hwnd_);
  dpi_ = dpi ? static_cast<int>(dpi) : 96;
  const float scale = static_cast<float>(dpi_) / 96.0f;
  RECT frame{0, 0, static_cast<LONG>(std::ceil(kWinW * scale)),
             static_cast<LONG>(std::ceil(kWinH * scale))};
  const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_STYLE));
  const DWORD ex_style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
  ::AdjustWindowRectExForDpi(&frame, style, FALSE, ex_style, dpi_);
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
  if (rt_) {
    RECT cr{};
    ::GetClientRect(hwnd_, &cr);
    rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, cr.right - cr.left)),
                            static_cast<UINT32>(std::max<LONG>(1, cr.bottom - cr.top))));
  }
}

void HandwritingWindow::Show(const ThemePalette& palette, bool dark, bool model_ready) {
  palette_ = palette;
  dark_ = dark;
  model_ready_ = model_ready;
  if (!hwnd_) return;
  visible_ = true;
  if (!placed_) {
    ResizeAndPosition();
    placed_ = true;
  }
  ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  ::SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void HandwritingWindow::Hide() {
  if (!hwnd_) return;
  visible_ = false;
  ::ShowWindow(hwnd_, SW_HIDE);
  Clear();
}

void HandwritingWindow::SetPalette(const ThemePalette& palette, bool dark) {
  palette_ = palette;
  dark_ = dark;
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void HandwritingWindow::SetModelReady(bool model_ready) {
  model_ready_ = model_ready;
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void HandwritingWindow::PostCandidates(int seq, std::vector<std::wstring> texts,
                                       std::vector<std::wstring> readings) {
  if (!hwnd_) return;
  auto* msg = new CandidateMessage();
  msg->seq = seq;
  msg->texts = std::move(texts);
  msg->readings = std::move(readings);
  if (!::PostMessageW(hwnd_, kMsgCandidates, 0, reinterpret_cast<LPARAM>(msg))) {
    delete msg;
  }
}

void HandwritingWindow::QueueClear() {
  if (hwnd_) ::PostMessageW(hwnd_, kMsgClear, 0, 0);
}

void HandwritingWindow::QueueUndo() {
  if (hwnd_) ::PostMessageW(hwnd_, kMsgUndo, 0, 0);
}

bool HandwritingWindow::InCanvas(float x, float y) const {
  return x >= kCanvasX && x <= kCanvasX + kCanvasW && y >= kCanvasY && y <= kCanvasY + kCanvasH;
}
bool HandwritingWindow::InUndo(float x, float y) const {
  return x >= kUndoX && x <= kUndoX + kBtnW && y >= kUndoY && y <= kUndoY + kBtnH;
}
bool HandwritingWindow::InClear(float x, float y) const {
  return x >= kClearX && x <= kClearX + kBtnW && y >= kUndoY && y <= kUndoY + kBtnH;
}
int HandwritingWindow::CellAt(float x, float y) const {
  for (int i = 0; i < 9; ++i) {
    const float cx = kGridX + static_cast<float>(i % 3) * (kCellW + kCellGap);
    const float cy = kGridY + static_cast<float>(i / 3) * (kCellH + kCellGap);
    if (x >= cx && x <= cx + kCellW && y >= cy && y <= cy + kCellH) return i;
  }
  return -1;
}

void HandwritingWindow::Clear() {
  if (drawing_) {
    drawing_ = false;
    if (::GetCapture() == hwnd_) ::ReleaseCapture();
  }
  active_stroke_ = nullptr;
  strokes_.clear();
  candidates_.clear();
  readings_.clear();
  ++seq_;
  if (hwnd_ && debounce_active_) {
    ::KillTimer(hwnd_, kTimerDebounce);
    debounce_active_ = false;
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void HandwritingWindow::ScheduleRecognize() {
  if (!hwnd_) return;
  if (debounce_active_) {
    ::KillTimer(hwnd_, kTimerDebounce);
    debounce_active_ = false;
  }
  if (strokes_.empty()) return;
  ::SetTimer(hwnd_, kTimerDebounce, kDebounceMs, nullptr);
  debounce_active_ = true;
}

void HandwritingWindow::FireRecognize() {
  if (debounce_active_ && hwnd_) {
    ::KillTimer(hwnd_, kTimerDebounce);
    debounce_active_ = false;
  }
  if (strokes_.empty()) return;
  if (cb_.recognize) cb_.recognize(strokes_, seq_.load());
}

void HandwritingWindow::Undo() {
  if (strokes_.empty()) return;
  strokes_.pop_back();
  active_stroke_ = nullptr;
  ++seq_;
  if (strokes_.empty()) {
    candidates_.clear();
    readings_.clear();
    if (hwnd_ && debounce_active_) {
      ::KillTimer(hwnd_, kTimerDebounce);
      debounce_active_ = false;
    }
    if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }
  if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
  FireRecognize();
}

void HandwritingWindow::Pick(int index) {
  if (index < 0 || index >= static_cast<int>(candidates_.size())) return;
  const std::wstring text = candidates_[index];
  if (cb_.commit) cb_.commit(text);
  Clear();
}

void HandwritingWindow::Paint() {
  if (!EnsureRenderTarget() || !solid_brush_) return;
  rt_->BeginDraw();
  rt_->Clear(RgbColor(palette_.bg, 1.0f));

  // Header.
  DrawText(rt_, solid_brush_, fmt_hint_,
           L"用鼠标书写 · 点击或按 1-9 选择候选 · Backspace 撤销 · Esc 关闭",
           20.0f, 16.0f, kWinW - 40.0f, 22.0f, palette_.comment_text, 0.95f);

  PaintCanvas();
  PaintCandidates();
  PaintButtons();

  if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardRenderTarget();
}

void HandwritingWindow::PaintCanvas() {
  const D2D1_RECT_F card =
      D2D1::RectF(kCanvasX, kCanvasY, kCanvasX + kCanvasW, kCanvasY + kCanvasH);
  FillRound(rt_, solid_brush_, card, 12.0f, palette_.tab_bg, 1.0f);
  StrokeRound(rt_, solid_brush_, card, 12.0f, palette_.border, 1.0f, 1.0f);

  solid_brush_->SetColor(RgbColor(palette_.border, 0.65f));
  const float cx = kCanvasX + kCanvasW * 0.5f;
  const float cy = kCanvasY + kCanvasH * 0.5f;
  rt_->DrawLine(D2D1::Point2F(kCanvasX + 8.0f, kCanvasY + 8.0f),
                D2D1::Point2F(kCanvasX + kCanvasW - 8.0f, kCanvasY + kCanvasH - 8.0f),
                solid_brush_, 1.0f);
  rt_->DrawLine(D2D1::Point2F(kCanvasX + kCanvasW - 8.0f, kCanvasY + 8.0f),
                D2D1::Point2F(kCanvasX + 8.0f, kCanvasY + kCanvasH - 8.0f),
                solid_brush_, 1.0f);
  rt_->DrawLine(D2D1::Point2F(cx, kCanvasY + 4.0f), D2D1::Point2F(cx, kCanvasY + kCanvasH - 4.0f),
                solid_brush_, 1.0f);
  rt_->DrawLine(D2D1::Point2F(kCanvasX + 4.0f, cy), D2D1::Point2F(kCanvasX + kCanvasW - 4.0f, cy),
                solid_brush_, 1.0f);

  solid_brush_->SetColor(RgbColor(palette_.text, 0.95f));
  rt_->PushAxisAlignedClip(card, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  for (const auto& stroke : strokes_) {
    if (stroke.empty()) continue;
    if (stroke.size() == 1) {
      const D2D1_POINT_2F p = D2D1::Point2F(kCanvasX + stroke[0].x, kCanvasY + stroke[0].y);
      rt_->FillEllipse(D2D1::Ellipse(p, 1.8f, 1.8f), solid_brush_);
      continue;
    }
    ID2D1PathGeometry* geo = nullptr;
    if (!d2d_factory_ || FAILED(d2d_factory_->CreatePathGeometry(&geo)) || !geo) continue;
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(geo->Open(&sink)) && sink) {
      sink->BeginFigure(D2D1::Point2F(kCanvasX + stroke[0].x, kCanvasY + stroke[0].y),
                        D2D1_FIGURE_BEGIN_HOLLOW);
      for (size_t i = 1; i < stroke.size(); ++i) {
        sink->AddLine(D2D1::Point2F(kCanvasX + stroke[i].x, kCanvasY + stroke[i].y));
      }
      sink->EndFigure(D2D1_FIGURE_END_OPEN);
      sink->Close();
      rt_->DrawGeometry(geo, solid_brush_, 3.6f, stroke_style_);
      sink->Release();
    }
    geo->Release();
  }
  rt_->PopAxisAlignedClip();
}

void HandwritingWindow::PaintCandidates() {
  const bool has = !candidates_.empty();
  for (int i = 0; i < 9; ++i) {
    const float cx = kGridX + static_cast<float>(i % 3) * (kCellW + kCellGap);
    const float cy = kGridY + static_cast<float>(i / 3) * (kCellH + kCellGap);
    const D2D1_RECT_F cell = D2D1::RectF(cx, cy, cx + kCellW, cy + kCellH);
    const bool filled = i < static_cast<int>(candidates_.size());
    if (filled && i == 0) {
      FillRound(rt_, solid_brush_, cell, 10.0f, palette_.accent, 0.16f);
      StrokeRound(rt_, solid_brush_, cell, 10.0f, palette_.accent, 0.55f, 1.2f);
    } else if (filled) {
      FillRound(rt_, solid_brush_, cell, 10.0f, palette_.tab_bg, 1.0f);
      StrokeRound(rt_, solid_brush_, cell, 10.0f, palette_.border, 0.9f, 1.0f);
    } else {
      FillRound(rt_, solid_brush_, cell, 10.0f, palette_.tab_bg, 0.35f);
    }
    if (!filled) continue;
    const std::wstring idx = std::to_wstring(i + 1);
    DrawText(rt_, solid_brush_, fmt_index_, idx, cx + 7.0f, cy + 5.0f, 20.0f, 16.0f,
             palette_.index_text, 1.0f, DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    DrawText(rt_, solid_brush_, fmt_cand_, candidates_[i], cx + 5.0f, cy + 20.0f, kCellW - 10.0f,
             40.0f, palette_.text, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (i < static_cast<int>(readings_.size()) && !readings_[i].empty()) {
      DrawText(rt_, solid_brush_, fmt_reading_, readings_[i], cx + 5.0f, cy + 64.0f,
               kCellW - 10.0f, 20.0f, palette_.comment_text, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
  }
  if (!has) {
    const float gx = kGridX + 10.0f;
    const float gy = kGridY + 10.0f;
    const float gw = kCellW * 3 + kCellGap * 2 - 20.0f;
    const float gh = kCellH * 3 + kCellGap * 2 - 20.0f;
    if (!model_ready_) {
      DrawText(rt_, solid_brush_, fmt_button_, L"未找到手写模型", gx, gy + gh * 0.5f - 34.0f, gw,
               28.0f, palette_.text, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER);
      DrawText(rt_, solid_brush_, fmt_hint_, L"models/hkhw.bin", gx, gy + gh * 0.5f + 2.0f, gw,
               26.0f, palette_.comment_text, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
      DrawText(rt_, solid_brush_, fmt_hint_, L"在左侧书写文字", gx, gy + gh * 0.5f - 20.0f, gw,
               24.0f, palette_.comment_text, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER);
      DrawText(rt_, solid_brush_, fmt_hint_, L"识别结果会出现在这里", gx, gy + gh * 0.5f + 4.0f,
               gw, 24.0f, palette_.comment_text, 0.85f, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
  }
}

void HandwritingWindow::PaintButtons() {
  const D2D1_RECT_F undo = D2D1::RectF(kUndoX, kUndoY, kUndoX + kBtnW, kUndoY + kBtnH);
  const D2D1_RECT_F clear = D2D1::RectF(kClearX, kUndoY, kClearX + kBtnW, kUndoY + kBtnH);
  const bool has_ink = !strokes_.empty();
  FillRound(rt_, solid_brush_, undo, 8.0f, palette_.tab_bg, has_ink ? 1.0f : 0.55f);
  FillRound(rt_, solid_brush_, clear, 8.0f, palette_.tab_bg, has_ink ? 1.0f : 0.55f);
  StrokeRound(rt_, solid_brush_, undo, 8.0f, palette_.border, 0.9f, 1.0f);
  StrokeRound(rt_, solid_brush_, clear, 8.0f, palette_.border, 0.9f, 1.0f);
  DrawText(rt_, solid_brush_, fmt_button_, L"撤销一笔", kUndoX, kUndoY, kBtnW, kBtnH,
           has_ink ? palette_.text : palette_.comment_text, 1.0f,
           DWRITE_TEXT_ALIGNMENT_CENTER);
  DrawText(rt_, solid_brush_, fmt_button_, L"重写", kClearX, kUndoY, kBtnW, kBtnH,
           has_ink ? palette_.text : palette_.comment_text, 1.0f,
           DWRITE_TEXT_ALIGNMENT_CENTER);
}

LRESULT CALLBACK HandwritingWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  HandwritingWindow* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<HandwritingWindow*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    if (self) self->hwnd_ = hwnd;
    return ::DefWindowProcW(hwnd, msg, wp, lp);
  }
  self = reinterpret_cast<HandwritingWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  return self ? self->HandleMessage(msg, wp, lp) : ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT HandwritingWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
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
    case WM_SIZE: {
      if (rt_) {
        rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, LOWORD(lp))),
                                static_cast<UINT32>(std::max<LONG>(1, HIWORD(lp)))));
      }
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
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
      if (InUndo(x, y)) {
        Undo();
        return 0;
      }
      if (InClear(x, y)) {
        Clear();
        return 0;
      }
      const int cell = CellAt(x, y);
      if (cell >= 0) {
        Pick(cell);
        return 0;
      }
      if (InCanvas(x, y)) {
        drawing_ = true;
        strokes_.push_back({});
        active_stroke_ = &strokes_.back();
        active_stroke_->push_back(
            {std::clamp(x - kCanvasX, 0.0f, kCanvasW), std::clamp(y - kCanvasY, 0.0f, kCanvasH)});
        ::SetCapture(hwnd_);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!drawing_ || !active_stroke_) return 0;
      const float x = std::clamp(PxToDip(GET_X_LPARAM(lp)) - kCanvasX, 0.0f, kCanvasW);
      const float y = std::clamp(PxToDip(GET_Y_LPARAM(lp)) - kCanvasY, 0.0f, kCanvasH);
      if (active_stroke_->empty()) {
        active_stroke_->push_back({x, y});
      } else {
        const auto& last = active_stroke_->back();
        if (std::hypot(x - last.x, y - last.y) >= 1.5f) {
          active_stroke_->push_back({x, y});
          ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
      }
      return 0;
    }
    case WM_LBUTTONUP: {
      if (!drawing_) return 0;
      if (active_stroke_) {
        const float x = std::clamp(PxToDip(GET_X_LPARAM(lp)) - kCanvasX, 0.0f, kCanvasW);
        const float y = std::clamp(PxToDip(GET_Y_LPARAM(lp)) - kCanvasY, 0.0f, kCanvasH);
        if (active_stroke_->empty()) {
          active_stroke_->push_back({x, y});
        } else {
          const auto& last = active_stroke_->back();
          if (std::hypot(x - last.x, y - last.y) >= 1.5f) {
            active_stroke_->push_back({x, y});
          }
        }
      }
      drawing_ = false;
      active_stroke_ = nullptr;
      if (::GetCapture() == hwnd_) ::ReleaseCapture();
      ++seq_;
      ScheduleRecognize();
      ::InvalidateRect(hwnd_, nullptr, FALSE);
      return 0;
    }
    case WM_CAPTURECHANGED: {
      if (drawing_) {
        drawing_ = false;
        active_stroke_ = nullptr;
        ++seq_;
        ScheduleRecognize();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return 0;
    }
    case WM_TIMER: {
      if (wp == kTimerDebounce) {
        ::KillTimer(hwnd_, kTimerDebounce);
        debounce_active_ = false;
        if (!strokes_.empty() && cb_.recognize) cb_.recognize(strokes_, seq_.load());
      }
      return 0;
    }
    case kMsgCandidates: {
      auto* incoming = reinterpret_cast<CandidateMessage*>(lp);
      if (incoming) {
        if (incoming->seq == seq_.load()) {
          candidates_ = std::move(incoming->texts);
          readings_ = std::move(incoming->readings);
          ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        delete incoming;
      }
      return 0;
    }
    case kMsgClear:
      Clear();
      return 0;
    case kMsgUndo:
      Undo();
      return 0;
    case WM_KEYDOWN: {
      if (wp == VK_ESCAPE) {
        Hide();
        if (cb_.closed) cb_.closed();
        return 0;
      }
      if (wp == VK_BACK) {
        Undo();
        return 0;
      }
      if (wp == VK_RETURN || wp == VK_SPACE) {
        Pick(0);
        return 0;
      }
      if (wp >= '1' && wp <= '9') {
        Pick(static_cast<int>(wp - '1'));
        return 0;
      }
      return 0;
    }
    case WM_CLOSE:
      Hide();
      if (cb_.closed) cb_.closed();
      return 0;
    default:
      return ::DefWindowProcW(hwnd_, msg, wp, lp);
  }
}

}  // namespace hkrime::win
