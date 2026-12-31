#pragma once

#include <string>
#include <vector>

namespace hkrime::win {

enum class SchemaKind {
  kUnknown = 0,
  kPhonetic,
  kDoublePinyin,
  kTable,
};

struct SchemaMeta {
  std::string id;
  std::wstring name;
  std::wstring version;
  std::wstring author;
  std::wstring description;
  SchemaKind kind = SchemaKind::kUnknown;
  std::wstring kind_label;  // 音码 / 双拼 / 码表
  std::wstring layouts;     // display text
  std::wstring dictionary;  // lexicon sources / dictionary
  std::wstring script;
  std::wstring support_note;

  bool has_table = false;
  bool has_gloss = false;
  bool has_transliteration = false;
  bool has_grammar_model = false;
  int table_max_code_length = 0;
  bool table_auto_select = false;
  bool table_completion = true;
  bool table_auto_space = false;
  std::vector<std::wstring> table_guide_tokens;

  bool has_double_pinyin = false;
  std::vector<std::wstring> double_pinyin_initials;

  bool has_phonology = false;
  bool has_tones = false;
  std::vector<std::wstring> phonology_multigraph_initials;
  std::vector<std::wstring> phonology_codas;
  std::vector<std::wstring> phonology_suffix_only;
};

// Parses a hkrime-core native TOML schema file using bundled toml.hpp.
SchemaMeta LoadSchemaMeta(const std::string& schema_path);

}  // namespace hkrime::win
