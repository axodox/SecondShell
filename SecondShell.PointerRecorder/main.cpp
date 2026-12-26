//A test application for the session probe tests: a window over the whole screen which records the pointer input and the
//raw mouse motion and keys (what games read) it receives, one JSON object per line, to the file given on its command
//line. The tests inject input in the child session and compare it with the record. Not part of SecondShell itself.
#include <windows.h>
#include <shellapi.h>
#include <format>
#include <fstream>
#include <string>

namespace
{
  std::ofstream _record;

  const char* EventName(UINT message)
  {
    switch (message)
    {
    case WM_POINTERDOWN: return "down";
    case WM_POINTERUP: return "up";
    default: return "update";
    }
  }

  const char* TypeName(POINTER_INPUT_TYPE type)
  {
    switch (type)
    {
    case PT_TOUCH: return "touch";
    case PT_PEN: return "pen";
    case PT_MOUSE: return "mouse";
    default: return "other";
    }
  }

  const char* Boolean(bool value)
  {
    return value ? "true" : "false";
  }

  //{"event": "down", "type": "pen", "id": 1, "x": 10, "y": 20, "inContact": true, "canceled": false, "pressure": 512, ...}
  void Record(UINT message, WPARAM wParam)
  {
    auto id = GET_POINTERID_WPARAM(wParam);
    POINTER_INPUT_TYPE type = PT_POINTER;
    POINTER_INFO info{};
    if (!GetPointerType(id, &type) || !GetPointerInfo(id, &info)) return;

    auto line = std::format(R"({{"event": "{}", "type": "{}", "id": {}, "x": {}, "y": {}, "inContact": {}, "canceled": {})",
      EventName(message), TypeName(type), id, info.ptPixelLocation.x, info.ptPixelLocation.y,
      Boolean(info.pointerFlags & POINTER_FLAG_INCONTACT), Boolean(info.pointerFlags & POINTER_FLAG_CANCELED));

    POINTER_PEN_INFO pen{};
    if (type == PT_PEN && GetPointerPenInfo(id, &pen))
    {
      line += std::format(R"(, "pressure": {}, "tiltX": {}, "tiltY": {}, "rotation": {}, "barrel": {}, "eraser": {}, "inverted": {})",
        pen.pressure, pen.tiltX, pen.tiltY, pen.rotation,
        Boolean(pen.penFlags & PEN_FLAG_BARREL), Boolean(pen.penFlags & PEN_FLAG_ERASER), Boolean(pen.penFlags & PEN_FLAG_INVERTED));
    }

    _record << line << "}\n";
    _record.flush();
  }

  //{"event": "move", "type": "rawMouse", "x": 5, "y": -3, "absolute": false}
  void RecordRawMouse(const RAWMOUSE& mouse)
  {
    if (mouse.lLastX == 0 && mouse.lLastY == 0) return;

    _record << std::format(R"({{"event": "move", "type": "rawMouse", "x": {}, "y": {}, "absolute": {}}})",
      mouse.lLastX, mouse.lLastY, Boolean(mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) << std::endl;
  }

  //{"event": "down", "type": "rawKey", "virtualKey": 37, "scanCode": 75, "extended": true}
  void RecordRawKey(const RAWKEYBOARD& key)
  {
    _record << std::format(R"({{"event": "{}", "type": "rawKey", "virtualKey": {}, "scanCode": {}, "extended": {}}})",
      key.Flags & RI_KEY_BREAK ? "up" : "down", key.VKey, key.MakeCode, Boolean(key.Flags & RI_KEY_E0)) << std::endl;
  }

  void RecordRawInput(HRAWINPUT handle)
  {
    RAWINPUT input{};
    UINT size = sizeof(input);
    if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;

    if (input.header.dwType == RIM_TYPEMOUSE) RecordRawMouse(input.data.mouse);
    if (input.header.dwType == RIM_TYPEKEYBOARD) RecordRawKey(input.data.keyboard);
  }

  void RegisterRawInput(HWND window)
  {
    const USHORT genericDesktop = 1, mouse = 2, keyboard = 6;
    RAWINPUTDEVICE devices[] = { { genericDesktop, mouse, 0, window }, { genericDesktop, keyboard, 0, window } };
    RegisterRawInputDevices(devices, UINT(std::size(devices)), sizeof(RAWINPUTDEVICE));
  }

  LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
  {
    switch (message)
    {
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
      Record(message, wParam);
      return 0;
    case WM_INPUT:
      RecordRawInput(HRAWINPUT(lParam));
      return DefWindowProcW(window, message, wParam, lParam);
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(window, message, wParam, lParam);
    }
  }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE /*previousInstance*/, PWSTR /*commandLine*/, int /*showCommand*/)
{
  //Positions are physical pixels, as the agent's are
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  auto argumentCount = 0;
  auto arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
  if (argumentCount < 2) return 1;

  _record.open(arguments[1]);
  LocalFree(arguments);
  if (!_record) return 1;

  WNDCLASSW windowClass{ .lpfnWndProc = WindowProc, .hInstance = instance, .hCursor = LoadCursorW(nullptr, IDC_ARROW), .hbrBackground = HBRUSH(GetStockObject(WHITE_BRUSH)), .lpszClassName = L"SecondShellPointerRecorder" };
  RegisterClassW(&windowClass);

  auto window = CreateWindowExW(0, windowClass.lpszClassName, L"SecondShell pointer recorder", WS_POPUP | WS_VISIBLE,
    0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), nullptr, nullptr, instance, nullptr);
  if (!window) return 1;
  RegisterRawInput(window);

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0)
  {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return 0;
}
