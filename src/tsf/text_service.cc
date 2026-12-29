#include "tsf/text_service.h"

#include <algorithm>
#include <cwchar>
#include <string>

namespace hkrime::win {
namespace {

constexpr wchar_t kHelperWndClass[] = L"HkrimeTsfHelper";
constexpr UINT_PTR kHelperTimerPoll = 1;
constexpr UINT kPollPanelMs = 30;
constexpr UINT kPollIdleMs = 120;

// Windows owned by the HKRIME server process (handwriting pad, symbol/clipboard
// panels, tray host, candidate popup, settings window) are never text input
// targets. The TSF text service is also loaded inside the server process, so
// these windows must not consume the pending commit queue: the queued text is
// meant for the next real input field that gains focus.
bool IsHkrimeToolWindowClass(const wchar_t* cls) {
  static constexpr const wchar_t* kClasses[] = {
      L"HkrimeHandwritingPad", L"HkrimeToolPanelWindow", L"HkrimeServerTrayHost",
      L"HkrimeCandidatePopup", L"HkrimeSettingsWindow", L"HkrimeSettingsWebView",
  };
  if (!cls) return false;
  for (const wchar_t* c : kClasses) {
    if (::wcscmp(cls, c) == 0) return true;
  }
  return false;
}

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

class HkrimeEditSession final : public ITfEditSession {
 public:
  HkrimeEditSession(HkrimeTextService* svc, ITfContext* ctx, IpcReply reply)
      : svc_(svc), ctx_(ctx), reply_(std::move(reply)) {
    DllAddRef();
    svc_->AddRef();
    ctx_->AddRef();
  }
  ~HkrimeEditSession() {
    ctx_->Release();
    svc_->Release();
    DllRelease();
  }

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_INVALIDARG;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
  STDMETHODIMP_(ULONG) Release() override {
    LONG r = --ref_;
    if (r == 0) delete this;
    return r;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    svc_->ApplyEditResult(ec, ctx_, reply_);
    return S_OK;
  }

 private:
  std::atomic<LONG> ref_{1};
  HkrimeTextService* svc_;
  ITfContext* ctx_;
  IpcReply reply_;
};

class CaretQueryEditSession final : public ITfEditSession {
 public:
  CaretQueryEditSession(HkrimeTextService* svc, ITfContext* ctx, ITfContextView* view = nullptr)
      : svc_(svc), ctx_(ctx), view_(view) {
    DllAddRef();
    svc_->AddRef();
    ctx_->AddRef();
    if (view_) view_->AddRef();
  }
  ~CaretQueryEditSession() {
    if (view_) view_->Release();
    ctx_->Release();
    svc_->Release();
    DllRelease();
  }

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_INVALIDARG;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
  STDMETHODIMP_(ULONG) Release() override {
    LONG r = --ref_;
    if (r == 0) delete this;
    return r;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ok_ = svc_->QueryCaretRectInSession(ec, ctx_, view_, nullptr);
    return S_OK;
  }

  bool ok() const { return ok_; }

 private:
  std::atomic<LONG> ref_{1};
  HkrimeTextService* svc_;
  ITfContext* ctx_;
  ITfContextView* view_;
  bool ok_ = false;
};

bool IsPlausibleCaretRect(const RECT& rc) {
  // Reject uninitialized / degenerate {0,0,0,0} rects that Chromium/Electron
  // sometimes return with S_OK before Blink finishes layout.
  if (rc.left == 0 && rc.top == 0 && rc.right == 0 && rc.bottom == 0) return false;
  const LONG w = rc.right - rc.left;
  const LONG h = rc.bottom - rc.top;
  if (w < 0 || h < 0 || w > 4096 || h > 4096) return false;
  if (w == 0 && h == 0) return false;
  return true;
}

void NormalizeRectToPhysicalScreen(HWND hwnd, RECT* rc) {
  if (!hwnd || !rc || !::IsWindow(hwnd)) return;
  using GetWindowDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI*)(HWND);
  using GetAwarenessFromDpiAwarenessContextFn = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
  using LogicalToPhysicalPointForPerMonitorDpiFn = BOOL(WINAPI*)(HWND, LPPOINT);
  HMODULE u32 = ::GetModuleHandleW(L"user32.dll");
  if (!u32) return;
  auto get_ctx = reinterpret_cast<GetWindowDpiAwarenessContextFn>(
      ::GetProcAddress(u32, "GetWindowDpiAwarenessContext"));
  auto get_aware = reinterpret_cast<GetAwarenessFromDpiAwarenessContextFn>(
      ::GetProcAddress(u32, "GetAwarenessFromDpiAwarenessContext"));
  auto l2p = reinterpret_cast<LogicalToPhysicalPointForPerMonitorDpiFn>(
      ::GetProcAddress(u32, "LogicalToPhysicalPointForPerMonitorDPI"));
  if (!get_ctx || !get_aware || !l2p) return;
  const DPI_AWARENESS awareness = get_aware(get_ctx(hwnd));
  if (awareness == DPI_AWARENESS_PER_MONITOR_AWARE) return;
  POINT tl{rc->left, rc->top};
  POINT br{rc->right, rc->bottom};
  if (l2p(hwnd, &tl) && l2p(hwnd, &br)) {
    rc->left = tl.x;
    rc->top = tl.y;
    rc->right = br.x;
    rc->bottom = br.y;
  }
}

// Map OEM/digit virtual keys to ASCII punctuation for hkrime-core Chinese punctuation handling.
uint32_t TranslateChinesePunctuation(WPARAM vk, bool shift) {
  switch (vk) {
    case VK_OEM_COMMA:  return shift ? '<' : ',';
    case VK_OEM_PERIOD: return shift ? '>' : '.';
    case VK_OEM_2:      return shift ? '?' : '/';
    case VK_OEM_1:      return shift ? ':' : ';';
    case VK_OEM_7:      return shift ? '"' : '\'';
    case VK_OEM_4:      return shift ? '{' : '[';
    case VK_OEM_6:      return shift ? '}' : ']';
    case VK_OEM_5:      return shift ? '|' : '\\';
    case VK_OEM_3:      return shift ? '~' : '`';
    case VK_OEM_MINUS:  return shift ? '_' : '-';
    case VK_OEM_PLUS:   return shift ? '+' : '=';
    case '1':           return shift ? '!' : 0;
    case '4':           return shift ? '$' : 0;
    case '6':           return shift ? '^' : 0;
    case '9':           return shift ? '(' : 0;
    case '0':           return shift ? ')' : 0;
    default:            return 0;
  }
}

}  // namespace

bool IsImmersiveHostProcess() {
  if (::IsImmersiveProcess(::GetCurrentProcess()) != FALSE) return true;
  HANDLE tok = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok)) {
    DWORD is_ac = 0;
    DWORD cb = sizeof(is_ac);
    const bool ok =
        ::GetTokenInformation(tok, TokenIsAppContainer, &is_ac, sizeof(is_ac), &cb) != FALSE;
    ::CloseHandle(tok);
    if (ok && is_ac != 0) return true;
  }
  return false;
}

HkrimeTextService::HkrimeTextService(HINSTANCE hinst) {
  DllAddRef();
  hinst_ = hinst;
  inproc_ui_mode_ = IsImmersiveHostProcess();
  inproc_popup_.SetInstance(hinst);
  pipe_.SetDllModule(hinst);
}

HkrimeTextService::~HkrimeTextService() {
  if (thread_mgr_) {
    // Guard against double-destroy if destructor somehow runs while still active.
    ++ref_;
    Deactivate();
    --ref_;
  }
  DllRelease();
}

STDMETHODIMP HkrimeTextService::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_INVALIDARG;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfTextInputProcessor) ||
      IsEqualIID(riid, IID_ITfTextInputProcessorEx)) {
    *ppv = static_cast<ITfTextInputProcessorEx*>(this);
  } else if (IsEqualIID(riid, IID_ITfKeyEventSink)) {
    *ppv = static_cast<ITfKeyEventSink*>(this);
  } else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink)) {
    *ppv = static_cast<ITfThreadMgrEventSink*>(this);
  } else if (IsEqualIID(riid, IID_ITfCompositionSink)) {
    *ppv = static_cast<ITfCompositionSink*>(this);
  } else if (IsEqualIID(riid, IID_ITfTextLayoutSink)) {
    *ppv = static_cast<ITfTextLayoutSink*>(this);
  } else {
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

STDMETHODIMP_(ULONG) HkrimeTextService::AddRef() { return ++ref_; }

STDMETHODIMP_(ULONG) HkrimeTextService::Release() {
  LONG r = --ref_;
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP HkrimeTextService::Activate(ITfThreadMgr* ptim, TfClientId tid) {
  return ActivateEx(ptim, tid, 0);
}

STDMETHODIMP HkrimeTextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD) {
  if (!ptim) return E_INVALIDARG;
  thread_mgr_ = ptim;
  thread_mgr_->AddRef();
  client_id_ = tid;

  ITfKeystrokeMgr* km = nullptr;
  if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&km)))) {
    km->AdviseKeyEventSink(client_id_, static_cast<ITfKeyEventSink*>(this), TRUE);
    km->Release();
  }

  ITfSource* src = nullptr;
  if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&src)))) {
    src->AdviseSink(IID_ITfThreadMgrEventSink,
                    static_cast<ITfThreadMgrEventSink*>(this),
                    &thread_mgr_sink_cookie_);
    src->Release();
  }
  CreateHelperWindow();
  if (::GetModuleHandleW(L"HkrimeServer.exe") == nullptr) {
    pipe_.Call(OpCode::kFocusIn, HelperHwndU32(), inproc_ui_mode_ ? 1u : 0u);
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::Deactivate() {
  // Keep `this` alive across UnadviseKeyEventSink / UnadviseSink callbacks so
  // MSCTF.dll releasing its sink refs can never destroy `this` mid-Deactivate().
  AddRef();
  if (::GetModuleHandleW(L"HkrimeServer.exe") == nullptr) {
    // arg0 = 1 signals TSF IME deactivation (switched away to another IME)
    // so HkrimeServer hides both candidate UI and the tray mode icon.
    pipe_.Call(OpCode::kFocusOut, 1u);
  }
  if (composition_) {
    composition_->Release();
    composition_ = nullptr;
  }
  composing_ = false;
  panel_open_ = false;
  inproc_popup_.Destroy();
  DestroyHelperWindow();
  SetActiveContext(nullptr);

  if (thread_mgr_) {
    ITfThreadMgr* mgr = thread_mgr_;
    thread_mgr_ = nullptr;
    const TfClientId cid = client_id_;
    client_id_ = TF_CLIENTID_NULL;

    ITfKeystrokeMgr* km = nullptr;
    if (cid != TF_CLIENTID_NULL &&
        SUCCEEDED(mgr->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&km))) && km) {
      km->UnadviseKeyEventSink(cid);
      km->Release();
    }
    if (thread_mgr_sink_cookie_ != TF_INVALID_COOKIE) {
      const DWORD cookie = thread_mgr_sink_cookie_;
      thread_mgr_sink_cookie_ = TF_INVALID_COOKIE;
      ITfSource* src = nullptr;
      if (SUCCEEDED(mgr->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&src))) && src) {
        src->UnadviseSink(cookie);
        src->Release();
      }
    }
    mgr->Release();
  }
  client_id_ = TF_CLIENTID_NULL;
  pipe_.Disconnect();
  Release();
  return S_OK;
}

LRESULT CALLBACK HkrimeTextService::HelperWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  HkrimeTextService* self = nullptr;
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    self = static_cast<HkrimeTextService*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return TRUE;
  }
  self = reinterpret_cast<HkrimeTextService*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self && ((msg == WM_TIMER && wp == kHelperTimerPoll) ||
               (self->wm_commit_ready_ != 0 && msg == self->wm_commit_ready_))) {
    self->PollPending();
    return 0;
  }
  return ::DefWindowProcW(hwnd, msg, wp, lp);
}

uint32_t HkrimeTextService::HelperHwndU32() const {
  return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(helper_hwnd_));
}

void HkrimeTextService::CreateHelperWindow() {
  if (helper_hwnd_ || !hinst_) return;
  if (wm_commit_ready_ == 0) {
    wm_commit_ready_ = ::RegisterWindowMessageW(kCommitReadyMessageName);
  }
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = &HkrimeTextService::HelperWndProc;
  wc.hInstance = hinst_;
  wc.lpszClassName = kHelperWndClass;
  ::RegisterClassExW(&wc);
  helper_hwnd_ = ::CreateWindowExW(0, kHelperWndClass, L"", WS_POPUP, 0, 0, 0, 0,
                                   HWND_MESSAGE, nullptr, hinst_, this);
  if (helper_hwnd_) UpdatePollTimer();
}

void HkrimeTextService::DestroyHelperWindow() {
  if (poll_timer_ && helper_hwnd_) {
    ::KillTimer(helper_hwnd_, kHelperTimerPoll);
  }
  poll_timer_ = false;
  poll_interval_ = 0;
  foreground_ = false;
  if (helper_hwnd_) {
    ::DestroyWindow(helper_hwnd_);
    helper_hwnd_ = nullptr;
  }
}

void HkrimeTextService::UpdatePollTimer() {
  if (!helper_hwnd_) return;
  // Server pushes wm_commit_ready_ directly to helper_hwnd_ whenever a tool
  // window queues a commit, so idle processes do not need a continuous 120ms
  // Named Pipe polling loop contending on the server mutex.
  if (!panel_open_) {
    if (poll_timer_) {
      ::KillTimer(helper_hwnd_, kHelperTimerPoll);
      poll_timer_ = false;
      poll_interval_ = 0;
    }
    return;
  }
  const UINT interval = kPollPanelMs;
  if (poll_timer_ && poll_interval_ == interval) return;
  if (poll_timer_) {
    ::KillTimer(helper_hwnd_, kHelperTimerPoll);
  }
  poll_timer_ = ::SetTimer(helper_hwnd_, kHelperTimerPoll, interval, nullptr) != 0;
  poll_interval_ = poll_timer_ ? interval : 0;
}

void HkrimeTextService::SetActiveContext(ITfContext* pic) {
  if (pic == context_) return;
  if (context_ && text_layout_sink_cookie_ != TF_INVALID_COOKIE) {
    ITfSource* src = nullptr;
    if (SUCCEEDED(context_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&src))) && src) {
      src->UnadviseSink(text_layout_sink_cookie_);
      src->Release();
    }
    text_layout_sink_cookie_ = TF_INVALID_COOKIE;
  }
  if (pic) pic->AddRef();
  if (context_) context_->Release();
  context_ = pic;
  has_valid_tsf_caret_ = false;
  has_sent_caret_ = false;
  if (context_) {
    ITfSource* src = nullptr;
    if (SUCCEEDED(context_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&src))) && src) {
      src->AdviseSink(IID_ITfTextLayoutSink,
                      static_cast<ITfTextLayoutSink*>(this),
                      &text_layout_sink_cookie_);
      src->Release();
    }
  }
}

void HkrimeTextService::CaptureContextFromDocument(ITfDocumentMgr* dim) {
  if (!dim) return;
  ITfContext* top = nullptr;
  if (SUCCEEDED(dim->GetTop(&top)) && top) {
    SetActiveContext(top);
    top->Release();
    return;
  }
  IEnumTfContexts* contexts = nullptr;
  if (FAILED(dim->EnumContexts(&contexts)) || !contexts) return;
  top = nullptr;
  ITfContext* current = nullptr;
  ULONG fetched = 0;
  while (contexts->Next(1, &current, &fetched) == S_OK && fetched == 1 && current) {
    if (top) top->Release();
    top = current;
    current = nullptr;
  }
  if (top) {
    SetActiveContext(top);
    top->Release();
  }
  contexts->Release();
}

void HkrimeTextService::ResolveActiveContext() {
  if (!thread_mgr_) return;
  ITfDocumentMgr* dim = nullptr;
  if (SUCCEEDED(thread_mgr_->GetFocus(&dim)) && dim) {
    CaptureContextFromDocument(dim);
    dim->Release();
  } else {
    SetActiveContext(nullptr);
  }
}

void HkrimeTextService::CommitPendingText(const std::string& text) {
  if (text.empty() || !context_ || client_id_ == TF_CLIENTID_NULL) return;
  IpcReply edit;
  edit.ok = true;
  edit.handled = true;
  edit.commit_text = text;
  auto* es = new HkrimeEditSession(this, context_, std::move(edit));
  HRESULT hr = S_OK;
  context_->RequestEditSession(client_id_, es, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
  es->Release();
}

void HkrimeTextService::PollPending() {
  if (!helper_hwnd_) return;
  // Never consume queued commits inside the HKRIME server process itself.
  if (::GetModuleHandleW(L"HkrimeServer.exe") != nullptr) return;
  // Only deliver queued tool-window commits while this text service's UI
  // thread is actually in the foreground (or owns TSF focus inside a UWP host).
  const HWND fg = ::GetForegroundWindow();
  if (!fg) return;
  DWORD fg_pid = 0;
  ::GetWindowThreadProcessId(fg, &fg_pid);
  wchar_t fg_class[64] = {};
  ::GetClassNameW(fg, fg_class, 64);
  if (IsHkrimeToolWindowClass(fg_class)) return;
  if (fg_pid != ::GetCurrentProcessId() && !foreground_) return;
  ResolveActiveContext();
  IpcReply reply = pipe_.Call(OpCode::kPollPendingPanel, context_ ? 1u : 0u, HelperHwndU32());
  if (!reply.ok) return;
  panel_open_ = reply.panel_open;
  UpdatePollTimer();
  if (!reply.commit_text.empty()) CommitPendingText(reply.commit_text);
}

void HkrimeTextService::SyncInprocPopup() {
  if (!inproc_ui_mode_) return;
  IpcReply ui_rep = pipe_.Call(OpCode::kGetUiSnapshot);
  if (!ui_rep.ok) {
    inproc_popup_.Hide();
    return;
  }
  HWND owner = ::GetForegroundWindow();
  if (!owner) owner = ::GetFocus();
  RECT caret = has_sent_caret_ ? last_sent_caret_ : RECT{200, 200, 202, 224};
  inproc_popup_.ApplySerialized(ui_rep.preedit, caret, owner);
}

STDMETHODIMP HkrimeTextService::OnSetFocus(BOOL foreground) {
  foreground_ = foreground;
  if (foreground) {
    ResolveActiveContext();
    if (helper_hwnd_ && ::GetModuleHandleW(L"HkrimeServer.exe") == nullptr) {
      pipe_.Call(OpCode::kFocusIn, HelperHwndU32(), inproc_ui_mode_ ? 1u : 0u);
      PollPending();
    }
  }
  UpdatePollTimer();
  if (!foreground && (composing_ || panel_open_)) {
    pipe_.Call(OpCode::kFocusOut);
    composing_ = false;
    panel_open_ = false;
    if (inproc_ui_mode_) inproc_popup_.Hide();
    UpdatePollTimer();
    SetActiveContext(nullptr);
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr*) {
  if (pdimFocus) {
    CaptureContextFromDocument(pdimFocus);
  } else {
    SetActiveContext(nullptr);
  }
  if (!pdimFocus && (composing_ || panel_open_)) {
    pipe_.Call(OpCode::kFocusOut);
    composing_ = false;
    panel_open_ = false;
    UpdatePollTimer();
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnCompositionTerminated(TfEditCookie, ITfComposition* pComp) {
  if (pComp == composition_) {
    composition_->Release();
    composition_ = nullptr;
    composing_ = false;
    pipe_.Call(OpCode::kFocusOut);
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnLayoutChange(ITfContext* pic, TfLayoutCode lcode,
                                               ITfContextView* pView) {
  if (lcode != TF_LC_CHANGE || !pic || client_id_ == TF_CLIENTID_NULL) return S_OK;
  if (!composing_ && !panel_open_) return S_OK;
  auto* es = new CaretQueryEditSession(this, pic, pView);
  HRESULT hr = S_OK;
  pic->RequestEditSession(client_id_, es, TF_ES_ASYNCDONTCARE | TF_ES_READ, &hr);
  es->Release();
  return S_OK;
}

void HkrimeTextService::SendCaretRect(HWND ref_hwnd, RECT rc) {
  if (!IsPlausibleCaretRect(rc)) return;
  if (ref_hwnd) NormalizeRectToPhysicalScreen(ref_hwnd, &rc);
  const LONG w = std::max<LONG>(1, rc.right - rc.left);
  const LONG h = std::max<LONG>(1, rc.bottom - rc.top);
  const RECT norm{rc.left, rc.top, rc.left + w, rc.top + h};
  if (has_sent_caret_ &&
      norm.left == last_sent_caret_.left && norm.top == last_sent_caret_.top &&
      norm.right == last_sent_caret_.right && norm.bottom == last_sent_caret_.bottom) {
    return;
  }
  last_sent_caret_ = norm;
  has_sent_caret_ = true;
  pipe_.Call(OpCode::kUpdateCaret,
             static_cast<uint32_t>(static_cast<int32_t>(norm.left)),
             static_cast<uint32_t>(static_cast<int32_t>(norm.top)),
             static_cast<uint32_t>(w),
             static_cast<uint32_t>(h));
}

bool HkrimeTextService::QueryCaretRectInSession(TfEditCookie ec, ITfContext* pic,
                                                ITfContextView* opt_view,
                                                ITfRange* opt_range) {
  if (!pic) return false;
  ITfContextView* view = opt_view;
  bool release_view = false;
  if (!view) {
    if (FAILED(pic->GetActiveView(&view)) || !view) return false;
    release_view = true;
  }

  ITfRange* range = opt_range;
  bool release_range = false;
  if (!range && composition_) {
    if (SUCCEEDED(composition_->GetRange(&range)) && range) {
      release_range = true;
    }
  }
  if (!range) {
    TF_SELECTION sel{};
    ULONG fetched = 0;
    if (SUCCEEDED(pic->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched)) &&
        fetched > 0 && sel.range) {
      range = sel.range;
      release_range = true;
    }
  }

  bool ok = false;
  if (range) {
    RECT rc{};
    BOOL clipped = FALSE;
    if (SUCCEEDED(view->GetTextExt(ec, range, &rc, &clipped)) && IsPlausibleCaretRect(rc)) {
      HWND view_hwnd = nullptr;
      view->GetWnd(&view_hwnd);
      if (!view_hwnd) view_hwnd = ::GetFocus();
      SendCaretRect(view_hwnd, rc);
      has_valid_tsf_caret_ = true;
      ok = true;
    }
  }

  if (release_range && range) range->Release();
  if (release_view && view) view->Release();
  return ok;
}

bool HkrimeTextService::SyncCaretFromContext(ITfContext* pic, bool sync_only) {
  if (!pic || client_id_ == TF_CLIENTID_NULL) return false;
  auto* es = new CaretQueryEditSession(this, pic, nullptr);
  HRESULT hr = S_OK;
  const DWORD flags = sync_only ? (TF_ES_SYNC | TF_ES_READ)
                                : (TF_ES_ASYNCDONTCARE | TF_ES_READ);
  const HRESULT req_hr = pic->RequestEditSession(client_id_, es, flags, &hr);
  const bool ok = SUCCEEDED(req_hr) && SUCCEEDED(hr) && es->ok();
  es->Release();
  return ok;
}

void HkrimeTextService::SyncCaretFallback() {
  GUITHREADINFO gti{};
  gti.cbSize = sizeof(gti);
  if (::GetGUIThreadInfo(0, &gti) && gti.hwndCaret) {
    RECT rc = gti.rcCaret;
    POINT tl{rc.left, rc.top};
    POINT br{rc.right, rc.bottom};
    ::ClientToScreen(gti.hwndCaret, &tl);
    ::ClientToScreen(gti.hwndCaret, &br);
    RECT screen_rc{tl.x, tl.y, br.x, br.y};
    if (IsPlausibleCaretRect(screen_rc)) {
      SendCaretRect(gti.hwndCaret, screen_rc);
      return;
    }
  }
  // Electron/Chromium apps do not expose a Win32 caret (hwndCaret == NULL).
  // Never overwrite a previously valid TSF GetTextExt position with a coarse
  // top-left window guess; wait for ApplyEditResult / OnLayoutChange instead.
  if (has_valid_tsf_caret_) return;
  if (gti.hwndFocus) {
    RECT rc{};
    if (::GetWindowRect(gti.hwndFocus, &rc)) {
      RECT guess{rc.left + 40, rc.top + 60, rc.left + 42, rc.top + 84};
      SendCaretRect(gti.hwndFocus, guess);
    }
  }
}

bool HkrimeTextService::ShouldEatKey(WPARAM vk, uint32_t* out_keyval, uint32_t* out_mods,
                                     PanelKind* out_panel) const {
  if (out_panel) *out_panel = PanelKind::kNone;
  const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (::GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;

  if (alt) return false;

  // Global HKRIME panel shortcuts (work in both Chinese and ASCII modes):
  // - Ctrl+Shift+; : Handwriting pad
  // - Ctrl+Shift+, : Symbols & Emoji panel
  // - Ctrl+Shift+. : Clipboard history panel
  // - Ctrl+Shift+/ : Quick Menu (schemas, toggles, open settings)
  // - F4 / Ctrl+`  : Quick Menu (aligned with ibus-hkrime)
  if (ctrl && shift) {
    if (vk == VK_OEM_COMMA) {
      if (out_panel) *out_panel = PanelKind::kSymbols;
      *out_keyval = ',';
      *out_mods = 0x5;
      return true;
    }
    if (vk == VK_OEM_PERIOD) {
      if (out_panel) *out_panel = PanelKind::kClipboard;
      *out_keyval = '.';
      *out_mods = 0x5;
      return true;
    }
    if (vk == VK_OEM_2) {
      if (out_panel) *out_panel = PanelKind::kQuickMenu;
      *out_keyval = '/';
      *out_mods = 0x5;
      return true;
    }
    if (vk == VK_OEM_1) {
      if (out_panel) *out_panel = PanelKind::kHandwriting;
      *out_keyval = ';';
      *out_mods = 0x5;
      return true;
    }
  }
  if (ctrl && !shift && vk == VK_OEM_3) {
    if (out_panel) *out_panel = PanelKind::kQuickMenu;
    *out_keyval = '`';
    *out_mods = 0x4;
    return true;
  }
  if (!ctrl && !shift && vk == VK_F4) {
    if (out_panel) *out_panel = PanelKind::kQuickMenu;
    *out_keyval = 0xFFBEu;
    *out_mods = 0;
    return true;
  }

  // When a tool panel (Symbols / Clipboard / QuickMenu) is open, all non-modifier keys
  // are owned by the panel (Android Hardware*Overlay behavior).
  if (panel_open_) {
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) return false;
    *out_mods = shift ? 1u : 0u;
    if (vk == VK_ESCAPE) *out_keyval = 0xFF1Bu;
    else if (vk == VK_TAB) *out_keyval = 0xFF09u;
    else if (vk == VK_SPACE) *out_keyval = ' ';
    else if (vk == VK_RETURN) *out_keyval = 0xFF0Du;
    else if (vk == VK_BACK) *out_keyval = 0xFF08u;
    else if (vk == VK_LEFT) *out_keyval = 0xFF51u;
    else if (vk == VK_UP) *out_keyval = 0xFF52u;
    else if (vk == VK_RIGHT) *out_keyval = 0xFF53u;
    else if (vk == VK_DOWN) *out_keyval = 0xFF54u;
    else if (vk == VK_PRIOR) *out_keyval = 0xFF55u;
    else if (vk == VK_NEXT) *out_keyval = 0xFF56u;
    else if (vk == VK_DELETE) *out_keyval = 0xFFFFu;
    else if (vk == VK_OEM_MINUS) *out_keyval = '-';
    else if (vk == VK_OEM_PLUS) *out_keyval = '=';
    else if (vk == VK_OEM_4) *out_keyval = '[';
    else if (vk == VK_OEM_6) *out_keyval = ']';
    else if (vk == 'P' && !shift) *out_keyval = 'p';
    else if (vk >= '1' && vk <= '9' && !shift) *out_keyval = static_cast<uint32_t>(vk);
    else if (vk >= 'A' && vk <= 'Z' && !shift) *out_keyval = static_cast<uint32_t>(vk - 'A' + 'a');
    else *out_keyval = 0;
    return true;
  }

  // Shift+Delete or Ctrl+Delete while composing deletes highlighted user candidate.
  if (composing_ && vk == VK_DELETE && (shift || ctrl)) {
    *out_keyval = 0xFFFFu;
    *out_mods = (shift ? 1u : 0u) | (ctrl ? 4u : 0u);
    return true;
  }

  if (ctrl) return false;

  if (ascii_mode_) return false;

  *out_mods = shift ? 1u : 0u;
  if (vk >= 'A' && vk <= 'Z') {
    if (shift && !composing_) return false;
    *out_keyval = static_cast<uint32_t>(shift ? vk : (vk - 'A' + 'a'));
    return true;
  }
  if (composing_) {
    if (vk == VK_SPACE) { *out_keyval = ' '; return true; }
    if (vk == VK_TAB && !shift) { *out_keyval = 0xFF09u; return true; }
    if (vk == VK_F2 && !shift) { *out_keyval = 0xFFBFu; return true; }
    if (vk == VK_BACK) { *out_keyval = 0xFF08u; return true; }
    if (vk == VK_RETURN) { *out_keyval = 0xFF0Du; return true; }
    if (vk == VK_ESCAPE) { *out_keyval = 0xFF1Bu; return true; }
    if (vk == VK_LEFT) { *out_keyval = 0xFF51u; return true; }
    if (vk == VK_UP) { *out_keyval = 0xFF52u; return true; }
    if (vk == VK_RIGHT) { *out_keyval = 0xFF53u; return true; }
    if (vk == VK_DOWN) { *out_keyval = 0xFF54u; return true; }
    if (vk == VK_PRIOR) { *out_keyval = 0xFF55u; return true; }
    if (vk == VK_NEXT) { *out_keyval = 0xFF56u; return true; }
    if (vk == VK_OEM_MINUS && !shift) { *out_keyval = '-'; return true; }
    if (vk == VK_OEM_PLUS && !shift) { *out_keyval = '='; return true; }
    if (vk == VK_OEM_4 && !shift) { *out_keyval = '['; return true; }
    if (vk == VK_OEM_6 && !shift) { *out_keyval = ']'; return true; }
    if (vk == VK_OEM_7 && !shift) { *out_keyval = '\''; return true; }
    if (vk >= '1' && vk <= '9' && !shift) { *out_keyval = static_cast<uint32_t>(vk); return true; }
  }

  // Chinese punctuation keys (routed to hkrime-core for full-width punctuation / candidates).
  if (uint32_t p = TranslateChinesePunctuation(vk, shift); p != 0) {
    *out_keyval = p;
    return true;
  }
  return false;
}

STDMETHODIMP HkrimeTextService::OnTestKeyDown(ITfContext*, WPARAM wparam, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  if (wparam == VK_SHIFT) {
    shift_alone_ = true;
    *eaten = FALSE;
    return S_OK;
  }
  shift_alone_ = false;
  uint32_t kv = 0, mods = 0;
  PanelKind pk = PanelKind::kNone;
  *eaten = ShouldEatKey(wparam, &kv, &mods, &pk) ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnTestKeyUp(ITfContext*, WPARAM wparam, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = FALSE;
  if (wparam == VK_SHIFT && shift_alone_) {
    shift_alone_ = false;
    ascii_mode_ = !ascii_mode_;
    pipe_.Call(OpCode::kSetAsciiMode, ascii_mode_ ? 1u : 0u);
    if (ascii_mode_ && composing_) {
      pipe_.Call(OpCode::kFocusOut);
      composing_ = false;
      if (inproc_ui_mode_) inproc_popup_.Hide();
    }
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnKeyDown(ITfContext* pic, WPARAM wparam, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  SetActiveContext(pic);
  foreground_ = true;
  UpdatePollTimer();
  uint32_t kv = 0, mods = 0;
  PanelKind panel = PanelKind::kNone;
  if (!ShouldEatKey(wparam, &kv, &mods, &panel)) {
    *eaten = FALSE;
    return S_OK;
  }

  IpcReply reply;
  if (panel != PanelKind::kNone) {
    if (!SyncCaretFromContext(pic, true)) SyncCaretFallback();
    reply = pipe_.Call(OpCode::kOpenPanel, static_cast<uint32_t>(panel), HelperHwndU32());
  } else {
    if (!composing_ && !panel_open_) {
      // Query TSF caret synchronously; if Chromium/Electron has no Win32 caret yet,
      // skip the coarse window-top-left fallback so the popup does not flash at the
      // top-left corner before ApplyEditResult / OnLayoutChange delivers the real rect.
      if (!SyncCaretFromContext(pic, true)) {
        GUITHREADINFO gti{};
        gti.cbSize = sizeof(gti);
        if (::GetGUIThreadInfo(0, &gti) && gti.hwndCaret) {
          SyncCaretFallback();
        }
      }
    }
    reply = pipe_.Call(OpCode::kKeyEvent, kv, mods);
  }

  if (!reply.ok || !reply.handled) {
    *eaten = FALSE;
    return S_OK;
  }

  composing_ = reply.composing;
  panel_open_ = reply.panel_open;
  UpdatePollTimer();
  if (pic && (!reply.commit_text.empty() || !reply.preedit.empty() || composition_ ||
              composing_ || panel_open_)) {
    auto* es = new HkrimeEditSession(this, pic, std::move(reply));
    HRESULT hr_sess = S_OK;
    pic->RequestEditSession(client_id_, es, TF_ES_SYNC | TF_ES_READWRITE, &hr_sess);
    es->Release();
  }
  if (inproc_ui_mode_) {
    SyncInprocPopup();
  }
  *eaten = TRUE;
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnPreservedKey(ITfContext*, REFGUID, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  return S_OK;
}

void HkrimeTextService::EndComposition(TfEditCookie ec) {
  if (composition_) {
    composition_->EndComposition(ec);
    composition_->Release();
    composition_ = nullptr;
  }
}

void HkrimeTextService::ApplyEditResult(TfEditCookie ec, ITfContext* pic, const IpcReply& reply) {
  if (!pic) return;

  ITfInsertAtSelection* insert = nullptr;
  ITfContextComposition* ctx_comp = nullptr;
  pic->QueryInterface(IID_ITfInsertAtSelection, reinterpret_cast<void**>(&insert));
  pic->QueryInterface(IID_ITfContextComposition, reinterpret_cast<void**>(&ctx_comp));

  // 1. Commit final text if present.
  if (!reply.commit_text.empty()) {
    const std::wstring wcommit = Utf8ToWide(reply.commit_text);
    if (composition_) {
      ITfRange* range = nullptr;
      if (SUCCEEDED(composition_->GetRange(&range)) && range) {
        range->SetText(ec, 0, wcommit.c_str(), static_cast<LONG>(wcommit.size()));
        range->Collapse(ec, TF_ANCHOR_END);
        TF_SELECTION sel{};
        sel.range = range;
        sel.style.ase = TF_AE_NONE;
        sel.style.fInterimChar = FALSE;
        pic->SetSelection(ec, 1, &sel);
        range->Release();
      }
      EndComposition(ec);
    } else if (insert) {
      ITfRange* range = nullptr;
      if (SUCCEEDED(insert->InsertTextAtSelection(
              ec, 0, wcommit.c_str(), static_cast<LONG>(wcommit.size()), &range)) && range) {
        range->Collapse(ec, TF_ANCHOR_END);
        TF_SELECTION sel{};
        sel.range = range;
        sel.style.ase = TF_AE_NONE;
        sel.style.fInterimChar = FALSE;
        pic->SetSelection(ec, 1, &sel);
        range->Release();
      }
    }
  }

  // 2. Update or end inline preedit composition.
  if (!reply.preedit.empty()) {
    const std::wstring wpre = Utf8ToWide(reply.preedit);
    if (!composition_ && insert && ctx_comp) {
      ITfRange* range = nullptr;
      if (SUCCEEDED(insert->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, nullptr, 0, &range)) && range) {
        ctx_comp->StartComposition(ec, range, static_cast<ITfCompositionSink*>(this), &composition_);
        range->Release();
      }
    }
    if (composition_) {
      ITfRange* range = nullptr;
      if (SUCCEEDED(composition_->GetRange(&range)) && range) {
        range->SetText(ec, 0, wpre.c_str(), static_cast<LONG>(wpre.size()));
        QueryCaretRectInSession(ec, pic, nullptr, range);
        range->Release();
      }
    }
  } else {
    if (composition_) {
      ITfRange* range = nullptr;
      if (SUCCEEDED(composition_->GetRange(&range)) && range) {
        range->SetText(ec, 0, L"", 0);
        range->Release();
      }
      EndComposition(ec);
    }
    if (reply.composing || reply.panel_open) {
      QueryCaretRectInSession(ec, pic, nullptr, nullptr);
    }
  }

  if (ctx_comp) ctx_comp->Release();
  if (insert) insert->Release();
}

}  // namespace hkrime::win
