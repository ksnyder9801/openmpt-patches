/*
 * ComboBoxSizing.h
 * ----------------
 * Purpose: Size dropdowns when opened without automatic resizing during population.
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */
#pragma once

#include <Windows.h>

namespace OpenMPTDropdownSizing
{

// CBS_NOINTEGRALHEIGHT must be set at creation. Windows still shrinks the
// opened popup to its contents, but no longer grows it for every added item.
inline bool SetMaximumVisibleItems(HWND combo, int rows = 30)
{
	if(!combo || rows <= 0 || !(GetWindowLongPtrW(combo, GWL_STYLE) & CBS_NOINTEGRALHEIGHT))
		return false;
	COMBOBOXINFO info{};
	info.cbSize = sizeof(info);
	RECT control{}, list{}, client{};
	const auto itemHeight = SendMessageW(combo, CB_GETITEMHEIGHT, 0, 0);
	if(itemHeight <= 0 || !GetComboBoxInfo(combo, &info)
		|| !GetWindowRect(combo, &control) || !GetWindowRect(info.hwndList, &list)
		|| !GetClientRect(info.hwndList, &client))
		return false;
	const int borderHeight = (list.bottom - list.top) - (client.bottom - client.top);
	const int height = (control.bottom - control.top) + static_cast<int>(itemHeight) * rows + borderHeight;
	return SetWindowPos(combo, nullptr, 0, 0, control.right - control.left, height,
		SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOREDRAW) != FALSE;
}

} // namespace OpenMPTDropdownSizing
