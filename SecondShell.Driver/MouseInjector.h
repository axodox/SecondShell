#pragma once
#include "IMouseInjector.h"

namespace SecondShell::Input
{
  class MouseInjector : public IMouseInjector
  {
  public:
    virtual Point Position() const override;
    virtual Point ScreenSize() const override;

    virtual void MoveTo(Point position) override;
    virtual void Press(Actions::MouseButton button) override;
    virtual void Release(Actions::MouseButton button) override;
    virtual void Wheel(float notches, Actions::WheelAxis axis) override;

  private:
    std::mutex _moveMutex;

    void Inject(uint32_t flags, int32_t data = 0, int32_t x = 0, int32_t y = 0);
  };
}
