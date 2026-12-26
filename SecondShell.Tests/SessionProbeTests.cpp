#include "pch.h"
#include "AppEnvironment.h"
#include "CaptureEncoder.h"
#include "ChildSessionApi.h"
#include "HostWindow.h"
#include "PhraseMatcher.h"
#include "McpProbe.h"

using namespace Axodox::Infrastructure;
using namespace Axodox::Json;
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
using namespace SecondShell::Actions;
using namespace SecondShell::Capture;
using namespace SecondShell::Environment;
using namespace SecondShell::Session;
using namespace std;
using namespace std::chrono_literals;
using namespace winrt::Windows::Globalization;
using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Ocr;
using namespace winrt::Windows::Storage::Streams;

namespace SecondShell::Tests
{
  namespace
  {
    const json_object& Structured(const value_ptr<json_value>& result)
    {
      return result->as<json_object>().at("structuredContent")->as<json_object>();
    }

    const json_object& SessionOf(const value_ptr<json_value>& result)
    {
      return Structured(result).at("session")->as<json_object>();
    }

    string StateOf(const value_ptr<json_value>& result)
    {
      return SessionOf(result).at("state")->as<json_string>().value;
    }

    double DriverProcessIdOf(const value_ptr<json_value>& result)
    {
      return SessionOf(result).at("driverPid")->as<json_number>().value;
    }

    bool IsError(const value_ptr<json_value>& result)
    {
      auto& object = result->as<json_object>();
      return object.value.contains("isError") && object.at("isError")->as<json_boolean>().value;
    }

    const json_object& ResultAt(const value_ptr<json_value>& result, size_t index)
    {
      return Structured(result).at("results")->as<json_array>().value.at(index)->as<json_object>();
    }

    string StringOf(const json_object& object, const char* name)
    {
      return object.at(name)->as<json_string>().value;
    }

    double NumberOf(const json_object& object, const char* name)
    {
      return object.at(name)->as<json_number>().value;
    }

    bool BooleanOf(const json_object& object, const char* name)
    {
      return object.at(name)->as<json_boolean>().value;
    }

    //The pointer input the recorder received, one object per message (SecondShell.PointerRecorder)
    vector<json_object> ReadPointerRecord(const filesystem::path& file)
    {
      vector<json_object> events;
      ifstream record{ file };
      for (string line; getline(record, line);)
      {
        string_view text{ line };
        if (auto event = json_value::from_string(text)) events.push_back(event->as<json_object>());
      }
      return events;
    }

    //Events of the type given, and the event name given ("down", "update", "up"), or all
    vector<json_object> EventsOf(const vector<json_object>& events, string_view type, string_view name = {})
    {
      vector<json_object> result;
      for (auto& event : events)
      {
        if (StringOf(event, "type") == type && (name.empty() || StringOf(event, "event") == name)) result.push_back(event);
      }
      return result;
    }

    //For the message of a failed assertion
    wstring Describe(const vector<json_object>& events)
    {
      string result;
      for (auto& event : events) result += event.to_string() + "\n";
      return to_wstring(result);
    }

    bool IsAt(const json_object& event, double x, double y)
    {
      return abs(NumberOf(event, "x") - x) <= 2 && abs(NumberOf(event, "y") - y) <= 2;
    }

    //The text with each %name% replaced by its value
    string With(string text, initializer_list<pair<string_view, string>> values)
    {
      for (auto& [name, value] : values)
      {
        auto placeholder = format("%{}%", name);
        for (auto position = text.find(placeholder); position != string::npos; position = text.find(placeholder, position + value.size()))
        {
          text.replace(position, placeholder.size(), value);
        }
      }
      return text;
    }

    vector<uint8_t> FirstImageOf(const value_ptr<json_value>& result)
    {
      for (auto& block : result->as<json_object>().at("content")->as<json_array>().value)
      {
        auto& content = block->as<json_object>();
        if (content.at("type")->as<json_string>().value != "image") continue;

        vector<uint8_t> image;
        Assert::IsTrue(try_decode_base64(content.at("data")->as<json_string>().value, image));
        return image;
      }

      Assert::Fail(L"the result should contain an image");
    }

    //Runs on a thread of the MTA, as the tests run on an STA thread, which must not block on async calls.
    string RecognizeText(const vector<uint8_t>& image)
    {
      auto engine = OcrEngine::TryCreateFromLanguage(Language{ L"en-US" });
      Assert::IsTrue(bool(engine), L"the English OCR language should be installed");

      return async(launch::async, [&] {
        winrt::init_apartment();
        InMemoryRandomAccessStream stream;
        DataWriter writer{ stream };
        writer.WriteBytes(image);
        writer.StoreAsync().get();
        writer.DetachStream();
        stream.Seek(0);

        auto decoder = BitmapDecoder::CreateAsync(stream).get();
        auto bitmap = decoder.GetSoftwareBitmapAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied).get();
        return winrt::to_string(engine.RecognizeAsync(bitmap).get().Text());
        }).get();
    }

    //Starts the driver in this session, as a leftover startup entry would at a normal logon, and returns its exit code.
    DWORD RunDriverInThisSession()
    {
      STARTUPINFOW startup{ .cb = sizeof(STARTUPINFOW) };
      PROCESS_INFORMATION process{};
      auto commandLine = format(L"\"{}\"", AppEnvironment().DriverExecutable().wstring());
      winrt::check_bool(CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process));
      winrt::handle driver{ process.hProcess };
      CloseHandle(process.hThread);

      Assert::AreEqual(DWORD(WAIT_OBJECT_0), WaitForSingleObject(driver.get(), 15000), L"the driver should exit");
      DWORD exitCode = 0;
      GetExitCodeProcess(driver.get(), &exitCode);
      return exitCode;
    }

    //Closes the host's window, as the user would, so the next tests find no host running.
    void CloseHost()
    {
      auto snapshot = winrt::handle{ CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) };
      PROCESSENTRY32W entry{ .dwSize = sizeof(PROCESSENTRY32W) };
      for (auto found = Process32FirstW(snapshot.get(), &entry); found; found = Process32NextW(snapshot.get(), &entry))
      {
        if (_wcsicmp(entry.szExeFile, AppEnvironment().HostExecutable().filename().c_str()) != 0) continue;

        winrt::handle host{ OpenProcess(SYNCHRONIZE, FALSE, entry.th32ProcessID) };
        if (!host) continue;

        EnumWindows([](HWND window, LPARAM processId) {
          DWORD windowProcessId = 0;
          GetWindowThreadProcessId(window, &windowProcessId);
          if (windowProcessId == DWORD(processId) && IsWindowVisible(window)) PostMessageW(window, WM_CLOSE, 0, 0);
          return TRUE;
          }, LPARAM(entry.th32ProcessID));

        Assert::AreEqual(DWORD(WAIT_OBJECT_0), WaitForSingleObject(host.get(), 30000), L"the host should exit when its window closes");
      }
    }
  }

  //Drives the child session through the real MCP server, host and driver, one session for the class. It needs the
  //password saved by a first manual Initialize-Session, logs off any child session that exists, and expects that no
  //SecondShell host is running; so it is not part of the normal test run (build.ps1 -SessionTests runs it). The tests
  //type only into consoles, which restore nothing from the user's profile, which the child session shares.
  TEST_CLASS(SessionProbeTests)
  {
    inline static unique_ptr<McpProbe> _probe;

    //Runs steps written over several lines; stdio frames messages by line, so they are sent as one.
    static value_ptr<json_value> Run(string steps, chrono::milliseconds timeout = 60s)
    {
      ranges::replace(steps, '\n', ' ');
      return _probe->CallTool("Run-Sequence", format(R"({{"steps": {}}})", steps), timeout);
    }

    //A failed step is not a tool error: the result says which step failed, and why
    static value_ptr<json_value> RunSucceeding(string steps, chrono::milliseconds timeout = 60s)
    {
      auto result = Run(move(steps), timeout);
      Assert::IsFalse(IsError(result) || Structured(result).value.contains("error"), to_wstring(result->to_string().substr(0, 2000)).c_str());
      return result;
    }

    //The error's code; the message is checked by the caller.
    static string RunFailing(string steps, string& message)
    {
      auto result = Run(move(steps));
      auto& structured = Structured(result);
      Assert::IsTrue(structured.value.contains("error"), L"the sequence should fail");
      message = StringOf(structured, "message");
      return StringOf(structured, "error");
    }

    static set<string> WindowIds()
    {
      set<string> windows;
      auto result = RunSucceeding(R"([{ "action": "Window.Enumerate" }])");
      for (auto& window : ResultAt(result, 0).at("windows")->as<json_array>().value) windows.insert(StringOf(window->as<json_object>(), "window"));
      return windows;
    }

    //A console of its own, started as the agent would; its window reports the cmd in it as its process. It is awaited
    //by its window, not by its banner's text: an earlier test's console may show the same text.
    static pair<string, uint32_t> StartConsole()
    {
      auto before = WindowIds();
      RunSucceeding(R"([{ "action": "Process.Run", "command": "conhost.exe", "shell": "None", "args": ["cmd.exe", "/d"], "async": true }])");
      return WaitForNewWindow(before);
    }

    //A window opened since the windows given, with its process; e.g. a new console, whose banner text an earlier
    //console may show too, so the text cannot tell that the new one is there.
    static pair<string, uint32_t> WaitForNewWindow(const set<string>& before)
    {
      auto deadline = chrono::steady_clock::now() + 10s;
      do
      {
        auto result = RunSucceeding(R"([{ "action": "Window.Enumerate" }])");
        for (auto& item : ResultAt(result, 0).at("windows")->as<json_array>().value)
        {
          auto& window = item->as<json_object>();
          if (!before.contains(StringOf(window, "window"))) return { StringOf(window, "window"), uint32_t(NumberOf(window, "pid")) };
        }
        this_thread::sleep_for(200ms);
      } while (chrono::steady_clock::now() < deadline);

      Assert::Fail(L"a new window should open");
    }

    //Runs the steps over the pointer recorder, which covers the session's screen, and returns what it received.
    static vector<json_object> RecordPointerInput(const string& steps)
    {
      auto folder = AppEnvironment().DriverExecutable().parent_path();
      auto record = folder / "PointerRecords" / format("{}.jsonl", chrono::system_clock::now().time_since_epoch().count());
      filesystem::create_directories(record.parent_path());

      //Paths with forward slashes need no escaping in JSON
      auto before = WindowIds();
      RunSucceeding(With(R"([{ "action": "Process.Run", "command": "%recorder%", "shell": "None", "args": ["%record%"], "async": true }])", {
        { "recorder", (folder / "SecondShell.PointerRecorder.exe").generic_string() },
        { "record", record.generic_string() } }));
      auto [window, pid] = WaitForNewWindow(before);

      auto result = Run(With(R"([{ "action": "Window.Focus", "window": "%window%" }, { "action": "Control.Wait", "duration": 300 }, )", { { "window", window } }) + steps.substr(1));
      RunSucceeding(With(R"([{ "action": "Control.Wait", "duration": 300 }, { "action": "Process.Kill", "pid": %pid% }])", { { "pid", to_string(pid) } }));
      Assert::IsFalse(IsError(result) || Structured(result).value.contains("error"), to_wstring(result->to_string().substr(0, 2000)).c_str());

      auto events = ReadPointerRecord(record);
      filesystem::remove(record);
      return events;
    }

    //That the session's screen keeps changing: a console opened by the agent shows in the next capture. Without OCR,
    //which depends on the wallpaper.
    static void AssertTheScreenFollows(const wchar_t* when)
    {
      auto before = FirstImageOf(RunSucceeding(R"([{ "action": "Capture.Screen" }])"));
      auto opened = RunSucceeding(R"([
        { "action": "Process.Run", "command": "conhost.exe", "shell": "None", "args": ["cmd.exe", "/d"], "async": true },
        { "action": "Control.Wait", "duration": 1500 },
        { "action": "Capture.Screen" }
      ])");
      Assert::IsTrue(FirstImageOf(opened) != before, format(L"the capture should show the new console {}", when).c_str());

      auto pid = to_string(uint32_t(NumberOf(ResultAt(opened, 0), "pid")));
      RunSucceeding(With(R"([{ "action": "Process.Kill", "pid": %pid%, "tree": true }])", { { "pid", pid } }));
    }

  public:
    TEST_CLASS_INITIALIZE(StartSession)
    {
      _probe = make_unique<McpProbe>();
      _probe->Initialize();

      //Signs in with the saved password, and accepts the driver started by RunOnce
      auto session = _probe->CallTool("Initialize-Session", R"({"existingSession": "Reset"})", 120s);
      Assert::IsFalse(IsError(session), to_wstring(session->to_string()).c_str());
      Assert::AreEqual(string("Ready"), StateOf(session));
    }

    //Also after a failure: logs the session off, and closes the host
    TEST_CLASS_CLEANUP(StopSession)
    {
      if (_probe)
      {
        _probe->CallTool("Shutdown-Session", "{}", 60s);
        auto state = StateOf(_probe->CallTool("Check-Session", "{}", 10s));
        _probe->Close();
        _probe.reset();

        Assert::AreEqual(string("Stopped"), state);
        Assert::IsFalse(ChildSessionApi().ChildSessionId().has_value(), L"the child session should be gone");
      }

      CloseHost();
    }

    TEST_METHOD(TheSessionKeepsWorkingWhateverTheWindowDoes)
    {
      HostWindow host;
      WINDOWPLACEMENT placement{ .length = sizeof(WINDOWPLACEMENT) };
      GetWindowPlacement(host.Handle(), &placement);

      ShowWindow(host.Handle(), SW_MINIMIZE);
      AssertTheScreenFollows(L"while the window is minimized");

      ShowWindow(host.Handle(), SW_RESTORE);
      SetWindowPos(host.Handle(), nullptr, 0, 0, 900, 600, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      AssertTheScreenFollows(L"after the window was resized");

      SetWindowPos(host.Handle(), nullptr, 60, 60, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      AssertTheScreenFollows(L"after the window was moved");

      SetWindowPlacement(host.Handle(), &placement);
    }

    TEST_METHOD(StopInterruptsTheAgentUntilControlIsGivenBack)
    {
      auto running = async(launch::async, [] { return Run(R"([{ "action": "Control.Wait", "duration": 20000 }])"); });
      this_thread::sleep_for(1s);

      HostWindow host;
      host.Click(L"Stop");
      auto result = running.get();
      auto& interrupted = Structured(result);
      Assert::AreEqual(string("UserInterrupted"), StringOf(interrupted, "error"));

      string message;
      Assert::AreEqual(string("AgentInputDisabled"), RunFailing(R"([{ "action": "Mouse.Move", "x": 10, "y": 10 }])", message), L"stopped, the agent is refused");

      host.Click(L"Give back control");
      RunSucceeding(R"([{ "action": "Mouse.Move", "x": 10, "y": 10 }])");
    }

    TEST_METHOD(TypedTextAppearsInTheCapture)
    {
      //Right after the sign-in, the Run dialog may take longer to open than the screen to look stable
      auto before = WindowIds();
      RunSucceeding(R"([{ "action": "Keyboard.Tap", "key": "R", "modifiers": ["Win"] }])");
      WaitForNewWindow(before);

      before = WindowIds();
      RunSucceeding(R"([{ "action": "Keyboard.Type", "text": "conhost.exe cmd.exe /d\n" }])");
      auto [console, pid] = WaitForNewWindow(before);

      RunSucceeding(With(R"([
        { "action": "Window.Focus", "window": "%window%" },
        { "action": "Keyboard.Type", "text": "echo Typed into the second session\n" },
        { "action": "Capture.WaitForText", "text": "Typed into the second session" }
      ])", { { "window", console } }));

      //The capture, not only the driver's own waits, shows it: the console's window, read as the waits read windows
      //(OCR of the whole screen is unreliable over a busy wallpaper, OcrOptions.md)
      auto capture = RunSucceeding(With(R"([{ "action": "Capture.Window", "window": "%window%" }])", { { "window", console } }));

      auto text = RecognizeText(FirstImageOf(capture));
      Assert::IsTrue(PhraseMatcher("Typed into the second session").IsIn(text), to_wstring(text).c_str());
    }

    TEST_METHOD(TheDriverRefusesTheUserSession)
    {
      auto driver = DriverProcessIdOf(_probe->CallTool("Check-Session", "{}", 10s));

      //A driver started in the user's session exits at once, and the child session keeps its own driver
      Assert::AreEqual(DWORD(1), RunDriverInThisSession());
      auto check = _probe->CallTool("Check-Session", "{}", 10s);
      Assert::AreEqual(string("Ready"), StateOf(check));
      Assert::AreEqual(driver, DriverProcessIdOf(check));
    }

    TEST_METHOD(CommandsReportTheirOutput)
    {
      auto result = RunSucceeding(R"([
        { "action": "Process.Run", "command": "Write-Output 'out ő'; [Console]::Error.WriteLine('err'); exit 3" },
        { "action": "Process.Run", "command": "echo %CD%& exit 7", "shell": "Cmd", "workingDirectory": "C:\\Windows" },
        { "action": "Process.Run", "command": "cmd.exe", "shell": "None", "args": ["/d", "/c", "echo", "a&b"] }
      ])");

      auto& powerShell = ResultAt(result, 0);
      Assert::AreEqual(3.0, NumberOf(powerShell, "exitCode"));
      Assert::IsTrue(StringOf(powerShell, "stdout").starts_with("out ő"), L"the output should be UTF-8");
      Assert::IsTrue(StringOf(powerShell, "stderr").starts_with("err"), L"errors should be text");

      auto& cmd = ResultAt(result, 1);
      Assert::AreEqual(7.0, NumberOf(cmd, "exitCode"));
      Assert::IsTrue(StringOf(cmd, "stdout").starts_with("C:\\Windows"), L"the command runs in its working directory");

      Assert::IsTrue(StringOf(ResultAt(result, 2), "stdout").starts_with("\"a&b\""), L"without a shell, & is an argument, not an operator");
    }

    TEST_METHOD(CommandsTimeOutWithTheirProcessId)
    {
      string message;
      Assert::AreEqual(string("Timeout"), RunFailing(R"([{ "action": "Process.Run", "command": "Start-Sleep 5", "timeout": 300 }])", message));
      Assert::IsTrue(message.find("keeps running") != string::npos, to_wstring(message).c_str());
    }

    TEST_METHOD(WindowsCanBeArranged)
    {
      auto window = StartConsole().first;
      auto result = RunSucceeding(With(R"([
        { "action": "Window.Focus", "window": "%window%" },
        { "action": "Window.Move", "window": "%window%", "x": 100, "y": 80 },
        { "action": "Window.Resize", "window": "%window%", "width": 800, "height": 500 },
        { "action": "Capture.Window", "window": "%window%" },
        { "action": "Window.Maximize", "window": "%window%" },
        { "action": "Window.Restore", "window": "%window%" },
        { "action": "Window.Minimize", "window": "%window%" },
        { "action": "Window.Restore", "window": "%window%" },
        { "action": "Window.Enumerate" }
      ])", { { "window", window } }));

      auto& capture = ResultAt(result, 3).at("image")->as<json_object>();
      Assert::AreEqual(800.0, NumberOf(capture, "width"), L"the capture shows the window's visible frame");
      Assert::AreEqual(500.0, NumberOf(capture, "height"));

      for (auto& item : ResultAt(result, 8).at("windows")->as<json_array>().value)
      {
        auto& info = item->as<json_object>();
        if (StringOf(info, "window") != window) continue;

        Assert::AreEqual(100.0, NumberOf(info, "x"));
        Assert::AreEqual(80.0, NumberOf(info, "y"));
        Assert::AreEqual(string("Normal"), StringOf(info, "state"));
        Assert::IsTrue(info.at("isForeground")->as<json_boolean>().value, L"a restored window gets the foreground back");
      }

      //Closed as with its X button; the console then ends cmd, and closes the window a moment later
      RunSucceeding(With(R"([{ "action": "Window.Close", "window": "%window%" }])", { { "window", window } }));
      auto isGone = false;
      for (auto attempt = 0; attempt < 20 && !isGone; attempt++)
      {
        isGone = !WindowIds().contains(window);
        if (!isGone) this_thread::sleep_for(100ms);
      }
      Assert::IsTrue(isGone, L"the window should be gone");
    }

    TEST_METHOD(ProcessTreesCanBeKilled)
    {
      auto result = RunSucceeding(R"([
        { "action": "Process.Run", "command": "cmd.exe", "shell": "None", "args": ["/d", "/c", "ping -n 60 127.0.0.1"], "async": true },
        { "action": "Control.Wait", "duration": 1000 }
      ])");
      auto root = to_string(uint32_t(NumberOf(ResultAt(result, 0), "pid")));

      auto pings = [&] {
        size_t count = 0;
        auto processes = RunSucceeding(R"([{ "action": "Process.Enumerate" }])");
        for (auto& item : ResultAt(processes, 0).at("processes")->as<json_array>().value)
        {
          auto& process = item->as<json_object>();
          if (to_string(uint32_t(NumberOf(process, "parentPid"))) == root && _stricmp(StringOf(process, "name").c_str(), "ping.exe") == 0) count++;
        }
        return count;
        };

      Assert::AreEqual(size_t(1), pings(), L"cmd should have started ping");
      RunSucceeding(With(R"([{ "action": "Process.Kill", "pid": %pid%, "tree": true }])", { { "pid", root } }));
      Assert::AreEqual(size_t(0), pings(), L"the tree should be gone");
    }

    TEST_METHOD(TheClipboardRoundTrips)
    {
      Pixels pixels{ 2, 1, { 255, 0, 0, 255, 0, 0, 255, 255 } };
      auto png = encode_base64(CaptureEncoder().Encode(pixels, nullopt, ImageFormat::Png).Data);

      auto result = RunSucceeding(With(R"([
        { "action": "Clipboard.Write", "content": [{ "format": "Text", "data": "Árvíztűrő" }, { "format": "Html", "data": "<b>Árvíztűrő</b>" }] },
        { "action": "Clipboard.Read" },
        { "action": "Clipboard.Read", "format": "Html" },
        { "action": "Clipboard.Write", "content": [{ "format": "Files", "data": ["C:\\Windows\\win.ini"] }] },
        { "action": "Clipboard.Read", "format": "Files" },
        { "action": "Clipboard.Write", "content": [{ "format": "Raw", "name": "SecondShell.Test", "data": "aGVsbG8=" }] },
        { "action": "Clipboard.Read", "format": "Raw", "name": "SecondShell.Test" },
        { "action": "Clipboard.Write", "content": [{ "format": "Image", "data": "%png%" }] },
        { "action": "Clipboard.Read", "format": "Image" }
      ])", { { "png", png } }));

      Assert::AreEqual(string("Árvíztűrő"), StringOf(ResultAt(result, 1).at("content")->as<json_object>(), "data"));
      Assert::AreEqual(string("<b>Árvíztűrő</b>"), StringOf(ResultAt(result, 2).at("content")->as<json_object>(), "data"));
      Assert::AreEqual(string("C:\\Windows\\win.ini"), ResultAt(result, 4).at("content")->as<json_object>().at("data")->as<json_array>().value.at(0)->as<json_string>().value);
      Assert::AreEqual(string("aGVsbG8="), StringOf(ResultAt(result, 6).at("content")->as<json_object>(), "data"));
      Assert::AreEqual(2.0, NumberOf(ResultAt(result, 8).at("image")->as<json_object>(), "width"));

      string message;
      Assert::AreEqual(string("ActionFailed"), RunFailing(R"([{ "action": "Clipboard.Read", "format": "Html" }])", message));
      Assert::IsTrue(message.find("PNG") != string::npos, L"the error lists what the clipboard has");
    }

    TEST_METHOD(ApplicationsPasteTheClipboard)
    {
      auto [window, client] = StartConsole();
      RunSucceeding(With(R"([
        { "action": "Clipboard.Write", "content": [{ "format": "Text", "data": "echo pasted into the session" }] },
        { "action": "Window.Focus", "window": "%window%" },
        { "action": "Keyboard.Tap", "key": "V", "modifiers": ["Ctrl"] },
        { "action": "Keyboard.Tap", "key": "Enter" },
        { "action": "Capture.WaitForText", "text": "pasted into the session" },
        { "action": "Process.Stop", "pid": %pid% }
      ])", { { "window", window }, { "pid", to_string(client) } }));
    }

    TEST_METHOD(WaitsTimeOutWithWhatTheyFound)
    {
      string message;
      Assert::AreEqual(string("Timeout"), RunFailing(R"([{ "action": "Capture.WaitForText", "text": "this never appears", "timeout": 1000 }])", message));
      Assert::IsTrue(message.find("The screen showed") != string::npos, to_wstring(message).c_str());

      //A corner of the wallpaper does not change
      RunSucceeding(R"([{ "action": "Capture.WaitForStable", "x": 1700, "y": 40, "width": 150, "height": 150 }])");
    }

    TEST_METHOD(DisplayChangesReachCaptures)
    {
      for (auto [width, height] : { pair{ 1280, 720 }, pair{ 1920, 1080 } })
      {
        auto display = _probe->CallTool("Set-Display", format(R"({{"display": {{"width": {}, "height": {}}}}})", width, height), 30s);
        Assert::IsFalse(IsError(display), to_wstring(display->to_string()).c_str());

        auto result = RunSucceeding(R"([{ "action": "Capture.Screen", "output": "File" }])");
        auto& image = ResultAt(result, 0).at("image")->as<json_object>();
        Assert::AreEqual(double(width), NumberOf(image, "width"));
        Assert::AreEqual(double(height), NumberOf(image, "height"));
      }

      //Only the scaling: the resolution stays
      for (auto scale : { 125, 100 })
      {
        auto display = _probe->CallTool("Set-Display", format(R"({{"display": {{"scale": {}}}}})", scale), 30s);
        Assert::IsFalse(IsError(display), to_wstring(display->to_string()).c_str());

        auto& settings = Structured(display).at("display")->as<json_object>();
        Assert::AreEqual(double(scale), NumberOf(settings, "scale"));
        Assert::AreEqual(1920.0, NumberOf(settings, "width"), L"what the change leaves out stays as it was");
        Assert::AreEqual(1080.0, NumberOf(settings, "height"));
      }
    }

    TEST_METHOD(TouchReachesApplicationsAsTouch)
    {
      auto events = RecordPointerInput(R"([
        { "action": "Touch.Tap", "id": 1, "x": 200, "y": 200 },
        { "action": "Touch.Press", "id": 2, "x": 400, "y": 300 },
        { "action": "Touch.Move", "id": 2, "x": 600, "y": 300, "duration": 200 },
        { "action": "Control.Wait", "duration": 600 },
        { "action": "Touch.Move", "id": 2, "x": 650, "y": 320 },
        { "action": "Touch.Release", "id": 2 },
        { "action": "Touch.Press", "id": 3, "x": 300, "y": 500 },
        { "action": "Touch.Press", "id": 4, "x": 500, "y": 500 },
        { "action": "Touch.Move", "id": 3, "x": 250, "y": 500, "duration": 200, "async": true },
        { "action": "Touch.Move", "id": 4, "x": 550, "y": 500, "duration": 200, "async": true },
        { "action": "Control.Join" },
        { "action": "Touch.Release", "id": 3 },
        { "action": "Touch.Release", "id": 4 }
      ])");

      auto downs = EventsOf(events, "touch", "down");
      auto ups = EventsOf(events, "touch", "up");
      Assert::AreEqual(size_t(4), downs.size(), (L"four fingers went down:\n" + Describe(events)).c_str());
      Assert::AreEqual(size_t(4), ups.size(), L"and four were lifted");
      Assert::IsTrue(IsAt(downs[0], 200, 200) && IsAt(downs[1], 400, 300) && IsAt(downs[2], 300, 500) && IsAt(downs[3], 500, 500), L"where they were put");
      Assert::IsTrue(IsAt(ups[0], 200, 200) && IsAt(ups[1], 650, 320), L"and lifted where they were");
      Assert::IsTrue(ranges::none_of(events, [](auto& event) { return BooleanOf(event, "canceled"); }), L"a finger held still is not dropped");

      //Both fingers in contact at once, with their own pointer IDs, moving apart
      Assert::IsTrue(NumberOf(downs[2], "id") != NumberOf(downs[3], "id"));
      Assert::IsTrue(IsAt(ups[2], 250, 500) || IsAt(ups[3], 250, 500), L"the left finger moved left");
      Assert::IsTrue(IsAt(ups[2], 550, 500) || IsAt(ups[3], 550, 500), L"the right finger moved right");
    }

    TEST_METHOD(TouchAndPenLandWhereToldWithDisplayScaling)
    {
      _probe->CallTool("Set-Display", R"({"display": {"scale": 150}})", 30s);
      auto events = RecordPointerInput(R"([
        { "action": "Touch.Tap", "id": 1000, "x": 1500, "y": 900 },
        { "action": "Pen.Tap", "x": 1300, "y": 800 },
        { "action": "Pen.Reset" }
      ])");
      _probe->CallTool("Set-Display", R"({"display": {"scale": 100}})", 30s);

      Assert::IsTrue(IsAt(EventsOf(events, "touch", "down").at(0), 1500, 900));
      Assert::IsTrue(IsAt(EventsOf(events, "pen", "down").at(0), 1300, 800));
    }

    TEST_METHOD(ThePenReachesApplicationsWithPressureAndTilt)
    {
      auto events = RecordPointerInput(R"([
        { "action": "Pen.Move", "x": 300, "y": 300 },
        { "action": "Pen.Move", "x": 320, "y": 300, "duration": 100 },
        { "action": "Pen.Press", "pressure": 0.3, "tiltX": 15, "tiltY": -10, "rotation": 30 },
        { "action": "Pen.Move", "x": 500, "y": 300, "duration": 200, "pressure": 0.9 },
        { "action": "Control.Wait", "duration": 600 },
        { "action": "Pen.Release" },
        { "action": "Pen.Tap", "x": 600, "y": 400, "barrel": true },
        { "action": "Pen.Tap", "x": 700, "y": 400, "eraser": true },
        { "action": "Pen.Reset" }
      ])");

      auto pen = EventsOf(events, "pen");
      auto downs = EventsOf(events, "pen", "down");
      Assert::AreEqual(size_t(3), downs.size(), L"a stroke and two taps");
      Assert::AreEqual(size_t(3), EventsOf(events, "pen", "up").size());
      Assert::IsTrue(ranges::none_of(events, [](auto& event) { return BooleanOf(event, "canceled"); }), L"a pen held still is not dropped");

      //Hovering before the stroke; pressure arrives as 0..1024
      Assert::IsFalse(BooleanOf(pen.front(), "inContact"), L"the pen hovers first");
      auto& stroke = downs[0];
      Assert::IsTrue(IsAt(stroke, 320, 300), L"it touches where it hovered");
      Assert::IsTrue(abs(NumberOf(stroke, "pressure") - 307) <= 2, to_wstring(stroke.to_string()).c_str());
      Assert::AreEqual(15.0, NumberOf(stroke, "tiltX"));
      Assert::AreEqual(-10.0, NumberOf(stroke, "tiltY"));
      Assert::AreEqual(30.0, NumberOf(stroke, "rotation"));

      //The last of the stroke: the pen held still at its end
      auto strokeEnd = pen | views::reverse;
      auto pressed = ranges::find_if(strokeEnd, [](auto& event) { return BooleanOf(event, "inContact") && IsAt(event, 500, 300); });
      Assert::IsTrue(pressed != strokeEnd.end(), L"the stroke reached its end");
      Assert::IsTrue(abs(NumberOf(*pressed, "pressure") - 922) <= 2, L"pressing harder");

      Assert::IsTrue(IsAt(downs[1], 600, 400) && BooleanOf(downs[1], "barrel"), L"the barrel button");
      Assert::IsTrue(IsAt(downs[2], 700, 400) && BooleanOf(downs[2], "eraser") && BooleanOf(downs[2], "inverted"), L"the eraser");
    }

    //Moves the cursor by (500, 200) in steps, and returns the motion games see of it.
    static pair<double, double> RecordMotion()
    {
      auto motions = EventsOf(RecordPointerInput(R"([
        { "action": "Mouse.Move", "x": 500, "y": 400 },
        { "action": "Mouse.Move", "x": 800, "y": 300, "duration": 200 },
        { "action": "Mouse.Click", "x": 1000, "y": 600 }
      ])"), "rawMouse");
      Assert::IsTrue(ranges::none_of(motions, [](auto& motion) { return BooleanOf(motion, "absolute"); }));
      Assert::IsTrue(motions.size() > 4, L"a move with a duration is made of steps");

      //All but the first, which depends on where the cursor was; exact only if the cursor is always where it was moved
      auto x = 0., y = 0.;
      for (auto& motion : motions | views::drop(1))
      {
        x += NumberOf(motion, "x");
        y += NumberOf(motion, "y");
      }
      return { x, y };
    }

    TEST_METHOD(MouseMovesReachGamesAsRelativeMotion)
    {
      Assert::IsTrue(RecordMotion() == pair{ 500., 200. });
    }

    TEST_METHOD(DisplayScalingDoesNotExaggerateMotion)
    {
      _probe->CallTool("Set-Display", R"({"display": {"scale": 150}})", 30s);
      auto [x, y] = RecordMotion();
      _probe->CallTool("Set-Display", R"({"display": {"scale": 100}})", 30s);

      //Windows multiplies the motion by the scaling; each step is rounded
      Assert::AreEqual(500 / 1.5, x, 10.);
      Assert::AreEqual(200 / 1.5, y, 10.);
    }

    TEST_METHOD(KeysReachGamesWithTheirScanCodes)
    {
      auto events = RecordPointerInput(R"([
        { "action": "Keyboard.Tap", "key": "F11" },
        { "action": "Keyboard.Tap", "key": "Left" },
        { "action": "Keyboard.Tap", "key": "NumPad4" },
        { "action": "Keyboard.Tap", "key": "RControlKey" }
      ])");

      struct { double VirtualKey, ScanCode; bool IsExtended; } expected[] = {
        { VK_F11, 0x57, false }, { VK_LEFT, 0x4B, true }, { VK_NUMPAD4, 0x4B, false }, { VK_CONTROL, 0x1D, true } };
      for (auto name : { "down", "up" })
      {
        auto keys = EventsOf(events, "rawKey", name);
        Assert::AreEqual(size(expected), keys.size());
        for (size_t index = 0; index < keys.size(); index++)
        {
          Assert::AreEqual(expected[index].VirtualKey, NumberOf(keys[index], "virtualKey"));
          Assert::AreEqual(expected[index].ScanCode, NumberOf(keys[index], "scanCode"));
          Assert::AreEqual(expected[index].IsExtended, BooleanOf(keys[index], "extended"));
        }
      }
    }

    TEST_METHOD(AFailedSequenceLiftsFingersAndThePen)
    {
      auto result = Run(R"([
        { "action": "Touch.Press", "id": 7, "x": 100, "y": 100 },
        { "action": "Pen.Press", "x": 200, "y": 100 },
        { "action": "Window.Focus", "window": "0x00000001" }
      ])");

      auto& released = Structured(result).at("releasedInput")->as<json_object>();
      auto& touchPoints = released.at("touchPoints")->as<json_array>().value;
      Assert::IsTrue(touchPoints.size() == 1 && touchPoints[0]->as<json_number>().value == 7, to_wstring(released.to_string()).c_str());
      Assert::IsTrue(BooleanOf(released, "pen"));

      RunSucceeding(R"([{ "action": "Touch.Tap", "id": 7, "x": 100, "y": 100 }, { "action": "Pen.Press", "x": 200, "y": 100 }, { "action": "Pen.Reset" }])");
    }
  };
}
