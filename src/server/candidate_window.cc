#include "server/candidate_window.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>

namespace hkrime::win {
namespace {

constexpr wchar_t kCandidateWndClass[] = L"HkrimeCandidatePopup";

// Windows 11 rounded corners attribute (safe no-op on Windows 10).
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwcpRound = 2;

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

  // Enable Win11 native DWM rounded corners when supported (harmlessly ignored on Win10).
  DWORD pref = kDwmwcpRound;
  ::DwmSetWindowAttribute(hwnd_, kDwmwaWindowCornerPreference, &pref, sizeof(pref));

  if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_))) {
    return false;
  }
  if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dw_factory_)))) {
    return false;
  }

  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                13.0f, L"zh-CN", &fmt_preedit_);
  dw_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                16.0f, L"zh-CN", &fmt_cand_);
  dw_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                13.0f, L"en-US", &fmt_index_);
  dw_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                12.0f, L"en-US", &fmt_comment_);

  if (fmt_cand_) fmt_cand_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  if (fmt_preedit_) fmt_preedit_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  if (fmt_comment_) fmt_comment_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

  return true;
}

void CandidateWindow::Destroy() {
  DiscardResources();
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

void CandidateWindow::ApplyState(const CandidateUiState& state) {
  state_ = state;
  if (!hwnd_) return;
  if (!state_.visible || (state_.preedit.empty() && state_.items.empty())) {
    ::ShowWindow(hwnd_, SW_HIDE);
    return;
  }
  ResizeAndPosition();
  ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  ::InvalidateRect(hwnd_, nullptr, FALSE);
  ::UpdateWindow(hwnd_);
}

bool CandidateWindow::EnsureResources() {
  if (rt_) return true;
  if (!d2d_factory_ || !hwnd_) return false;
  RECT rc{};
  ::GetClientRect(hwnd_, &rc);
  D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                               static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
  return SUCCEEDED(d2d_factory_->CreateHwndRenderTarget(
      D2D1::RenderTargetProperties(),
      D2D1::HwndRenderTargetProperties(hwnd_, sz),
      &rt_));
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

  // Estimate compact vertical card width & height in DIPs.
  float max_row_w = 180.0f;
  const float preedit_w = static_cast<float>(state_.preedit.size()) * 8.5f + 28.0f;
  max_row_w = std::max(max_row_w, preedit_w);
  for (const auto& it : state_.items) {
    const float w = 36.0f + static_cast<float>(it.text.size()) * 17.5f +
                    static_cast<float>(it.comment.size()) * 7.5f + 28.0f;
    max_row_w = std::max(max_row_w, w);
  }
  max_row_w = std::min(max_row_w, 460.0f);

  const float header_h = state_.preedit.empty() ? 8.0f : 32.0f;
  const float row_h = 30.0f;
  const float total_h = header_h + static_cast<float>(state_.items.size()) * row_h + 10.0f;

  win_w_ = static_cast<int>(std::ceil(max_row_w * scale));
  win_h_ = static_cast<int>(std::ceil(total_h * scale));

  int x = state_.caret_rect.left;
  int y = state_.caret_rect.bottom + static_cast<int>(4.0f * scale);

  POINT pt{state_.caret_rect.left, state_.caret_rect.bottom};
  HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (::GetMonitorInfoW(mon, &mi)) {
    const RECT& wa = mi.rcWork;
    if (x + win_w_ > wa.right) x = wa.right - win_w_ - 6;
    if (x < wa.left) x = wa.left + 6;
    if (y + win_h_ > wa.bottom) {
      y = state_.caret_rect.top - win_h_ - static_cast<int>(4.0f * scale);
    }
    if (y < wa.top) y = wa.top + 6;
  }

  ::SetWindowPos(hwnd_, HWND_TOPMOST, x, y, win_w_, win_h_,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  if (rt_) {
    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, win_w_)),
                            static_cast<UINT32>(std::max(1, win_h_))));
  }
}

void CandidateWindow::Paint() {
  if (!EnsureResources()) return;

  const D2D1_SIZE_F sz = rt_->GetSize();
  rt_->BeginDraw();
  rt_->Clear(RgbColor(0xFFFFFF));

  ID2D1SolidColorBrush* br_border = nullptr;
  ID2D1SolidColorBrush* br_preedit = nullptr;
  ID2D1SolidColorBrush* br_text = nullptr;
  ID2D1SolidColorBrush* br_accent = nullptr;
  ID2D1SolidColorBrush* br_pill = nullptr;
  ID2D1SolidColorBrush* br_muted = nullptr;

  rt_->CreateSolidColorBrush(RgbColor(0xD8DEE9), &br_border);
  rt_->CreateSolidColorBrush(RgbColor(0x475569), &br_preedit);
  rt_->CreateSolidColorBrush(RgbColor(0x1E293B), &br_text);
  rt_->CreateSolidColorBrush(RgbColor(0x1A73E8), &br_accent);
  rt_->CreateSolidColorBrush(RgbColor(0xE8F0FE), &br_pill);
  rt_->CreateSolidColorBrush(RgbColor(0x64748B), &br_muted);

  // Outer 6dp rounded border (DESIGN.md).
  D2D1_ROUNDED_RECT frame = D2D1::RoundedRect(
      D2D1::RectF(0.5f, 0.5f, sz.width - 0.5f, sz.height - 0.5f), 6.0f, 6.0f);
  if (br_border) rt_->DrawRoundedRectangle(frame, br_border, 1.0f);

  float y = 6.0f;
  if (!state_.preedit.empty() && fmt_preedit_ && br_preedit) {
    D2D1_RECT_F prc = D2D1::RectF(12.0f, y, sz.width - 12.0f, y + 22.0f);
    rt_->DrawTextW(state_.preedit.c_str(), static_cast<UINT32>(state_.preedit.size()),
                   fmt_preedit_, prc, br_preedit);
    y += 26.0f;
    if (br_border) {
      rt_->DrawLine(D2D1::Point2F(10.0f, y - 2.0f), D2D1::Point2F(sz.width - 10.0f, y - 2.0f),
                    br_border, 0.75f);
    }
  }

  for (size_t i = 0; i < state_.items.size(); ++i) {
    const bool active = (static_cast<int>(i) == state_.highlighted);
    const D2D1_RECT_F row_rc = D2D1::RectF(6.0f, y, sz.width - 6.0f, y + 28.0f);
    if (active && br_pill) {
      rt_->FillRoundedRectangle(D2D1::RoundedRect(row_rc, 6.0f, 6.0f), br_pill);
    }

    const std::wstring idx_str = std::to_wstring(i + 1);
    if (fmt_index_) {
      rt_->DrawTextW(idx_str.c_str(), static_cast<UINT32>(idx_str.size()),
                     fmt_index_, D2D1::RectF(14.0f, y + 5.0f, 30.0f, y + 26.0f),
                     active ? br_accent : br_muted);
    }
    const auto& it = state_.items[i];
    if (fmt_cand_) {
      rt_->DrawTextW(it.text.c_str(), static_cast<UINT32>(it.text.size()),
                     fmt_cand_, D2D1::RectF(32.0f, y + 3.0f, sz.width - 12.0f, y + 26.0f),
                     active ? br_accent : br_text);
    }
    y += 30.0f;
  }

  if (br_muted) br_muted->Release();
  if (br_pill) br_pill->Release();
  if (br_accent) br_accent->Release();
  if (br_text) br_text->Release();
  if (br_preedit) br_preedit->Release();
  if (br_border) br_border->Release();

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
