#pragma once
#include "ITouchInjector.h"
#include "InjectionHeartbeat.h"
#include "SyntheticPointerDevice.h"

namespace SecondShell::Input
{
  //Touch with a synthetic pointer device; while fingers are down it repeats the last frame, as Windows needs.
  class TouchInjector : public ITouchInjector
  {
  public:
    TouchInjector();
    ~TouchInjector();

    virtual void Inject(std::span<const TouchContact> frame) override;

  private:
    std::mutex _mutex;
    SyntheticPointerDevice _device;
    std::vector<TouchContact> _downContacts;  //as last injected
    std::chrono::steady_clock::time_point _lastInjection;
    InjectionHeartbeat _heartbeat;  //last: stops before the rest is destroyed

    void Send(std::span<const TouchContact> frame);
    void RepeatIfIdle();
  };
}
