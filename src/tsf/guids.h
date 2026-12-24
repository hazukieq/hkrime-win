#pragma once

#include <guiddef.h>

namespace hkrime::win {

// {6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}
inline constexpr CLSID kClsidHkrimeTextService = {
    0x6e7b4a21, 0x9d3c, 0x4b8f, {0xa1, 0x2e, 0x5c, 0x8f, 0x3a, 0x1d, 0x7e, 0x01}};

// {6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E02}
inline constexpr GUID kGuidHkrimeProfile = {
    0x6e7b4a21, 0x9d3c, 0x4b8f, {0xa1, 0x2e, 0x5c, 0x8f, 0x3a, 0x1d, 0x7e, 0x02}};

inline constexpr wchar_t kServiceName[] = L"HKRIME 客语输入法";
inline constexpr wchar_t kClsidString[] = L"{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}";

}  // namespace hkrime::win
