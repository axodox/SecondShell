#pragma once
#include "JsonRpcPeer.h"
#include "PipeTransport.h"

namespace SecondShell::Driver
{
  //The driver's connection to the host, and the driver's half of the session guard (Design.md, Session guard): the host
  //must be in another session, and must accept this driver's session with driver/hello. Nothing touches input or the
  //screen before Hello returns true.
  class HostConnection
  {
    inline static const Axodox::Infrastructure::logger _logger{ "HostConnection" };

  public:
    explicit HostConnection(Axodox::Infrastructure::dependency_container* container);
    ~HostConnection();

    //Connects to the host's driver pipe; false if there is none, or if it is in this session (not a child session).
    bool Open(std::chrono::milliseconds timeout);

    //For the handlers, which are added between Open and Hello.
    Rpc::JsonRpcPeer& Peer();

    //Starts the peer and asks the host to accept this driver; false if it does not.
    bool Hello(std::chrono::milliseconds timeout);
    bool IsAccepted() const;

    //For the handlers of requests: the host may send some right after it accepted this driver, before Hello has its
    //answer; waits for that. Not for notifications, which are handled on the thread the answer arrives on.
    bool WaitForAcceptance();

    //The host's process, at the other end of the pipe.
    uint32_t HostProcessId() const;

    void WaitUntilClosed();

  private:
    //Declared before the transport and the peer, which use its channel, so it is destroyed after them
    Axodox::Networking::named_pipe_messaging_client _client;
    Axodox::Infrastructure::event_subscription _connectedSubscription;
    Axodox::Threading::manual_reset_event _connected;
    std::shared_ptr<Rpc::PipeTransport> _transport;
    std::unique_ptr<Rpc::JsonRpcPeer> _peer;
    Axodox::Infrastructure::event_subscription _closedSubscription;
    Axodox::Threading::manual_reset_event _closed;
    std::atomic_bool _isAccepted = false;
    Axodox::Threading::manual_reset_event _helloCompleted;

    bool RequestAcceptance(std::chrono::milliseconds timeout);

    void OnConnected(Axodox::Networking::messaging_client* client, Axodox::Networking::messaging_channel* channel);
  };
}
