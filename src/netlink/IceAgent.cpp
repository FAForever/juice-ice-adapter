#include "netlink/IceAgent.h"
#include "bridge/Socket.h"

#include <juice/juice.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef _WIN32
#include <netdb.h>
#endif

extern "C" std::uint32_t juice_crc32(const void* data, std::size_t size);

namespace native_ice::netlink
{
  namespace
  {
    IceState MapJuiceState(juice_state_t state)
    {
      switch (state) {
        case JUICE_STATE_DISCONNECTED: return IceState::Disconnected;
        case JUICE_STATE_GATHERING:    return IceState::New;
        case JUICE_STATE_CONNECTING:   return IceState::Checking;
        case JUICE_STATE_CONNECTED:    return IceState::Connected;
        case JUICE_STATE_COMPLETED:    return IceState::Completed;
        case JUICE_STATE_FAILED:       return IceState::Failed;
      }
      return IceState::Disconnected;
    }
  } // namespace

  struct IceAgentTrampoline
  {
    static void OnStateChanged(juice_agent_t* /*agent*/, juice_state_t state, void* userPtr)
    {
      if (auto* self = static_cast<IceAgent*>(userPtr)) {
        self->DispatchStateChanged(MapJuiceState(state));
      }
    }

    static void OnGatheringDone(juice_agent_t* /*agent*/, void* userPtr)
    {
      if (auto* self = static_cast<IceAgent*>(userPtr)) {
        self->DispatchGatheringDone();
      }
    }

    static void OnRecv(juice_agent_t* /*agent*/, const char* data, std::size_t size, void* userPtr)
    {
      if (auto* self = static_cast<IceAgent*>(userPtr)) {
        self->DispatchRecv(data, size);
      }
    }
  };

  namespace
  {
    std::mutex gLogMutex;
    std::function<void(const std::string&)> gLogCallback;
    juice_log_level_t gConfiguredLogLevel = JUICE_LOG_LEVEL_WARN;

    struct DnsCacheEntry
    {
      std::string ip;
      std::chrono::steady_clock::time_point expiresAt;
    };

    constexpr auto kDnsCacheTtl = std::chrono::seconds(300);

    struct DnsState
    {
      std::mutex mutex;
      std::condition_variable cv;
      std::unordered_map<std::string, DnsCacheEntry> cache;
      std::unordered_set<std::string> inFlight;
      DnsResolverFn resolverOverride;
    };

    // Immortal heap allocation so an in-flight detached getaddrinfo() never touches destroyed statics at exit.
    DnsState& GetDnsState()
    {
      static auto* s = new DnsState();
      return *s;
    }

    bool IsIpLiteral(const std::string& host)
    {
      in_addr addr4{};
      if (inet_pton(AF_INET, host.c_str(), &addr4) == 1) {
        return true;
      }
      in6_addr addr6{};
      return inet_pton(AF_INET6, host.c_str(), &addr6) == 1;
    }

    std::string DefaultResolveHost(const std::string& host)
    {
      addrinfo hints{};
      hints.ai_family = AF_UNSPEC;
      hints.ai_socktype = SOCK_DGRAM;

      addrinfo* result = nullptr;
      int rc = getaddrinfo(host.c_str(), nullptr, &hints, &result);
#ifdef _WIN32
      bool wsaInitialized = false;
      if (rc == WSANOTINITIALISED) {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
          wsaInitialized = true;
          rc = getaddrinfo(host.c_str(), nullptr, &hints, &result);
        }
      }
#endif
      std::string resolved;
      if (rc == 0 && result != nullptr) {
        char buf[INET6_ADDRSTRLEN]{};
        // Prefer IPv4, matching libjuice's agent_resolve_servers preference.
        for (const addrinfo* p = result; p != nullptr; p = p->ai_next) {
          if (p->ai_family == AF_INET) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
            if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) != nullptr) {
              resolved = buf;
              break;
            }
          } else if (p->ai_family == AF_INET6 && resolved.empty()) {
            const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(p->ai_addr);
            if (inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf)) != nullptr) {
              resolved = buf;
            }
          }
        }
        freeaddrinfo(result);
      }
#ifdef _WIN32
      if (wsaInitialized) {
        WSACleanup();
      }
#endif
      return resolved;
    }

    std::string ResolveHostCached(const std::string& host)
    {
      if (host.empty() || IsIpLiteral(host)) {
        return host;
      }

      auto& dns = GetDnsState();
      const auto now = std::chrono::steady_clock::now();
      DnsResolverFn resolver;
      std::string staleIp;
      bool shouldSpawn = false;
      {
        std::lock_guard lock(dns.mutex);
        if (const auto it = dns.cache.find(host); it != dns.cache.end()) {
          if (now < it->second.expiresAt) {
            return it->second.ip;
          }
          staleIp = it->second.ip;
        }
        if (dns.inFlight.insert(host).second) {
          shouldSpawn = true;
          resolver = dns.resolverOverride;
        }
      }

      if (shouldSpawn) {
        // Warm/refresh the cache asynchronously so IceAgent::Start() never blocks Bridge::Run().
        std::thread([host, resolver = std::move(resolver)]() {
          auto& state = GetDnsState();
          const std::string resolved = resolver ? resolver(host) : DefaultResolveHost(host);
          {
            std::lock_guard lock(state.mutex);
            if (!resolved.empty()) {
              state.cache[host] = DnsCacheEntry{resolved, std::chrono::steady_clock::now() + kDnsCacheTtl};
            }
            state.inFlight.erase(host);
          }
          state.cv.notify_all();
        }).detach();
      }

      return staleIp.empty() ? host : staleIp;
    }

    int LogVerbosityRank(juice_log_level_t level)
    {
      switch (level) {
        case JUICE_LOG_LEVEL_NONE:    return 0;
        case JUICE_LOG_LEVEL_FATAL:   return 1;
        case JUICE_LOG_LEVEL_ERROR:   return 2;
        case JUICE_LOG_LEVEL_WARN:    return 3;
        case JUICE_LOG_LEVEL_INFO:    return 4;
        case JUICE_LOG_LEVEL_DEBUG:   return 5;
        case JUICE_LOG_LEVEL_VERBOSE: return 6;
      }
      return 3;
    }

    bool IsNoisyHandshakeWarn(const std::string& text)
    {
      return text.find("Received unexpected non-STUN datagram") != std::string::npos
          || text.find("Send failed, errno=10051") != std::string::npos
          || text.find("Send failed, errno=101") != std::string::npos;
    }

    const char* JuiceLogLevelName(juice_log_level_t level)
    {
      switch (level) {
        case JUICE_LOG_LEVEL_VERBOSE: return "VERBOSE";
        case JUICE_LOG_LEVEL_DEBUG:   return "DEBUG";
        case JUICE_LOG_LEVEL_INFO:    return "INFO";
        case JUICE_LOG_LEVEL_WARN:    return "WARN";
        case JUICE_LOG_LEVEL_ERROR:   return "ERROR";
        case JUICE_LOG_LEVEL_FATAL:   return "FATAL";
        case JUICE_LOG_LEVEL_NONE:    return "NONE";
      }
      return "UNKNOWN";
    }

    void OnJuiceLog(juice_log_level_t level, const char* message)
    {
      if (message == nullptr) {
        return;
      }

      std::string text(message);
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
      }

      if (level == JUICE_LOG_LEVEL_WARN && IsNoisyHandshakeWarn(text)) {
        level = JUICE_LOG_LEVEL_DEBUG;
      }

      std::function<void(const std::string&)> cb;
      juice_log_level_t configuredLevel = JUICE_LOG_LEVEL_WARN;
      {
        std::lock_guard lock(gLogMutex);
        cb = gLogCallback;
        configuredLevel = gConfiguredLogLevel;
      }
      if (cb && LogVerbosityRank(level) <= LogVerbosityRank(configuredLevel)) {
        cb(std::string("libjuice [") + JuiceLogLevelName(level) + "] " + text);
      }
    }
  } // namespace

  void SetDnsResolverForTesting(DnsResolverFn resolver)
  {
    auto& dns = GetDnsState();
    std::unique_lock lock(dns.mutex);
    dns.cv.wait(lock, [&dns] { return dns.inFlight.empty(); });
    dns.resolverOverride = std::move(resolver);
  }

  void ClearDnsCacheForTesting()
  {
    auto& dns = GetDnsState();
    std::unique_lock lock(dns.mutex);
    dns.cv.wait(lock, [&dns] { return dns.inFlight.empty(); });
    dns.cache.clear();
  }

  void PrefetchIceServers(const std::vector<IceServerConfig>& servers)
  {
    for (const auto& s : servers) {
      if (!s.stunHost.empty()) {
        (void)ResolveHostCached(s.stunHost);
      }
      if (!s.turnHost.empty()) {
        (void)ResolveHostCached(s.turnHost);
      }
    }
  }

  void SetIceLogCallback(std::function<void(const std::string&)> cb)
  {
    const bool hasCb = static_cast<bool>(cb);
    juice_log_level_t level = JUICE_LOG_LEVEL_WARN;
    if (hasCb) {
      if (const char* env = std::getenv("JUICE_LOG_LEVEL")) {
        if (std::strcmp(env, "VERBOSE") == 0) level = JUICE_LOG_LEVEL_VERBOSE;
        else if (std::strcmp(env, "DEBUG") == 0) level = JUICE_LOG_LEVEL_DEBUG;
        else if (std::strcmp(env, "INFO") == 0) level = JUICE_LOG_LEVEL_INFO;
      }
    }
    {
      std::lock_guard lock(gLogMutex);
      gLogCallback = std::move(cb);
      gConfiguredLogLevel = level;
    }
    if (hasCb) {
      juice_set_log_level(level);
      juice_set_log_handler(&OnJuiceLog);
    } else {
      juice_set_log_handler(nullptr);
    }
  }

  const char* IceStateName(IceState state)
  {
    switch (state) {
      case IceState::New:          return "New";
      case IceState::Checking:     return "Checking";
      case IceState::Connected:    return "Connected";
      case IceState::Completed:    return "Completed";
      case IceState::Failed:       return "Failed";
      case IceState::Disconnected: return "Disconnected";
    }
    return "Disconnected";
  }

  IceAgent::IceAgent(
    std::string bindAddress,
    IceAgentCallbacks callbacks
  )
    : mBindAddress(std::move(bindAddress))
    , mCallbacks(std::move(callbacks))
  {
  }

  IceAgent::~IceAgent()
  {
    Close();
  }

  SelectedIceEndpoints SelectIceEndpoints(const std::vector<IceServerConfig>& servers, bool forceRelay)
  {
    SelectedIceEndpoints selected;
    for (const auto& s : servers) {
      if (selected.stunHost.empty() && !s.stunHost.empty()) {
        selected.stunHost = s.stunHost;
        selected.stunPort = s.stunPort;
      }
      if (!s.turnHost.empty()) {
        selected.turnServers.push_back(s);
      }
    }
    if (forceRelay && !selected.turnServers.empty()) {
      selected.stunHost.clear();
      selected.stunPort = 3478;
    } else if (!forceRelay && selected.stunHost.empty() && !selected.turnServers.empty()) {
      // A TURN server answers STUN Binding requests too when no explicit STUN URL was provided.
      selected.stunHost = selected.turnServers[0].turnHost;
      selected.stunPort = selected.turnServers[0].turnPort;
    }
    return selected;
  }

  bool IceAgent::Start(const std::vector<IceServerConfig>& servers, bool forceRelay, bool controlling)
  {
    {
      std::lock_guard lock(mMutex);
      if (mAgent != nullptr) {
        return false;
      }
    }

    // Pre-initialize libjuice's static CRC32 lookup table before spawning agent threads
    // (libjuice lazily populates it without synchronization on first STUN FINGERPRINT check).
    static std::once_flag crcInitOnce;
    std::call_once(crcInitOnce, [] { juice_crc32("", 0); });

    juice_config_t config{};
    config.concurrency_mode = JUICE_CONCURRENCY_MODE_THREAD;
    config.consent_from_requests = true;
    config.ice_role = controlling ? JUICE_ICE_ROLE_CONTROLLING : JUICE_ICE_ROLE_CONTROLLED;

    const SelectedIceEndpoints selected = SelectIceEndpoints(servers, forceRelay);
    const std::string resolvedStunHost = ResolveHostCached(selected.stunHost);
    std::vector<std::string> resolvedTurnHosts;
    resolvedTurnHosts.reserve(selected.turnServers.size());
    std::vector<juice_turn_server_t> turnServers;
    turnServers.reserve(selected.turnServers.size());
    for (const auto& s : selected.turnServers) {
      std::string resolved = ResolveHostCached(s.turnHost);
      if (resolved.empty()) {
        continue;
      }
      resolvedTurnHosts.push_back(std::move(resolved));
      juice_turn_server_t ts{};
      ts.host = resolvedTurnHosts.back().c_str();
      ts.port = s.turnPort;
      ts.username = s.turnUsername.c_str();
      ts.password = s.turnPassword.c_str();
      turnServers.push_back(ts);
    }

    if (!resolvedStunHost.empty()) {
      config.stun_server_host = resolvedStunHost.c_str();
      config.stun_server_port = selected.stunPort;
    }
    if (!turnServers.empty()) {
      config.turn_servers = turnServers.data();
      config.turn_servers_count = static_cast<int>(turnServers.size());
    }
    if (!mBindAddress.empty()) {
      config.bind_address = mBindAddress.c_str();
    }

    config.cb_state_changed = &IceAgentTrampoline::OnStateChanged;
    config.cb_gathering_done = &IceAgentTrampoline::OnGatheringDone;
    config.cb_recv = &IceAgentTrampoline::OnRecv;
    config.user_ptr = this;

    juice_agent* agent = juice_create(&config);
    if (agent == nullptr) {
      return false;
    }
    {
      std::lock_guard lock(mMutex);
      if (mAgent != nullptr) {
        juice_destroy(agent);
        return false;
      }
      mAgent = agent;
    }

    if (juice_gather_candidates(agent) != JUICE_ERR_SUCCESS) {
      {
        std::lock_guard lock(mMutex);
        if (mAgent == agent) {
          mAgent = nullptr;
        }
      }
      juice_destroy(agent);
      return false;
    }
    return true;
  }

  bool IceAgent::SetRemoteDescription(const std::string& sdp)
  {
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
    }
    if (agent == nullptr) {
      return false;
    }
    return juice_set_remote_description(agent, sdp.c_str()) == JUICE_ERR_SUCCESS;
  }

  void IceAgent::SetRemoteGatheringDone()
  {
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
    }
    if (agent != nullptr) {
      juice_set_remote_gathering_done(agent);
    }
  }

  std::string IceAgent::LocalDescription() const
  {
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
    }
    if (agent == nullptr) {
      return {};
    }
    char buf[16384]{};
    if (juice_get_local_description(agent, buf, sizeof(buf)) != JUICE_ERR_SUCCESS) {
      return {};
    }
    return std::string(buf);
  }

  namespace
  {
    void ParseCandidateSummary(const char* sdp, std::string& outAddress, std::string& outType)
    {
      if (sdp == nullptr || *sdp == '\0') {
        return;
      }
      std::string line(sdp);
      if (line.rfind("a=candidate:", 0) == 0) {
        line.erase(0, 12);
      }
      std::istringstream iss(line);
      std::string foundation, component, protocol, priority, ip, port, typKw, type;
      if (iss >> foundation >> component >> protocol >> priority >> ip >> port >> typKw >> type) {
        if (typKw == "typ") {
          outAddress = ip + ":" + port;
          outType = type;
        }
      }
    }
  } // namespace

  SelectedCandidatePair IceAgent::SelectedCandidates() const
  {
    SelectedCandidatePair pair;
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
    }
    if (agent == nullptr) {
      return pair;
    }
    char local[512]{};
    char remote[512]{};
    if (juice_get_selected_candidates(agent, local, sizeof(local), remote, sizeof(remote)) != JUICE_ERR_SUCCESS) {
      return pair;
    }
    ParseCandidateSummary(local, pair.localAddress, pair.localType);
    ParseCandidateSummary(remote, pair.remoteAddress, pair.remoteType);
    return pair;
  }

  bool IceAgent::IsUsingRelay() const
  {
    const SelectedCandidatePair pair = SelectedCandidates();
    return pair.localType == "relay" || pair.remoteType == "relay";
  }

  bool IceAgent::Send(const std::uint8_t* data, std::size_t size)
  {
    if (data == nullptr || size == 0) {
      return false;
    }
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
    }
    if (agent == nullptr) {
      return false;
    }
    return juice_send(agent, reinterpret_cast<const char*>(data), size) == JUICE_ERR_SUCCESS;
  }

  void IceAgent::Close()
  {
    juice_agent* agent = nullptr;
    {
      std::lock_guard lock(mMutex);
      agent = mAgent;
      mAgent = nullptr;
    }
    if (agent != nullptr) {
      juice_destroy(agent);
    }
  }

  void IceAgent::DispatchStateChanged(IceState state)
  {
    if (mCallbacks.onStateChanged) {
      mCallbacks.onStateChanged(state);
    }
  }

  void IceAgent::DispatchGatheringDone()
  {
    if (mCallbacks.onGatheringDone) {
      mCallbacks.onGatheringDone();
    }
  }

  void IceAgent::DispatchRecv(const char* data, std::size_t size)
  {
    if (data != nullptr && size > 0 && mCallbacks.onData) {
      mCallbacks.onData(reinterpret_cast<const std::uint8_t*>(data), size);
    }
  }
} // namespace native_ice::netlink
