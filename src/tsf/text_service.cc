#include "tsf/text_service.h"

#include <string>

namespace hkrime::win {
namespace {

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
    svc_->AddRef();
    ctx_->AddRef();
  }
  ~HkrimeEditSession() {
    ctx_->Release();
    svc_->Release();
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

}  // namespace

HkrimeTextService::HkrimeTextService(HINSTANCE hinst) {
  pipe_.SetDllModule(hinst);
}

HkrimeTextService::~HkrimeTextService() {
  Deactivate();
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
  return S_OK;
}

STDMETHODIMP HkrimeTextService::Deactivate() {
  if (composition_) {
    composition_->Release();
    composition_ = nullptr;
  }
  composing_ = false;

  if (thread_mgr_) {
    ITfKeystrokeMgr* km = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&km)))) {
      km->UnadviseKeyEventSink(client_id_);
      km->Release();
    }
    if (thread_mgr_sink_cookie_ != TF_INVALID_COOKIE) {
      ITfSource* src = nullptr;
      if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&src)))) {
        src->UnadviseSink(thread_mgr_sink_cookie_);
        src->Release();
      }
      thread_mgr_sink_cookie_ = TF_INVALID_COOKIE;
    }
    thread_mgr_->Release();
    thread_mgr_ = nullptr;
  }
  client_id_ = TF_CLIENTID_NULL;
  pipe_.Disconnect();
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnSetFocus(BOOL foreground) {
  if (!foreground && composing_) {
    pipe_.Call(OpCode::kFocusOut);
    composing_ = false;
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr*) {
  if (!pdimFocus && composing_) {
    pipe_.Call(OpCode::kFocusOut);
    composing_ = false;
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

bool HkrimeTextService::ShouldEatKey(WPARAM vk, uint32_t* out_keyval, uint32_t* out_mods) const {
  const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (::GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;

  if (alt) return false;
  if (ctrl) {
    // Ctrl + Shift + / cycles schema.
    if (shift && vk == VK_OEM_2) {
      *out_keyval = '/';
      *out_mods = 0x5;
      return true;
    }
    return false;
  }
  if (ascii_mode_) return false;

  *out_mods = shift ? 1u : 0u;
  if (vk >= 'A' && vk <= 'Z') {
    if (shift && !composing_) return false;
    *out_keyval = static_cast<uint32_t>(shift ? vk : (vk - 'A' + 'a'));
    return true;
  }
  if (composing_) {
    if (vk == VK_SPACE) { *out_keyval = ' '; return true; }
    if (vk == VK_BACK) { *out_keyval = 0xFF08u; return true; }
    if (vk == VK_RETURN) { *out_keyval = 0xFF0Du; return true; }
    if (vk == VK_ESCAPE) { *out_keyval = 0xFF1Bu; return true; }
    if (vk == VK_UP) { *out_keyval = 0xFF52u; return true; }
    if (vk == VK_DOWN) { *out_keyval = 0xFF54u; return true; }
    if (vk == VK_PRIOR) { *out_keyval = 0xFF55u; return true; }
    if (vk == VK_NEXT) { *out_keyval = 0xFF56u; return true; }
    if (vk == VK_OEM_MINUS) { *out_keyval = '-'; return true; }
    if (vk == VK_OEM_PLUS) { *out_keyval = '='; return true; }
    if (vk == VK_OEM_7 && !shift) { *out_keyval = '\''; return true; }
    if (vk >= '1' && vk <= '9' && !shift) { *out_keyval = static_cast<uint32_t>(vk); return true; }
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
  *eaten = ShouldEatKey(wparam, &kv, &mods) ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnTestKeyUp(ITfContext*, WPARAM wparam, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = FALSE;
  if (wparam == VK_SHIFT && shift_alone_) {
    shift_alone_ = false;
    ascii_mode_ = !ascii_mode_;
    if (ascii_mode_ && composing_) {
      pipe_.Call(OpCode::kFocusOut);
      composing_ = false;
    }
  }
  return S_OK;
}

STDMETHODIMP HkrimeTextService::OnKeyDown(ITfContext* pic, WPARAM wparam, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  uint32_t kv = 0, mods = 0;
  if (!ShouldEatKey(wparam, &kv, &mods)) {
    *eaten = FALSE;
    return S_OK;
  }

  IpcReply reply;
  if (mods == 0x5 && kv == '/') {
    reply = pipe_.Call(OpCode::kSwitchSchema);
  } else {
    reply = pipe_.Call(OpCode::kKeyEvent, kv, mods);
  }

  if (!reply.ok || !reply.handled) {
    *eaten = FALSE;
    return S_OK;
  }

  composing_ = reply.composing;
  if (pic) {
    auto* es = new HkrimeEditSession(this, pic, std::move(reply));
    HRESULT hr_sess = S_OK;
    pic->RequestEditSession(client_id_, es, TF_ES_SYNC | TF_ES_READWRITE, &hr_sess);
    es->Release();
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

        // Query screen caret rect to anchor HkrimeServer's Direct2D candidate popup.
        ITfContextView* view = nullptr;
        if (SUCCEEDED(pic->GetActiveView(&view)) && view) {
          RECT rc{};
          BOOL clipped = FALSE;
          if (SUCCEEDED(view->GetTextExt(ec, range, &rc, &clipped))) {
            pipe_.Call(OpCode::kUpdateCaret,
                       static_cast<uint32_t>(rc.left),
                       static_cast<uint32_t>(rc.top),
                       static_cast<uint32_t>(rc.right - rc.left),
                       static_cast<uint32_t>(rc.bottom - rc.top));
          }
          view->Release();
        }
        range->Release();
      }
    }
  } else if (composition_) {
    ITfRange* range = nullptr;
    if (SUCCEEDED(composition_->GetRange(&range)) && range) {
      range->SetText(ec, 0, L"", 0);
      range->Release();
    }
    EndComposition(ec);
  }

  if (ctx_comp) ctx_comp->Release();
  if (insert) insert->Release();
}

}  // namespace hkrime::win
