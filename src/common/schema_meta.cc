#include "common/schema_meta.h"

#include <windows.h>

#include <filesystem>
#include <sstream>

#define TOML_EXCEPTIONS 0
#include "toml.hpp"

namespace hkrime::win {
namespace {

std::wstring Widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                      nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

}  // namespace

SchemaMeta LoadSchemaMeta(const std::string& schema_path) {
  SchemaMeta meta;
  std::error_code ec;
  if (!std::filesystem::exists(schema_path, ec)) return meta;
  auto res = toml::parse_file(schema_path);
  if (!res) return meta;
  const toml::table& doc = res.table();

  const toml::table* schema = doc["schema"].as_table();
  if (!schema) return meta;
  if (auto v = (*schema)["id"].value<std::string>()) meta.id = *v;
  if (auto v = (*schema)["name"].value<std::string>()) meta.name = Widen(*v);
  if (auto v = (*schema)["version"].value<std::string>()) meta.version = Widen(*v);
  if (auto v = (*schema)["description"].value<std::string>()) meta.description = Widen(*v);
  if (auto v = (*schema)["script"].value<std::string>()) meta.script = Widen(*v);
  if (auto* author = (*schema)["author"].as_array()) {
    std::wstring out;
    for (const auto& item : *author) {
      if (auto s = item.value<std::string>()) {
        if (!out.empty()) out += L"、";
        out += Widen(*s);
      }
    }
    meta.author = out;
  } else if (auto v = (*schema)["author"].value<std::string>()) {
    meta.author = Widen(*v);
  }
  if (auto* layouts = (*schema)["layouts"].as_array()) {
    std::wstring out;
    for (const auto& item : *layouts) {
      if (auto s = item.value<std::string>()) {
        if (!out.empty()) out += L" / ";
        out += Widen(*s);
      }
    }
    meta.layouts = out;
  }

  std::string paradigm;
  if (auto v = (*schema)["paradigm"].value<std::string>()) paradigm = *v;
  if (paradigm == "table") { meta.kind = SchemaKind::kTable; meta.kind_label = L"码表"; }
  else if (paradigm == "double_pinyin") { meta.kind = SchemaKind::kDoublePinyin; meta.kind_label = L"双拼"; }
  else if (paradigm == "phonology") { meta.kind = SchemaKind::kPhonetic; meta.kind_label = L"音码"; }
  if (meta.kind == SchemaKind::kUnknown) {
    if (doc["table"].as_table()) { meta.kind = SchemaKind::kTable; meta.kind_label = L"码表"; }
    else if (doc["double_pinyin"].as_table()) { meta.kind = SchemaKind::kDoublePinyin; meta.kind_label = L"双拼"; }
    else if (doc["phonology"].as_table()) { meta.kind = SchemaKind::kPhonetic; meta.kind_label = L"音码"; }
  }

  if (const toml::table* lex = doc["lexicon"].as_table()) {
    if (auto v = (*lex)["dictionary"].value<std::string>()) meta.dictionary = Widen(*v);
    if (auto* sources = (*lex)["sources"].as_array()) {
      std::wstring out;
      for (const auto& item : *sources) {
        if (const toml::table* st = item.as_table()) {
          if (auto f = (*st)["file"].value<std::string>()) {
            if (!out.empty()) out += L", ";
            out += Widen(*f);
          }
        } else if (auto s = item.value<std::string>()) {
          if (!out.empty()) out += L", ";
          out += Widen(*s);
        }
      }
      if (!out.empty()) meta.dictionary = out;
    }
  }

  if (const toml::table* lx = doc["lexicon"].as_table()) {
    if (auto v = (*lx)["gloss_file"].value<std::string>(); v && !v->empty()) {
      meta.has_gloss = true;
    }
    if (auto* gms = (*lx)["grammar_models"].as_array(); gms && !gms->empty()) {
      meta.has_grammar_model = true;
    }
    if (auto v = (*lx)["neural_model"].value<std::string>(); v && !v->empty()) {
      meta.has_grammar_model = true;
    }
    if (auto v = (*lx)["pos_connection"].value<std::string>(); v && !v->empty()) {
      meta.has_grammar_model = true;
    }
  }
  if (doc["transliteration"].as_table() != nullptr) {
    meta.has_transliteration = true;
  }

  if (const toml::table* table = doc["table"].as_table()) {
    meta.has_table = true;
    if (auto v = (*table)["auto_select"].value<bool>()) meta.table_auto_select = *v;
    if (auto v = (*table)["completion"].value<bool>()) meta.table_completion = *v;
    else if (auto v = (*table)["enable_completion"].value<bool>()) meta.table_completion = *v;
    if (auto v = (*table)["auto_space"].value<bool>()) meta.table_auto_space = *v;
    if (auto v = (*table)["max_code_length"].value<int64_t>()) meta.table_max_code_length = static_cast<int>(*v);
    if (const toml::table* dm = (*table)["display_map"].as_table()) {
      for (const auto& [k, v] : *dm) {
        if (auto sv = v.value<std::string>()) {
          std::wstring pair = Widen(std::string(k.str())) + L" → " + Widen(*sv);
          meta.table_guide_tokens.push_back(std::move(pair));
        }
      }
    } else if (auto v = (*table)["alphabet"].value<std::string>()) {
      meta.table_guide_tokens.push_back(Widen(*v));
    }
  }

  if (const toml::table* dp = doc["double_pinyin"].as_table()) {
    meta.has_double_pinyin = true;
    if (const toml::table* initials = (*dp)["initials"].as_table()) {
      for (const auto& [k, v] : *initials) {
        if (auto sv = v.value<std::string>()) {
          meta.double_pinyin_initials.push_back(Widen(std::string(k.str())) + L" → " + Widen(*sv));
        }
      }
    }
  }

  auto read_phono = [&](const toml::table* ph) {
    if (!ph) return;
    meta.has_phonology = true;
    if (auto* tarr = (*ph)["tones"].as_array(); tarr && !tarr->empty()) {
      meta.has_tones = true;
    }
    auto read_arr = [&](const char* key, std::vector<std::wstring>& out) {
      if (auto* arr = (*ph)[key].as_array()) {
        for (const auto& item : *arr) {
          if (auto s = item.value<std::string>()) out.push_back(Widen(*s));
        }
      }
    };
    read_arr("multigraph_initials", meta.phonology_multigraph_initials);
    read_arr("codas", meta.phonology_codas);
    read_arr("suffix_only", meta.phonology_suffix_only);
  };

  if (const toml::table* ph = doc["phonology"].as_table()) {
    read_phono(ph);
  } else if (const toml::table* dp = doc["double_pinyin"].as_table()) {
    // Double pinyin inherits phonology (codas / multigraph_initials) from base_phonology.
    if (auto base_id = (*dp)["base_phonology"].value<std::string>(); base_id && !base_id->empty()) {
      const std::filesystem::path base_path =
          std::filesystem::path(schema_path).parent_path() / (*base_id + ".toml");
      if (std::filesystem::is_regular_file(base_path, ec)) {
        auto base_res = toml::parse_file(base_path.string());
        if (base_res) {
          read_phono(base_res.table()["phonology"].as_table());
        }
      }
    }
  }
  return meta;
}

}  // namespace hkrime::win
