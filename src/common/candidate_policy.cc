#include "common/candidate_policy.h"

#include <algorithm>
#include <string>

namespace hkrime::win::policy {

bool IsAutoCommentMode(const std::string& mode) {
  return mode != "off" && mode != "show";
}

bool CommentAllowed(const std::string& mode, float text_width,
                    float comment_width_with_gap, float max_unscrolled_width) {
  if (mode == "off") return false;
  if (mode == "show") return true;
  return text_width + comment_width_with_gap <= max_unscrolled_width + 0.5f;
}

bool HidePageCommentsInAuto(const std::string& mode, float total_width_with_comments,
                           float max_inner_width) {
  return IsAutoCommentMode(mode) && total_width_with_comments > max_inner_width + 0.5f;
}

PageSlice SlicePage(uint32_t total_count, uint32_t page_size, uint32_t page_no,
                    uint32_t highlighted_slot, bool has_more_engine) {
  PageSlice out;
  const uint32_t safe_size = std::max<uint32_t>(1, page_size);
  if (total_count == 0) {
    out.page_no = 0;
    out.start_index = 0;
    out.end_exclusive = 0;
    out.highlighted_slot = 0;
    out.is_last_page = !has_more_engine;
    return out;
  }
  const uint32_t max_page = (total_count - 1) / safe_size;
  out.page_no = std::min(page_no, max_page);
  out.start_index = out.page_no * safe_size;
  out.end_exclusive = std::min(total_count, out.start_index + safe_size);
  const uint32_t count_on_page = std::max<uint32_t>(1, out.end_exclusive - out.start_index);
  out.highlighted_slot = std::min(highlighted_slot, count_on_page - 1);
  out.is_last_page = out.end_exclusive >= total_count && !has_more_engine;
  return out;
}

std::pair<uint32_t, uint32_t> MoveHighlight(uint32_t total_count, uint32_t page_size,
                                            uint32_t page_no, uint32_t highlighted_slot,
                                            int delta) {
  const uint32_t safe_size = std::max<uint32_t>(1, page_size);
  if (total_count == 0) return {0, 0};
  const int64_t max_index = static_cast<int64_t>(total_count) - 1;
  int64_t current = static_cast<int64_t>(page_no) * safe_size + highlighted_slot;
  current = std::clamp<int64_t>(current, 0, max_index);
  int64_t target = current + delta;
  target = std::clamp<int64_t>(target, 0, max_index);
  return {static_cast<uint32_t>(target / safe_size),
          static_cast<uint32_t>(target % safe_size)};
}

uint32_t NextPage(uint32_t total_count, uint32_t page_size, uint32_t page_no) {
  const uint32_t safe_size = std::max<uint32_t>(1, page_size);
  if (total_count == 0) return 0;
  const uint32_t max_page = (total_count - 1) / safe_size;
  return std::min(page_no + 1, max_page);
}

uint32_t PrevPage(uint32_t page_no) { return page_no > 0 ? page_no - 1 : 0; }

}  // namespace hkrime::win::policy
