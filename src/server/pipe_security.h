#pragma once

#ifdef _WIN32
#include <sddl.h>
#include <windows.h>

namespace hkrime::win {

// Builds a Named Pipe SECURITY_ATTRIBUTES granting read/write access to:
//   - SYSTEM (SY), Administrators (BA), Authenticated Users / Owner (AU/OW)
//   - ALL APPLICATION PACKAGES (S-1-15-2-1, i.e. "AC") so UWP / Store AppContainer
//     processes hosting HkrimeTsf.dll can communicate with HkrimeServer.exe.
class AppContainerPipeSecurity {
 public:
  AppContainerPipeSecurity() {
    // D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)(A;;GRGW;;;AC)(A;;GRGW;;;S-1-15-2-2)
    // AU = Authenticated Users (standard desktop apps like Notepad/Chrome/VS Code)
    // AC = ALL APPLICATION PACKAGES (UWP / Store AppContainer apps)
    // S-1-15-2-2 = ALL RESTRICTED APPLICATION PACKAGES (Windows Search SearchApp/SearchHost LPAC)
    // S:(ML;;NW;;;LW) -> Low Mandatory Label so Low-Integrity / AppContainer clients can connect.
    static constexpr wchar_t kSddl[] =
        L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)(A;;GRGW;;;AC)(A;;GRGW;;;S-1-15-2-2)"
        L"S:(ML;;NW;;;LW)";
    if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            kSddl, SDDL_REVISION_1, &sd_, nullptr)) {
      sa_.nLength = sizeof(SECURITY_ATTRIBUTES);
      sa_.lpSecurityDescriptor = sd_;
      sa_.bInheritHandle = FALSE;
      valid_ = true;
    }
  }

  ~AppContainerPipeSecurity() {
    if (sd_) ::LocalFree(sd_);
  }

  AppContainerPipeSecurity(const AppContainerPipeSecurity&) = delete;
  AppContainerPipeSecurity& operator=(const AppContainerPipeSecurity&) = delete;

  bool valid() const { return valid_; }
  SECURITY_ATTRIBUTES* get() { return valid_ ? &sa_ : nullptr; }

 private:
  PSECURITY_DESCRIPTOR sd_ = nullptr;
  SECURITY_ATTRIBUTES sa_{};
  bool valid_ = false;
};

}  // namespace hkrime::win
#endif
