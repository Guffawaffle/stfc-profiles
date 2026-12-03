#pragma once

#include "theme.h"
#include <array>

namespace stfc::profiles::windows_ui {
// A layout is chosen once for the available work area. Content never selects
// a layout; only initial creation or an explicit monitor/DPI transition does.
struct PickerLayout {
  int width, height, footer;
  bool compact, dense;
  Box profile_label, combo, name_label, name, create, rename, status_label, status,
      progress, refresh, primary, installation, name_field;
  std::array<Box, 2> cards;
  explicit PickerLayout(ClientSize available)
      : width(std::min(620, available.width)), height(std::min(566, available.height)),
        compact(width < 620 || height < 566), dense(false) {
    RequireUsableClient(available);
    if (!compact) {
      footer = 476;
      profile_label={44,138,532,18}; combo={44,164,532,250}; name_label={44,222,280,18};
      name={56,256,256,22}; create={336,246,112,42}; rename={460,246,116,42};
      status_label={44,348,532,16}; status={44,370,532,56}; progress={24,456,572,4};
      refresh={24,494,112,40}; primary={364,490,232,48}; installation={24,542,572,16};
      name_field={44,246,280,42}; cards={Box{24,120,572,196},Box{24,332,572,112}};
      return;
    }
    height = std::min(height, 480); dense = height < 420 || width < 560;
    const int top=dense?76:84, form_height=dense?108:156;
    const int row=dense?152:190, button=dense?80:96, gap=12;
    const int input_width=width-80-2*button-2*gap;
    footer=height-(dense?48:64);
    profile_label={40,top+8,width-80,12}; combo={40,top+(dense?24:36),width-80,250};
    name_label={40,dense?138:170,input_width,14}; name_field={40,row,input_width,dense?26:36};
    name={52,row+(dense?3:8),input_width-24,dense?20:22};
    create={40+input_width+gap,row,button,dense?26:36}; rename={width-40-button,row,button,dense?26:36};
    const int status_top=top+form_height+12, status_bottom=footer-(dense?16:22);
    cards={Box{24,top,width-48,form_height},Box{24,status_top,width-48,status_bottom-status_top}};
    if(dense){status_label={40,status_top+8,68,12};status={116,status_top+6,width-156,20};}
    else{status_label={40,status_top+12,width-80,14};status={40,status_top+32,width-80,status_bottom-status_top-44};}
    progress={24,footer-(dense?8:12),width-48,3};
    refresh={24,footer+8,dense?80:112,dense?32:36};
    primary={width-24-(dense?200:208),footer+6,dense?200:208,dense?36:40};
    installation={24,56,width-48,18};
  }
};

struct MaintenanceLayout {
  int width, height, footer;
  bool compact, dense;
  Box installation, summary, table, status_label, status, progress, reopen, refresh, cancel, primary;
  std::array<Box,2> cards;
  std::array<int,5> columns;
  explicit MaintenanceLayout(ClientSize available)
      : width(std::min(900,available.width)),height(std::min(636,available.height)),
        compact(width<900||height<636),dense(compact&&(height<420||width<680)) {
    RequireUsableClient(available);
    if(!compact){
      footer=552;installation={24,108,852,20};summary={44,158,812,22};table={40,192,820,176};
      status_label={44,412,812,18};status={44,436,812,36};progress={24,504,852,6};
      reopen={24,524,500,22};refresh={24,568,112,40};cancel={498,568,116,40};primary={630,564,246,48};
      cards={Box{24,144,852,240},Box{24,400,852,88}};columns={248,82,80,126,252};return;
    }
    footer=height-(dense?48:72);
    const int checkbox=footer-(dense?22:28), rail=checkbox-(dense?8:12);
    const int status_top=rail-(dense?36:88), status_height=dense?28:76, table_top=dense?76:84;
    installation={24,56,width-48,18};cards={Box{24,table_top,width-48,status_top-12-table_top},
                                         Box{24,status_top,width-48,status_height}};
    summary={40,table_top+8,width-80,dense?16:22};
    table={40,table_top+(dense?32:44),width-80,
           cards[0].height-(dense?40:56)};
    if(dense){status_label={40,status_top+8,68,12};status={116,status_top+4,width-156,20};}
    else{status_label={40,status_top+10,width-80,14};status={40,status_top+28,width-80,36};}
    progress={24,rail,width-48,dense?3:4};reopen={24,checkbox,width-48,dense?18:22};
    const int primary_width=dense?200:246, cancel_width=dense?80:116;
    primary={width-24-primary_width,footer+(dense?6:12),primary_width,dense?36:48};
    cancel={primary.x-12-cancel_width,footer+(dense?8:16),cancel_width,dense?32:40};
    refresh={24,footer+(dense?8:16),dense?80:112,dense?32:40};
    const int available_columns=width-104;
    columns[0]=std::clamp(available_columns*32/100,110,248);
    columns[1]=dense?54:72;columns[2]=dense?56:72;columns[3]=dense?84:112;
    columns[4]=available_columns-columns[0]-columns[1]-columns[2]-columns[3];
  }
};
} // namespace stfc::profiles::windows_ui
