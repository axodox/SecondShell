#pragma once

namespace SecondShell::Input
{
  //A touch screen or a pen simulated by Windows, plugged in at the first input.
  class SyntheticPointerDevice
  {
  public:
    SyntheticPointerDevice(POINTER_INPUT_TYPE type, uint32_t maxContacts);

    //One frame: all contacts of the device. Throws access denied while Windows refuses input.
    void Inject(std::span<const POINTER_TYPE_INFO> contacts);

  private:
    POINTER_INPUT_TYPE _type;
    uint32_t _maxContacts;
    std::unique_ptr<std::remove_pointer_t<HSYNTHETICPOINTERDEVICE>, decltype(&DestroySyntheticPointerDevice)> _device;
  };
}
