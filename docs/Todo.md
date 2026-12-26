# Todo

Features to consider; not yet implemented.

## Working while the screen is locked: what is left

Built: Keep working while the screen is locked, `InputUnavailable`, and `isUserPresent` / `input` in `Check-Session` (Design.md, Working while the screen is locked; Findings.md 2.17). Still open:

- **UI Automation actions** (invoke, toggle or set value on an element found by name): on hold. They do not cover canvas or 3D views, which need real mouse and touch input.
- **The window** could show that the session is being kept unlocked behind the lock screen, e.g. in the status bar, for when the user comes back.

## Reset of a running session

`Initialize-Session` with `"existingSession": "Reset"` on a session that was already running returned the same session id and driver PID 3 times out of 5, without saying it hadn't reset anything. Either reset the running session (log it off and start a new one) or say that it didn't.

## Session lost right after starting

Twice, `Initialize-Session` returned `Ready` with the driver connected, and the next `Run-Sequence` failed with `SessionNotActive`; `Check-Session` then showed the driver disconnected. Once, the session ended on its own within 25 minutes of a `Set-Display` change from 3840×2160 back to 1920×1080 (possibly unrelated).

## The first touch is sometimes canceled

`SessionProbeTests::TouchReachesApplicationsAsTouch` fails now and then (3 of 9 runs which changed the display before it, 0 of 5 runs of it alone, 2026-12-26): Windows cancels the driver's first tap (`POINTER_FLAG_CANCELED`) and the next frame puts the finger down again, so the application sees two taps. It happened with `InputInjector` and with synthetic pointer devices. Ruled out by measuring, in a session a while after its start: a gap in the heartbeat (60 holds), a display change shortly before (15 taps), a new touch device (210 taps). Left to try: the first touch of a new session, after a display change.

## Tighter window resize (optional)

Change the host window's resize logic so it leaves no empty space around the display view. This must not interfere with window swapping.

## Microsoft Store shipping

Prepared (`Packaging\Store.md`): the Store's upload, the certification kit's results, the justifications and the notes for certification. Left: reserving the name in Partner Center and setting its identity in AppVeyor, a privacy policy, checking whether child sessions work on Windows Home, and the Store's answer on `unvirtualizedResources`.

## Tray icon shows agent activity

The tray icon should indicate when an agent is actively using the app.
