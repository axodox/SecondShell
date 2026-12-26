#include "pch.h"
#include "KeyboardInjector.h"
#include "Win32Input.h"

using namespace std;

namespace SecondShell::Input
{
  namespace
  {
    //Keys which share their scan codes with the numpad's: without the flag, e.g. the arrows would arrive as those.
    //MapVirtualKey does not report their E0 prefix.
    bool IsNumpadTwin(uint16_t virtualKey)
    {
      switch (virtualKey)
      {
      case VK_INSERT:
      case VK_DELETE:
      case VK_HOME:
      case VK_END:
      case VK_PRIOR:
      case VK_NEXT:
      case VK_LEFT:
      case VK_RIGHT:
      case VK_UP:
      case VK_DOWN:
      case VK_NUMLOCK:
      case VK_SNAPSHOT:
        return true;
      default:
        return false;
      }
    }
  }

  void KeyboardInjector::Press(uint16_t virtualKey)
  {
    InjectKey(virtualKey, false);
  }

  void KeyboardInjector::Release(uint16_t virtualKey)
  {
    InjectKey(virtualKey, true);
  }

  void KeyboardInjector::TypeCharacter(char32_t character)
  {
    //Characters outside the basic plane are sent as their UTF-16 surrogate pair
    if (character > 0xFFFF)
    {
      character -= 0x10000;
      InjectUnicode(wchar_t(0xD800 + (character >> 10)));
      InjectUnicode(wchar_t(0xDC00 + (character & 0x3FF)));
    }
    else
    {
      InjectUnicode(wchar_t(character));
    }
  }

  void KeyboardInjector::InjectKey(uint16_t virtualKey, bool isUp)
  {
    //Both codes: games read the scan code, and a virtual key derived from it would depend on the application's layout
    auto scanCode = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);
    auto hasExtendedPrefix = HIBYTE(MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC_EX)) == 0xE0;

    KEYBDINPUT input{ .wVk = virtualKey, .wScan = WORD(scanCode) };
    if (hasExtendedPrefix || IsNumpadTwin(virtualKey)) input.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (isUp) input.dwFlags |= KEYEVENTF_KEYUP;
    Win32Input::Send(input);
  }

  void KeyboardInjector::InjectUnicode(wchar_t codeUnit)
  {
    Win32Input::Send(KEYBDINPUT{ .wScan = WORD(codeUnit), .dwFlags = KEYEVENTF_UNICODE });
    Win32Input::Send(KEYBDINPUT{ .wScan = WORD(codeUnit), .dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP });
  }
}
