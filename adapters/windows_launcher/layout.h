#pragma once

#include "theme.h"
#include <array>

namespace stfc::profiles::windows_ui {
// Both views reserve one copyable game-folder line below their action row.
inline Box InstallationFooter(int width, int height) { return {24, height - 24, width - 48, 16}; }
// A layout is chosen once for the available work area. Content never selects
// a layout; only initial creation or an explicit monitor/DPI transition does.
struct PickerLayout {
  int width, height, footer;
  bool compact, dense;
  Box profile_label, combo, name_label, name, create, rename, status_label, status, progress, refresh, primary,
      installation, name_field, active, archived, folder, archive, repair, archive_hint, erase, restore;
  std::array<Box, 2> cards;
  void PlaceManagement(int primary_y, int primary_height) {
    const int gap = dense ? 6 : 10;
    archived = {width - 124, compact ? 12 : 30, 100, 34};
    active = {archived.x - 94, archived.y, 88, 34};
    const int folder_width = dense ? 112 : 172;
    combo.width -= folder_width + gap;
    folder = {combo.x + combo.width + gap, combo.y, folder_width, 36};
    const int erase_width = dense ? 106 : 172;
    erase = {folder.x + folder.width - erase_width, dense ? rename.y : name_label.y + 5,
             erase_width, rename.height};
    archive_hint = {combo.x, dense ? erase.y + 4 : name_label.y, erase.x - gap - combo.x,
                    dense ? erase.height - 4 : rename.y + rename.height - name_label.y};
    repair = {refresh.x + refresh.width + gap, refresh.y, dense ? 86 : 178, refresh.height};
    archive = {repair.x + repair.width + gap, refresh.y, dense ? 96 : 138, refresh.height};
    const int left = archive.x + archive.width + gap;
    primary = {left, primary_y, width - 24 - left, primary_height};
    restore = {archive.x, primary_y, width - 24 - archive.x, primary_height};
  }
  explicit PickerLayout(ClientSize available, bool embedded_page = false)
      : width(std::min(620, available.width)), height(std::min(566, available.height)),
        compact(width < 620 || height < 566), dense(false) {
    if (embedded_page) {
      if (available.width < 440 || available.height < 252)
        throw std::runtime_error("The launcher needs a larger display work area at this scale.");
    } else RequireUsableClient(available);
    if (!compact) {
      footer = 476;
      profile_label = {44, 138, 532, 18};
      combo = {44, 164, 532, 250};
      name_label = {44, 222, 280, 18};
      name = {56, 256, 256, 22};
      create = {336, 246, 112, 42};
      rename = {460, 246, 116, 42};
      status_label = {44, 348, 532, 16};
      status = {44, 370, 532, 56};
      progress = {24, 456, 572, 4};
      refresh = {24, 494, 92, 40};
      PlaceManagement(490, 48);
      installation = InstallationFooter(width, height);
      name_field = {44, 246, 280, 42};
      cards = {Box{24, 120, 572, 196}, Box{24, 332, 572, 112}};
      return;
    }
    height = std::min(height, 480);
    dense = height < 420 || width < 560;
    const int top = 64, form_height = dense ? 96 : 156;
    const int row = dense ? 132 : 170, button = dense ? 80 : 96, gap = 12;
    const int input_width = width - 80 - 2 * button - 2 * gap;
    footer = height - (dense ? 72 : 80);
    profile_label = {40, top + 8, width - 80, 12};
    combo = {40, top + (dense ? 24 : 36), width - 80, 250};
    name_label = {40, dense ? row + 6 : 150, dense ? 36 : input_width, 14};
    name_field = {dense ? 84 : 40, row, input_width - (dense ? 44 : 0), dense ? 26 : 36};
    name = {name_field.x + 12, row + (dense ? 3 : 8), name_field.width - 24, dense ? 20 : 22};
    create = {40 + input_width + gap, row, button, dense ? 26 : 36};
    rename = {width - 40 - button, row, button, dense ? 26 : 36};
    if (height < 288) {
      // The optional navigation strip shares the old 288-high minimum frame.
      // A fixed, shorter status row keeps every profile control in its viewport.
      footer = height - 58;
      status_label = {40, 168, 68, 12};
      status = {116, 164, width - 156, footer - 170};
      cards = {Box{24, top, width - 48, form_height}, Box{24, 162, width - 48, footer - 168}};
      progress = {24, footer - 6, width - 48, 3};
      refresh = {24, footer + 4, 82, 26};
      PlaceManagement(footer + 2, 28);
      installation = InstallationFooter(width, height);
      return;
    }
    const int status_top = top + form_height + 12, status_bottom = footer - (dense ? 16 : 22);
    cards = {Box{24, top, width - 48, form_height}, Box{24, status_top, width - 48, status_bottom - status_top}};
    if (dense) {
      status_label = {40, status_top + 8, 68, 12};
      status = {116, status_top + 6, width - 156, 20};
    } else {
      status_label = {40, status_top + 12, width - 80, 14};
      status = {40, status_top + 32, width - 80, status_bottom - status_top - 44};
    }
    progress = {24, footer - (dense ? 8 : 12), width - 48, 3};
    refresh = {24, footer + 8, dense ? 82 : 92, dense ? 32 : 36};
    PlaceManagement(footer + 6, dense ? 36 : 40);
    installation = InstallationFooter(width, height);
  }
};

struct MaintenanceLayout {
  int width, height, footer;
  bool compact, dense;
  Box installation, summary, table, status_label, status, progress, reopen, refresh, cancel, primary;
  std::array<Box, 2> cards;
  std::array<int, 5> columns;
  explicit MaintenanceLayout(ClientSize available)
      : width(std::min(900, available.width)), height(std::min(636, available.height)),
        compact(width < 900 || height < 636), dense(compact && (height < 420 || width < 680)) {
    RequireUsableClient(available);
    if (!compact) {
      footer = 546;
      installation = InstallationFooter(width, height);
      summary = {44, 134, 812, 22};
      table = {40, 168, 820, 200};
      status_label = {44, 412, 812, 18};
      status = {44, 436, 812, 36};
      progress = {24, 498, 852, 6};
      reopen = {24, 518, 500, 22};
      refresh = {24, 562, 112, 40};
      cancel = {498, 562, 116, 40};
      primary = {630, 558, 246, 48};
      cards = {Box{24, 120, 852, 264}, Box{24, 400, 852, 88}};
      columns = {248, 82, 80, 126, 252};
      return;
    }
    footer = height - (dense ? 72 : 96);
    const int checkbox = footer - (dense ? 22 : 28), rail = checkbox - (dense ? 8 : 12);
    const int status_top = rail - (dense ? 36 : 88), status_height = dense ? 28 : 76, table_top = 64;
    installation = InstallationFooter(width, height);
    cards = {Box{24, table_top, width - 48, status_top - 12 - table_top},
             Box{24, status_top, width - 48, status_height}};
    summary = {40, table_top + 8, width - 80, dense ? 16 : 22};
    table = {40, table_top + (dense ? 32 : 44), width - 80, cards[0].height - (dense ? 40 : 56)};
    if (dense) {
      status_label = {40, status_top + 8, 68, 12};
      status = {116, status_top + 4, width - 156, 20};
    } else {
      status_label = {40, status_top + 10, width - 80, 14};
      status = {40, status_top + 28, width - 80, 36};
    }
    progress = {24, rail, width - 48, dense ? 3 : 4};
    reopen = {24, checkbox, width - 48, dense ? 18 : 22};
    const int primary_width = dense ? 200 : 246, cancel_width = dense ? 80 : 116;
    primary = {width - 24 - primary_width, footer + (dense ? 6 : 12), primary_width, dense ? 36 : 48};
    cancel = {primary.x - 12 - cancel_width, footer + (dense ? 8 : 16), cancel_width, dense ? 32 : 40};
    refresh = {24, footer + (dense ? 8 : 16), dense ? 80 : 112, dense ? 32 : 40};
    const int available_columns = width - 104;
    columns[0] = std::clamp(available_columns * 32 / 100, 110, 248);
    columns[1] = dense ? 54 : 72;
    columns[2] = dense ? 56 : 72;
    columns[3] = dense ? 84 : 112;
    columns[4] = available_columns - columns[0] - columns[1] - columns[2] - columns[3];
  }
};

// Shared installation controls fit the same permanent viewport in a launcher
// tab or a standalone repair window. Data and operation state never select it.
struct MaintenancePanelLayout {
  int width, height, footer;
  bool compact, dense;
  Box installed, choices, prereleases, notes, hint, status, progress, refresh, details, restore, close, install,
      installation;
  Box picker_card, reader_card, back, reader_title, reader;
  explicit MaintenancePanelLayout(ClientSize available)
      : width(available.width), height(available.height), footer(height - (height < 340 ? 56 : 74)),
        compact(width < 660 || height < 500), dense(height < 380 || width < 560) {
    if (width < 440 || height < 252)
      throw std::runtime_error("The maintenance panel needs a larger display work area at this scale.");
    const int start = dense ? 60 : compact ? 72 : 116;
    const int field = dense ? 26 : 36, gap = dense ? 8 : 12;
    const int rail = footer - (dense ? 6 : 10);
    const int picker_y = start + (dense ? 20 : 28);
    const int links_y = picker_y + field + (dense ? 4 : 12);
    const int links_height = dense ? 24 : 34;
    installed = {24, start, width - 48 - (dense ? 182 : 0), dense ? 16 : 20};
    refresh = {width - 24 - (dense ? 84 : 104), picker_y, dense ? 84 : 104, field};
    choices = {24, picker_y, refresh.x - gap - 24, 250};
    // On small displays move the filter up beside the installed version,
    // leaving space for both reading actions above the status.
    prereleases = dense ? Box{width - 198, start, 174, 18} : Box{24, links_y, 174, links_height};
    notes = {width - 168, links_y, 144, links_height};
    const int status_top = links_y + links_height + (dense ? 6 : 18);
    hint = {24, status_top + (dense ? 2 : 12), width - 48,
            dense ? (height < 288 ? 15 : 30) : (height < 440 ? 22 : 42)};
    const int message_y = hint.y + hint.height + (dense ? 1 : 6);
    status = {24, message_y, width - 48, rail - message_y - (dense ? 2 : 8)};
    progress = {24, rail, width - 48, dense ? 3 : 4};
    const int row = footer + (dense ? 4 : 8), button_height = dense ? 26 : 40;
    details = dense ? Box{24, links_y, 160, links_height} : Box{24, row, 150, button_height};
    restore = {dense ? 24 : details.x + details.width + gap, row, dense ? 116 : 128, button_height};
    close = {restore.x + restore.width + gap, row, dense ? 70 : 76, button_height};
    const int action_x = close.x + close.width + gap;
    install = {action_x, row, width - 24 - action_x, button_height};
    installation = InstallationFooter(width, height);
    picker_card = {16, start - 6, width - 32, links_y + links_height - start + (dense ? 8 : 14)};

    // Both readers replace the page in place, keeping the copyable game path.
    reader_card = {16, 56, width - 32, height - 96};
    back = {24, 64, 128, dense ? 26 : 34};
    reader_title = {back.x + back.width + gap, back.y, width - 24 - back.x - back.width - gap, back.height};
    const int text_y = back.y + back.height + gap;
    reader = {24, text_y, width - 48, reader_card.y + reader_card.height - text_y - 8};
  }
};
} // namespace stfc::profiles::windows_ui
