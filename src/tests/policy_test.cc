#include <windows.h>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "common/candidate_policy.h"
#include "common/clipboard_store.h"
#include "common/symbol_repo.h"

using namespace hkrime::win;

int main() {
  ::SetConsoleOutputCP(CP_UTF8);

  // Comment policy modes.
  assert(policy::CommentAllowed("off", 30.0f, 25.0f, 200.0f) == false);
  assert(policy::CommentAllowed("show", 190.0f, 35.0f, 200.0f) == true);
  assert(policy::CommentAllowed("auto", 120.0f, 40.0f, 200.0f) == true);
  assert(policy::CommentAllowed("auto", 175.0f, 40.0f, 200.0f) == false);
  assert(policy::HidePageCommentsInAuto("auto", 300.0f, 280.0f) == true);
  assert(policy::HidePageCommentsInAuto("show", 300.0f, 280.0f) == false);

  // Pagination & cross-page highlight clamping.
  {
    auto s = policy::SlicePage(12, 5, 2, 4, false);
    assert(s.page_no == 2 && s.start_index == 10 && s.end_exclusive == 12);
    assert(s.highlighted_slot == 1 && s.is_last_page);
    auto m = policy::MoveHighlight(12, 5, 0, 4, +1);
    assert(m.first == 1 && m.second == 0);
    auto m2 = policy::MoveHighlight(12, 5, 1, 0, -1);
    assert(m2.first == 0 && m2.second == 4);
    auto m3 = policy::MoveHighlight(12, 5, 0, 0, -1);
    assert(m3.first == 0 && m3.second == 0);
    assert(policy::NextPage(12, 5, 0) == 1);
    assert(policy::PrevPage(0) == 0);
  }

  // SymbolRepository parser: tags, badges, split directive, comments.
  {
    const std::wstring content =
        L"# comment line\r\n"
        L"# badge: 英\r\n"
        L", . ? !\r\n"
        L"\r\n"
        L"😀 😂\r\n";
    auto cat = ParseSymbolTxt("03_英文.txt", content);
    assert(cat.title == L"英文");
    assert(cat.items.size() == 6);
    assert(cat.items[0].text == L",");
    assert(cat.items[0].badge == L"英");

    const std::wstring split_content =
        L"# split: line\r\n"
        L"a\tA\r\n"
        L"long phrase\r\n";
    auto cat2 = ParseSymbolTxt("01_常用.txt", split_content);
    assert(cat2.items.size() == 2);
    assert(cat2.items[0].badge == L"A");
    assert(cat2.items[1].text == L"long phrase");
  }

  // ClipboardStore semantics & persistence.
  {
    wchar_t tmp[MAX_PATH] = {};
    ::GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"hkrime_policy_test_clipboard.tsv";
    ::DeleteFileW(path.c_str());
    std::string utf8_path;
    {
      int n = ::WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
      utf8_path.resize(static_cast<size_t>(n));
      ::WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8_path.data(), n, nullptr, nullptr);
      if (!utf8_path.empty() && utf8_path.back() == '\0') utf8_path.pop_back();
    }
    auto store = std::make_unique<ClipboardStore>(utf8_path);
    store->Load();
    assert(store->Entries().empty());
    assert(store->Record(L"one", 100));
    assert(store->Record(L"two", 200));
    assert(store->Record(L"one", 300));  // dedupe moves one to top
    auto entries = store->Entries();
    assert(entries.size() == 2 && entries[0].text == L"one" && entries[1].text == L"two");
    const int64_t id_one = entries[0].id;
    assert(store->TogglePin(id_one));
    assert(store->Record(L"three", 400));
    entries = store->Entries();
    assert(entries.size() == 3 && entries[0].pinned && entries[0].text == L"one");
    for (int i = 0; i < 70; ++i) {
      assert(store->Record(L"item-" + std::to_wstring(i), 1000 + i));
    }
    entries = store->Entries();
    size_t unpinned = 0;
    for (const auto& e : entries) {
      if (!e.pinned) ++unpinned;
    }
    assert(unpinned == ClipboardStore::kMaxUnpinned);
    // New store instance loads persisted pinned item and history.
    auto store2 = std::make_unique<ClipboardStore>(utf8_path);
    store2->Load();
    auto loaded = store2->Entries();
    assert(!loaded.empty() && loaded[0].pinned && loaded[0].text == L"one");
    assert(store2->Delete(id_one));
    ::DeleteFileW(path.c_str());
  }
  return 0;
}
