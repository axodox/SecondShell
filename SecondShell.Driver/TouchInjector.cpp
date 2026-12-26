#include "pch.h"
#include "TouchInjector.h"

using namespace std;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace SecondShell::Input
{
  //Repeated sooner than this, Windows would see more input than there is
  const milliseconds _repeatAfter{ 40 };

  //A fingertip, in session pixels from its centre
  const int32_t _contactRadius = 4;
  const uint32_t _pressure = 819;  //of 1024

  namespace
  {
    POINTER_FLAGS FlagsOf(TouchPhase phase)
    {
      switch (phase)
      {
      case TouchPhase::Down:
        return POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      case TouchPhase::Moved:
        return POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      default:
        return POINTER_FLAG_UP;
      }
    }

    POINTER_TYPE_INFO PointerInfoOf(const TouchContact& contact)
    {
      POINTER_TYPE_INFO info{ .type = PT_TOUCH };
      auto& touch = info.touchInfo;
      touch.pointerInfo.pointerType = PT_TOUCH;
      touch.pointerInfo.pointerId = contact.Id;
      touch.pointerInfo.pointerFlags = FlagsOf(contact.Phase);
      touch.pointerInfo.ptPixelLocation = { contact.Position.X, contact.Position.Y };
      touch.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
      touch.rcContact = { contact.Position.X - _contactRadius, contact.Position.Y - _contactRadius, contact.Position.X + _contactRadius, contact.Position.Y + _contactRadius };
      touch.pressure = _pressure;
      return info;
    }
  }

  TouchInjector::TouchInjector() :
    _device(PT_TOUCH, MAX_TOUCH_COUNT),
    _heartbeat([this] { RepeatIfIdle(); })
  { }

  TouchInjector::~TouchInjector()
  {
    //The heartbeat then finds nothing to repeat
    lock_guard lock{ _mutex };
    _downContacts.clear();
  }

  void TouchInjector::Inject(span<const TouchContact> frame)
  {
    lock_guard lock{ _mutex };
    Send(frame);

    _downContacts.clear();
    for (auto& contact : frame)
    {
      if (contact.Phase != TouchPhase::Up) _downContacts.push_back({ contact.Id, contact.Position, TouchPhase::Moved });
    }

    if (_downContacts.empty()) _heartbeat.Stop();
    else _heartbeat.Start();
  }

  void TouchInjector::Send(span<const TouchContact> frame)
  {
    vector<POINTER_TYPE_INFO> touches;
    for (auto& contact : frame) touches.push_back(PointerInfoOf(contact));

    _device.Inject(touches);
    _lastInjection = steady_clock::now();
  }

  void TouchInjector::RepeatIfIdle()
  {
    lock_guard lock{ _mutex };
    if (_downContacts.empty() || steady_clock::now() - _lastInjection < _repeatAfter) return;

    Send(_downContacts);
  }
}
