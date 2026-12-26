#pragma once

namespace SecondShell::Input
{
  //Mouse and keyboard input with SendInput, in effect when it returns: InputInjector's follows a little later, and drops
  //the scan codes of keys (Findings.md 2.18). Mixing the two would change the order of the input.
  struct Win32Input
  {
    //Throws access denied while Windows refuses input, as the user's session is locked. The input functions do not all
    //report it.
    static void CheckIsAccepted();

    static void Send(const MOUSEINPUT& input);
    static void Send(const KEYBDINPUT& input);

  private:
    static void Send(INPUT input);
  };
}
