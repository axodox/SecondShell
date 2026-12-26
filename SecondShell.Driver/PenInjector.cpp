#include "pch.h"
#include "PenInjector.h"

using namespace std;
using namespace std::chrono;

namespace SecondShell::Input
{
  const milliseconds _repeatAfter{ 40 };
  const float _maxPressure = 1024.f;

  namespace
  {
    //The pointer flags for going from one state to the next
    POINTER_FLAGS FlagsOf(const PenState& previous, const PenState& next)
    {
      if (!next.IsInRange) return POINTER_FLAG_UPDATE;

      POINTER_FLAGS flags = POINTER_FLAG_INRANGE;
      if (next.IsInContact) flags |= POINTER_FLAG_INCONTACT;

      if (next.IsInContact && !previous.IsInContact) flags |= POINTER_FLAG_DOWN;
      else if (!next.IsInContact && previous.IsInContact) flags |= POINTER_FLAG_UP;
      else flags |= POINTER_FLAG_UPDATE;
      return flags;
    }

    //The eraser end shows as inverted while hovering, and as inverted and erasing in contact (Findings.md 2.14)
    PEN_FLAGS PenFlagsOf(const PenState& state)
    {
      PEN_FLAGS flags = PEN_FLAG_NONE;
      if (state.IsBarrelPressed) flags |= PEN_FLAG_BARREL;
      if (state.IsEraser) flags |= state.IsInContact ? PEN_FLAG_INVERTED | PEN_FLAG_ERASER : PEN_FLAG_INVERTED;
      return flags;
    }
  }

  PenInjector::PenInjector() :
    _device(PT_PEN, 1),
    _heartbeat([this] { RepeatIfIdle(); })
  { }

  PenInjector::~PenInjector()
  {
    lock_guard lock{ _mutex };
    _state = {};
  }

  void PenInjector::Inject(const PenState& state)
  {
    lock_guard lock{ _mutex };
    //Out of range already, there is nothing to tell
    if (!state.IsInRange && !_state.IsInRange) return;

    //Windows ignores the other end while the pen stays in range: a hand turning the pen over takes it away first
    if (state.IsInRange && _state.IsInRange && state.IsEraser != _state.IsEraser)
    {
      auto away = _state;
      away.IsInRange = false;
      away.IsInContact = false;
      Send(away, FlagsOf(_state, away));
      _state = away;
    }

    Send(state, FlagsOf(_state, state));
    _state = state;

    if (_state.IsInRange) _heartbeat.Start();
    else _heartbeat.Stop();
  }

  void PenInjector::Send(const PenState& state, POINTER_FLAGS flags)
  {
    POINTER_TYPE_INFO info{ .type = PT_PEN };
    auto& pen = info.penInfo;
    pen.pointerInfo.pointerType = PT_PEN;
    pen.pointerInfo.pointerFlags = flags;
    pen.pointerInfo.ptPixelLocation = { state.Position.X, state.Position.Y };
    pen.penFlags = PenFlagsOf(state);
    pen.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION;
    pen.pressure = state.IsInContact ? uint32_t(lround(state.Pressure * _maxPressure)) : 0;
    pen.tiltX = state.TiltX;
    pen.tiltY = state.TiltY;
    pen.rotation = state.Rotation;

    _device.Inject({ &info, 1 });
    _lastInjection = steady_clock::now();
  }

  void PenInjector::RepeatIfIdle()
  {
    lock_guard lock{ _mutex };
    if (!_state.IsInRange || steady_clock::now() - _lastInjection < _repeatAfter) return;

    Send(_state, FlagsOf(_state, _state));
  }
}
