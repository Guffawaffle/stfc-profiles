#pragma once

#include <Windows.h>
#include <array>
#include <nlohmann/json.hpp>

namespace stfc::profiles::detail {
// Collect facts without allocating or throwing across the EnumWindows callback.
// The sample limit never limits the number of eligible windows that receive WM_CLOSE.
struct CloseRequest {
  struct Window {
    bool visible, owned, posted;
    DWORD error;
  };
  DWORD pid;
  unsigned matched = 0, visible = 0, owned = 0, eligible = 0, posted = 0;
  DWORD first_post_error = 0, enum_error = 0;
  bool enum_ok = false;
  std::array<Window, 16> windows{};

  void Observe(bool shown, bool has_owner, auto post) noexcept {
    Window w{shown, has_owner, false, 0};
    visible += shown;
    owned += has_owner;
    if (shown && !has_owner) {
      ++eligible;
      w.posted = post() != FALSE;
      if (w.posted)
        ++posted;
      else {
        w.error = GetLastError();
        if (eligible - posted == 1)
          first_post_error = w.error;
      }
    }
    if (matched < windows.size())
      windows[matched] = w;
    ++matched;
  }

  nlohmann::json Details() const {
    using Json = nlohmann::json;
    Json record{{"enumOk", enum_ok}, {"matched", matched}, {"visible", visible},
                {"owned", owned}, {"eligible", eligible}, {"posted", posted}, {"windows", Json::array()}};
    if (!enum_ok)
      record["enumError"] = enum_error;
    if (posted < eligible)
      record["firstPostError"] = first_post_error;
    for (std::size_t i = 0; i < matched && i < windows.size(); ++i) {
      const auto& w = windows[i];
      Json item{{"visible", w.visible}, {"owned", w.owned}, {"posted", w.posted}};
      if (w.visible && !w.owned && !w.posted)
        item["error"] = w.error;
      record["windows"].push_back(std::move(item));
    }
    return record;
  }
};
} // namespace stfc::profiles::detail
