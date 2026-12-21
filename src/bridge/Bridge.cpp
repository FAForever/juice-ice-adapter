#include "bridge/Bridge.h"

#include "netlink/Signal.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <limits>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <timeapi.h>
#endif

namespace native_ice::bridge
{
  namespace
  {
    template <typename IntT>
    bool ParseStrictInt(const char* v, IntT& out)
    {
      if (v == nullptr || *v == '\0') {
        return false;
      }
      const std::string_view sv(v);
      const char* begin = sv.data();
      const char* end = begin + sv.size();
      const auto [ptr, ec] = std::from_chars(begin, end, out);
      return ec == std::errc{} && ptr == end;
    }

    std::uint16_t ParsePortArg(const char* v)
    {
      std::int64_t parsed = 0;
      if (!ParseStrictInt(v, parsed) || parsed <= 0 || parsed > 65535) {
        return 0;
      }
      return static_cast<std::uint16_t>(parsed);
    }

    std::uint16_t QueryBoundPort(SocketHandle s)
    {
      sockaddr_in addr{};
      socklen_t len = sizeof(addr);
      if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        return ntohs(addr.sin_port);
      }
      return 0;
    }

    std::uint16_t PickFreeUdpPort(const std::string& ip)
    {
      std::uint16_t ephemeral = 0;
      SocketHandle s = BindUdpLoopback(ip, ephemeral);
      if (s != kInvalidSocket) {
        CloseSocket(s);
        if (ephemeral != 0) {
          return ephemeral;
        }
      }
      for (std::uint16_t candidate = 20000; candidate < 21000; ++candidate) {
        std::uint16_t port = candidate;
        SocketHandle fallback = BindUdpLoopback(ip, port);
        if (fallback != kInvalidSocket) {
          CloseSocket(fallback);
          return port;
        }
      }
      return 0;
    }

    nlohmann::json GpgArgsToJson(const std::vector<GpgArg>& args)
    {
      nlohmann::json arr = nlohmann::json::array();
      for (const auto& a : args) {
        if (std::holds_alternative<std::int32_t>(a)) {
          arr.push_back(std::get<std::int32_t>(a));
        } else {
          arr.push_back(std::get<std::string>(a));
        }
      }
      return arr;
    }

    std::vector<GpgArg> JsonToGpgArgs(const nlohmann::json& arr)
    {
      std::vector<GpgArg> args;
      if (!arr.is_array()) {
        return args;
      }
      for (const auto& item : arr) {
        if (item.is_number_unsigned()) {
          const auto uval = item.get<std::uint64_t>();
          if (uval <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
            args.emplace_back(static_cast<std::int32_t>(uval));
          } else {
            args.emplace_back(item.dump());
          }
        } else if (item.is_number_integer()) {
          const auto sval = item.get<std::int64_t>();
          if (sval >= std::numeric_limits<std::int32_t>::min() &&
              sval <= std::numeric_limits<std::int32_t>::max())
          {
            args.emplace_back(static_cast<std::int32_t>(sval));
          } else {
            args.emplace_back(item.dump());
          }
        } else if (item.is_boolean()) {
          args.emplace_back(static_cast<std::int32_t>(item.get<bool>() ? 1 : 0));
        } else if (item.is_string()) {
          args.emplace_back(item.get<std::string>());
        } else {
          args.emplace_back(item.dump());
        }
      }
      return args;
    }
  } // namespace

  BridgeOptions ParseBridgeArgs(int argc, char** argv)
  {
    BridgeOptions opt;
    auto nextVal = [&](int& i) -> const char* {
      if (i + 1 < argc) {
        return argv[++i];
      }
      return nullptr;
    };

    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--id" || arg == "--user-id") {
        if (const char* v = nextVal(i)) {
          std::int64_t parsed = 0;
          if (ParseStrictInt(v, parsed)) {
            opt.id = parsed;
          }
        }
      } else if (arg == "--game-id") {
        if (const char* v = nextVal(i)) {
          std::int64_t parsed = 0;
          if (ParseStrictInt(v, parsed)) {
            opt.gameId = parsed;
          }
        }
      } else if (arg == "--login" || arg == "--user-name") {
        if (const char* v = nextVal(i)) opt.login = v;
      } else if (arg == "--rpc-port") {
        if (const char* v = nextVal(i)) opt.rpcPort = ParsePortArg(v);
      } else if (arg == "--gpgnet-port") {
        if (const char* v = nextVal(i)) opt.gpgnetPort = ParsePortArg(v);
      } else if (arg == "--lobby-port") {
        if (const char* v = nextVal(i)) opt.lobbyPort = ParsePortArg(v);
      } else if (arg == "--force-relay" || arg == "--force-turn-relay") {
        opt.forceRelay = true;
      } else if (arg == "--version" || arg == "-V") {
        opt.showVersion = true;
      } else if (arg == "--duplicate-ms") {
        if (const char* v = nextVal(i)) {
          if (std::string(v) == "off") {
            opt.duplicateMs = -1;
          } else {
            std::int64_t parsed = 0;
            if (ParseStrictInt(v, parsed)) {
              if (parsed < 0) {
                opt.duplicateMs = -1;
              } else {
                opt.duplicateMs = static_cast<int>(parsed > 500 ? 500 : parsed);
              }
            }
          }
        }
      } else if (arg == "--bind-address") {
        if (const char* v = nextVal(i)) opt.bindAddress = v;
      } else if (arg == "--game-address") {
        if (const char* v = nextVal(i)) opt.gameAddress = v;
      } else if (arg == "--log-file") {
        if (const char* v = nextVal(i)) opt.logPath = v;
      } else if (arg == "--info-window" || arg == "--debug-window") {
        opt.showUiOnStart = true;
      } else if (arg == "--no-tray") {
        opt.enableTray = false;
      } else if (arg == "--delay-ui") {
        if (const char* v = nextVal(i)) {
          std::int64_t parsed = 0;
          if (ParseStrictInt(v, parsed) && parsed >= 0) {
            opt.delayUiMs = static_cast<int>(parsed > 60000 ? 60000 : parsed);
          }
        }
      }
      // Unknown flags (e.g. JVM/telemetry flags from FAF clients) are ignored.
    }
    return opt;
  }

  namespace
  {
    std::filesystem::path PathFromUtf8(const std::string& path)
    {
#ifdef _WIN32
      if (path.empty()) {
        return {};
      }
      auto convert = [&](UINT codePage, DWORD flags) -> std::wstring {
        const int needed = MultiByteToWideChar(
          codePage, flags, path.data(), static_cast<int>(path.size()), nullptr, 0
        );
        if (needed <= 0) {
          return {};
        }
        std::wstring wide(static_cast<std::size_t>(needed), L'\0');
        const int written = MultiByteToWideChar(
          codePage, flags, path.data(), static_cast<int>(path.size()), wide.data(), needed
        );
        if (written <= 0) {
          return {};
        }
        return wide;
      };
      std::wstring wide = convert(CP_UTF8, MB_ERR_INVALID_CHARS);
      if (wide.empty()) {
        wide = convert(CP_ACP, 0);
      }
      return std::filesystem::path(std::move(wide));
#else
      return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size())
      );
#endif
    }

    std::filesystem::path MakeRotatedLogPath(const std::filesystem::path& logPath)
    {
      std::filesystem::path out = logPath;
      if (out.extension() == ".log") {
        out.replace_extension("");
      }
      out += ".1.log";
      return out;
    }
  } // namespace

  void Logger::OpenFile(const char* mode)
  {
    const std::filesystem::path p = PathFromUtf8(mPath);
#ifdef _WIN32
    mFile = _wfopen(p.c_str(), (mode && mode[0] == 'w') ? L"w" : L"a");
#else
    mFile = std::fopen(p.c_str(), mode);
#endif
    if (mFile != nullptr && mode && mode[0] == 'a') {
      std::error_code ec;
      const auto sz = std::filesystem::file_size(p, ec);
      mBytesWritten = ec ? 0 : static_cast<std::size_t>(sz);
    } else {
      mBytesWritten = 0;
    }
  }

  void Logger::RotateLocked()
  {
    if (mFile != nullptr) {
      std::fclose(mFile);
      mFile = nullptr;
    }
    const std::filesystem::path cur = PathFromUtf8(mPath);
    const std::filesystem::path rotated = MakeRotatedLogPath(cur);
    std::error_code ec;
    std::filesystem::remove(rotated, ec);
    ec.clear();
    std::filesystem::rename(cur, rotated, ec);
    OpenFile(ec ? "a" : "w");
    if (ec) {
      // Avoid retrying rename on every line while another process holds the file open.
      mBytesWritten = 0;
    }
  }

  Logger::Logger(const std::string& path)
    : mPath(path)
  {
    if (!mPath.empty()) {
      OpenFile("a");
    }
  }

  Logger::~Logger()
  {
    std::lock_guard lock(mMutex);
    if (mFile != nullptr) {
      std::fclose(mFile);
      mFile = nullptr;
    }
  }

  void Logger::SetMaxBytesForTesting(std::size_t maxBytes)
  {
    std::lock_guard lock(mMutex);
    mMaxBytes = maxBytes;
  }

  void Logger::Write(const std::string& line)
  {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#ifdef _WIN32
    localtime_s(&tmBuf, &tt);
#else
    localtime_r(&tt, &tmBuf);
#endif
    char ts[96];
    std::snprintf(
      ts,
      sizeof(ts),
      "%04d-%02d-%02d %02d:%02d:%02d.%03d",
      tmBuf.tm_year + 1900,
      tmBuf.tm_mon + 1,
      tmBuf.tm_mday,
      tmBuf.tm_hour,
      tmBuf.tm_min,
      tmBuf.tm_sec,
      static_cast<int>(ms.count())
    );

    std::lock_guard lock(mMutex);
    std::fprintf(stderr, "[%s] [juice-ice] %s\n", ts, line.c_str());
    if (mFile != nullptr) {
      if (mMaxBytes > 0 && mBytesWritten >= mMaxBytes) {
        RotateLocked();
      }
      if (mFile != nullptr) {
        const int written = std::fprintf(mFile, "[%s] [juice-ice] %s\n", ts, line.c_str());
        std::fflush(mFile);
        if (written > 0) {
          mBytesWritten += static_cast<std::size_t>(written);
        }
      }
    }
  }

  Bridge::Bridge(BridgeOptions options, Logger& log)
    : mOptions(std::move(options))
    , mLog(log)
  {
    mRpcCallbacks = BuildRpcCallbacks();
    mSnapshot.localId = mOptions.id;
    mSnapshot.gameId = mOptions.gameId;
    mSnapshot.localLogin = mOptions.login;
    mSnapshot.rpcPort = mOptions.rpcPort;
    mSnapshot.gpgnetPort = mOptions.gpgnetPort;
    mSnapshot.lobbyPort = mOptions.lobbyPort;
    mSnapshot.forceRelay = mOptions.forceRelay;
    mSnapshot.duplicateMs = mOptions.duplicateMs;
    mSnapshot.logPath = mOptions.logPath;
  }

  Bridge::~Bridge()
  {
    for (auto& [id, peer] : mPeers) {
      if (peer) {
        peer->Close();
      }
    }
    mPeers.clear();
    mWakeup.Close();
    CloseSocket(mRpcClient);
    CloseSocket(mRpcListen);
    CloseSocket(mGpgClient);
    CloseSocket(mGpgListen);
  }

  bool Bridge::Listen()
  {
    if (mRpcListen != kInvalidSocket && mGpgListen != kInvalidSocket) {
      return true;
    }

    mRpcListen = ListenTcpLoopback(mOptions.rpcPort);
    if (mRpcListen == kInvalidSocket) {
      mLog.Write("Failed to listen on RPC port");
      return false;
    }
    mActualRpcPort = QueryBoundPort(mRpcListen);

    mGpgListen = ListenTcpLoopback(mOptions.gpgnetPort);
    if (mGpgListen == kInvalidSocket) {
      CloseSocket(mRpcListen);
      mActualRpcPort = 0;
      mLog.Write("Failed to listen on GPGNet port");
      return false;
    }
    mActualGpgnetPort = QueryBoundPort(mGpgListen);

    mLobbyPort = mOptions.lobbyPort != 0
      ? mOptions.lobbyPort
      : PickFreeUdpPort(mOptions.gameAddress);
    if (mLobbyPort == 0) {
      CloseSocket(mRpcListen);
      CloseSocket(mGpgListen);
      mActualRpcPort = 0;
      mActualGpgnetPort = 0;
      mLog.Write("Failed to pick free UDP lobby port");
      return false;
    }

    if (!mWakeup.Open()) {
      mLog.Write("Failed to open wakeup channel");
      CloseSocket(mRpcListen);
      CloseSocket(mGpgListen);
      mActualRpcPort = 0;
      mActualGpgnetPort = 0;
      mLobbyPort = 0;
      return false;
    }

    mLog.Write(
      "Listening RPC=" + std::to_string(mActualRpcPort) +
      " GPGNet=" + std::to_string(mActualGpgnetPort) +
      " LobbyUDP=" + std::to_string(mLobbyPort)
    );
    UpdateSnapshot();
    mLastSnapshotAt = std::chrono::steady_clock::now();
    mSnapshotDirty = false;
    return true;
  }

  void Bridge::RequestStop()
  {
    mQuit = true;
    mWakeup.Signal();
  }

  void Bridge::SetExternalStopFlag(const std::atomic<bool>* flag)
  {
    mExternalStop = flag;
  }

  void Bridge::RequestReconnect(std::int64_t remoteId)
  {
    {
      std::lock_guard lock(mReconnectMutex);
      mPendingReconnects.push_back(remoteId);
    }
    mWakeup.Signal();
  }

  void Bridge::SetSnapshotEnabled(bool enabled)
  {
    mSnapshotEnabled.store(enabled, std::memory_order_relaxed);
    if (enabled) {
      mWakeup.Signal();
    }
  }

  void Bridge::SetFastSnapshot(bool fast)
  {
    mFastSnapshot.store(fast, std::memory_order_relaxed);
    if (fast) {
      mWakeup.Signal();
    }
  }

  BridgeSnapshot Bridge::Snapshot() const
  {
    std::lock_guard lock(mSnapshotMutex);
    return mSnapshot;
  }

  void Bridge::DrainReconnectRequests(std::chrono::steady_clock::time_point now)
  {
    std::vector<std::int64_t> ids;
    {
      std::lock_guard lock(mReconnectMutex);
      if (mPendingReconnects.empty()) {
        return;
      }
      ids.swap(mPendingReconnects);
    }
    for (const auto remoteId : ids) {
      auto it = mPeers.find(remoteId);
      if (it == mPeers.end() || !it->second) {
        mLog.Write("Manual reconnect ignored: peer " + std::to_string(remoteId) + " not found");
        continue;
      }
      if (!it->second->IsOfferer()) {
        mLog.Write("Manual reconnect ignored: peer " + std::to_string(remoteId) + " is not offerer");
        continue;
      }
      if (it->second->Reconnect(now)) {
        mSnapshotDirty = true;
      }
    }
  }

  void Bridge::UpdateSnapshot()
  {
    const auto now = std::chrono::steady_clock::now();
    BridgeSnapshot next;
    next.localId = mOptions.id;
    next.gameId = mOptions.gameId;
    next.localLogin = mOptions.login;
    next.rpcPort = mActualRpcPort;
    next.rpcConnected = (mRpcClient != kInvalidSocket);
    next.gpgnetPort = mActualGpgnetPort;
    next.gpgnetConnected = (mGpgClient != kInvalidSocket);
    next.lobbyPort = mLobbyPort;
    next.gameState = mGameState;
    next.forceRelay = mOptions.forceRelay;
    next.duplicateMs = mOptions.duplicateMs;
    if (mSessionHoldDeadline.has_value()) {
      if (*mSessionHoldDeadline > now) {
        next.sessionHoldRemainingSec = std::chrono::duration_cast<std::chrono::seconds>(
          *mSessionHoldDeadline - now + std::chrono::milliseconds(999)
        ).count();
      } else {
        next.sessionHoldRemainingSec = 0;
      }
    }
    next.iceServersSize = mIceServers.size();
    next.logPath = mOptions.logPath;
    next.peers.reserve(mPeers.size());
    for (const auto& [id, peer] : mPeers) {
      if (!peer) {
        continue;
      }
      const auto sel = peer->SelectedCandidates();
      PeerSnapshot ps;
      ps.remoteId = peer->RemoteId();
      ps.remoteLogin = peer->RemoteLogin();
      ps.offerer = peer->IsOfferer();
      ps.state = peer->State();
      ps.connected = peer->IsConnected();
      ps.usingRelay = peer->IsUsingRelay();
      ps.duplicateActive = peer->IsDuplicateActive();
      ps.localUdpPort = peer->LocalUdpPort();
      ps.rttMs = peer->RttMs();
      ps.lastActivityAgeMs = peer->LastActivityAgeMs(now);
      ps.restartCount = peer->RestartCount();
      if (const char* reason = peer->LastRestartReason()) {
        ps.lastRestartReason = reason;
      }
      ps.txPackets = peer->TxPackets();
      ps.txBytes = peer->TxBytes();
      ps.rxPackets = peer->RxPackets();
      ps.rxBytes = peer->RxBytes();
      ps.outboundDropped = peer->OutboundDropped();
      ps.dupDropped = peer->DupDropped();
      ps.dupSent = peer->DupSent();
      ps.localCandAddr = sel.localAddress;
      ps.localCandType = sel.localType;
      ps.remoteCandAddr = sel.remoteAddress;
      ps.remoteCandType = sel.remoteType;
      next.peers.push_back(std::move(ps));
    }
    std::lock_guard lock(mSnapshotMutex);
    mSnapshot = std::move(next);
  }

  void Bridge::QueueRpcOutgoing()
  {
    constexpr std::size_t kMaxRpcOutBytes = 8 * 1024 * 1024;
    const auto lines = mRpc.DrainOutgoing();
    for (const auto& line : lines) {
      if (mRpcClient == kInvalidSocket) {
        return;
      }
      const std::size_t pending = mRpcOut.size() - mRpcOutPos;
      if (pending + line.size() > kMaxRpcOutBytes) {
        HandleRpcClientLost("RPC client exceeded output buffer limit, disconnected");
        return;
      }
      const auto* ptr = reinterpret_cast<const std::uint8_t*>(line.data());
      mRpcOut.insert(mRpcOut.end(), ptr, ptr + line.size());
    }
  }

  int Bridge::Run()
  {
    if (!Listen()) {
      return 1;
    }

#ifdef _WIN32
    struct HighResTimerGuard
    {
      bool active = false;
      explicit HighResTimerGuard(bool enable)
        : active(enable && timeBeginPeriod(1) == TIMERR_NOERROR)
      {
      }
      ~HighResTimerGuard()
      {
        if (active) {
          timeEndPeriod(1);
        }
      }
    } timerGuard(mOptions.duplicateMs > 0);
#endif

    while (!mQuit && !(mExternalStop != nullptr && mExternalStop->load(std::memory_order_relaxed))) {
      mPollFds.clear();
      mPollTags.clear();

      auto addFd = [&](SocketHandle s, short events, PollTag::Kind kind, std::int64_t remoteId = 0) {
        if (s != kInvalidSocket) {
          pollfd p{};
          p.fd = s;
          p.events = events;
          mPollFds.push_back(p);
          mPollTags.push_back({kind, remoteId});
        }
      };

      addFd(mWakeup.ReadHandle(), POLLIN, PollTag::Kind::Wakeup);
      addFd(mRpcListen, POLLIN, PollTag::Kind::RpcListen);
      addFd(mRpcClient, static_cast<short>(POLLIN | (mRpcOutPos >= mRpcOut.size() ? 0 : POLLOUT)), PollTag::Kind::RpcClient);
      addFd(mGpgListen, POLLIN, PollTag::Kind::GpgListen);
      addFd(mGpgClient, static_cast<short>(POLLIN | (mGpgOutPos >= mGpgOut.size() ? 0 : POLLOUT)), PollTag::Kind::GpgClient);
      for (const auto& [id, peer] : mPeers) {
        if (peer) {
          addFd(peer->UdpSocket(), POLLIN, PollTag::Kind::PeerUdp, id);
        }
      }

      int timeoutMs = 250;
      const auto beforePoll = std::chrono::steady_clock::now();
      auto considerDeadline = [&](const std::optional<std::chrono::steady_clock::time_point>& deadline) {
        if (!deadline) {
          return;
        }
        if (*deadline <= beforePoll) {
          timeoutMs = 0;
          return;
        }
        const auto deltaMs = std::chrono::duration_cast<std::chrono::milliseconds>(
          *deadline - beforePoll + std::chrono::microseconds(999)
        ).count();
        if (deltaMs < timeoutMs) {
          timeoutMs = static_cast<int>(deltaMs);
        }
      };
      considerDeadline(mSessionHoldDeadline);
      for (const auto& [id, peer] : mPeers) {
        if (!peer || timeoutMs == 0) {
          continue;
        }
        considerDeadline(peer->NextWakeup());
      }

      int ready = 0;
      if (!mPollFds.empty()) {
#ifdef _WIN32
        ready = WSAPoll(mPollFds.data(), static_cast<ULONG>(mPollFds.size()), timeoutMs);
#else
        ready = poll(mPollFds.data(), static_cast<nfds_t>(mPollFds.size()), timeoutMs);
#endif
      }

      if (ready > 0) {
        bool rpcReplaced = false;
        bool gpgReplaced = false;
        for (std::size_t i = 0; i < mPollFds.size(); ++i) {
          const short revents = mPollFds[i].revents;
          if (revents == 0) {
            continue;
          }
          const auto& tag = mPollTags[i];
          switch (tag.kind) {
            case PollTag::Kind::Wakeup:
              if (revents & (POLLIN | POLLERR | POLLHUP)) {
                mWakeup.Drain();
              }
              break;
            case PollTag::Kind::RpcListen:
              if (revents & POLLIN) {
                rpcReplaced = AcceptRpc() || rpcReplaced;
              }
              break;
            case PollTag::Kind::RpcClient:
              if (rpcReplaced) {
                break;
              }
              if (revents & (POLLIN | POLLERR | POLLHUP)) {
                ReadRpc();
              }
              if ((revents & (POLLOUT | POLLERR | POLLHUP)) && mRpcClient != kInvalidSocket) {
                FlushTcp(mRpcClient, mRpcOut, mRpcOutPos);
              }
              break;
            case PollTag::Kind::GpgListen:
              if (revents & POLLIN) {
                gpgReplaced = AcceptGpg() || gpgReplaced;
              }
              break;
            case PollTag::Kind::GpgClient:
              if (gpgReplaced) {
                break;
              }
              if (revents & (POLLIN | POLLERR | POLLHUP)) {
                ReadGpg();
              }
              if ((revents & (POLLOUT | POLLERR | POLLHUP)) && mGpgClient != kInvalidSocket) {
                FlushTcp(mGpgClient, mGpgOut, mGpgOutPos);
              }
              break;
            case PollTag::Kind::PeerUdp:
              if (revents & (POLLIN | POLLERR | POLLHUP)) {
                auto it = mPeers.find(tag.remoteId);
                if (it != mPeers.end() && it->second) {
                  it->second->PollUdpToIce();
                }
              }
              break;
          }
        }
      }

      const auto now = std::chrono::steady_clock::now();
      DrainReconnectRequests(now);
      for (auto& [id, peer] : mPeers) {
        if (peer) {
          peer->Tick(now);
        }
      }
      CheckSessionHoldTimeout(now);

      QueueRpcOutgoing();
      if (mRpcOutPos < mRpcOut.size()) {
        FlushTcp(mRpcClient, mRpcOut, mRpcOutPos);
      }
      if (mGpgOutPos < mGpgOut.size()) {
        FlushTcp(mGpgClient, mGpgOut, mGpgOutPos);
      }
      if (mSnapshotEnabled.load(std::memory_order_relaxed)) {
        const auto interval = mFastSnapshot.load(std::memory_order_relaxed)
          ? std::chrono::milliseconds(250)
          : std::chrono::milliseconds(1000);
        if (mSnapshotDirty || now - mLastSnapshotAt >= interval) {
          UpdateSnapshot();
          mLastSnapshotAt = now;
          mSnapshotDirty = false;
        }
      }
    }
    return 0;
  }

  void Bridge::PollOnce()
  {
    AcceptRpc();
    AcceptGpg();
    ReadRpc();
    ReadGpg();

    QueueRpcOutgoing();
    FlushTcp(mRpcClient, mRpcOut, mRpcOutPos);
    FlushTcp(mGpgClient, mGpgOut, mGpgOutPos);

    const auto now = std::chrono::steady_clock::now();
    DrainReconnectRequests(now);
    for (auto& [id, peer] : mPeers) {
      if (peer) {
        peer->PollUdpToIce();
        peer->Tick(now);
      }
    }
    CheckSessionHoldTimeout(now);

    QueueRpcOutgoing();
    FlushTcp(mRpcClient, mRpcOut, mRpcOutPos);
    FlushTcp(mGpgClient, mGpgOut, mGpgOutPos);

    UpdateSnapshot();
    mLastSnapshotAt = now;
    mSnapshotDirty = false;
  }

  bool Bridge::IsInActiveMatch() const
  {
    if (mSessionHoldDeadline.has_value()) {
      return true;
    }
    return mGpgClient != kInvalidSocket && mGameState == "Launching";
  }

  bool Bridge::ShouldHoldSessionOnExit() const
  {
    return mKeepSessionSeconds > 0 && mGameState == "Launching" && !mPeers.empty();
  }

  void Bridge::StartSessionHold()
  {
    mSessionHoldDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(mKeepSessionSeconds);
    mLog.Write("Keeping session for " + std::to_string(mKeepSessionSeconds) + " s for a restarted game");
  }

  void Bridge::CancelSessionHold()
  {
    mSessionHoldDeadline.reset();
  }

  void Bridge::CheckSessionHoldTimeout(std::chrono::steady_clock::time_point now)
  {
    if (!mSessionHoldDeadline.has_value() || mGpgClient != kInvalidSocket || now < *mSessionHoldDeadline) {
      return;
    }
    CancelSessionHold();
    mLog.Write("No game came back before hold timeout, closing peers");
    CloseAllPeers();
    mSnapshotDirty = true;
    if (mRpcClient == kInvalidSocket && !IsInActiveMatch()) {
      mLog.Write("Stopping adapter after session hold timeout with no RPC client");
      RequestStop();
    }
  }

  void Bridge::HandleGpgDisconnect(const std::string& logReason)
  {
    const bool hold = ShouldHoldSessionOnExit();
    ResetGpgClient(true, !hold, true);
    mLog.Write(logReason);
    if (hold) {
      StartSessionHold();
    } else {
      CancelSessionHold();
    }
    mSnapshotDirty = true;
  }

  void Bridge::HandleRpcClientLost(const std::string& logReason)
  {
    CloseSocket(mRpcClient);
    mRpc.OnClientDisconnected();
    mRpcIn.clear();
    mRpcInPos = 0;
    mRpcOut.clear();
    mRpcOutPos = 0;
    mLog.Write(logReason);
    mSnapshotDirty = true;
    if (!IsInActiveMatch()) {
      mLog.Write("Stopping adapter after RPC client disconnect outside active match");
      RequestStop();
    }
  }

  bool Bridge::AcceptRpc()
  {
    if (mRpcListen == kInvalidSocket) {
      return false;
    }
    SocketHandle client = accept(mRpcListen, nullptr, nullptr);
    if (client == kInvalidSocket) {
      return false;
    }
    SetNonBlocking(client);
    if (mRpcClient != kInvalidSocket) {
      CloseSocket(mRpcClient);
      mRpc.OnClientDisconnected();
    }
    mRpcIn.clear();
    mRpcInPos = 0;
    mRpcOut.clear();
    mRpcOutPos = 0;
    mRpcClient = client;
    mRpc.OnClientConnected();
    mSnapshotDirty = true;
    mLog.Write("RPC client connected");
    return true;
  }

  void Bridge::ReadRpc()
  {
    if (mRpcClient == kInvalidSocket) {
      return;
    }
    char buf[4096];
    bool closed = false;
    while (true) {
      const int n = recv(mRpcClient, buf, sizeof(buf), 0);
      if (n > 0) {
        if ((mRpcIn.size() - mRpcInPos) + static_cast<std::size_t>(n) > 1024 * 1024) {
          HandleRpcClientLost("RPC client exceeded input buffer limit, disconnected");
          return;
        }
        mRpcIn.append(buf, static_cast<std::size_t>(n));
        continue;
      }
      if (n == 0) {
        closed = true;
        break;
      }
      if (WouldBlock()) {
        break;
      }
      const int err = LastSocketError();
      HandleRpcClientLost("RPC client recv failed, err=" + std::to_string(err) + ", disconnected");
      return;
    }

    bool parseError = false;
    std::size_t pos = 0;
    while ((pos = mRpcIn.find('\n', mRpcInPos)) != std::string::npos) {
      std::string line = mRpcIn.substr(mRpcInPos, pos - mRpcInPos);
      mRpcInPos = pos + 1;
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (!line.empty()) {
        if (!mRpc.HandleLine(line, mRpcCallbacks)) {
          parseError = true;
          break;
        }
      }
    }
    if (mRpcInPos == mRpcIn.size()) {
      mRpcIn.clear();
      mRpcInPos = 0;
    } else if (mRpcInPos > 4096) {
      mRpcIn.erase(0, mRpcInPos);
      mRpcInPos = 0;
    }

    if (parseError) {
      QueueRpcOutgoing();
      FlushTcp(mRpcClient, mRpcOut, mRpcOutPos);
      if (mRpcClient != kInvalidSocket) {
        HandleRpcClientLost("RPC client sent malformed JSON, disconnected");
      }
      return;
    }

    if (closed) {
      HandleRpcClientLost("RPC client disconnected");
    }
  }

  void Bridge::ClosePeer(PeerSession& peer)
  {
    const std::int64_t remoteId = peer.RemoteId();
    const bool wasConnected = peer.IsConnected();
    const bool wasDisconnectedState = (peer.State() == netlink::IceState::Disconnected);
    peer.Close();
    if (wasConnected) {
      mLog.Write("Peer " + std::to_string(remoteId) + " connected -> false");
      mRpc.NotifyConnected(mOptions.id, remoteId, false);
    }
    if (!wasDisconnectedState) {
      mRpc.NotifyIceConnectionStateChanged(mOptions.id, remoteId, "Disconnected");
    }
  }

  void Bridge::CloseAllPeers()
  {
    for (auto& [id, peer] : mPeers) {
      if (peer) {
        ClosePeer(*peer);
      }
    }
    mPeers.clear();
  }

  void Bridge::ResetGpgClient(bool notifyDisconnected, bool closePeers, bool clearPendingLobby)
  {
    CloseSocket(mGpgClient);
    mGpgIn = GpgDecoder{};
    mGpgOut.clear();
    mGpgOutPos = 0;
    mGameInLobby = false;
    mGameState = "None";
    if (clearPendingLobby) {
      mPendingLobbyMessages.clear();
    }
    if (closePeers) {
      CloseAllPeers();
    }
    if (notifyDisconnected) {
      mRpc.NotifyConnectionStateChanged("Disconnected");
    }
  }

  bool Bridge::AcceptGpg()
  {
    if (mGpgListen == kInvalidSocket) {
      return false;
    }
    SocketHandle client = accept(mGpgListen, nullptr, nullptr);
    if (client == kInvalidSocket) {
      return false;
    }
    SetNonBlocking(client);
    const bool wasConnected = (mGpgClient != kInvalidSocket);
    const bool keepPeers = wasConnected && ShouldHoldSessionOnExit();
    CancelSessionHold();
    ResetGpgClient(wasConnected, wasConnected && !keepPeers, wasConnected);
    mGpgClient = client;
    mRpc.NotifyConnectionStateChanged("Connected");
    mSnapshotDirty = true;
    mLog.Write("GPGNet game client connected");
    return true;
  }

  void Bridge::ReadGpg()
  {
    if (mGpgClient == kInvalidSocket) {
      return;
    }
    constexpr std::size_t kMaxGpgBufferBytes = 8 * 1024 * 1024;
    std::uint8_t buf[4096];
    bool closed = false;
    while (true) {
      const int n = recv(mGpgClient, reinterpret_cast<char*>(buf), sizeof(buf), 0);
      if (n > 0) {
        if (mGpgIn.BufferedBytes() + static_cast<std::size_t>(n) > kMaxGpgBufferBytes) {
          HandleGpgDisconnect("GPGNet game client exceeded input buffer limit, disconnected");
          return;
        }
        mGpgIn.Feed(buf, static_cast<std::size_t>(n));
        continue;
      }
      if (n == 0) {
        closed = true;
        break;
      }
      if (WouldBlock()) {
        break;
      }
      const int err = LastSocketError();
      HandleGpgDisconnect("GPGNet game client recv failed, err=" + std::to_string(err) + ", disconnected");
      return;
    }

    GpgMessage msg;
    bool invalid = false;
    while (mGpgIn.Pop(msg, &invalid)) {
      HandleGpgMessage(msg);
    }

    if ((invalid || closed) && mGpgClient != kInvalidSocket) {
      HandleGpgDisconnect(
        invalid ? "GPGNet game client sent invalid frame, disconnected" : "GPGNet game client disconnected"
      );
    }
  }

  void Bridge::HandleGpgMessage(const GpgMessage& msg)
  {
    if (msg.command == "GameState" && !msg.args.empty() &&
        std::holds_alternative<std::string>(msg.args[0]))
    {
      mGameState = std::get<std::string>(msg.args[0]);
      mSnapshotDirty = true;
      mLog.Write("GameState -> " + mGameState);
      if (mGameState == "Idle") {
        mGameInLobby = false;
        GpgMessage createLobby;
        createLobby.command = "CreateLobby";
        createLobby.args = {
          mInitMode,
          static_cast<std::int32_t>(mLobbyPort),
          mOptions.login,
          static_cast<std::int32_t>(mOptions.id),
          std::int32_t{1}
        };
        SendGpgMessage(createLobby);
      } else if (mGameState == "Lobby") {
        mGameInLobby = true;
        for (const auto& queued : mPendingLobbyMessages) {
          SendGpgMessage(queued);
        }
        mPendingLobbyMessages.clear();
      }
    }

    mRpc.NotifyGpgNetMessageReceived(msg.command, GpgArgsToJson(msg.args));
  }

  void Bridge::SendGpgMessage(const GpgMessage& msg)
  {
    if (mGpgClient == kInvalidSocket) {
      return;
    }
    constexpr std::size_t kMaxGpgOutBytes = 4 * 1024 * 1024;
    const auto bytes = EncodeGpgMessage(msg);
    const std::size_t pending = mGpgOut.size() - mGpgOutPos;
    if (pending + bytes.size() > kMaxGpgOutBytes) {
      HandleGpgDisconnect("GPGNet client exceeded output buffer limit, disconnected");
      return;
    }
    mGpgOut.insert(mGpgOut.end(), bytes.begin(), bytes.end());
  }

  void Bridge::QueueOrSendLobbyMessage(const GpgMessage& msg)
  {
    if (mGameInLobby && mGpgClient != kInvalidSocket) {
      SendGpgMessage(msg);
    } else {
      constexpr std::size_t kMaxPendingLobbyMessages = 512;
      if (mPendingLobbyMessages.size() >= kMaxPendingLobbyMessages) {
        mPendingLobbyMessages.erase(mPendingLobbyMessages.begin());
        mLog.Write("Pending lobby message queue full, dropped oldest message");
      }
      mPendingLobbyMessages.push_back(msg);
    }
  }

  void Bridge::FlushTcp(SocketHandle& sock, std::vector<std::uint8_t>& outBuf, std::size_t& outPos)
  {
#ifdef MSG_NOSIGNAL
    constexpr int kSendFlags = MSG_NOSIGNAL;
#else
    constexpr int kSendFlags = 0;
#endif
    while (outPos < outBuf.size() && sock != kInvalidSocket) {
      const int n = send(
        sock,
        reinterpret_cast<const char*>(outBuf.data() + outPos),
        static_cast<int>(outBuf.size() - outPos),
        kSendFlags
      );
      if (n > 0) {
        outPos += static_cast<std::size_t>(n);
        if (outPos == outBuf.size()) {
          outBuf.clear();
          outPos = 0;
        } else if (outPos > 65536 && outPos * 2 >= outBuf.size()) {
          outBuf.erase(outBuf.begin(), outBuf.begin() + static_cast<std::ptrdiff_t>(outPos));
          outPos = 0;
        }
      } else if (WouldBlock()) {
        break;
      } else {
        outBuf.clear();
        outPos = 0;
        if (sock == mRpcClient) {
          HandleRpcClientLost("RPC client send failed, disconnected");
        } else if (sock == mGpgClient) {
          HandleGpgDisconnect("GPGNet client send failed, disconnected");
        } else {
          CloseSocket(sock);
        }
        break;
      }
    }
  }

  PeerSession* Bridge::EnsurePeer(const std::string& login, std::int64_t remoteId, bool offerer)
  {
    auto it = mPeers.find(remoteId);
    if (it != mPeers.end() && it->second) {
      ClosePeer(*it->second);
      mPeers.erase(it);
    }

    PeerSessionCallbacks cb;
    cb.onLocalCandidates = [this, remoteId](const netlink::CandidatesMessage& msg) {
      mRpc.NotifyIceMsg(mOptions.id, remoteId, netlink::SerializeCandidatesJson(msg));
    };
    cb.onIceStateChanged = [this, remoteId](netlink::IceState state) {
      const char* stateName = netlink::IceStateName(state);
      mLog.Write("Peer " + std::to_string(remoteId) + " IceState -> " + stateName);
      mRpc.NotifyIceConnectionStateChanged(mOptions.id, remoteId, stateName);
      mSnapshotDirty = true;
    };
    cb.onConnectedChanged = [this, remoteId](bool connected) {
      mLog.Write("Peer " + std::to_string(remoteId) + " connected -> " + (connected ? "true" : "false"));
      mRpc.NotifyConnected(mOptions.id, remoteId, connected);
      mSnapshotDirty = true;
    };
    cb.onWakeup = [this]() {
      mWakeup.Signal();
    };
    cb.onLog = [this](const std::string& msg) {
      mLog.Write(msg);
    };

    auto peer = std::make_unique<PeerSession>(
      mOptions.id,
      remoteId,
      login,
      offerer,
      mOptions.forceRelay,
      mOptions.bindAddress,
      mOptions.gameAddress,
      mLobbyPort,
      std::move(cb),
      mOptions.duplicateMs
    );
    if (!peer->Start(mIceServers)) {
      mLog.Write("Failed to start ICE agent for peer " + std::to_string(remoteId));
      peer->Close();
      return nullptr;
    }
    PeerSession* raw = peer.get();
    mPeers[remoteId] = std::move(peer);
    mSnapshotDirty = true;
    return raw;
  }

  RpcCallbacks Bridge::BuildRpcCallbacks()
  {
    RpcCallbacks cb;
    cb.onQuit = [this]() {
      RequestStop();
    };
    cb.onHostGame = [this](const std::string& map) {
      GpgMessage msg;
      msg.command = "HostGame";
      msg.args = {map};
      QueueOrSendLobbyMessage(msg);
    };
    auto connectPeer = [this](const char* command, const std::string& login, std::int64_t id, bool offerer) {
      PeerSession* peer = EnsurePeer(login, id, offerer);
      if (peer == nullptr) {
        return;
      }
      mLog.Write(
        std::string(command) + " peer=" + std::to_string(id) +
        " login=" + login +
        " offerer=" + (offerer ? "true" : "false") +
        " localUdpPort=" + std::to_string(peer->LocalUdpPort())
      );
      const std::string addr = mOptions.gameAddress + ":" + std::to_string(peer->LocalUdpPort());
      GpgMessage msg;
      msg.command = command;
      msg.args = {addr, login, static_cast<std::int32_t>(id)};
      QueueOrSendLobbyMessage(msg);
    };
    cb.onJoinGame = [connectPeer](const std::string& login, std::int64_t id) {
      connectPeer("JoinGame", login, id, false);
    };
    cb.onConnectToPeer = [this, connectPeer](const std::string& login, std::int64_t id, bool offerer) {
      if (mGameState == "Launching") {
        mLog.Write("Not connecting: the game is Launching");
        return;
      }
      connectPeer("ConnectToPeer", login, id, offerer);
    };
    cb.onDisconnectFromPeer = [this](std::int64_t id) {
      mLog.Write("DisconnectFromPeer peer=" + std::to_string(id));
      GpgMessage msg;
      msg.command = "DisconnectFromPeer";
      msg.args = {static_cast<std::int32_t>(id)};
      QueueOrSendLobbyMessage(msg);
      auto it = mPeers.find(id);
      if (it != mPeers.end()) {
        if (it->second) {
          ClosePeer(*it->second);
        }
        mPeers.erase(it);
        mSnapshotDirty = true;
      }
    };
    cb.onSetLobbyInitMode = [this](const std::string& mode) {
      if (mode == "auto" || mode == "1") {
        mInitMode = 1;
      } else {
        mInitMode = 0;
      }
      mSnapshotDirty = true;
    };
    cb.onSetIceServers = [this](const nlohmann::json& servers) {
      std::size_t rawUrlCount = 0;
      if (servers.is_array()) {
        for (const auto& entry : servers) {
          if (!entry.is_object()) continue;
          if (entry.contains("urls")) {
            const auto& urls = entry["urls"];
            if (urls.is_string()) {
              ++rawUrlCount;
            } else if (urls.is_array()) {
              for (const auto& u : urls) {
                if (u.is_string()) ++rawUrlCount;
              }
            }
          } else if (entry.contains("url") && entry["url"].is_string()) {
            ++rawUrlCount;
          }
        }
      }
      std::size_t dedupedCount = 0;
      mIceServers = netlink::ParseIceServersJson(servers, &dedupedCount);
      mSnapshotDirty = true;
      for (auto& [id, peer] : mPeers) {
        if (peer) {
          peer->UpdateIceServers(mIceServers);
        }
      }
      const std::size_t accountedCount = mIceServers.size() + dedupedCount;
      const std::size_t skippedCount = rawUrlCount > accountedCount ? rawUrlCount - accountedCount : 0;
      netlink::PrefetchIceServers(mIceServers);
      std::size_t stunCount = 0;
      std::size_t turnCount = 0;
      std::string summary;
      for (const auto& s : mIceServers) {
        if (!s.stunHost.empty()) {
          ++stunCount;
          if (!summary.empty()) summary += ", ";
          summary += "stun(udp):" + s.stunHost + ":" + std::to_string(s.stunPort);
        }
        if (!s.turnHost.empty()) {
          ++turnCount;
          if (!summary.empty()) summary += ", ";
          summary += "turn(udp):" + s.turnHost + ":" + std::to_string(s.turnPort);
          if (s.turnPort == 5349) {
            mLog.Write(
              "WARNING: TURN server " + s.turnHost + ":5349 uses standard TURNS/TLS port "
              "over plain UDP (libjuice supports UDP only) and may time out"
            );
          }
        }
      }
      mLog.Write(
        "setIceServers: total=" + std::to_string(mIceServers.size()) +
        " (stun=" + std::to_string(stunCount) + ", turn=" + std::to_string(turnCount) + ")" +
        (dedupedCount > 0 ? " deduped=" + std::to_string(dedupedCount) : "") +
        (skippedCount > 0 ? " skipped=" + std::to_string(skippedCount) : "") +
        (summary.empty() ? "" : " [" + summary + "]")
      );
    };
    cb.onIceMsg = [this](std::int64_t remoteId, const nlohmann::json& payload) {
      const auto parsed = netlink::ParseCandidatesJson(payload);
      if (!parsed.has_value()) {
        return;
      }
      auto it = mPeers.find(remoteId);
      if (it != mPeers.end() && it->second) {
        it->second->OnRemoteIceMsg(*parsed);
      } else {
        mLog.Write("Ignoring early iceMsg for unknown peer " + std::to_string(remoteId));
      }
    };
    cb.onSendToGpgNet = [this](const std::string& header, const nlohmann::json& args) {
      GpgMessage msg;
      msg.command = header;
      msg.args = JsonToGpgArgs(args);
      SendGpgMessage(msg);
    };
    cb.onStatus = [this]() {
      nlohmann::json relays = nlohmann::json::array();
      for (const auto& [id, peer] : mPeers) {
        if (!peer) continue;
        const auto sel = peer->SelectedCandidates();
        relays.push_back({
          {"remote_player_id", peer->RemoteId()},
          {"remote_player_login", peer->RemoteLogin()},
          {"local_game_udp_port", peer->LocalUdpPort()},
          {"ice", {
            {"state", netlink::IceStateName(peer->State())},
            {"connected", peer->IsConnected()},
            {"offerer", peer->IsOfferer()},
            {"loc_cand_addr", sel.localAddress},
            {"loc_cand_type", sel.localType},
            {"rem_cand_addr", sel.remoteAddress},
            {"rem_cand_type", sel.remoteType}
          }}
        });
      }
      return nlohmann::json{
        {"version", "juice-ice-adapter"},
        {"ice_servers_size", mIceServers.size()},
        {"lobby_port", mLobbyPort},
        {"init_mode", mInitMode == 1 ? "auto" : "normal"},
        {"options", {
          {"player_id", mOptions.id},
          {"player_login", mOptions.login},
          {"rpc_port", mActualRpcPort},
          {"gpgnet_port", mActualGpgnetPort},
          {"force_relay", mOptions.forceRelay}
        }},
        {"gpgnet", {
          {"connected", mGpgClient != kInvalidSocket},
          {"game_state", mGameState}
        }},
        {"relays", std::move(relays)}
      };
    };
    cb.onSetKeepSessionOnGameExit = [this](std::int64_t seconds) {
      mKeepSessionSeconds = std::clamp<std::int64_t>(seconds, 0, 86400);
      mLog.Write("setKeepSessionOnGameExit=" + std::to_string(mKeepSessionSeconds));
      if (mSessionHoldDeadline.has_value()) {
        if (mKeepSessionSeconds == 0) {
          CancelSessionHold();
          CloseAllPeers();
        } else {
          StartSessionHold();
        }
        mSnapshotDirty = true;
      }
    };
    cb.onPeerPorts = [this]() {
      nlohmann::json peers = nlohmann::json::object();
      for (const auto& [id, peer] : mPeers) {
        if (peer) {
          peers[std::to_string(id)] = peer->LocalUdpPort();
        }
      }
      return nlohmann::json{
        {"lobbyPort", mLobbyPort},
        {"peers", std::move(peers)}
      };
    };
    return cb;
  }
} // namespace native_ice::bridge
