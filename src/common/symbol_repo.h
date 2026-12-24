#pragma once

#include <string>
#include <vector>

namespace hkrime::win {

struct SymbolItem {
  std::wstring text;
  std::wstring badge;
};

struct SymbolCategory {
  std::wstring id;
  std::wstring title;
  std::wstring sort_key;
  std::string file_name;
  std::vector<SymbolItem> items;
};

// Parses a single `symbols/*.txt` file following Android SymbolRepository.parseTxt.
SymbolCategory ParseSymbolTxt(const std::string& file_name, const std::wstring& content);

// Loads embedded bundled categories plus user overrides from `<user_dir>/symbols/*.txt`.
std::vector<SymbolCategory> LoadSymbolCategories(const std::string& user_dir);

// Embedded file names (for tests / resource mapping).
const std::vector<std::string>& BundledSymbolFileNames();

}  // namespace hkrime::win
