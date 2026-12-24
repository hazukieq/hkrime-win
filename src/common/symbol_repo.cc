#include "common/symbol_repo.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace hkrime::win {
namespace {

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = static_cast<int>(s.size());
  int wn = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), n, nullptr, 0);
  if (wn <= 0) return {};
  std::wstring out(static_cast<size_t>(wn), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), n, out.data(), wn);
  return out;
}

std::string WideToUtf8(const std::wstring& s) {
  if (s.empty()) return {};
  int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n, nullptr, nullptr);
  return out;
}

bool IsSpaceW(wchar_t c) { return std::iswspace(static_cast<wint_t>(c)) != 0; }

std::wstring TrimW(const std::wstring& s) {
  size_t a = 0;
  size_t b = s.size();
  while (a < b && IsSpaceW(s[a])) ++a;
  while (b > a && IsSpaceW(s[b - 1])) --b;
  return s.substr(a, b - a);
}

std::wstring StripLeadingOrderPrefix(const std::wstring& stem) {
  size_t i = 0;
  while (i < stem.size() && std::iswdigit(static_cast<wint_t>(stem[i]))) ++i;
  if (i == 0 || i >= stem.size()) return stem;
  bool has_sep = false;
  while (i < stem.size() &&
         (stem[i] == L'.' || stem[i] == L'_' || stem[i] == L'-' || IsSpaceW(stem[i]))) {
    has_sep = true;
    ++i;
  }
  if (!has_sep) return stem;
  return stem.substr(i);
}

bool IsAsciiBadgeCandidate(const std::wstring& token) {
  static const std::wstring kSet =
      L",.?!:;'\"()[]{}<>#*-_~/\\|+=@$%^&`";
  return token.size() == 1 && kSet.find(token[0]) != std::wstring::npos;
}

std::wstring InferBadge(const std::wstring& category_title, const std::wstring& token) {
  if (category_title == L"常用") {
    static const std::set<std::wstring> kCommonEnglish = {L",", L":", L"*", L"#", L";", L"?", L"!"};
    if (kCommonEnglish.count(token) > 0) return L"英";
  }
  if (category_title == L"英文" && IsAsciiBadgeCandidate(token)) return L"英";
  return {};
}

bool IsCommentLine(const std::wstring& trimmed) {
  if (trimmed.size() < 2 || trimmed[0] != L'#') return false;
  const wchar_t next = trimmed[1];
  if (next == L'\t' || next == 0xFE0F || next == 0x20E3) return false;
  return true;
}

bool ParseAnnotatedLine(const std::wstring& line, const std::wstring& default_badge,
                        SymbolItem* out) {
  const size_t tab = line.find(L'\t');
  if (tab == std::wstring::npos) {
    const std::wstring text = TrimW(line);
    if (text.empty()) return false;
    out->text = text;
    out->badge = default_badge;
    return true;
  }
  const std::wstring text = TrimW(line.substr(0, tab));
  if (text.empty()) return false;
  std::wstring badge = TrimW(line.substr(tab + 1));
  if (badge.empty()) badge = default_badge;
  out->text = text;
  out->badge = badge;
  return true;
}

}  // namespace

const std::vector<std::string>& BundledSymbolFileNames() {
  static const std::vector<std::string> kNames = {
      "01_常用.txt", "02_中文.txt", "03_英文.txt", "04_网络.txt",
      "05_数学.txt", "06_序号.txt", "07_表情.txt", "08_颜文.txt",
      "09_特殊.txt",
  };
  return kNames;
}

SymbolCategory ParseSymbolTxt(const std::string& file_name, const std::wstring& content) {
  SymbolCategory cat;
  std::wstring stem = Utf8ToWide(file_name);
  if (stem.size() >= 4 &&
      (stem.compare(stem.size() - 4, 4, L".txt") == 0 ||
       stem.compare(stem.size() - 4, 4, L".TXT") == 0)) {
    stem.resize(stem.size() - 4);
  }
  cat.sort_key = stem;
  cat.title = StripLeadingOrderPrefix(stem);
  if (cat.title.empty()) cat.title = stem;
  cat.id = cat.title;
  cat.file_name = file_name;

  bool split_by_line = false;
  std::wstring explicit_badge;
  std::vector<std::wstring> tokens;
  {
    std::wstring line;
    std::wstringstream ss(content);
    while (std::getline(ss, line)) {
      if (!line.empty() && line.back() == L'\r') line.pop_back();
      const std::wstring trimmed = TrimW(line);
      if (trimmed.empty()) continue;
      if (IsCommentLine(trimmed)) {
        const std::wstring directive = TrimW(trimmed.substr(1));
        std::wstring lower = directive;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        if (lower == L"split: line" || lower == L"split:line") {
          split_by_line = true;
        } else if (lower.rfind(L"badge:", 0) == 0) {
          const std::wstring b = TrimW(directive.substr(6));
          if (!b.empty()) explicit_badge = b;
        }
        continue;
      }
      if (split_by_line) {
        tokens.emplace_back(TrimW(line));
      } else if (line.find(L'\t') != std::wstring::npos) {
        tokens.emplace_back(TrimW(line));
      } else {
        std::wstring cur;
        for (wchar_t ch : line) {
          if (IsSpaceW(ch)) {
            if (!cur.empty()) {
              tokens.push_back(cur);
              cur.clear();
            }
          } else {
            cur.push_back(ch);
          }
        }
        if (!cur.empty()) tokens.push_back(cur);
      }
    }
  }

  for (const auto& raw : tokens) {
    SymbolItem item;
    if (raw.find(L'\t') != std::wstring::npos || split_by_line) {
      if (!ParseAnnotatedLine(raw, explicit_badge, &item)) continue;
      if (item.badge.empty()) item.badge = InferBadge(cat.title, item.text);
    } else {
      item.text = raw;
      item.badge = explicit_badge.empty() ? InferBadge(cat.title, raw) : explicit_badge;
    }
    if (!item.text.empty()) cat.items.push_back(std::move(item));
  }
  return cat;
}

namespace {

void LoadEmbeddedSymbols(std::map<std::wstring, SymbolCategory>& by_title) {
  HMODULE mod = ::GetModuleHandleW(nullptr);
  if (!mod) return;
  // Resource ids are 101..107 in the same order as BundledSymbolFileNames().
  for (size_t i = 0; i < BundledSymbolFileNames().size(); ++i) {
    const int id = 101 + static_cast<int>(i);
    HRSRC res = ::FindResourceW(mod, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) continue;
    HGLOBAL h = ::LoadResource(mod, res);
    if (!h) continue;
    const void* data = ::LockResource(h);
    const DWORD size = ::SizeofResource(mod, res);
    if (!data || size == 0) continue;
    std::string utf8(static_cast<const char*>(data), size);
    SymbolCategory cat = ParseSymbolTxt(BundledSymbolFileNames()[i], Utf8ToWide(utf8));
    by_title[cat.title] = std::move(cat);
  }
}

}  // namespace

std::vector<SymbolCategory> LoadSymbolCategories(const std::string& user_dir) {
  std::map<std::wstring, SymbolCategory> by_title;
  LoadEmbeddedSymbols(by_title);

  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::path(user_dir) / "symbols";
  if (std::filesystem::exists(dir, ec)) {
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      const auto ext = entry.path().extension().wstring();
      if (ext != L".txt" && ext != L".TXT") continue;
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
      std::ifstream ifs(f, std::ios::binary);
      if (!ifs) continue;
      std::ostringstream oss;
      oss << ifs.rdbuf();
      SymbolCategory cat = ParseSymbolTxt(WideToUtf8(f.filename().wstring()), Utf8ToWide(oss.str()));
      by_title[cat.title] = std::move(cat);
    }
  }

  std::vector<SymbolCategory> out;
  out.reserve(by_title.size());
  for (auto& kv : by_title) out.push_back(std::move(kv.second));
  std::sort(out.begin(), out.end(), [](const SymbolCategory& a, const SymbolCategory& b) {
    if (a.sort_key != b.sort_key) return a.sort_key < b.sort_key;
    return a.title < b.title;
  });
  return out;
}

}  // namespace hkrime::win
