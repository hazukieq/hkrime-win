#include "server/footer_plugin.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <thread>

namespace hkrime::win {
namespace {

std::string EscapeJson(const char* s) {
  if (!s) return "";
  std::string out;
  out.reserve(std::strlen(s) + 8);
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
    switch (*p) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (*p < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", *p);
          out += buf;
        } else {
          out.push_back(static_cast<char>(*p));
        }
    }
  }
  return out;
}

bool ExtractJsonStringAt(const std::string& json, size_t start_quote, std::string* out,
                         size_t* end_pos) {
  if (start_quote >= json.size() || json[start_quote] != '"') return false;
  std::string res;
  size_t i = start_quote + 1;
  while (i < json.size()) {
    char c = json[i++];
    if (c == '"') {
      if (out) *out = std::move(res);
      if (end_pos) *end_pos = i;
      return true;
    }
    if (c == '\\' && i < json.size()) {
      char esc = json[i++];
      switch (esc) {
        case '"': res.push_back('"'); break;
        case '\\': res.push_back('\\'); break;
        case '/': res.push_back('/'); break;
        case 'b': res.push_back('\b'); break;
        case 'f': res.push_back('\f'); break;
        case 'n': res.push_back('\n'); break;
        case 'r': res.push_back('\r'); break;
        case 't': res.push_back('\t'); break;
        default: res.push_back(esc); break;
      }
    } else {
      res.push_back(c);
    }
  }
  return false;
}

bool ExtractJsonStringField(const std::string& json, const char* key, std::string* out) {
  const std::string needle = std::string("\"") + key + "\"";
  size_t pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ':')) ++pos;
  if (pos >= json.size() || json[pos] != '"') return false;
  return ExtractJsonStringAt(json, pos, out, nullptr);
}

void ExtractJsonStringArrayField(const std::string& json, const char* key,
                                 std::vector<std::string>* out) {
  out->clear();
  const std::string needle = std::string("\"") + key + "\"";
  size_t pos = json.find(needle);
  if (pos == std::string::npos) return;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ':')) ++pos;
  if (pos >= json.size() || json[pos] != '[') return;
  ++pos;
  while (pos < json.size() && out->size() < kFooterPluginMaxSuggestions) {
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ',' || json[pos] == '\r' ||
            json[pos] == '\n')) {
      ++pos;
    }
    if (pos >= json.size() || json[pos] == ']') break;
    if (json[pos] == '"') {
      std::string item;
      size_t next_pos = pos;
      if (!ExtractJsonStringAt(json, pos, &item, &next_pos)) break;
      if (!item.empty()) out->push_back(std::move(item));
      pos = next_pos;
    } else {
      break;
    }
  }
}

std::wstring ResolvePipePath(const std::string& endpoint) {
  std::string path = endpoint.empty() ? "hkrime-footer-plugin" : endpoint;
  if (path.rfind("\\\\.\\pipe\\", 0) != 0) {
    path = "\\\\.\\pipe\\" + path;
  }
  int n = ::MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0);
  if (n <= 0) return L"\\\\.\\pipe\\hkrime-footer-plugin";
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), w.data(), n);
  return w;
}

}  // namespace

bool QueryFooterPluginAsync(const std::string& endpoint,
                            int timeout_ms,
                            uint64_t generation,
                            const HkCandidateContext& ctx,
                            std::function<void(FooterPluginResult)> on_done) {
  if (!on_done) return false;
  const int clamped_timeout = std::clamp(timeout_ms, 200, 10000);
  const std::wstring pipe_path = ResolvePipePath(endpoint);

  std::ostringstream req;
  req << "{\"jsonrpc\":\"2.0\",\"id\":" << generation
      << ",\"method\":\"footer.query\",\"params\":{"
      << "\"schema_id\":\"" << EscapeJson(ctx.schema_id) << "\","
      << "\"raw_input\":\"" << EscapeJson(ctx.raw_input) << "\","
      << "\"preedit\":\"" << EscapeJson(ctx.preedit) << "\","
      << "\"preceding_text\":\"" << EscapeJson(ctx.preceding_text) << "\","
      << "\"candidate_index\":" << ctx.candidate_index << ","
      << "\"raw_text\":\"" << EscapeJson(ctx.raw_text) << "\","
      << "\"display_text\":\"" << EscapeJson(ctx.display_text) << "\","
      << "\"reading\":\"" << EscapeJson(ctx.reading) << "\""
      << "}}\n";
  std::string payload = req.str();

  std::thread([pipe_path, clamped_timeout, generation, payload = std::move(payload),
               on_done = std::move(on_done)]() {
    FooterPluginResult res;
    res.generation = generation;

    if (!::WaitNamedPipeW(pipe_path.c_str(), static_cast<DWORD>(clamped_timeout))) {
      on_done(std::move(res));
      return;
    }
    HANDLE h = ::CreateFileW(pipe_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      on_done(std::move(res));
      return;
    }

    HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) {
      ::CloseHandle(h);
      on_done(std::move(res));
      return;
    }

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(clamped_timeout);
    auto remaining_ms = [&]() -> DWORD {
      auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                      deadline - std::chrono::steady_clock::now())
                      .count();
      return left > 0 ? static_cast<DWORD>(left) : 0u;
    };

    // Write request
    bool io_ok = true;
    size_t sent_total = 0;
    while (sent_total < payload.size()) {
      OVERLAPPED ov{};
      ov.hEvent = ev;
      ::ResetEvent(ev);
      DWORD written = 0;
      BOOL ok = ::WriteFile(h, payload.data() + sent_total,
                            static_cast<DWORD>(payload.size() - sent_total), &written, &ov);
      if (!ok) {
        if (::GetLastError() != ERROR_IO_PENDING) {
          io_ok = false;
          break;
        }
        const DWORD wait_rc = ::WaitForSingleObject(ev, remaining_ms());
        if (wait_rc != WAIT_OBJECT_0 || !::GetOverlappedResult(h, &ov, &written, FALSE)) {
          ::CancelIo(h);
          io_ok = false;
          break;
        }
      }
      if (written == 0) {
        io_ok = false;
        break;
      }
      sent_total += written;
    }

    // Read single NDJSON line response
    std::string line;
    if (io_ok) {
      char buf[1024];
      while (line.size() < 16384) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ::ResetEvent(ev);
        DWORD got = 0;
        BOOL ok = ::ReadFile(h, buf, sizeof(buf), &got, &ov);
        if (!ok) {
          DWORD err = ::GetLastError();
          if (err == ERROR_IO_PENDING) {
            const DWORD wait_rc = ::WaitForSingleObject(ev, remaining_ms());
            if (wait_rc != WAIT_OBJECT_0 || !::GetOverlappedResult(h, &ov, &got, FALSE)) {
              ::CancelIo(h);
              break;
            }
          } else {
            break;
          }
        }
        if (got == 0) break;
        line.append(buf, got);
        if (line.find('\n') != std::string::npos) break;
      }
    }

    ::CloseHandle(ev);
    ::CloseHandle(h);

    if (!line.empty()) {
      const size_t nl = line.find('\n');
      if (nl != std::string::npos) line.resize(nl);
      ExtractJsonStringField(line, "text", &res.text);
      ExtractJsonStringField(line, "badge", &res.badge);
      ExtractJsonStringField(line, "commit_text", &res.commit_text);
      ExtractJsonStringArrayField(line, "suggestions", &res.suggestions);
      res.ok = (!res.text.empty() || !res.suggestions.empty() || !res.commit_text.empty());
    }
    on_done(std::move(res));
  }).detach();
  return true;
}

}  // namespace hkrime::win
