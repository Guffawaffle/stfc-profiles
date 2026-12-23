#pragma once

#include <Windows.h>
#include <array>
#include <stdexcept>
#include <string>

namespace stfc::profiles::windows_ui {
// User32 dialogs work in the unmanifested launcher host too. The modal view
// receives a snapshot, never a reference into the live, observed combo rows.
struct ProfileConfirmation {
  std::wstring name;
  std::wstring details;
  bool permanent;
  static constexpr int input = 1201;

  bool Matches(HWND dialog) const {
    if (!permanent)
      return true;
    // A catalog name contains at most 48 Unicode scalars. Leave space for
    // surplus input so an exact prefix can never be accepted by truncation.
    std::array<wchar_t, 128> typed{};
    const auto edit = GetDlgItem(dialog, input);
    return !name.empty() && edit && GetWindowTextLengthW(edit) == static_cast<int>(name.size()) &&
           GetWindowTextW(edit, typed.data(), static_cast<int>(typed.size())) == static_cast<int>(name.size()) &&
           name == typed.data();
  }

  static INT_PTR CALLBACK Procedure(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    const auto* state = reinterpret_cast<const ProfileConfirmation*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
      state = reinterpret_cast<const ProfileConfirmation*>(lparam);
      SetWindowLongPtrW(dialog, DWLP_USER, lparam);
      SetWindowTextW(dialog, state->permanent ? L"Delete profile permanently?" : L"Archive profile?");
      const auto add = [&](const wchar_t* type, const wchar_t* label, DWORD style, int id, RECT box) {
        MapDialogRect(dialog, &box);
        const auto child = CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE | style, box.left, box.top,
            box.right - box.left, box.bottom - box.top, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        if (child)
          SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return child;
      };
      const int y = state->permanent ? 102 : 68;
      if (!add(L"EDIT", state->details.c_str(), ES_READONLY | ES_MULTILINE | WS_VSCROLL | WS_TABSTOP, 1200,
               {8, 7, 202, 63}) ||
          (state->permanent &&
           (!add(L"STATIC", L"Type the exact profile name to confirm deletion", 0, 1202, {8, 66, 202, 78}) ||
            !add(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, input, {8, 79, 202, 94}))) ||
          !add(L"BUTTON", state->permanent ? L"Delete permanently" : L"Archive profile", WS_TABSTOP | BS_PUSHBUTTON,
               IDOK, {35, y, 135, y + 17}) ||
          !add(L"BUTTON", L"Cancel", WS_TABSTOP | BS_DEFPUSHBUTTON, IDCANCEL, {141, y, 202, y + 17})) {
        EndDialog(dialog, -1);
        return TRUE;
      }
      EnableWindow(GetDlgItem(dialog, IDOK), !state->permanent);
      SendMessageW(dialog, DM_SETDEFID, IDCANCEL, 0);
      SetFocus(GetDlgItem(dialog, state->permanent ? input : IDCANCEL));
      return FALSE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
      EndDialog(dialog, IDCANCEL);
      return TRUE;
    }
    if (message == WM_COMMAND && state) {
      if (LOWORD(wparam) == input && HIWORD(wparam) == EN_CHANGE) {
        EnableWindow(GetDlgItem(dialog, IDOK), state->Matches(dialog));
        return TRUE;
      }
      if (LOWORD(wparam) == IDOK) {
        if (state->Matches(dialog))
          EndDialog(dialog, IDOK);
        return TRUE;
      }
    }
    return FALSE;
  }
};

inline bool ConfirmProfileChange(HWND owner, const std::wstring& name, const std::wstring& id, bool permanent) {
  struct alignas(DWORD) Template {
    DLGTEMPLATE dialog;
    WORD menu = 0, window_class = 0, title = 0;
  } resource{};
  resource.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
  resource.dialog.cx = 210;
  resource.dialog.cy = permanent ? 126 : 92;
  ProfileConfirmation state{name, name + L"\r\nProfile ID  " + id + L"\r\n\r\n" +
      (permanent ? L"This permanently deletes the local saved login, settings, logs and separate sign-in browser data. "
                   L"This cannot be undone."
                 : L"This removes the profile from Active and keeps its saved login, settings, logs and sign-in browser "
                   L"data. You can restore it from Archived."), permanent};
  const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &resource.dialog, owner,
      ProfileConfirmation::Procedure, reinterpret_cast<LPARAM>(&state));
  if (result == -1)
    throw std::runtime_error("The profile confirmation could not open. No changes were made.");
  return result == IDOK;
}
} // namespace stfc::profiles::windows_ui
