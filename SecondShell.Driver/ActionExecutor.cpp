#include "pch.h"
#include "ActionExecutor.h"

using namespace Axodox::Infrastructure;
using namespace SecondShell::Actions;
using namespace SecondShell::Capture;
using namespace SecondShell::Input;
using namespace SecondShell::Protocol;
using namespace SecondShell::Rpc;
using namespace std;

namespace SecondShell::Driver
{
  ActionExecutor::ActionExecutor(dependency_container* container) :
    _connection(container->resolve<HostConnection>()),
    _inputState(container->resolve<InputStateTracker>()),
    _mouse(container->resolve<MouseActionHandler>()),
    _keyboard(container->resolve<KeyboardActionHandler>()),
    _touch(container->resolve<TouchActionHandler>()),
    _pen(container->resolve<PenActionHandler>()),
    _capture(container->resolve<CaptureActionHandler>()),
    _windows(container->resolve<WindowActionHandler>()),
    _processes(container->resolve<ProcessActionHandler>()),
    _clipboard(container->resolve<ClipboardActionHandler>()),
    _capturer(container->resolve<ScreenCapturer>())
  {
    _connection->Peer().AddHandler(this, &ActionExecutor::ExecuteAction);
    _connection->Peer().AddHandler(this, &ActionExecutor::ResetInput);
    _connection->Peer().AddHandler(this, &ActionExecutor::GetScreen);
  }

  ActionExecutor::~ActionExecutor()
  {
    //_lifetime then waits for them to return
    CancelAsyncActions();
  }

  RpcResult<ExecuteActionResponse> ActionExecutor::ExecuteAction(const ExecuteActionRequest& request, const CancellationToken& cancellation)
  {
    //The session guard: nothing runs before the host has accepted this driver
    if (!_connection->WaitForAcceptance()) return JsonRpcError{ JsonRpcErrorCode::InvalidRequest, "The host has not accepted this driver." };
    if (!request.Action) return JsonRpcError{ JsonRpcErrorCode::InvalidParams, "The action is missing." };

    //Keeps this alive until the handler returns, whatever the order the services are destroyed in
    auto guard = _lifetime.try_guard();
    if (!guard) return JsonRpcError{ JsonRpcErrorCode::ConnectionClosed, "The driver is shutting down." };

    if (request.Action->IsAsync())
    {
      StartAsync(request.ActionId, request.Action);
      return ExecuteActionResponse{ ActionResult::Succeeded() };
    }

    return ExecuteActionResponse{ Execute(*request.Action, cancellation) };
  }

  RpcResult<ResetInputResponse> ActionExecutor::ResetInput(const ResetInputRequest& /*request*/, const CancellationToken& /*cancellation*/)
  {
    if (!_connection->WaitForAcceptance()) return JsonRpcError{ JsonRpcErrorCode::InvalidRequest, "The host has not accepted this driver." };

    auto guard = _lifetime.try_guard();
    if (!guard) return JsonRpcError{ JsonRpcErrorCode::ConnectionClosed, "The driver is shutting down." };

    CancelAsyncActions();
    return ResetInputResponse{ _inputState->ReleaseAll() };
  }

  RpcResult<ScreenResponse> ActionExecutor::GetScreen(const GetScreenRequest& /*request*/, const CancellationToken& /*cancellation*/)
  {
    if (!_connection->WaitForAcceptance()) return JsonRpcError{ JsonRpcErrorCode::InvalidRequest, "The host has not accepted this driver." };

    auto screen = _capturer->Screen();
    return ScreenResponse{ screen.Width, screen.Height };
  }

  value_ptr<ActionResult> ActionExecutor::Execute(const Action& action, const CancellationToken& cancellation)
  {
    try
    {
      switch (action.Kind())
      {
      case ActionKind::Mouse:
        return _mouse->Execute(action, cancellation);
      case ActionKind::Keyboard:
        return _keyboard->Execute(action, cancellation);
      case ActionKind::Touch:
        return _touch->Execute(action, cancellation);
      case ActionKind::Pen:
        return _pen->Execute(action, cancellation);
      case ActionKind::Capture:
        return _capture->Execute(action, cancellation);
      case ActionKind::Window:
        return _windows->Execute(action, cancellation);
      case ActionKind::Process:
        return _processes->Execute(action, cancellation);
      case ActionKind::Clipboard:
        return _clipboard->Execute(action, cancellation);
      default:
        return ActionResult::Failed(ErrorCode::ActionFailed, format("{} is not available yet.", action.Name()));
      }
    }
    catch (const winrt::hresult_error& error)
    {
      //All input to this session is refused while the user's own session is locked (Findings.md 2.17); the host knows
      //whether it comes back soon and says so
      auto isInput = action.Kind() == ActionKind::Mouse || action.Kind() == ActionKind::Keyboard || action.Kind() == ActionKind::Touch || action.Kind() == ActionKind::Pen;
      if (isInput && error.code() == E_ACCESSDENIED)
      {
        _logger.log(log_severity::warning, "{}: Windows refused the input.", action.Name());
        return ActionResult::Failed(ErrorCode::InputUnavailable, "Windows refused the input: the user's own Windows session is locked, which stops all input to this session.");
      }

      auto message = winrt::to_string(error.message());
      _logger.log(log_severity::error, "{} failed: {}", action.Name(), message);
      return ActionResult::Failed(ErrorCode::ActionFailed, format("{} failed: {}", action.Name(), message));
    }
    catch (const exception& exception)
    {
      _logger.log(log_severity::error, "{} failed: {}", action.Name(), exception.what());
      return ActionResult::Failed(ErrorCode::ActionFailed, format("{} failed: {}", action.Name(), exception.what()));
    }
  }

  void ActionExecutor::StartAsync(uint64_t actionId, value_ptr<Action> action)
  {
    auto guard = _lifetime.try_guard();
    if (!guard) return;

    auto cancellation = make_shared<CancellationToken>();
    {
      lock_guard lock{ _mutex };
      _asyncActions[actionId] = cancellation;
    }

    thread([this, guard = move(guard), actionId, action = move(action), cancellation] {
      auto result = Execute(*action, *cancellation);
      {
        lock_guard lock{ _mutex };
        _asyncActions.erase(actionId);
      }

      _connection->Peer().Notify(ActionCompletedNotification{ actionId, move(result) });
      }).detach();
  }

  void ActionExecutor::CancelAsyncActions()
  {
    vector<shared_ptr<CancellationToken>> running;
    {
      lock_guard lock{ _mutex };
      for (auto& [actionId, cancellation] : _asyncActions) running.push_back(cancellation);
    }

    for (auto& cancellation : running) cancellation->Cancel();
  }
}
