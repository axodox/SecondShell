#include "pch.h"
#include "MouseInjector.h"
#include "Win32Input.h"

using namespace SecondShell::Actions;
using namespace std;

namespace SecondShell::Input
{
  namespace
  {
    //Without acceleration, the cursor moves as far as the mouse, times the display scaling. Only for this session, and not
    //saved. Set at every move, not at the start: the driver may then still be in the user's session, which it leaves.
    void DisablePointerAcceleration()
    {
      const intptr_t unscaledSpeed = 10;
      int thresholdsAndAcceleration[3] = {};
      SystemParametersInfoW(SPI_SETMOUSE, 0, thresholdsAndAcceleration, 0);
      SystemParametersInfoW(SPI_SETMOUSESPEED, 0, reinterpret_cast<void*>(unscaledSpeed), 0);
    }

    //How far the mouse has to move for the cursor to move by the pixels given
    int32_t ToMotion(int32_t pixels, uint32_t dpi)
    {
      return MulDiv(pixels, USER_DEFAULT_SCREEN_DPI, int32_t(dpi));
    }

    uint32_t ScreenDpi()
    {
      uint32_t x = USER_DEFAULT_SCREEN_DPI, y = USER_DEFAULT_SCREEN_DPI;
      winrt::check_hresult(GetDpiForMonitor(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), MDT_EFFECTIVE_DPI, &x, &y));
      return x;
    }
  }

  Point MouseInjector::Position() const
  {
    POINT position{};
    winrt::check_bool(GetCursorPos(&position));
    return { position.x, position.y };
  }

  Point MouseInjector::ScreenSize() const
  {
    return { GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
  }

  void MouseInjector::MoveTo(Point position)
  {
    //Relative motion, as a mouse's: DirectInput games take the normalized coordinates of absolute moves for huge motions
    //(Findings.md 2.18)
    lock_guard lock{ _moveMutex };
    DisablePointerAcceleration();
    auto start = Position();
    auto dpi = ScreenDpi();
    Inject(MOUSEEVENTF_MOVE, 0, ToMotion(position.X - start.X, dpi), ToMotion(position.Y - start.Y, dpi));

    //What rounding left, with display scaling; games do not see this as motion
    if (Position() != position) winrt::check_bool(SetCursorPos(position.X, position.Y));
  }

  void MouseInjector::Press(MouseButton button)
  {
    switch (button)
    {
    case MouseButton::Left:
      Inject(MOUSEEVENTF_LEFTDOWN);
      break;
    case MouseButton::Right:
      Inject(MOUSEEVENTF_RIGHTDOWN);
      break;
    case MouseButton::Middle:
      Inject(MOUSEEVENTF_MIDDLEDOWN);
      break;
    }
  }

  void MouseInjector::Release(MouseButton button)
  {
    switch (button)
    {
    case MouseButton::Left:
      Inject(MOUSEEVENTF_LEFTUP);
      break;
    case MouseButton::Right:
      Inject(MOUSEEVENTF_RIGHTUP);
      break;
    case MouseButton::Middle:
      Inject(MOUSEEVENTF_MIDDLEUP);
      break;
    }
  }

  void MouseInjector::Wheel(float notches, WheelAxis axis)
  {
    auto delta = int32_t(lround(notches * WHEEL_DELTA));
    Inject(axis == WheelAxis::Horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL, delta);
  }

  void MouseInjector::Inject(uint32_t flags, int32_t data, int32_t x, int32_t y)
  {
    Win32Input::Send(MOUSEINPUT{ .dx = x, .dy = y, .mouseData = DWORD(data), .dwFlags = flags });
  }
}
