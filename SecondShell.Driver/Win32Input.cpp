#include "pch.h"
#include "Win32Input.h"

namespace SecondShell::Input
{
  void Win32Input::CheckIsAccepted()
  {
    POINT position{};
    winrt::check_bool(GetCursorPos(&position));
  }

  void Win32Input::Send(const MOUSEINPUT& input)
  {
    Send(INPUT{ .type = INPUT_MOUSE, .mi = input });
  }

  void Win32Input::Send(const KEYBDINPUT& input)
  {
    Send(INPUT{ .type = INPUT_KEYBOARD, .ki = input });
  }

  void Win32Input::Send(INPUT input)
  {
    CheckIsAccepted();
    winrt::check_bool(SendInput(1, &input, sizeof(INPUT)) == 1);
  }
}
