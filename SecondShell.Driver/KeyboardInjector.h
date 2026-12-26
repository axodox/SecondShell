#pragma once
#include "IKeyboardInjector.h"

namespace SecondShell::Input
{
  class KeyboardInjector : public IKeyboardInjector
  {
  public:
    virtual void Press(uint16_t virtualKey) override;
    virtual void Release(uint16_t virtualKey) override;
    virtual void TypeCharacter(char32_t character) override;

  private:
    void InjectKey(uint16_t virtualKey, bool isUp);
    void InjectUnicode(wchar_t codeUnit);
  };
}
