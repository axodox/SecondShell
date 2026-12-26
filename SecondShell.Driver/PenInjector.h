#pragma once
#include "IPenInjector.h"
#include "InjectionHeartbeat.h"
#include "SyntheticPointerDevice.h"

namespace SecondShell::Input
{
  //The pen with a synthetic pointer device; while it is in range it repeats the last state, as Windows needs.
  class PenInjector : public IPenInjector
  {
  public:
    PenInjector();
    ~PenInjector();

    virtual void Inject(const PenState& state) override;

  private:
    std::mutex _mutex;
    SyntheticPointerDevice _device;
    PenState _state;  //as last injected
    std::chrono::steady_clock::time_point _lastInjection;
    InjectionHeartbeat _heartbeat;  //last: stops before the rest is destroyed

    void Send(const PenState& state, POINTER_FLAGS flags);
    void RepeatIfIdle();
  };
}
