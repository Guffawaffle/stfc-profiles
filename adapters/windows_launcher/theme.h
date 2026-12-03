#pragma once

// Shared native presentation. Measurements are logical pixels and independent
// of state/text; only a monitor DPI change may rescale the fixed layout.
#include "stfc_profiles/windows_launcher.h"
#include <Windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <initializer_list>
#include <stdexcept>
#include <string>

namespace stfc::profiles::windows_ui {
enum class Font { Body, Small, Strong, Title };
struct Box { int x, y, width, height; };

class ThreadDpiScope {
  DPI_AWARENESS_CONTEXT previous_ = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
public:
  ~ThreadDpiScope() { if (previous_) SetThreadDpiAwarenessContext(previous_); }
};

class Theme {
  HFONT body_ = nullptr, small_ = nullptr, strong_ = nullptr, title_ = nullptr;
  HBRUSH background_brush_ = nullptr, surface_brush_ = nullptr, field_brush_ = nullptr;
  bool high_contrast_ = false;
  static constexpr auto surface_property = L"STFCProfiles.Surface";
  static constexpr auto muted_property = L"STFCProfiles.Muted";
  static constexpr auto error_property = L"STFCProfiles.Error";
  static constexpr auto field_property = L"STFCProfiles.Field";
  static constexpr auto hover_property = L"STFCProfiles.Hover";
  struct ProgressState { const Theme* theme; bool marquee = false; int phase = 0; };

  static COLORREF Blend(COLORREF a, COLORREF b, int amount) {
    const auto part = [amount](int x, int y) { return (x * amount + y * (100 - amount)) / 100; };
    return RGB(part(GetRValue(a), GetRValue(b)), part(GetGValue(a), GetGValue(b)), part(GetBValue(a), GetBValue(b)));
  }
  void ReleaseFonts() {
    for (auto font : {body_, small_, strong_, title_}) if (font) DeleteObject(font);
    body_ = small_ = strong_ = title_ = nullptr;
  }
  void ReleaseBrushes() {
    for (auto brush : {background_brush_, surface_brush_, field_brush_}) if (brush) DeleteObject(brush);
    background_brush_ = surface_brush_ = field_brush_ = nullptr;
  }
  HFONT MakeFont(int size, int weight) const {
    return CreateFontW(-Px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  }
  HFONT Handle(Font font) const {
    switch (font) {
      case Font::Small: return small_;
      case Font::Strong: return strong_;
      case Font::Title: return title_;
      default: return body_;
    }
  }
  static LRESULT CALLBACK ButtonProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR) {
    if (message == WM_MOUSEMOVE && !GetPropW(window, hover_property)) {
      SetPropW(window, hover_property, reinterpret_cast<HANDLE>(1));
      TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0}; TrackMouseEvent(&tracking);
      InvalidateRect(window, nullptr, FALSE);
    }
    if (message == WM_MOUSELEAVE || message == WM_ENABLE) {
      RemovePropW(window, hover_property); InvalidateRect(window, nullptr, FALSE);
    }
    if (message == WM_NCDESTROY) {
      RemovePropW(window, hover_property); RemoveWindowSubclass(window, ButtonProcedure, id);
    }
    return DefSubclassProc(window, message, wparam, lparam);
  }
  static LRESULT CALLBACK ProgressProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                            UINT_PTR id, DWORD_PTR reference) {
    auto& state = *reinterpret_cast<ProgressState*>(reference);
    if (message == PBM_SETMARQUEE) {
      state.marquee = wparam != 0; state.phase = 0;
      if (state.marquee) SetTimer(window, 1, 40, nullptr); else KillTimer(window, 1);
      InvalidateRect(window, nullptr, FALSE); return TRUE;
    }
    if (message == WM_TIMER && wparam == 1) {
      state.phase = (state.phase + 2) % 140; InvalidateRect(window, nullptr, FALSE); return 0;
    }
    if (message == WM_ERASEBKGND || message == WM_NCPAINT) return 1;
    if (message == WM_PAINT || message == WM_PRINTCLIENT) {
      PAINTSTRUCT paint{};
      const auto dc = message == WM_PRINTCLIENT ? reinterpret_cast<HDC>(wparam) : BeginPaint(window, &paint);
      const auto saved = SaveDC(dc); RECT rect{}; GetClientRect(window, &rect);
      const auto clear = CreateSolidBrush(state.theme->background); FillRect(dc, &rect, clear); DeleteObject(clear);
      state.theme->Round(dc, rect, state.theme->border, state.theme->border, 6);
      IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
      auto fill = rect;
      if (state.marquee) {
        const auto width = rect.right - rect.left;
        fill.left = rect.left + MulDiv(width, state.phase - 35, 100);
        fill.right = fill.left + width / 3;
      } else {
        PBRANGE range{}; SendMessageW(window, PBM_GETRANGE, FALSE, reinterpret_cast<LPARAM>(&range));
        const auto position = static_cast<int>(SendMessageW(window, PBM_GETPOS, 0, 0));
        fill.right = rect.left + MulDiv(rect.right - rect.left,
            std::clamp(position - range.iLow, 0, std::max(range.iHigh - range.iLow, 0)),
            std::max(range.iHigh - range.iLow, 1));
      }
      if (fill.right > fill.left) state.theme->Round(dc, fill, state.theme->accent, state.theme->accent, 6);
      RestoreDC(dc, saved); if (message == WM_PAINT) EndPaint(window, &paint); return 0;
    }
    if (message == WM_NCDESTROY) {
      KillTimer(window, 1); RemoveWindowSubclass(window, ProgressProcedure, id); delete &state;
    }
    return DefSubclassProc(window, message, wparam, lparam);
  }
  static LRESULT CALLBACK ReadOnlyProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                            UINT_PTR id, DWORD_PTR) {
    if (message == WM_GETDLGCODE && (wparam == VK_TAB || wparam == VK_ESCAPE))
      return DefSubclassProc(window, message, wparam, lparam) & ~(DLGC_WANTTAB | DLGC_WANTALLKEYS);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, ReadOnlyProcedure, id);
    return DefSubclassProc(window, message, wparam, lparam);
  }
  static void ComboText(HWND window, UINT index, wchar_t* text, int capacity, const wchar_t* placeholder) {
    if (index == static_cast<UINT>(-1)) { lstrcpynW(text, placeholder, capacity); return; }
    const auto length = SendMessageW(window, CB_GETLBTEXTLEN, index, 0);
    if (length == CB_ERR || length >= capacity) { lstrcpynW(text, L"Profile name unavailable", capacity); return; }
    SendMessageW(window, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text));
  }
  static LRESULT CALLBACK ComboProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR reference) {
    const auto& theme = *reinterpret_cast<const Theme*>(reference);
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_NCPAINT) return 0;
    if (message == WM_PAINT || message == WM_PRINTCLIENT) {
      PAINTSTRUCT paint{};
      const auto dc = message == WM_PRINTCLIENT ? reinterpret_cast<HDC>(wparam) : BeginPaint(window, &paint);
      const auto saved = SaveDC(dc); RECT rect{}; GetClientRect(window, &rect);
      FillRect(dc, &rect, theme.surface_brush_);
      theme.Round(dc, rect, theme.field, GetFocus() == window ? theme.accent : theme.border, 8);
      wchar_t label[256]{};
      ComboText(window, static_cast<UINT>(SendMessageW(window, CB_GETCURSEL, 0, 0)), label, 256, L"Choose a profile");
      auto content = rect; content.left += theme.Px(12); content.right -= theme.Px(40);
      SelectObject(dc, theme.body_); SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, IsWindowEnabled(window) ? theme.text : theme.muted);
      DrawTextW(dc, label, -1, &content, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      const auto pen = CreatePen(PS_SOLID, theme.Px(2), theme.muted); const auto old = SelectObject(dc, pen);
      const int middle = rect.right - theme.Px(19), center = (rect.top + rect.bottom) / 2;
      MoveToEx(dc, middle - theme.Px(4), center - theme.Px(2), nullptr);
      LineTo(dc, middle, center + theme.Px(2)); LineTo(dc, middle + theme.Px(4), center - theme.Px(2));
      SelectObject(dc, old); DeleteObject(pen);
      if (GetFocus() == window && !(SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        auto focus = rect; InflateRect(&focus, -theme.Px(4), -theme.Px(4)); DrawFocusRect(dc, &focus);
      }
      RestoreDC(dc, saved); if (message == WM_PAINT) EndPaint(window, &paint); return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, ComboProcedure, id);
    const auto result = DefSubclassProc(window, message, wparam, lparam);
    if (message == CB_SETCURSEL || message == CB_RESETCONTENT || message == WM_ENABLE
        || message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_LBUTTONUP)
      InvalidateRect(window, nullptr, FALSE);
    return result;
  }
  static LRESULT CALLBACK HeaderProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR reference) {
    const auto& theme = *reinterpret_cast<const Theme*>(reference);
    // This table has no sorting or resize actions. Keep its columns fixed even
    // in system DLL hosts using an older common-controls activation context.
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_LBUTTONDBLCLK) return 0;
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT || message == WM_PRINTCLIENT) {
      PAINTSTRUCT paint{};
      const auto dc = message == WM_PRINTCLIENT ? reinterpret_cast<HDC>(wparam) : BeginPaint(window, &paint);
      const auto saved = SaveDC(dc); RECT client{}; GetClientRect(window, &client);
      FillRect(dc, &client, theme.surface_brush_); SetBkMode(dc, TRANSPARENT);
      SelectObject(dc, theme.small_); SetTextColor(dc, theme.muted);
      const auto count = static_cast<int>(SendMessageW(window, HDM_GETITEMCOUNT, 0, 0));
      for (int index = 0; index < count; ++index) {
        RECT rect{}; SendMessageW(window, HDM_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect));
        wchar_t label[256]{}; HDITEMW column{}; column.mask = HDI_TEXT; column.pszText = label; column.cchTextMax = 256;
        SendMessageW(window, HDM_GETITEMW, index, reinterpret_cast<LPARAM>(&column));
        rect.left += theme.Px(4); rect.right -= theme.Px(4);
        DrawTextW(dc, label, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
      }
      const auto pen = CreatePen(PS_SOLID, 1, theme.border); const auto old = SelectObject(dc, pen);
      MoveToEx(dc, client.left, client.bottom - 1, nullptr); LineTo(dc, client.right, client.bottom - 1);
      SelectObject(dc, old); DeleteObject(pen); RestoreDC(dc, saved);
      if (message == WM_PAINT) EndPaint(window, &paint); return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, HeaderProcedure, id);
    return DefSubclassProc(window, message, wparam, lparam);
  }
  void Round(HDC dc, const RECT& rect, COLORREF fill, COLORREF edge, int radius) const {
    const auto brush = CreateSolidBrush(fill);
    const auto pen = CreatePen(PS_SOLID, 1, edge);
    const auto old_brush = SelectObject(dc, brush), old_pen = SelectObject(dc, pen);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, Px(radius), Px(radius));
    SelectObject(dc, old_pen); SelectObject(dc, old_brush); DeleteObject(pen); DeleteObject(brush);
  }
  void Label(HDC dc, const wchar_t* value, Box box, Font font, COLORREF color, UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS) const {
    auto rect = Rect(box); SelectObject(dc, Handle(font)); SetTextColor(dc, color); SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, value, -1, &rect, flags | DT_NOPREFIX);
  }
public:
  UINT dpi = 96;
  COLORREF background{}, surface{}, field{}, text{}, muted{}, accent{}, on_accent{}, border{};
  Theme() { Attach(nullptr, GetDpiForSystem()); }
  ~Theme() { ReleaseFonts(); ReleaseBrushes(); }
  Theme(const Theme&) = delete;
  Theme& operator=(const Theme&) = delete;
  int Px(int logical) const { return MulDiv(logical, static_cast<int>(dpi), 96); }
  RECT Rect(Box box) const { return {Px(box.x), Px(box.y), Px(box.x + box.width), Px(box.y + box.height)}; }
  void Attach(HWND window, UINT explicit_dpi = 0) {
    const auto next = explicit_dpi ? explicit_dpi : window ? GetDpiForWindow(window) : GetDpiForSystem();
    if (next && (next != dpi || !body_)) {
      dpi = next; ReleaseFonts();
      body_ = MakeFont(13, FW_NORMAL); small_ = MakeFont(11, FW_NORMAL);
      strong_ = MakeFont(13, FW_SEMIBOLD); title_ = MakeFont(23, FW_BOLD);
    }
    HIGHCONTRASTW contrast{sizeof(contrast)};
    high_contrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
                     && (contrast.dwFlags & HCF_HIGHCONTRASTON);
    DWORD light = 1, size = sizeof(light);
    (void)RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    const bool dark = !light && !high_contrast_;
    background = dark ? RGB(16,26,35) : RGB(245,248,250);
    surface = dark ? RGB(23,37,48) : RGB(255,255,255);
    field = dark ? RGB(18,30,40) : RGB(245,248,250);
    text = dark ? RGB(235,243,247) : RGB(22,43,54);
    muted = dark ? RGB(165,185,198) : RGB(91,113,127);
    border = dark ? RGB(43,63,78) : RGB(218,229,235);
    accent = RGB(89,214,227); on_accent = RGB(15,43,48);
    if (high_contrast_) {
      background = surface = field = GetSysColor(COLOR_WINDOW); text = muted = GetSysColor(COLOR_WINDOWTEXT);
      border = GetSysColor(COLOR_WINDOWTEXT); accent = GetSysColor(COLOR_HIGHLIGHT); on_accent = GetSysColor(COLOR_HIGHLIGHTTEXT);
    }
    ReleaseBrushes(); background_brush_ = CreateSolidBrush(background);
    surface_brush_ = CreateSolidBrush(surface); field_brush_ = CreateSolidBrush(field);
    if (window) {
      const BOOL immersive = dark;
      (void)DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    }
  }
  void SizeWindow(HWND window, int width, int height) const {
    auto rect = Rect({0, 0, width, height});
    AdjustWindowRectExForDpi(&rect, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                             static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)), dpi);
    SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  void SetFont(HWND control, Font font) const {
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(Handle(font)), TRUE);
  }
  void Place(HWND control, Box box, Font font = Font::Body) const {
    SetWindowPos(control, nullptr, Px(box.x), Px(box.y), Px(box.width), Px(box.height), SWP_NOZORDER | SWP_NOACTIVATE);
    SetFont(control, font);
  }
  HWND Control(HWND parent, const wchar_t* kind, const wchar_t* value, int id, DWORD styles,
               Box box, Font font = Font::Body, bool on_surface = true) const {
    const auto child = CreateWindowExW(0, kind, value, WS_CHILD | WS_VISIBLE | styles,
        Px(box.x), Px(box.y), Px(box.width), Px(box.height), parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (!child) throw std::runtime_error("A profile window control could not be created.");
    SetPropW(child, surface_property, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(on_surface ? 1 : 0)));
    SetFont(child, font);
    if (lstrcmpW(kind, L"BUTTON") == 0 && (styles & BS_TYPEMASK) == BS_OWNERDRAW)
      SetWindowSubclass(child, ButtonProcedure, 1, 0);
    else if (lstrcmpW(kind, L"BUTTON") == 0) SetWindowTheme(child, L"", L"");
    if (lstrcmpW(kind, L"EDIT") == 0 && (styles & ES_READONLY) && (styles & ES_MULTILINE))
      SetWindowSubclass(child, ReadOnlyProcedure, 1, 0);
    if (lstrcmpW(kind, L"COMBOBOX") == 0) SetWindowSubclass(child, ComboProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    if (lstrcmpW(kind, PROGRESS_CLASSW) == 0) {
      SetWindowLongPtrW(child, GWL_STYLE, GetWindowLongPtrW(child, GWL_STYLE) & ~WS_BORDER);
      SetWindowLongPtrW(child, GWL_EXSTYLE,
          GetWindowLongPtrW(child, GWL_EXSTYLE) & ~(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
      SetWindowPos(child, nullptr, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
      auto state = std::make_unique<ProgressState>(); state->theme = this;
      if (!SetWindowSubclass(child, ProgressProcedure, 1, reinterpret_cast<DWORD_PTR>(state.get())))
        throw std::runtime_error("The progress display could not start.");
      state.release();
    }
    return child;
  }
  void Muted(HWND control) const { SetPropW(control, muted_property, reinterpret_cast<HANDLE>(1)); }
  void Error(HWND control, bool error) const {
    if (error) SetPropW(control, error_property, reinterpret_cast<HANDLE>(1));
    else RemovePropW(control, error_property);
    InvalidateRect(control, nullptr, TRUE);
  }
  void FieldControl(HWND control) const { SetPropW(control, field_property, reinterpret_cast<HANDLE>(1)); }
  LRESULT Colors(UINT message, WPARAM wparam, LPARAM lparam) const {
    if (message != WM_CTLCOLORSTATIC && message != WM_CTLCOLOREDIT && message != WM_CTLCOLORBTN && message != WM_CTLCOLORLISTBOX) return 0;
    const auto control = reinterpret_cast<HWND>(lparam); const auto dc = reinterpret_cast<HDC>(wparam);
    const bool card = GetPropW(control, surface_property) != nullptr;
    const bool input = GetPropW(control, field_property) != nullptr;
    const auto problem = high_contrast_ ? text : GetRValue(background) < 100 ? RGB(255,180,171) : RGB(180,35,24);
    SetTextColor(dc, GetPropW(control, error_property) ? problem
                      : GetPropW(control, muted_property) || !IsWindowEnabled(control) ? muted : text);
    SetBkColor(dc, input ? field : card ? surface : background); SetBkMode(dc, OPAQUE);
    return reinterpret_cast<LRESULT>(input ? field_brush_ : card ? surface_brush_ : background_brush_);
  }
  bool DrawCombo(const DRAWITEMSTRUCT& item, const wchar_t* placeholder) const {
    if (item.CtlType != ODT_COMBOBOX) return false;
    const auto saved = SaveDC(item.hDC);
    const bool selected = (item.itemState & ODS_SELECTED) && !(item.itemState & ODS_COMBOBOXEDIT);
    const auto fill = CreateSolidBrush(selected ? accent : field);
    FillRect(item.hDC, &item.rcItem, fill); DeleteObject(fill);
    wchar_t label[256]{};
    ComboText(item.hwndItem, item.itemID, label, 256, placeholder);
    auto rect = item.rcItem; rect.left += Px(12); rect.right -= Px(12);
    SelectObject(item.hDC, body_); SetTextColor(item.hDC, selected ? on_accent : text); SetBkMode(item.hDC, TRANSPARENT);
    DrawTextW(item.hDC, label, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (item.itemState & ODS_FOCUS) { auto focus = item.rcItem; InflateRect(&focus, -2, -2); DrawFocusRect(item.hDC, &focus); }
    RestoreDC(item.hDC, saved); return true;
  }
  bool DrawButton(const DRAWITEMSTRUCT& item, int primary_id) const {
    if (item.CtlType != ODT_BUTTON) return false;
    const auto saved = SaveDC(item.hDC);
    const bool primary = static_cast<int>(item.CtlID) == primary_id, disabled = item.itemState & ODS_DISABLED;
    const bool pressed = item.itemState & ODS_SELECTED, hover = GetPropW(item.hwndItem, hover_property);
    const auto parent_background = GetPropW(item.hwndItem, surface_property) ? surface : background;
    const auto brush = CreateSolidBrush(parent_background); FillRect(item.hDC, &item.rcItem, brush); DeleteObject(brush);
    const auto fill = primary ? disabled ? Blend(accent, background, 30) : pressed ? Blend(accent, on_accent, 82)
                                  : hover ? Blend(accent, RGB(255,255,255), 84) : accent
                              : pressed ? field : hover ? Blend(surface, accent, 92) : surface;
    Round(item.hDC, item.rcItem, fill, primary ? fill : border, 9);
    wchar_t label[512]{}; GetWindowTextW(item.hwndItem, label, 512);
    auto content = item.rcItem; content.left += Px(12); content.right -= Px(12);
    SelectObject(item.hDC, strong_); SetTextColor(item.hDC, disabled ? muted : primary ? on_accent : text);
    SetBkMode(item.hDC, TRANSPARENT);
    DrawTextW(item.hDC, label, -1, &content, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
    if (item.itemState & ODS_FOCUS) {
      auto focus = item.rcItem; InflateRect(&focus, -Px(4), -Px(4)); DrawFocusRect(item.hDC, &focus);
    }
    RestoreDC(item.hDC, saved); return true;
  }
  void Field(HDC dc, Box box) const { Round(dc, Rect(box), field, border, 8); }
  void Paint(HWND window, std::initializer_list<Box> cards, int footer_y,
             const WindowsLauncherAppearance& appearance, const wchar_t* title,
             const wchar_t* subtitle, const wchar_t* kicker,
             std::initializer_list<Box> fields = {}) const {
    PAINTSTRUCT paint{}; const auto dc = BeginPaint(window, &paint); const auto saved = SaveDC(dc);
    RECT client{}; GetClientRect(window, &client); FillRect(dc, &client, background_brush_);
    for (const auto& card : cards) Round(dc, Rect(card), surface, border, 12);
    for (const auto& field_box : fields) Field(dc, field_box);
    const RECT footer{0, Px(footer_y), client.right, client.bottom}; FillRect(dc, &footer, surface_brush_);
    const auto pen = CreatePen(PS_SOLID, 1, border); const auto old = SelectObject(dc, pen);
    MoveToEx(dc, 0, footer.top, nullptr); LineTo(dc, client.right, footer.top); SelectObject(dc, old); DeleteObject(pen);
    int left = 24;
    if (appearance.icon_module && appearance.icon_resource > 0) {
      const auto icon = static_cast<HICON>(LoadImageW(appearance.icon_module, MAKEINTRESOURCEW(appearance.icon_resource),
          IMAGE_ICON, Px(56), Px(56), LR_SHARED));
      if (icon) DrawIconEx(dc, Px(24), Px(26), icon, Px(56), Px(56), 0, nullptr, DI_NORMAL);
      left = 96;
    }
    const auto width = MulDiv(client.right, 96, dpi) - left - 24;
    Label(dc, kicker, {left, 18, width, 17}, Font::Small, muted);
    Label(dc, title, {left, 36, width, 32}, Font::Title, text);
    Label(dc, subtitle, {left, 74, width, 28}, Font::Body, muted);
    RestoreDC(dc, saved); EndPaint(window, &paint);
  }
  void StyleList(HWND list) const {
    SetFont(list, Font::Body);
    SendMessageW(list, LVM_SETBKCOLOR, 0, surface);
    SendMessageW(list, LVM_SETTEXTBKCOLOR, 0, surface);
    SendMessageW(list, LVM_SETTEXTCOLOR, 0, text);
    const auto header = reinterpret_cast<HWND>(SendMessageW(list, LVM_GETHEADER, 0, 0));
    if (header) {
      SetFont(header, Font::Small);
      SetWindowSubclass(header, HeaderProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    }
  }
  void DpiChanged(HWND window, WPARAM wparam, LPARAM lparam) {
    Attach(window, LOWORD(wparam)); const auto& rect = *reinterpret_cast<const RECT*>(lparam);
    SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
  }
};
} // namespace stfc::profiles::windows_ui
