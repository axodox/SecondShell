#include "pch.h"
#include "SyntheticPointerDevice.h"
#include "Win32Input.h"

using namespace std;

namespace SecondShell::Input
{
  SyntheticPointerDevice::SyntheticPointerDevice(POINTER_INPUT_TYPE type, uint32_t maxContacts) :
    _type(type),
    _maxContacts(maxContacts),
    _device(nullptr, &DestroySyntheticPointerDevice)
  { }

  void SyntheticPointerDevice::Inject(span<const POINTER_TYPE_INFO> contacts)
  {
    Win32Input::CheckIsAccepted();

    if (!_device)
    {
      _device.reset(CreateSyntheticPointerDevice(_type, _maxContacts, POINTER_FEEDBACK_DEFAULT));
      winrt::check_bool(_device != nullptr);
    }
    winrt::check_bool(InjectSyntheticPointerInput(_device.get(), contacts.data(), uint32_t(contacts.size())));
  }
}
