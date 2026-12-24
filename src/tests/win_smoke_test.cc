#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include "hkrime/core_c_api.h"

namespace {

void LogCb(int level, const char* tag, const char* msg) {
  static const char* kLvl[] = {"D", "I", "W", "E"};
  const char* l = (level >= 0 && level < 4) ? kLvl[level] : "?";
  std::fprintf(stderr, "[%s/%s] %s\n", l, tag ? tag : "", msg ? msg : "");
}

std::string ResolveUserDir() {
  char buf[MAX_PATH] = {};
  DWORD n = ::GetEnvironmentVariableA("APPDATA", buf, MAX_PATH);
  std::filesystem::path base = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf)
                                                        : std::filesystem::current_path();
  return (base / "hkrime").string();
}

}  // namespace

int main() {
  ::SetConsoleOutputCP(CP_UTF8);
  hk_set_log_level(0);
  hk_set_log_callback(LogCb);

  const std::string dir = ResolveUserDir();
  std::printf("UserDir: %s\n", dir.c_str());

  HkEngine* eng = hk_engine_create(dir.c_str(), dir.c_str());
  if (!eng) {
    std::fprintf(stderr, "FAIL: hk_engine_create returned null\n");
    return 1;
  }
  const bool deployed = hk_engine_deploy(eng, false);
  std::printf("Deploy: %s (schemas=%u)\n", deployed ? "OK" : "FAIL",
              hk_engine_schema_count(eng));
  for (uint32_t i = 0; i < hk_engine_schema_count(eng); ++i) {
    std::printf("  schema[%u]: id=%s name=%s\n", i,
                hk_engine_schema_id(eng, i), hk_engine_schema_name(eng, i));
  }

  HkSession* sess = hk_session_create(eng, "hakka");
  if (!sess) {
    std::fprintf(stderr, "FAIL: hk_session_create(hakka) returned null\n");
    hk_engine_destroy(eng);
    return 2;
  }

  const char* input = "ngaidenhar";
  for (const char* p = input; *p; ++p) {
    hk_session_key_event(sess, static_cast<uint32_t>(*p), 0);
  }
  const HkSnapshot* snap = hk_session_snapshot(sess, 5);
  if (!snap) {
    std::fprintf(stderr, "FAIL: snapshot null\n");
    return 3;
  }
  std::printf("Preedit: [%s] cands=%u\n", snap->preedit ? snap->preedit : "",
              snap->num_candidates);
  for (uint32_t i = 0; i < snap->num_candidates; ++i) {
    std::printf("  #%u: %s (cmt=%s)\n", i + 1,
                snap->candidates[i].display_text ? snap->candidates[i].display_text : "",
                snap->candidates[i].comment ? snap->candidates[i].comment : "");
  }

  hk_session_select_candidate(sess, 0);
  snap = hk_session_snapshot(sess, 5);
  std::printf("Commit: [%s]\n", (snap && snap->commit_text) ? snap->commit_text : "");

  hk_session_destroy(sess);
  hk_engine_flush(eng);
  hk_engine_destroy(eng);
  return 0;
}
