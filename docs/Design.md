# SecondShell

Second shell is a secondary interactive shell for Windows that allows AI agents to work with the desktop environment without disturbing the user.

## Features

- Screen capture: allows the AI agent to capture the current state of the desktop environment.

- Display management: allows the AI to resize the display, change the display resolution, and query display information.

- Input emulation: allows the AI agent to simulate user input, such as mouse clicks, single and multi-touch input, gamepad input and keyboard presses.

- Clipboard management: allows the AI agent to read from and write to the clipboard.

- Window management: allows the AI agent to manage windows, such as moving, resizing, minimizing, maximizing, and closing windows.

- Process management: allows the AI agent to start and stop processes, and wait for processes to complete.

- Observability: provides visual feedback to the user about input sequences and screen captures performed by the AI agent. It also provides a log of all actions performed by the AI agent.

- Manual input: allows the user to manually provide input to the second session, such as mouse clicks and keyboard presses, touch and gamepad input.

To provide good performance multiple inputs and screen captures may be performed in a single tool call. The AI agent can request an action sequence consisting of various inputs and screen captures with timing information.

## Architecture

SecondShell is built on two Windows features (see Findings.md): **child sessions**, a second session of the same user on the same machine, and the in-box **Remote Desktop ActiveX control** (`mstscax.dll`), which connects to the child session over a local loopback.

The solution consists of three executables and a shared library. Both builds (portable and MSIX) ship the same binaries.

| Component | Runs in | Purpose |
|---|---|---|
| `SecondShell.exe` | User's session | The host: the SecondShell window. Owns the RDP connection (in a separate hidden window, see Session display), signs in, manages the session lifecycle and display settings, shows the session using frames from the driver, draws the visualization overlay, and enforces read-only mode and the Stop button. Even without AI, the user can use it to work in the second session. Single instance. Also performs machine-wide setup when started elevated with `--setup` (see Setup and repair). |
| `SecondShell.Mcp.exe` | User's session | stdio MCP server started by the AI client. Translates tool calls into requests to the host. Short-lived: when the AI client restarts it, it reconnects to the running host, and the session is unaffected. Starts the host if it isn't running. |
| `SecondShell.Driver.exe` | Child session | No visible UI. Performs all actions inside the session: input, capture, windows, processes, clipboard, OCR. It has a hidden message window for clipboard monitoring, and is per-monitor DPI-aware (v2) so that its coordinates are session pixels. |
| `SecondShell.Common.dll` | (all) | Shared code: the pipe protocol, data structures, and the build-specific settings (see Deployment). |

```
AI client ──stdio──► SecondShell.Mcp.exe ──pipe──► SecondShell.exe (host window) ──RDP──► child session
                                                          ▲                                   │
                                                          └──────────────pipe───── SecondShell.Driver.exe
```

**All requests go through the host.** The MCP server never talks to the driver directly, so the host sees every action before it is executed. This is what makes the overlay complete and the Stop button reliable.

### Working without focus

SecondShell must work while the user is working in other applications. It must never need its window to be in the foreground, and never take focus from the user. All agent actions are performed by the driver inside the child session, which doesn't depend on the host window's state (verified for capture and `SendInput` with the RDP window hidden, see Findings.md 2.5). The driver itself is started by Windows as a startup app, so starting it doesn't need focus either (see Starting the driver).

### Session display

The RDP control only keeps the session alive; it is not what the user sees.

- The RDP control lives in its **own hidden window**, separate from the visible SecondShell window. Its window is never shown and never minimized. Minimizing the RDP window stops the session from drawing, so captures fail (Findings.md 2.5), but hiding it or moving it off-screen does not.
- The **driver captures the session** (`Windows.Graphics.Capture`) and passes the frames to the host. Within the GPU this uses shared textures; the host draws them into its own DirectX swap chain.
- The host draws the **visualization overlay** into the same swap chain, so there is no separate overlay window and no airspace problem between the RDP control and the UI.
- The visible SecondShell window can be minimized, resized or moved freely without affecting the session.
- In interactive mode, the user's mouse and keyboard input in the SecondShell window is forwarded to the driver, which injects it with `SendInput`. The RDP control's own input handling is not used.

To verify: frame transport between sessions with `Windows.Graphics.Capture` and shared textures (the tests so far used GDI captures written to files), and the latency of interactive mode.

### Session lifecycle

- **Start**: the host connects to the child session. If a disconnected child session already exists (e.g. after a host crash), the connection resumes it with its apps still running. The host reports this, and the user or `Initialize-Session` chooses whether to keep it or reset it: without an `existingSession` policy, the window asks the user. Resuming is not supported yet (the driver of that session exited with its host), so the choice is Reset or Cancel.
- **End**: disconnecting does not reliably end a child session; it can stay alive, disconnected, indefinitely (Findings.md 2.3). The host therefore always logs the session off explicitly (`WTSLogoffSession`, no elevation needed) when the window is closed, on `Shutdown-Session`, and when resetting.
- **Startup apps**: the child session is a full logon of the same user, so the user's startup apps run in it a second time (e.g. sync clients, media servers, torrent clients). This is accepted and documented. Apps that conflict with themselves (fixed ports, exclusive data files) are the user's to configure.
- **Shared app state**: apps started in the child session see the user's own app state, and may write to it. For example, Notepad restores the user's open tabs (including unsaved ones) in the child session and saves window state back to the shared profile (Findings.md 2.10). The agent must treat such apps as working on the user's real data.

### Starting the driver

A process in the user's session cannot start a process in another session without SYSTEM privileges. Instead, the host lets Windows start the driver at the child session's logon, using a **`RunOnce` entry**: Windows runs it at the user's next logon and deletes it. The user's own session is already logged on, so the next logon of the user is the child session's. No elevation, keystrokes or focus are needed (verified: started 12 s after sign-in with the RDP window hidden, and the entry was consumed, Findings.md 2.8).

**Startup task (packaged, as built):** the package declares a startup task for the driver (`windows.startupTask`, `SecondShellDriver`, enabled in the manifest, declared under the host's app since an app sees only its own startup tasks, and starting `SecondShell.Driver.exe`), which Windows runs at every sign-in of the user with the startup apps, and removes with the package; SecondShell neither registers nor removes it. Measured here: 6–20 s after sign-in (`Ready` in 13–29 s); it runs in the same queue of Explorer's as `RunOnce`, just before the user's `RunOnce`, which took 20–74 s on a busier day, so Settings, General has **Faster session start**: on, the sign-in task below starts the driver too, and the host keeps whichever driver says hello first (the other is refused and exits). If the user turns the startup task off in Task Manager, the sign-in task starts the driver whatever the setting. The driver exits at once wherever no host listens, whatever started it (the startup task passes no arguments).

**Sign-in task (portable; packaged with Faster session start, as built, 2026-11-11):** while the host runs, a per-user scheduled task, `SecondShell driver (<domain> <user>)`, starts `SecondShell.Driver.exe --logon` at every sign-in of the user. Task Scheduler starts it as the session signs in, not after Explorer's startup programs: the driver was accepted 3 s after sign-in and `Initialize-Session` returned in 6–9 s, where `RunOnce` took 20–74 s (Findings.md 2.16).

- **Lifetime**: the host registers the task (or updates its path) as it starts, and removes it as its window closes, so nothing is left once SecondShell is closed or uninstalled. An MSIX uninstall can remove only what the manifest declares and runs no code; a declared startup task (`windows.startupTask`, WinRT `StartupTask`) would go with the package, but Explorer runs it in the same slow queue as `RunOnce`. After a crash, or an uninstall while SecondShell is open, the task stays until the next start replaces it; without a host it starts nothing.
- **No elevation**: a logon trigger for the user's own account, running with their limited token (`TASK_LOGON_INTERACTIVE_TOKEN`), in the root task folder (other folders need administrator rights); parallel instances, no time limit, also on battery, normal priority (Task Scheduler's default is below normal).
- **Other sessions**: with `--logon` the driver exits at once, without logging, if no host's pipe exists; in the session the host runs in (the user's own) it exits as it connects (0.1 s); the host's session guard refuses any session that is not the child session it expects.
- **Timing**: the driver waits until its session's input desktop is `Default`, the user's desktop (about 3 s; at most 60 s): capturing the screen while Windows still shows its sign-in desktop blocks. Then it says hello, so `Ready` means the screen can be captured. The host may still be waiting for the RDP control to report the sign-in: it holds a driver's hello up to 20 s until it knows which child session to expect.
- **Fallback**: if Task Scheduler refuses the task (e.g. by policy), the `RunOnce` entry below starts the driver, later.

The `RunOnce` entry, the fallback (and the only method before):

1. Just before connecting to a **new** child session, the host writes the per-user `RunOnce` entry `HKCU\Software\Microsoft\Windows\CurrentVersion\RunOnce\SecondShellDriver` = the absolute path of `SecondShell.Driver.exe`.
2. Windows starts the driver during the child session's logon and deletes the entry.
3. The host waits for the driver to connect to its pipe and pass the session guard. If it doesn't within the timeout of `Initialize-Session` (default 3 minutes, as the driver starts with the user's startup programs, which can take more than a minute), the host reports an error.
4. If the connection fails before logon, or **resumes an existing session** (no new logon happens, and the driver started at that session's logon is normally still running), the host deletes the unconsumed entry.

Compared with a permanent `Run` entry (also verified, Findings.md 2.8), `RunOnce` doesn't start the driver at the user's normal logons, doesn't appear in Task Manager's startup list, and can't be disabled there by accident. If the host crashes between writing the entry and the logon, the entry runs at the user's next normal logon instead; the session guard makes the driver exit immediately there, and the host deletes any leftover entry on its next start.

- **Driver crash**: the host resets the session (log off, write the entry, connect again), and the driver starts at the new logon. This loses the session's state, which is acceptable for a crash.
- **MSIX build**: HKCU writes from a packaged app are redirected into the package (see Deployment), so Explorer may not see the entry. *To verify*; the fallbacks are writing it from a process outside the package context, or a startup task declared in the manifest (which would behave like a permanent `Run` entry).

Two other methods were examined and are not used (Findings.md 2.6, 2.7):

- Typing the launch command (Win+R) into the session through the RDP control works, but only while the RDP window is active, which conflicts with Working without focus.
- COM activation in the child session (`Session:<id>!clsid:{...}`, as the Windows Simulator does) starts the server in the caller's session when it is registered per user. It probably needs a machine-wide registration, i.e. elevation.

### Session guard

Every SecondShell program that runs in the child session (the driver) must make sure, before doing anything else, that it is running in the child session the host expects:

1. On start, the driver connects to the host's pipe. If there is no host pipe, e.g. at a normal logon of the user's own session, it exits immediately.
2. The host checks the client's session ID (`GetNamedPipeClientSessionId`) against the current child session ID. If they differ, it tells the driver to exit, and the driver exits immediately.
3. Only after the host has accepted it does the driver touch input, the screen or the clipboard.

This prevents a misdirected start from moving the user's real mouse or showing windows on the user's desktop. That happened once in testing, with COM starting a test program in the user's session (Findings.md 2.7). The same guard, based on a file instead of the pipe, was verified with test programs started both by COM and as a startup app.

### Working while the screen is locked

While the user's own session is locked or disconnected, Windows stops all input to its child session: injected mouse, keyboard, touch and pen input is dropped or refused, for the user's account and for SYSTEM alike, although the child session still reports itself unlocked and captures keep working (Findings.md 2.17). An agent working while the user is away would lose its input at the first lock.

With **Keep working while the screen is locked** on (Settings, General; off by default), SecondShell keeps the user's session unlocked behind the lock screen while the agent's session runs:

- **Lock**: when the user's session locks, or is disconnected, at the PC, SecondShell waits 5 s (a lock taken back at once changes nothing), then signs the user's session in again through Remote Desktop to `127.0.0.2`, this PC itself, with the saved password. Windows moves the session off the PC's screen, which keeps showing the lock screen, and unlocks it; the agent's input works again within seconds.
- **Out of sight**: the connection is the RDP ActiveX control inside SecondShell, in a window that is never shown, like the child session's connection: no window, taskbar button or dialog, also when the connection ends. It uses the main display's size and scaling, so the user's windows keep their places as far as possible, and sound keeps playing on the PC. Auto-reconnect is off: the control never takes the session back by itself.
- **Return**: when the user signs in at the PC, Windows moves the session back to the screen and ends the connection, which SecondShell then releases. Only a lock after the user has unlocked at the PC starts it again; its own connection's lock and unlock, and the brief lock while the user signs back in, do not.
- **Lost connection**: if the connection ends while the user is still away, or cannot start, SecondShell tries again after 15 s, up to 3 times. Without a saved password, or with Remote Desktop turned off on the PC, it does nothing, and the log says why.
- **Off**: turning the setting off, or the agent's session ending, ends the connection, which leaves the user's session disconnected and locked.
- **The agent waits instead of failing**: while input is `Resuming`, an input step waits until input is back, at most 20 s and within the sequence's timeout; an input step refused during a switch runs again after it, a few times, half a second apart (when the user signs in at the PC, Windows reports the session unlocked about 2 s before it takes input). Steps other than input never wait. Measured, the switch takes about 11 s (Findings.md 2.17), so the agent sees a slower sequence, not an error.
- **The agent is told**: an input action that cannot wait it out, because input is `Unavailable` (the setting is off and the user is away) or did not come back within 20 s, fails with `InputUnavailable`, and its message says why. `Check-Session` reports `isUserPresent` (false: the PC is unattended) and `input` (`Available`, `Resuming` or `Unavailable`).
- **Requirements**: Remote Desktop allowed on the PC (Settings says so when it is not), and the saved password.

**Security**: the PC's screen stays locked throughout, so nobody at the PC can use the session without signing in. But while the user is away their session is unlocked, reachable only through the connection inside SecondShell, and SecondShell uses the saved password to unlock it whenever the user locks the PC. That is why it is off by default; on a managed PC the organization's policy decides whether it is acceptable. Policies that end idle Remote Desktop sessions end this connection too.

### Telling the agent what changed

MCP clients do not show the model notifications that arrive between tool calls, so the agent hears about changes with its next call instead. Every response of `Initialize-Session`, `Check-Session` and `Run-Sequence` carries what changed since the agent's previous call:

- **`events`**: each with its local `time`, an `event` and a `message` that says what it means for the agent: the user took control (`ControlTaken`), stopped the agent (`AgentStopped`) or gave control back (`ControlReturned`); input paused while the session is kept unlocked behind the lock screen (`InputPaused`), stopped until the user signs in (`InputUnavailable`) or is back (`InputAvailable`); the user left the PC (`UserLeft`) or came back (`UserReturned`). Each MCP connection reads the events after its previous call, from when it connected; the host keeps the last 100.
- **`newWindows`**: the windows of the session that were not there at the previous call, dialogs and windows of other programs included, as `Window.Enumerate` with `all` lists them. They are the agent's own windows and dialogs, but also prompts nobody answers otherwise, e.g. endpoint protection asking about a new program, which would time out and block it (seen with Trend Micro Apex One). The first call of a connection, and the first after a session started, only learns which windows there are.
- **Waiting for control**: `Check-Session` with `waitForControl` (milliseconds) waits until the agent may send input again: the user gave control back and input reaches the session. The `AgentInputDisabled` message and the `ControlTaken`/`AgentStopped` events point to it. Waits beyond a minute take several calls, as clients give up on long ones.

## MCP tools

- `Initialize-Session`: initializes a new session and starts the second shell process. Display settings and capture settings (see `Configure-Capture`) can be specified, otherwise the defaults will be used. Waits until the login is complete, or until its timeout expires (default 3 minutes).

- `Check-Session`: checks the status of the current session and returns information about the session, such as whether it is active, the display settings, and the process ID of the second shell process. Normally it can be assumed after initialization that the session is active, and running a sequence will check the session status anyways and return an error if the session is not active. It also reports `isUserPresent` (the user's own session is unlocked on the PC's screen; false: the PC is unattended), `input`: `Available`, `Resuming` (the user's session locked and is being kept unlocked behind the lock screen: input steps wait the few seconds that takes) or `Unavailable` (until the user signs in again; see Working while the screen is locked), and `control`: `Agent`, `User` (the user took control) or `Stopped`. With `waitForControl` it first waits until the agent may send input again (see Telling the agent what changed).

- `Shutdown-Session`: closes the current session and terminates the second shell process.

- `Run-Sequence`: performs a sequence of actions, this is the main tool used by the AI agent to perform input simulation and screen capture. Its description gives a few examples of steps: agents rebuild calls from memory after their context is compacted, and guessed property names were most of the failed calls in practice.

The server's instructions also say that the user may watch, take control or stop the agent, and that applications in the session render at most at its compose rate, about 30 to 40 frames per second (Findings.md 2.13), so performance checks there are not misread.

- `Set-Display`: sets the display resolution and other display settings (resolution, scaling, orientation); settings left out stay as they are. Returns once captures show the new size.

- `Get-Display`: gets the current display settings and information.

- `Configure-Capture`: sets the session's capture defaults: the capture resolution (see `"resolution"` under Capture output), the default format, and the maximum number of inline captures per sequence. Capture actions may override the resolution and format individually.

All tools that wait for something have a timeout with a sensible default, which the caller may override. When a timeout expires the tool returns a `Timeout` error (see Errors and timeouts).

## Input simulation

### Basics

Inputs are defined as a sequence of actions, which are executed in order. Each action is represented as a JSON object with an `"action"` field specifying the type of action, and additional fields specifying the parameters for that action. Action names and enum values (e.g. `"Left"`, `"inline"`) are case-insensitive; the tool schema lists enum values in PascalCase. Unknown properties are rejected, so typos are reported instead of ignored. Every problem is reported at once: all invalid steps, each on a line of its own with all of its problems (unknown properties with the valid ones, missing and invalid values), and then no step runs, so the agent fixes them in one round trip. Guessed names are not accepted as aliases; the descriptions say what to use instead (e.g. key `A` with modifiers `["Ctrl"]` for `Ctrl+A`, `resolution` for a smaller capture, `Mouse.Press`, `Mouse.Move` and `Mouse.Release` for a drag).

Actions are normally executed sequentially. Most actions require no duration setting, instead a default duration is used, so the system may register the input and process it. 

Some actions, such as mouse movement, may require a duration setting to specify how long the action should take. The duration is specified in milliseconds. For now the animated value is linear, but in the future it may be possible to specify different easing functions.

Any action which has a duration setting may be executed asynchronously, by specifying `"async": true` in the action object. In this case the action will be executed in parallel with the next actions until it is completed.

### Input injection

The driver injects all input inside the child session with **`Windows.UI.Input.Preview.Injection.InputInjector`** (WinRT). One API covers every device SecondShell supports, and applications receive the input through the same pipeline as real input:

| Device | `InputInjector` methods | Status |
|---|---|---|
| Keyboard | `InjectKeyboardInput` | Verified unpackaged in the child session (Findings.md 2.9): Unicode text (`InjectedInputKeyOptions.Unicode`, layout-independent, typed `ÁÉŐŰ` correctly into Notepad) and virtual keys (Ctrl+S, Ctrl+W). |
| Mouse | `InjectMouseInput` | Verified: absolute move in session pixels, all buttons and both wheels (Findings.md 2.14). |
| Touch | `InitializeTouchInjection`, `InjectTouchInput`, `UninitializeTouchInjection` | Verified in the child session: tap, drag, multi-touch, as `WM_POINTER` touch input (Findings.md 2.14). The contact rectangle is in absolute screen pixels. |
| Pen | `InitializePenInjection`, `InjectPenInput`, `UninitializePenInjection` | Verified in the child session: hover, pressure, tilt, rotation, barrel button, eraser (`Inverted` + `Eraser`) (Findings.md 2.14). |
| Gamepad | `InitializeGamepadInjection`, `InjectGamepadInput`, `UninitializeGamepadInjection` | **Deferred.** From an unpackaged process the injected controller is not seen by Windows.Gaming.Input, XInput or GameInput (Findings.md 2.15). Options for later: a packaged build with `inputInjectionBrokered`, or a virtual controller driver (elevation to install). The gamepad actions below are kept as the target design. |

`InputInjector.TryCreate()` works unpackaged, although the API is documented as needing the restricted capability `inputInjectionBrokered`, and it is still in the `Preview` namespace. Both could change in a future Windows version. The driver therefore keeps its injection code behind one internal interface, with the Win32 APIs as a fallback if `TryCreate()` ever fails:

- mouse and keyboard: `SendInput` (also verified in the child session, Findings.md 2.5);
- touch and pen: `CreateSyntheticPointerDevice` + `InjectSyntheticPointerInput` (Windows 10 1809+);
- gamepad: no Win32 equivalent.

Limits that apply to all injected input:

- **Elevated applications**: Windows blocks injected input from a non-elevated process to windows of elevated processes (UIPI). The agent can therefore not operate applications running as administrator, nor UAC prompts (which appear on the secure desktop). Lifting this would need a signed `uiAccess` build installed under Program Files, which conflicts with the portable build; not planned.
- **Detectable**: injected mouse and keyboard input is marked as injected. A few applications (e.g. games with anti-cheat) detect or ignore it.

### Coordinates

All coordinates, sizes and regions in actions and results are in **session pixels**: physical pixels of the child session's desktop, with (0, 0) at its top-left corner. This applies regardless of the session's DPI scaling, the size of the SecondShell window, and the resolution of captures. When a capture is returned at a lower resolution than the session, its result reports the scale factor, so positions seen in the image can be converted back to session pixels.

### Errors and timeouts

- **Description**: `Run-Sequence` takes an optional `"description"`, what the sequence does in a few words ("Opening the settings"), which the status bar and the log show to the user.
- **Run until failure**: `Run-Sequence` executes actions in order until one fails, then stops. The result contains the results of all completed actions (including captures already taken), the index of the failed action, an error code and a message.

- **Input state after failure**: when a sequence stops early, all inputs are released as by `Control.Reset` (held mouse buttons, keys, touch points, the pen and gamepad buttons; gamepad sticks and triggers return to rest), and the result reports what was held, so the agent knows the state it left the session in.

- **User interruption**: if the user presses "Stop" or switches the window to interactive mode, the running sequence stops with a `UserInterrupted` error. Until the user gives control back, all further sequences fail immediately with `AgentInputDisabled`; `Check-Session` with `waitForControl` waits for control to come back, and the next response's `events` say when it did.

- **Timeouts**:
  - `Run-Sequence` accepts a master `"timeout"` for the whole sequence (default 60 seconds).
  - Every action that waits for something (`Process.WaitForProcess`, `Capture.WaitForText`, synchronous `Process.Run`, etc.) accepts its own `"timeout"` (default 10 seconds).
  - Session tools (`Initialize-Session`, `Shutdown-Session`, etc.) have default timeouts too.
  - Whichever timeout expires first stops the sequence with a `Timeout` error.
  - **The AI client's own timeout**: clients give up on a tool call after a while, often a minute, whatever the sequence's timeout. The tool description says so, and suggests starting longer work in the background (`Process.Run` with `async`) and checking on it with short sequences. While a step runs long, the host reports progress whenever nothing has been reported for 20 s, just often enough for clients that reset their timeout on progress; short sequences report only their completed steps. A call the client gives up on is cancelled (`notifications/cancelled`, or its connection closing), and the cancellation reaches the host, which stops the sequence and releases what it held, so its later steps never run.

- **Error codes**: `SessionNotActive`, `UserInterrupted`, `AgentInputDisabled`, `Timeout`, `InvalidArgument` (e.g. unknown window ID or coordinates outside the screen), `ActionFailed` (the action itself failed; the message has the details), `SetupRequired`, `InputUnavailable` (Windows refused an input action because the user's own session is locked, and input is not coming back within seconds; the message says why, see Working while the screen is locked).

### Control

- `{ "action": "Control.Wait", "duration": durationMS }`: **Wait**: waits for the specified duration in milliseconds before executing the next action.

- `{ "action": "Control.Join" }`: **Join**: waits for all asynchronous actions to complete before executing the next action.

- `{ "action": "Control.Reset" }`: **Reset**: cancels any pending asynchronous actions and releases all inputs on all devices: mouse buttons, keys, touch points, the pen (lifted and out of range), gamepad buttons, and gamepad sticks and triggers back to their rest positions. It does not move the mouse cursor. Equivalent to running every device's `Reset` action.

### Process management

- `{ "action": "Process.Run", "command": command, "shell": "PowerShell/Pwsh/Cmd/None", "args": [arg], "workingDirectory": path, "async": true/false, "timeout": timeoutMS }`: **Run**: executes a command inside the child session.
  - `shell` selects how `command` is interpreted: `PowerShell` (default, Windows PowerShell), `Pwsh` (PowerShell 7, if installed), `Cmd`, or `None`. The default shell can be changed in the SecondShell settings.
  - Without `args`, `command` is a command line for the shell. With `args`, or with `None`, `command` is the program to run and `args` its arguments, each passed as it is, never parsed by the shell: An executable runs as itself (Windows PowerShell would drop double quotes inside the arguments); anything else goes through the shell: PowerShell runs `& 'program' 'arg' ...` (so the program may also be a script or a cmdlet), Cmd runs `"program" arg ...`. (Earlier, `args` went to a PowerShell script block as `$args`, so `cmd.exe` with `/c ...` started interactively and ignored them.)
  - Packaged (Store) apps start through their execution alias, with `workingDirectory` set to the package folder, as some load files relative to it; there is no action of its own for them.
  - **With output** (`"async": true, "output": true`): for programs that keep running and write a log, e.g. a development server. The program gets no window; both of its output streams are collected as they arrive, in one stream (decoded from UTF-8, or the console's OEM code page if it is not UTF-8), and its input is a pipe the agent writes to. The result has `outputFile`, where the output goes.
    - **Files**: `Output\<time>-<pid>-<program>.log` in the data folder; past the part size (Settings, default 100 MB) the output goes on in `….2.log`, `….3.log`. So a verbose tool fills files, not memory.
    - **Memory**: the driver keeps the last 1 MB of each output, which reads and waits use; older output is read from the files. It keeps the 20 most recent ended processes, for reading after the exit.
    - **Offsets** count the bytes of the UTF-8 output from its start, both streams together; every read returns `next`, the offset to read on from.
    - **Colors**: many tools color their output only for a terminal, so these programs get `FORCE_COLOR=1`, `CLICOLOR_FORCE=1`, `CARGO_TERM_COLOR=always` and `PY_COLORS=1` (unless already set). The files keep the escape codes; the agent gets text without them (`Process.ReadOutput`, `Process.WaitForOutput`, which also matches across colors), and the user sees the colors in the Processes flyout. No pseudo-console: programs that redraw (progress bars) would need a terminal emulator.
  - **Storage limit**: captures and output files together take at most the storage limit (Settings, default 1 GB); beyond it the oldest files are deleted, at the start and every 10 minutes. Files in use stay. The days-based capture retention applies as before.

- `{ "action": "Process.ReadOutput", "pid": pid, "tail": lines, "from": offset, "maxBytes": bytes }`: **Read output**: of a process started with output: by default its last 50 lines; with `from`, the output from that offset on (from the files if it is no longer in memory), at most `maxBytes` (default 16 KB; `truncated` when more follows). Also says whether it is running, and its exit code.

- `{ "action": "Process.WaitForOutput", "pid": pid, "text": text, "from": offset, "timeout": timeoutMS }`: **Wait for output**: until a line of the output contains the text, ignoring case, e.g. "Listening on". By default also the output written before the wait, as far as it is in memory, so a line printed before the step began counts. Returns that line and `next`. Fails at once if the process exits first, and on timeout, with the last lines in the message.

- `{ "action": "Process.WriteInput", "pid": pid, "text": text, "close": true/false }`: **Write input**: text to the process's input, as UTF-8; `close` ends the input afterwards, which tells many programs that nothing more comes.

- **The user sees the output live**: the status bar's **Processes** button shows the number of the agent's processes running. Its flyout lists them (newest first, running or with their exit code), with the output files of this run's earlier ones below (like the log, it starts empty with SecondShell; older files stay in the output folder); filters (All, Running, Finished) and search narrow the list. It shows the selected one's output as it arrives, or the end of an earlier one's file (see UIDesign.md, Processes flyout).
  - `workingDirectory` is optional; default is the user's profile folder.
  - Synchronous (default): waits for the process to exit, then returns its exit code and its output and error streams. Each stream is truncated to 64 KB, and the result says if it was. If `timeout` (default 10 seconds) expires, the sequence stops with a `Timeout` error; the process keeps running and its PID is reported, so it can be stopped or killed.
  - Synchronous runs have no window and an empty input stream, so they suit commands, not programs to interact with.
  - Asynchronous (`"async": true`): starts the program as Explorer would and returns its PID immediately; it keeps running in parallel with the next actions, and `Control.Join` does not wait for it. Console programs get a window of their own, and nothing is redirected, so the output is not collected. Use this for GUI applications, which otherwise block until they are closed, and for consoles to interact with. With `shell` `None` the PID is the program's own; with a shell it is the shell's. `Process.WaitForProcess` waits for it later.

- `{ "action": "Process.Stop", "pid": pid, "timeout": timeoutMS }`: **Stop process**: asks the process to exit gracefully, like a user would: its windows receive a close request (as when clicking X), and console processes receive Ctrl+C. The application may still ask for confirmation (e.g. to save changes). Waits up to `timeout` (default 10 seconds) for the process to exit and returns its exit code. If it hasn't exited by then, the sequence stops with a `Timeout` error; use `Process.Kill` to force it.

- `{ "action": "Process.Kill", "pid": pid, "tree": true/false }`: **Kill process**: terminates the process immediately, without giving it a chance to save or clean up. With `"tree": true` its child processes are terminated as well (default false). Returns once the process has exited.

- `{ "action": "Process.WaitForProcess", "pid": pid, "timeout": timeoutMS }`: **Wait for process**: waits for the specified process to complete before executing the next action, and returns its exit code. The PID of the process can be obtained from a previous `Process.Run` action. The timeout is the maximum time to wait for the process to complete, default is 10 seconds.

- `{ "action": "Process.Enumerate" }`: **Enumerate processes**: returns a list of all running processes with their PIDs, names, and other relevant information, such as CPU/GPU/RAM/disk/network utilization.

### Screen capture

#### Capture output

All capture actions share these optional fields:

- `"tag"`: a label for the capture, returned with it in the result. Default: the index of the capture in the current sequence.

- `"output"`: where the capture goes:
  - `"inline"` (default): returned as MCP image content in the `Run-Sequence` result. This is the only form the model can see directly, so it is the default for the usual act-then-look loop.
  - `"file"`: saved to disk. The result contains the file path and the image dimensions instead of the image. Use for evidence, baselines, and high-volume captures (e.g. animations) that would fill the agent's context if returned inline.
  - `"both"`: returned inline and saved to disk.

- `"path"`: the file path for `"file"` / `"both"`. Default: `%LOCALAPPDATA%\SecondShell\Captures\<session>\<sequence>-<step>-<tag>.<ext>`. Old session folders are cleaned up automatically. The child session shares the file system with the user's session, so saved paths are also valid for the AI client's own file tools.

- `"format"`: `"png"` (default) or `"jpeg"`. Inline captures are always PNG: with Claude, an image's token cost depends on its pixel size, not its file size, and PNG keeps text sharp. JPEG is only useful to save disk space for files. The default can be changed with `Configure-Capture`.

- `"resolution"`: `{ "width": w, "height": h }`, the maximum size of the capture. The captured image is downscaled to fit within it, keeping its aspect ratio, and is never upscaled. The default comes from `Initialize-Session` / `Configure-Capture`; if neither sets it, captures are at full session resolution. The result reports the resulting scale factor (see Coordinates). To save context, prefer capturing a smaller area (`Capture.Window`, `Capture.Region`) over a lower resolution, which makes text harder to read.

A sequence returns at most 4 inline captures (configurable). Further captures marked `"inline"` are saved to file instead, and their result says so. This stops a runaway sequence from flooding the agent's context.

#### Capture actions

- `{ "action": "Capture.Screen" }`: **Capture screen**: captures the whole desktop of the session.

- `{ "action": "Capture.Window", "window": windowId }`: **Capture window**: captures a single window, given by ID or by `title`, `processName` or `pid` as for the window actions. If none is set, the active window is captured.

- `{ "action": "Capture.Region", "x": x, "y": y, "width": width, "height": height }`: **Capture region**: captures the specified rectangle of the screen.

- `{ "action": "Capture.WaitForText", "text": text, "interval": intervalMS, "timeout": timeoutMS }`: **Wait for text**: waits for the specified text to appear on the screen before executing the next action. The text is specified as a string. The interval is the time in milliseconds between checks, default is 250 milliseconds. The timeout is the maximum time to wait for the text to appear, default is 10 seconds. This relies on UI Automation and OCR to detect the text on the screen, so it may not be 100% accurate. How it searches (OcrOptions.md, Decided design for text waits):
  - **Matching** is forgiving: both sides are normalized (Unicode compatibility forms, case, spacing, look-alikes such as 0 / O, 1 / l / I and rn / m), lines are rebuilt from the words' positions (OCR engines do not keep a reliable reading order) and joined, so a phrase may wrap, and about a fifth of the phrase's characters may differ (none for phrases of up to five characters).
  - **At the start, a quick search** of every window: the text it exposes to UI Automation (TextPattern for consoles and editors, names and values elsewhere), and Windows OCR on its crop. Then a **thorough pass** over the whole screen in the background: overlapping bands 300 pixels tall, upscaled 1.5x, on a low-priority thread.
  - **Then, at each interval**, the quick search on the windows which changed, and every 1.5 seconds, if anything changed since, the thorough pass again. What changed comes from the capture's dirty regions (Windows 11 24H2 and later), or else from comparing the screen's tiles. Only the lines which changed are read again: each change grows to its window's or band's width and about a line above and below. A static screen costs nothing.
  - **One recognition per tier and check:** everything to be read (windows, bands, changed lines) is packed into one image, an atlas, with flat gutters between the pieces, and each word found maps back to the screen through the piece holding it.
  - **What each window and band read is kept** with a fingerprint of its pixels, also between waits, so an unchanged area is never read twice, and a wait for text already on the screen answers at once.
  - The recognizers sit behind one interface (an atlas of a captured frame in, words out, asynchronously), so the engine of either tier can be replaced, e.g. by a PP-OCR model, without changing the waits. An engine chooses its device when it is created; the atlas gives the frame's pixels on the CPU only when asked, and its texture and layout for an engine on the GPU.

- `{ "action": "Capture.WaitForStable", "stable": stableMS, "window": windowId, "interval": intervalMS, "timeout": timeoutMS }`: **Wait for stable screen**: waits until the screen stops changing, i.e. until it has stayed the same for `stable` milliseconds (default 500). Use it after an action whose effect takes an unknown time, such as opening a window or loading a page, instead of a fixed `Control.Wait`. `window` is optional and limits the check to one window; alternatively `x`, `y`, `width` and `height` limit it to a region. Defaults: `interval` 100 milliseconds, `timeout` 10 seconds. Ongoing animations (e.g. a blinking caret or a spinner) can keep the screen from ever becoming stable, so in that case limit the check to the relevant window or region.

### Mouse input

Actions:

- `{ "action": "Mouse.Move", "x": x, "y": y, "duration": durationMS }`: **Move to (x, y)**: moves the mouse cursor to the specified screen coordinates.

- `{ "action": "Mouse.Click", "button": "Left/Right/Middle", "x": x, "y": y }`: **Click (left, right, middle)**: simulates a mouse click. If `x` and `y` are specified, the cursor first moves there instantly; otherwise the click happens at the current cursor position. Duration can be specified to simulate a long press, but optional.

- `{ "action": "Mouse.DoubleClick", "button": "Left/Right/Middle", "x": x, "y": y }`: **Double click**: simulates a double click, by default with the left button. `x` and `y` are optional, as for `Mouse.Click`.

- `{ "action": "Mouse.Wheel", "delta": notches, "axis": "Vertical/Horizontal", "x": x, "y": y }`: **Wheel**: rotates the mouse wheel by the given number of notches (may be fractional for high-resolution scrolling). For the vertical axis positive scrolls up, for the horizontal axis positive scrolls right. `axis` defaults to vertical. `x` and `y` are optional; if specified, the cursor first moves there, since the wheel scrolls the element under the cursor.

- `{ "action": "Mouse.Press", "button": "Left/Right/Middle" }`: **Press (left, right, middle)**: simulates pressing a mouse button at the current cursor position. The mouse button is held down until a release action is received.

- `{ "action": "Mouse.Release", "button": "Left/Right/Middle" }`: **Release (left, right, middle)**: simulates releasing a mouse button at the current cursor position.

- `{ "action": "Mouse.Reset" }`: **Reset**: releases all mouse buttons. The cursor stays where it is.

### Touch input

- `{ "action": "Touch.Press", "id": touchId, "x": x, "y": y }`: **Start touch**: puts a finger down at the specified screen coordinates. The touch identifier must not be in use by another active touch point.

- `{ "action": "Touch.Release", "id": touchId }`: **End touch**: lifts the finger with the specified touch identifier, at its current position.

- `{ "action": "Touch.Tap", "id": touchId, "x": x, "y": y }`: **Tap**: simulates a quick touch press and release at the specified screen coordinates with a unique touch identifier.

- `{ "action": "Touch.Move", "id": touchId, "x": x, "y": y, "duration": durationMS }`: **Move touch**: simulates a touch move event for the specified touch identifier to the new screen coordinates.

- `{ "action": "Touch.Reset" }`: **Reset**: lifts all active touch points.

A finger held still stays down: Windows drops injected touch and pen input that is not updated at least every 100 ms, so the driver repeats the last frame while a finger is down or the pen is in range.

### Pen input

One pen, which is out of range, hovering over the screen, or touching it. Its pressure is 0..1, its tilts are degrees from upright (-90..90; `tiltX` positive leans right, `tiltY` positive toward the user), and its rotation is degrees clockwise around its axis (0..359).

- `{ "action": "Pen.Move", "x": x, "y": y, "duration": durationMS, "pressure": pressure, "tiltX": degrees, "tiltY": degrees, "rotation": degrees }`: **Move pen**: moves the pen to the coordinates; touching the screen it draws, otherwise it hovers. A pen out of range comes into range above the coordinates. The pressure, tilts and rotation given change gradually over the move; the others stay as they are. With `"async": true` it runs in parallel with the next actions.

- `{ "action": "Pen.Press", "x": x, "y": y, "pressure": pressure, "tiltX": degrees, "tiltY": degrees, "rotation": degrees, "barrel": true, "eraser": true }`: **Pen down**: touches the screen with the pen where it hovers, or at the coordinates, and keeps it there until `Pen.Release`. Pressure defaults to 0.5, tilts and rotation to 0. `barrel` holds the barrel button (applications usually treat it as a right click); `eraser` uses the eraser end.

- `{ "action": "Pen.Release" }`: **Pen up**: lifts the pen off the screen; it keeps hovering there.

- `{ "action": "Pen.Tap", "x": x, "y": y, "pressure": pressure, "barrel": true, "eraser": true }`: **Tap**: a quick press and release at the coordinates; the pen keeps hovering there.

- `{ "action": "Pen.Reset" }`: **Reset**: lifts the pen and takes it out of range.

A hand-drawn stroke is a `Pen.Press` at its start, a `Pen.Move` (with a duration) for each part of it, and a `Pen.Release`.

### Keyboard input

**Key names** are the member names of the .NET `System.Windows.Forms.Keys` enumeration, case-insensitive, for example `Enter`, `Escape`, `Tab`, `Back`, `Delete`, `F5`, `A`, `D1` (the 1 key above the letters), `NumPad1`, `Left`, `PageDown`, `LWin`. Its values are the Windows virtual key codes, so a numeric virtual key code is accepted as well. Common aliases are also accepted, because models tend to use them: `Ctrl` (= `ControlKey`), `Alt` (= `Menu`), `Shift` (= `ShiftKey`), `Win` (= `LWin`), `Esc`, `Backspace`, and `0`–`9` for `D0`–`D9`.

**Modifiers** are `Shift`, `Ctrl`, `Alt` and `Win`.

Keys that cannot be simulated: Ctrl+Alt+Del is handled by Windows itself and can't be injected. Win+L locks the child session, and simulated input can't unlock it.

- `{ "action": "Keyboard.Type", "text": text }`: **Type text**: simulates typing the specified text string. The text is typed as Unicode characters, so it doesn't depend on the session's keyboard layout and may contain any character. A line break (`\n`) is typed as Enter and a tab (`\t`) as Tab; use `Keyboard.Tap` for other special keys. `"pause": durationMS` can be specified to add a delay between keystrokes otherwise a default delay is used. `"sensitive": true` hides the typed text from the action log and the on-screen visualization (e.g. for passwords).

- `{ "action": "Keyboard.Tap", "key": key, "modifiers": [modifier] }`: **Tap key**: simulates pressing and releasing a specific key (see Key names). Modifiers can be specified to simulate holding down modifier keys (e.g., Shift, Ctrl, Alt) while pressing the key, e.g. `{ "action": "Keyboard.Tap", "key": "S", "modifiers": ["Ctrl"] }` for Ctrl+S.

- `{ "action": "Keyboard.Press", "key": key, "modifiers": [modifier] }`: **Press key**: presses the modifiers, then the key, and holds them down until they are released.

- `{ "action": "Keyboard.Release", "key": key, "modifiers": [modifier] }`: **Release key**: releases the key, then the modifiers.

- `{ "action": "Keyboard.Reset" }`: **Reset**: releases all pressed keys and resets the keyboard state.

### Gamepad input

The simulated gamepad is an Xbox controller. Names follow `Windows.Gaming.Input`:

- **Buttons**: `A`, `B`, `X`, `Y`, `LeftShoulder`, `RightShoulder`, `View`, `Menu`, `LeftThumbstick`, `RightThumbstick` (pressing the stick), `DPadUp`, `DPadDown`, `DPadLeft`, `DPadRight`.
- **Axes**: `LeftThumbstickX`, `LeftThumbstickY`, `RightThumbstickX`, `RightThumbstickY` range from -1.0 to 1.0 (right and up are positive), rest position 0. `LeftTrigger` and `RightTrigger` range from 0.0 to 1.0, rest position 0.

Actions:

- `{ "action": "Gamepad.ButtonPress", "button": button }`: **Press button**: presses a button and holds it down until it is released.

- `{ "action": "Gamepad.ButtonRelease", "button": button }`: **Release button**: releases a button.

- `{ "action": "Gamepad.ButtonTap", "button": button }`: **Tap button**: simulates a quick press and release of a button.

- `{ "action": "Gamepad.MoveAxis", "axis": axis, "value": value, "duration": durationMS }`: **Move axis**: moves a stick axis or trigger to the given value, over `duration` milliseconds if specified (otherwise instantly). The axis stays there until moved again or reset.

- `{ "action": "Gamepad.Reset" }`: **Reset**: releases all buttons and returns all sticks and triggers to their rest positions.

### Window management

**Window IDs** are window handles (HWND) written as hexadecimal strings, e.g. `"0x0001A2B4"`. They are valid only inside the child session and only while the window exists. Using the ID of a window that has closed gives an `InvalidArgument` error.

**Finding a window without its ID**: IDs change when an application restarts, so every action below that takes `window` also takes, instead, any of `title` (a part of the title, ignoring case), `processName` (e.g. `"notepad.exe"` or `"notepad"`, ignoring case) and `pid`. The action is for the topmost window that matches all of those given, dialogs included. Giving `window` together with them is an error, and so is giving none. If no window matches, the `InvalidArgument` message lists the windows there are (at most 20), so the agent can correct the query without another call.

- `{ "action": "Window.Enumerate", "all": false }`: **Enumerate windows**: returns a list of all open top-level windows, topmost first, with their ID, title, process ID and name, position and size, state (normal, minimized, maximized), and which one is in the foreground. By default the windows the taskbar shows; with `all`, also dialogs and other windows it does not show, if they have a title.

- `{ "action": "Window.Focus", "window": windowId }` or `{ "action": "Window.Focus", "title": "Notepad" }`: **Focus window**: brings the window to the foreground and gives it keyboard focus, restoring it first if it is minimized. Use it before typing into a window. Returns an error if Windows refused to switch the foreground window.

- `{ "action": "Window.Move", "window": windowId, "x": x, "y": y }`: **Move window**: moves the specified window to the specified screen coordinates.

- `{ "action": "Window.Resize", "window": windowId, "width": width, "height": height }`: **Resize window**: resizes the specified window to the specified width and height.

- `{ "action": "Window.Minimize", "window": windowId }`: **Minimize window**: minimizes the specified window.

- `{ "action": "Window.Maximize", "window": windowId }`: **Maximize window**: maximizes the specified window.

- `{ "action": "Window.Restore", "window": windowId }`: **Restore window**: restores the specified window to its previous size and position.

- `{ "action": "Window.Close", "window": windowId }`: **Close window**: asks the window to close, as when clicking its X button. The application may ask for confirmation first.

### Clipboard management

Clipboard content is described by a **format** and its **data**:

| Format | Data | Windows clipboard format |
|---|---|---|
| `text` | string | `CF_UNICODETEXT` |
| `html` | string, an HTML fragment | `HTML Format` (SecondShell adds the required header) |
| `image` | base64-encoded PNG, or `"path"` to an image file instead of `"data"` | `CF_DIBV5` and `PNG` |
| `files` | array of file paths (valid in the session, which shares the user's file system) | `CF_HDROP` |
| `raw` | base64-encoded bytes, plus `"name"`: a registered clipboard format name or a standard format number | as named |

- `{ "action": "Clipboard.Read", "format": format }`: **Read clipboard**: reads the clipboard in the requested format, and lists the formats currently on it. Without `format`, returns the text too, if there is any. For `raw`, `"name"` gives the clipboard format, as for writing. Images are returned like captures: inline by default, and the capture output fields (`output`, `path`, `resolution`) apply. Raw data is limited to 1 MB.

- `{ "action": "Clipboard.Write", "content": [{ "format": format, "data": data }] }`: **Write clipboard**: replaces the clipboard content. `content` is a list, so the same content can be offered in several formats at once (e.g. `text` and `html`), as applications usually do.

Both actions work on the child session's own clipboard. Every Windows session has its own clipboard, and SecondShell turns off RDP clipboard redirection, so by default the agent's clipboard and the user's clipboard are completely separate: the agent never overwrites what the user copied, and never sees it.

When the user switches the window to interactive mode, SecondShell syncs the two clipboards in both directions, so the user can copy and paste between their desktop and the session. Leaving interactive mode stops syncing. Interactive mode is off by default. Syncing is implemented by SecondShell itself (watching the clipboard on both sides and copying changes across), not by RDP clipboard redirection: as far as we know, RDP redirection settings apply only when connecting, and reconnecting would end the child session (see Findings.md).

## Visualization

The window's look, its status bar, log and dialogs are in UIDesign.md.

The SecondShell GUI provides visual feedback to the user about the actions performed by the AI agent. All visualization is an overlay drawn by the SecondShell window on top of its view of the session. Nothing is drawn inside the child session, so the visualization never appears in captures and never affects the applications being tested.

This includes:

- Displaying the desktop in a window, by default the desktop is displayed in a read-only mode, but the user can switch to an interactive mode to provide manual input. This is to avoid accidental input from the user while the AI agent is performing actions. The user can also interrupt the AI agent at any time by clicking a "Stop" button, which will reset all input devices and stop any ongoing actions until the user gives back control.

- The agents input is visualized on the screen:

  - Mouse/touch input is visualized with a cursor and click animations. For the mouse the buttons and scroll wheel are also visualized. For touch input, the touch points are visualized with circles that expand and fade out when released. The pen is a ring where it hovers, with a dot when it touches the screen and a short fading trail behind it while it draws.

  - Keyboard input is visualized with on-screen keys that highlight when pressed. Keystrokes are shown for a short duration in the bottom left corner of the screen, then they scroll up and fade out, as more input is added.

  - Gamepad input is visualized with on-screen buttons that highlight when pressed. The axes and sticks are visualized with on-screen indicators that move according to the input values.

  - Screen captures are visualized with a yellow flashing border which fades out after a short duration.

  - Issued commands are visualized with a small overlay showing the process name and PID, which scrolls up and fades out after a short duration. In the same view where the keyboard, gamepad input is shown.

  - Clipboard read/write actions are visualized with a small overlay showing the content of the clipboard, which scrolls up and fades out after a short duration. In the same view where the keyboard, gamepad input is shown.

## Security

### Threat model

The child session runs as the same Windows user as the user's own desktop. Anything running in it, including commands started by the agent, has the same access to the user's files, registry, network and stored secrets. SecondShell isolates **input, display and clipboard** from the user's desktop, not **data**.

The measures below protect against accidental exposure and against other users and machines. They cannot fully protect against a deliberately malicious agent running as the same user. Users must only connect agents they would trust with their own account.

### Credentials

The child session needs the user's Windows password to sign in, because single sign-on does not work on every machine (see Findings.md).

- **Storage**: the password is stored in Windows Credential Manager as a generic credential named `SecondShell:ChildSession`. The stored blob is additionally encrypted with DPAPI (`CryptProtectData`, user scope) using an application-specific entropy value, so a plain Credential Manager read, by a script or a tool such as `cmdkey`, does not yield the password.
- **Target name**: never `termsrv/*`, `localhost` or similar RDP target names. Those change how RDP signs in to the child session, and the Windows Simulator refuses to run when they exist.
- **First sign-in**: the password is requested with the standard Windows credential prompt (`CredUIPromptForWindowsCredentials`), shown by the SecondShell window in the foreground. It is saved only after the sign-in has succeeded.
- **Rejected password**: if a stored password is rejected (e.g. after a password change), it is deleted and the user is prompted again.
- **Use**: signing in to the child session; and, with Keep working while the screen is locked on, signing the user's own session in again behind the lock screen (saved password only, never a prompt; see Working while the screen is locked). A rejection there deletes nothing.
- **Handling**: only `SecondShell.exe` ever handles the password. It is never passed to the MCP server or into the child session, never written to logs or command lines, and is kept in memory only for the duration of the connection attempt, then cleared.
- **Removal**: the SecondShell window has a "Forget saved password" command.

### Inter-process communication

- All communication uses local named pipes, created with `PIPE_REJECT_REMOTE_CLIENTS` and an access list that allows only the current user.
- `SecondShell.exe` accepts in-session connections only from processes whose session ID (`GetNamedPipeClientSessionId`) is the current child session.
- No network ports are opened. With Keep working while the screen is locked on, SecondShell connects to this PC's own Remote Desktop listener through the loopback address `127.0.0.2`.

### Privileges

- `SecondShell.exe`, `SecondShell.Mcp.exe` and everything in the child session run without elevation.
- Enabling child sessions is a separate one-time setup step that requests elevation (UAC) on its own (e.g. `SecondShell.exe --setup`).
- Commands started by the agent cannot elevate unattended: UAC prompts appear on the secure desktop of the child session, which simulated input cannot reach. This is intended.

### User control

- The window starts in read-only mode, so the user cannot accidentally interfere with the agent.
- The "Stop" button acts immediately: SecondShell stops forwarding agent actions, discards queued input, releases all held inputs, and keeps rejecting agent input until the user gives control back (see Errors and timeouts).
- Every agent action is written to the action log. Text typed with `"sensitive": true` is redacted. Clipboard contents are truncated in the log and in overlays.

### Files

Captures and logs are stored under `%LOCALAPPDATA%\SecondShell`, which is accessible only to the user. Old session folders are deleted automatically, at start, after the time set in Settings (7 days by default). The settings themselves are `settings.json` there; what the agent leaves out (the display and sign-in timeout of `Initialize-Session`, the capture format and inline limit, the shell of `Process.Run`) comes from them.

## Setup and repair

Normal use never needs elevation. Machine-wide setup needs it once per machine, and again only if that setup breaks or the app is moved.

### Checks on every start

`SecondShell.exe` checks, without elevation:

- **Machine-wide**: child sessions are enabled (`WTSIsChildSessionsEnabled`). This is the only required step that needs elevation. They start only after Windows restarts once they are enabled, although `WTSIsChildSessionsEnabled` reports them enabled at once: when the host sees them become enabled, it notes the boot ID (`BootId` under `HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management\PrefetchParameters`, which Windows increases on every boot) in `restart-pending` in the data folder. Until the boot ID changes, setup is not ready: the window offers to restart (`ExitWindowsEx`, which asks applications to close as Start does), Settings says so, and `Initialize-Session` fails with `SetupRequired`, asking the agent to have the user restart.
- **Machine-wide, optional**: the smooth session view (below) is on. Its absence is not a problem: it is reported, not repaired.
- **Per-user**:
  - no leftover driver `RunOnce` entry exists (deleted if found, see Starting the driver);
  - the data and capture folder exists;
  - AI client integrations point at the current `SecondShell.Mcp.exe` (see AI client integration).

### Smooth session view (optional)

A child session is a Remote Desktop session, which Windows composes at about 30 fps; the session view then feels sluggish when the user takes control. `DWMFRAMEINTERVAL` = 15 (`HKLM\SYSTEM\CurrentControlSet\Control\Terminal Server\WinStations`, DWORD) raises it to about 60 fps (65 fps measured, Findings.md 3), which is enough for most purposes; the host draws at the screen's own refresh rate either way.

- Offered as an option of the one-time setup (on by default), and in Settings; turning it on or off is a machine-wide step, so it needs elevation like the others.
- It applies to every Remote Desktop session on the machine from its next sign-in, including incoming connections, which then use more bandwidth and encoding. The setup dialog says so.
- Setup remembers whether the value existed before it set it; uninstall and turning it off remove it only if SecondShell set it.

### Repair

- **Per-user problems are fixed silently, without elevation.** They must be fixed by the unelevated process. If the user is a standard user, approving a UAC prompt runs the elevated process as a *different* (administrator) account, whose HKCU is a different registry hive.
- **Machine-wide problems** show one dialog explaining what is missing and why. Choosing "Repair" starts `SecondShell.exe --setup` as an elevated child process, which performs only the machine-wide steps and exits. The host waits for it and checks again.
- **If the user declines**, the session view explains that the agent session can't start, with a "Set up" button in its place. MCP tools return a `SetupRequired` error with the same explanation.
- **Setup is idempotent**: it is safe to run any number of times, so first-time setup and repair are the same code.
- The window shows the setup state in a status line, so a broken setup is visible directly, not only as a failed connection.

### Uninstall

`SecondShell.exe --uninstall` removes any leftover driver `RunOnce` entry and the AI client integrations, and removes the smooth session view setting if SecondShell set it (elevated: one administrator prompt). The saved password and the data folder go only when asked, with `--forget-password` and `--delete-data`. It leaves child sessions enabled, since other tools (e.g. the Windows Simulator) rely on them. Settings, General has the same as "Remove SecondShell from this PC", with both choices offered (on), for the portable build before its folder is deleted and the MSIX build before the package is uninstalled. Files in use by the running SecondShell (its own log) stay, and the result says so.

## Implementation

### Language and platforms

- **C++20** with **C++/WinRT**, built with MSVC, for **x64 and ARM64**. All executables are native; nothing needs a .NET runtime.
- **Host UI**: WinUI 3. The session view is a DirectX swap chain in the window (see Session display). The RDP control lives in a separate hidden Win32 window.
- **Driver, MCP server**: no UI framework.

### Libraries

[Axodox.Common](https://github.com/axodox/axodox-common) (NuGet package `Axodox.Common`, local repository `G:\dev\axodox-common`) is the base library for all components. It is shipped as a DLL next to the executables, and is built for x64 and ARM64 (its build script builds both, although its readme only mentions x64).

| Need | Axodox.Common module |
|---|---|
| Dependency injection, events (signals), logging, named enums, Win32/WinRT helpers | `Infrastructure` (`dependency_container`, `event_publisher` / `event_handler`, `logger`, ...) |
| Background threads, queues, cancellable async operations, dispatchers, locks | `Threading` (`background_thread`, `blocking_collection`, `async_operation`, ...) |
| Protocol messages between the components and MCP JSON-RPC messages | `Json` (`json_serializer`, `json_object_base` for declarative property binding) |
| **MCP tool input schemas and argument validation** | `Json` (`JsonSchema.h`): the JSON Schema of each tool is generated from the same C++ types that hold the parsed arguments, and incoming arguments are validated against it. One definition per action serves as parser, validator and the schema the AI client sees. |
| Streams, file IO, folder discovery | `Storage` |
| Direct3D 11 device, textures (including shared textures for captured frames), swap chains for the session view | `Graphics` (`GraphicsDevice`, `Texture2D`, `HwndSwapChain` / `CompositionSwapChain` / `XamlSwapChain`) |

Not covered by Axodox.Common, implemented in SecondShell (or contributed to Axodox.Common where generally useful):

- **Named pipe transport** between the components. Axodox.Common's messaging layer (`messaging_channel` / `messaging_server` / `messaging_client`) is transport-independent but only has TCP implementations. Named pipes are preferred over loopback TCP: they can be restricted to the current user, refuse remote clients, need no ports, and report the client's session ID for the session guard. A named-pipe implementation of the messaging layer is proposed as an addition to Axodox.Common (Architecture.md, section 9).
- **MCP protocol**: there is no official C++ MCP SDK. SecondShell implements the subset it needs (stdio transport, server side, tools only: `initialize`, `tools/list`, `tools/call`, `ping`, cancellation and progress notifications) on top of `Json`.
- **Windows features used directly**: the RDP ActiveX control (COM hosting), `Windows.Graphics.Capture`, `InputInjector`, WTS session APIs, Credential Manager and DPAPI, UI Automation, `Windows.Media.Ocr`.

Axodox.Common's `XamlSwapChain` is written for UWP XAML (`winrt::Windows::UI::Xaml::Controls::SwapChainPanel`), not WinUI 3 (`Microsoft::UI::Xaml`). The host needs a small WinUI 3 counterpart (via `ISwapChainPanelNative`), which could also be contributed to Axodox.Common.

### Coding conventions

SecondShell follows the coding conventions of Project Asgard (`H:\work\asgard`), documented in `H:\work\asgard-docs\Developer documentation\Coding-Conventions.md`. The main points:

- Two spaces for indentation, no tabs; opening braces on their own line (except initializer lists); always braces for loops.
- **Naming**: PascalCase for types, methods, public members and namespaces; camelCase for locals and arguments; `_underscoreCamelCase` for private members; `IMyInterface` for interfaces; `TItemType` for template arguments; `isSomething` / `hasSomething` for booleans. Code that provides basic library-like functionality (e.g. a named-pipe stream) uses snake_case like the standard library, WinRT and Axodox.Common.
- **Namespaces**: everything under the root namespace `SecondShell`; never `using namespace` in headers; alphabetically ordered `using namespace` lines in `.cpp` files.
- **Headers**: fixed member order (types, constants, public, protected, private); `.cpp` files follow the header's order.
- **Types and values**: `enum class` only; `auto` for locals but not for RAII objects; `type(expression)` casts for numbers; `std::unique_ptr` for owned dynamic objects, raw pointers to expose them; `override` together with `virtual`.
- **Errors**: exceptions with human-readable messages for rare failures; `winrt::check_hresult` and similar to turn error-code APIs into exceptions; error codes where failure is expected.
- **Warnings**: highest warning level with conformance mode; warnings don't fail the build, but each change should reduce them.
- **Files**: one type per file pair (`MyType.h` / `MyType.cpp`) with PascalCase file names, as in Axodox.Common.
- **Git**: snake_case branch names (`fix_` prefix for bug fixes), work branches from the latest `master`, pull requests for finished features.

## Deployment

SecondShell ships in two builds of the same binaries: a **portable** folder and an **MSIX** package. Portable comes first, being the simplest and enough for development and testing. MSIX follows once the design is stable.

### Portable

- A zip with a self-contained folder: the three executables and the shared library, with no installation and no runtime prerequisites. For .NET, trimming must be disabled (it breaks WinForms and COM interop; Native AOT is not possible for the same reason).
- Can run from any folder. The driver's `RunOnce` entry is written fresh for each new session with the current path, and the checks on every start keep the AI client integrations pointing at the current location, so moving the folder only needs a restart.
- Doesn't create a Start menu entry or any other shortcut; users can create one themselves.
- Should be code-signed: unsigned downloaded executables trigger SmartScreen, and an unsigned program that injects input is likely to be flagged by security software.
- **As built** (`package.ps1`): `SecondShell-<version>-<platform>.zip` holds one folder, `SecondShell`, with no version in its name, so an update extracted over it keeps the path the AI apps run (a moved folder shows as Out of date in Add to AI apps); the self-contained Windows App SDK and the Visual C++ runtime (app-local) are in it. SecondShell's own binaries are signed; for now with a self-signed `CN=Axodox` certificate (10 years), which Windows does not trust, so SmartScreen still warns until a trusted certificate replaces it. The symbols are a separate zip. The version is `<major>.<minor>.<build>.<revision>`, from `Build\SecondShell.Cpp.props`: `SecondShellMajorMinor` (`1.0`, raised by hand), the build number (CI's, through the `SecondShellBuild` environment variable; 0 for local builds) and a revision of 0. It is the binaries' version resource and the packages' version; the file names, the release tags and the window show the short form, `1.0.<build>`, without a revision of 0 (`SecondShellVersion`). `package.ps1` reads it from the built `SecondShell.exe`, so a package always has its binaries' version.

### MSIX

- Appears as a normal app in the Start menu.
- Desktop app with the `runFullTrust` capability (not a sandboxed AppContainer app), so named pipes, Credential Manager, DPAPI and input injection work as in the portable build.
- Registers **App Execution Aliases** with the same names as the executables: `SecondShell.exe` (host) and `SecondShell.Mcp.exe` (MCP server). Aliases stay the same across updates, unlike the versioned install folder. The AI client integrations use them.
- Starts the driver in the child session the same way as the portable build (`RunOnce`), if the registry redirection below allows it; otherwise through a **startup task** declared in the manifest. Packages are registered per user, so the packaged driver is available in the child session. *To verify.*
- Package identity (with the `inputInjectionBrokered` capability) may be required for gamepad injection with `InputInjector` (see Input injection).
- Updates through an `.appinstaller` file or the Microsoft Store.
- Must be signed with a trusted certificate (a CA or the Store). A self-signed certificate needs elevation to trust, which defeats the no-elevation goal.
- On first start (and on every start, see Setup and repair) it detects whether child sessions need enabling, and if so starts its elevated setup child process.

- **As built** (`Packaging\AppxManifest.xml`, `package.ps1`): one package per platform made from the portable folder, and a bundle of both, signed with the same certificate (publisher `CN=Axodox`), with an `.appinstaller` file for the GitHub releases (checks for updates on launch). The Windows App SDK stays self-contained inside it. Three applications, each with its alias: `SecondShell.exe` (the window, in the Start menu), `SecondShell.Mcp.exe` (console) and `SecondShell.Driver.exe`; packaged, `AppEnvironment` returns these alias paths, so the AI apps' entries and the driver's `RunOnce` entry outlive updates. Registry and file system write virtualization are turned off (`desktop6`, with the `unvirtualizedResources` capability), so the `RunOnce` entry reaches Explorer and the data folder is the real `%LOCALAPPDATA%\SecondShell`, as in the portable build (the driver's startup came later: Starting the driver). Verified on this PC (layout registered in Developer Mode): the MCP server's alias started the packaged host, the `RunOnce` entry with the driver's alias started the driver in the child session, and a sequence ran. `unvirtualizedResources` is a restricted capability: the Store would have to approve it.
- **Icons**: Start and the taskbar draw a package's icon on a plate unless `Square44x44Logo.targetsize-NN_altform-unplated.png` (and `lightunplated`) variants are in its `resources.pri`. `Assets\make_icon.py` draws them; `package.ps1` makes `resources.pri` with `makepri` from the logos and the app's own `SecondShell.pri` (the window's XAML resources, merged in), where it used to copy `SecondShell.pri` alone.
- **Signing and installing** (as unpaint does it): `Packaging\key.pfx` is the self-signed `CN=Axodox` certificate (RSA 3072, SHA-256, valid ten years), password-protected; it is ignored by git and kept on the signing PC (unpaint commits its `key.pfx`; that is the owner's call), and its password is the `SECONDSHELL_CERT_PW` environment variable (a secret in CI). `Packaging\New-SigningKey.ps1` creates it (the subject must stay `CN=Axodox`, to match the manifest's `Publisher`) and prints its base64 for the CI secret `SECONDSHELL_CERT_PFX`. `package.ps1` signs the binaries, the packages and the bundle with it (`signtool /f`), timestamped by DigiCert, and puts `SecondShell.cer` and `Install.ps1` next to them (also in `Packaging`). `Install.ps1` trusts the certificate in `Cert:\LocalMachine\TrustedPeople` once per PC (one administrator prompt), then installs the bundle, or this PC's package, for the user (`Add-AppxPackage`); later versions install without the prompt. Until a trusted certificate replaces it, that one elevation stays.
- **Microsoft Store** (`Packaging\Store.md`): the manifest's identity is filled in by `package.ps1` (`Name`, `Publisher`, `PublisherDisplayName`); given the identity Partner Center reserves (`-StoreName`, `-StorePublisher`, `-StorePublisherDisplayName`, or the AppVeyor variables `SECONDSHELL_STORE_*`), it also makes `artifacts\store\SecondShell-<version>.msixupload`: the same packages with that identity, unsigned, versioned `<version>.0`, with their symbols (`.appxsym`). The certification kit passes (2026-11-11), with the application count (three, one per alias) and blocked executables (S mode only) failing without failing it. `unvirtualizedResources` is meant for games and external-location packages, so the Store may refuse it; `Store.md` has the justification and the fallbacks.

MSIX-specific behaviour to handle (as designed; settled by the above):

- **File redirection**: new files that a packaged app writes under `%LOCALAPPDATA%` are redirected into the package's own folder (`...\Packages\<package>\LocalCache\...`). Paths returned to the AI client (captures, logs) must be the real paths, or its file tools won't find them.
- **Registry redirection**: HKCU writes are redirected as well, so a `RunOnce` entry written from inside the package may be invisible to Explorer (see Starting the driver).
- **Elevated setup**: it is not yet verified that enabling child sessions works from inside the package context. If it doesn't, the setup step is run outside the package context.

### CI (GitHub Actions, AppVeyor)

As unpaint's: on every push the CI runs `ci.ps1` (image/runner with Visual Studio 2022): Release for x64 and ARM64 and `package.ps1`, signed and timestamped; the unit tests run locally (`build.ps1`), as they take long there (and crashed the test host there once, 2026-11-11, which they do not here). Builds are versioned `1.0.<build>.0` with the CI run number (`ci.ps1` passes the build number to the binaries), so each build installs over the last; files and tags are named `1.0.<build>`. Two CIs run the same scripts: `.github\workflows\build.yml` (GitHub Actions, `windows-2022`) and `appveyor.yml` (AppVeyor, project `axodox/secondshell`); `ci.ps1` reads the run number and branch from whichever is set (`GITHUB_RUN_NUMBER`/`GITHUB_REF_NAME` or `APPVEYOR_*`). Their run numbers are independent counters, so running both in parallel produces different version numbers.

- **Signing**: the repository's secrets `SECONDSHELL_CERT_PFX` (`Packaging\key.pfx`, base64) and `SECONDSHELL_CERT_PW` (GitHub Actions secrets, or AppVeyor secure variables); `ci.ps1` writes the key to `Packaging\key.pfx` for the build and deletes it after.
- **Axodox.Common prereleases**: `build.ps1` restores from nuget.org and from axodox-common's AppVeyor project feed (`https://ci.appveyor.com/nuget/axodox-common-y9xf835cfw51`), which is public, so no credentials are needed, in either CI or locally. axodox-common builds every branch: `main` deploys to nuget.org, other branches make `1.0.<build>-<branch>` prereleases, which AppVeyor publishes to its project feed as package artifacts, for internal use of unfinished versions (SecondShell now uses the nuget.org release `1.0.142`). The account feed should list them too, but the build worker's registered account feed did not find the package (2026-11-11).
- **Releases**: every build is published as a GitHub release, with the bundle, the zips, `SecondShell.appinstaller`, `SecondShell.cer` and `Install.ps1` (`ci.ps1` gathers them in `artifacts\release`). master's builds are releases tagged `v1.0.<build>` (not prereleases, so the `.appinstaller` file's `latest/download` address finds them); other branches' are prereleases tagged `v1.0.<build>-<branch>`, for testing unfinished work (as unpaint's builds are). `ci.ps1` emits the tag and kind (`release` or `prerelease`) as GitHub Actions step outputs (`build.yml` creates the release with `gh release create`), or as AppVeyor build variables `SECONDSHELL_RELEASE_TAG`/`SECONDSHELL_RELEASE_KIND` (which pick its deployment). GitHub Actions uses the workflow's built-in `GITHUB_TOKEN` (`contents: write`); AppVeyor uses a fine-grained token encrypted for the axodox account.

### Build differences in code

The differences are kept behind one abstraction in `SecondShell.Common.dll`, selected at startup by whether the process has package identity (`GetCurrentPackageFullName`):

| | Portable | MSIX |
|---|---|---|
| Driver startup | Sign-in task, or `RunOnce` entry (HKCU) with the absolute path of `SecondShell.Driver.exe` | The package's startup task (or the sign-in task, Settings); `RunOnce` entry with the `SecondShell.Driver.exe` alias if neither (registry virtualization off) |
| Data and capture folder | `%LOCALAPPDATA%\SecondShell` | The same (file system virtualization off) |
| MCP server path written into AI client configs | Absolute path of `SecondShell.Mcp.exe` | Full path of the `SecondShell.Mcp.exe` alias |
| Start menu entry | None (users can create a shortcut themselves) | Provided by the package |

## AI client integration

The SecondShell window has an **"Add to AI apps"** page. It lists the supported AI clients found on the machine, shows for each whether SecondShell is already configured, and adds, updates or removes the SecondShell entry on request. `SecondShell.exe --integrate <client>` and `--unintegrate <client>` do the same from the command line.

### Rules

- **Never overwrite the user's configuration.** Read the existing file, add or update only the `secondshell` entry, keep everything else (including formatting where possible), and write a backup (`<file>.bak`) first.
- **Use the client's own command-line tool where the file is the client's own business**: Claude Code rewrites `~/.claude.json` while it runs, so SecondShell uses `claude mcp add` / `remove` there. Elsewhere SecondShell edits the file itself, as text: only its entry changes, and the file's order, formatting and comments (JSONC) stay, which `code --add-mcp` cannot undo anyway.
- **One entry**: an entry under another name that runs a `SecondShell.Mcp.exe` (directly, or through `cmd /c`) counts as SecondShell's, and is updated rather than added twice; updating it changes only its `command` and `args`, keeping its other settings (e.g. `env`). A file that cannot be read or parsed is left alone and shown as such.
- **Show what will change** before writing, and say whether the client needs a restart to pick it up.
- **Keep entries current**: the checks on every start detect entries that point at an old location (portable build moved) and offer to update them.
- **Uninstall removes all entries** that SecondShell added.

The entry runs the MCP server (`McpLaunch`):

- **Portable**: the executable's full path, with no arguments.
- **Packaged**: `cmd` with `/c SecondShell.Mcp.exe`. cmd finds the App Execution Alias on PATH (`%LOCALAPPDATA%\Microsoft\WindowsApps`), whose path stays the same across updates, unlike the versioned install folder (`C:\Program Files\WindowsApps\Axodox.SecondShell_<version>_<platform>__<hash>`); and some tools cannot start an alias directly, since it is a reparse point rather than an ordinary file.

### Supported clients

Config locations and formats change between client versions, so each must be verified at implementation time. Each client is a small, separate adapter, so new clients are easy to add.

Checked in October 2026 against each client's documentation (and Asgard's `Holomaps.Mcp` installer, which configures several of them):

| Client | How | Config |
|---|---|---|
| Claude Desktop | Edit config | `%APPDATA%\Claude\claude_desktop_config.json`, `mcpServers`. The Store (MSIX) build reads `%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Roaming\Claude\` instead (anthropics/claude-code#26073); used when that package folder exists. Quit and start again. |
| Claude Code | CLI | `claude mcp add --transport stdio --scope user secondshell -- <path>`, `claude mcp remove secondshell --scope user`; state from `%USERPROFILE%\.claude.json`, `mcpServers`. Found as `%USERPROFILE%\.local\bin\claude.exe` or on the PATH. |
| VS Code (GitHub Copilot) | Edit config | `%APPDATA%\Code\User\mcp.json`, `servers`, entries with `"type": "stdio"`; Insiders in `Code - Insiders`. Picked up without a restart. |
| Visual Studio | Edit config | `%USERPROFILE%\.mcp.json`, `servers`, `"type": "stdio"`. Its tools are enabled once in the chat. |
| Cursor | Edit config | `%USERPROFILE%\.cursor\mcp.json`, `mcpServers`, `"type": "stdio"`. Restart. |
| Windsurf (Devin Desktop since June 2026) | Edit config | `%USERPROFILE%\.codeium\windsurf\mcp_config.json` if there, else `%APPDATA%\devin\mcp_config.json`; `mcpServers`. |
| LM Studio | Edit config | `<home>\mcp.json`, `mcpServers`; home from `%USERPROFILE%\.lmstudio-home-pointer`, else `.lmstudio`, else (older) `.cache\lm-studio`. |
| Gemini CLI | Edit config | `%USERPROFILE%\.gemini\settings.json`, `mcpServers`. |
| OpenAI Codex (CLI, IDE extension, ChatGPT app) | Edit config | `%CODEX_HOME%` or `%USERPROFILE%\.codex`, `config.toml`, `[mcp_servers.secondshell]` with `command` (a TOML literal string) and `args`. |
| Others (GitHub Copilot CLI, Antigravity, Zed, Cline, Roo Code, Kiro, Continue, JetBrains, opencode, ...) | Snippet | Shown as "Another app" with a ready-to-paste snippet. |

For any client that isn't supported, the page offers a generic snippet to copy:

```json
{ "mcpServers": { "secondshell": { "command": "<path to SecondShell.Mcp.exe>" } } }
```
