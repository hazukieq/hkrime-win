#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace hkrime::win::policy {

struct PageSlice {
  uint32_t page_no = 0;
  uint32_t start_index = 0;
  uint32_t end_exclusive = 0;
  uint32_t highlighted_slot = 0;
  bool is_last_page = true;
};

bool IsAutoCommentMode(const std::string& mode);
bool CommentAllowed(const std::string& mode, float text_width,
                    float comment_width_with_gap, float max_unscrolled_width);
bool HidePageCommentsInAuto(const std::string& mode, float total_width_with_comments,
                           float max_inner_width);

PageSlice SlicePage(uint32_t total_count, uint32_t page_size, uint32_t page_no,
                    uint32_t highlighted_slot, bool has_more_engine);
std::pair<uint32_t, uint32_t> MoveHighlight(uint32_t total_count, uint32_t page_size,
                                            uint32_t page_no, uint32_t highlighted_slot,
                                            int delta);
uint32_t NextPage(uint32_t total_count, uint32_t page_size, uint32_t page_no);
uint32_t PrevPage(uint32_t page_no);

}  // namespace hkrime::win::policy
