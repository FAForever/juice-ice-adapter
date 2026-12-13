#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct juice_agent;

namespace native_ice::netlink
{
  enum class IceState
  {
    New = 0,
    Checking,
    Connected,
    Completed,
    Failed,
    Disconnected
  };

  const char* IceStateName(IceState state);
  void SetIceLogCallback(std::function<void(const std::string&)> cb);

  using DnsResolverFn = std::function<std::string(const std::string& host)>;
  void SetDnsResolverForTesting(DnsResolverFn resolver);
  void ClearDnsCacheForTesting();

  struct IceServerConfig
  {
    std::string stunHost;
    std::uint16_t stunPort = 3478;
    std::string turnHost;
    std::uint16_t turnPort = 3478;
    std::string turnUsername;
    std::string turnPassword;
  };

  void PrefetchIceServers(const std::vector<IceServerConfig>& servers);

  struct SelectedIceEndpoints
  {
    std::string stunHost;
    std::uint16_t stunPort = 3478;
    std::vector<IceServerConfig> turnServers;
  };

  struct SelectedCandidatePair
  {
    std::string localAddress;
    std::string localType;
    std::string remoteAddress;
    std::string remoteType;
  };

  SelectedIceEndpoints SelectIceEndpoints(const std::vector<IceServerConfig>& servers, bool forceRelay);

  struct IceAgentCallbacks
  {
    std::function<void(IceState state)> onStateChanged;
    std::function<void()> onGatheringDone;
    std::function<void(const std::uint8_t* data, std::size_t size)> onData;
  };

  // Thin RAII wrapper over libjuice's juice_agent_t for a single peer link.
  class IceAgent
  {
  public:
    IceAgent(std::string bindAddress, IceAgentCallbacks callbacks);
    ~IceAgent();

    IceAgent(const IceAgent&) = delete;
    IceAgent& operator=(const IceAgent&) = delete;

    bool Start(const std::vector<IceServerConfig>& servers, bool forceRelay = false, bool controlling = true);
    bool SetRemoteDescription(const std::string& sdp);
    void SetRemoteGatheringDone();

    std::string LocalDescription() const;
    SelectedCandidatePair SelectedCandidates() const;
    bool IsUsingRelay() const;
    bool Send(const std::uint8_t* data, std::size_t size);
    void Close();

    // Internal dispatchers called by libjuice C callbacks.
    void DispatchStateChanged(IceState state);
    void DispatchGatheringDone();
    void DispatchRecv(const char* data, std::size_t size);

  private:
    std::string mBindAddress;
    IceAgentCallbacks mCallbacks;

    mutable std::mutex mMutex;
    juice_agent* mAgent = nullptr;
  };
} // namespace native_ice::netlink
