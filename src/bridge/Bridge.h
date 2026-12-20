#pragma once

#include "bridge/GpgNet.h"
#include "bridge/PeerSession.h"
#include "bridge/RpcProtocol.h"
#include "bridge/Socket.h"
#include "netlink/IceAgent.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace native_ice::bridge
{
  struct BridgeOptions
  {
    std::int64_t id = 0;
    std::int64_t gameId = 0;
    std::string login;
    std::uint16_t rpcPort = 0;
    std::uint16_t gpgnetPort = 0;
    std::uint16_t lobbyPort = 0; // 0: pick OS ephemeral UDP port (fallback 20000..20999)
    bool forceRelay = false;
    bool showVersion = false;
    int duplicateMs = -1; // -1: off (default), 0..500: resend UDP payload copy after N ms (auto-skipped on relay)
    std::string bindAddress;
    std::string gameAddress = "127.0.0.1";
    std::string logPath;
    bool enableTray = true;
    bool showUiOnStart = false;
    int delayUiMs = 0;
  };

  struct PeerSnapshot
  {
    std::int64_t remoteId = 0;
    std::string remoteLogin;
    bool offerer = false;
    netlink::IceState state = netlink::IceState::New;
    bool connected = false;
    bool usingRelay = false;
    bool duplicateActive = false;
    std::uint16_t localUdpPort = 0;
    std::int64_t rttMs = -1;
    std::int64_t lastActivityAgeMs = -1;
    std::uint32_t restartCount = 0;
    std::string lastRestartReason;
    std::uint64_t txPackets = 0;
    std::uint64_t txBytes = 0;
    std::uint64_t rxPackets = 0;
    std::uint64_t rxBytes = 0;
    std::uint64_t outboundDropped = 0;
    std::uint64_t dupDropped = 0;
    std::uint64_t dupSent = 0;
    std::string localCandAddr;
    std::string localCandType;
    std::string remoteCandAddr;
    std::string remoteCandType;
  };

  struct BridgeSnapshot
  {
    std::int64_t localId = 0;
    std::int64_t gameId = 0;
    std::string localLogin;
    std::uint16_t rpcPort = 0;
    bool rpcConnected = false;
    std::uint16_t gpgnetPort = 0;
    bool gpgnetConnected = false;
    std::uint16_t lobbyPort = 0;
    std::string gameState = "None";
    bool forceRelay = false;
    int duplicateMs = -1;
    std::int64_t sessionHoldRemainingSec = -1;
    std::size_t iceServersSize = 0;
    std::string logPath;
    std::vector<PeerSnapshot> peers;
  };

  BridgeOptions ParseBridgeArgs(int argc, char** argv);

  class Logger
  {
  public:
    explicit Logger(const std::string& path);
    ~Logger();

    void Write(const std::string& line);
    void SetMaxBytesForTesting(std::size_t maxBytes);

  private:
    void OpenFile(const char* mode);
    void RotateLocked();

    std::mutex mMutex;
    std::string mPath;
    std::FILE* mFile = nullptr;
    std::size_t mBytesWritten = 0;
    std::size_t mMaxBytes = 10 * 1024 * 1024;
  };

  class Bridge
  {
  public:
    Bridge(BridgeOptions options, Logger& log);
    ~Bridge();

    bool Listen();
    int Run();
    void PollOnce();
    void RequestStop();
    void SetExternalStopFlag(const std::atomic<bool>* flag);
    void RequestReconnect(std::int64_t remoteId);
    void SetSnapshotEnabled(bool enabled);
    void SetFastSnapshot(bool fast);
    BridgeSnapshot Snapshot() const;
    bool IsStopped() const { return mQuit; }

    std::uint16_t RpcPort() const { return mActualRpcPort; }
    std::uint16_t GpgnetPort() const { return mActualGpgnetPort; }

  private:
    bool AcceptRpc();
    void ReadRpc();
    bool AcceptGpg();
    void ReadGpg();
    bool IsInActiveMatch() const;
    bool ShouldHoldSessionOnExit() const;
    void StartSessionHold();
    void CancelSessionHold();
    void CheckSessionHoldTimeout(std::chrono::steady_clock::time_point now);
    void HandleGpgDisconnect(const std::string& logReason);
    void HandleRpcClientLost(const std::string& logReason);
    void HandleGpgMessage(const GpgMessage& msg);
    void ResetGpgClient(bool notifyDisconnected, bool closePeers, bool clearPendingLobby);
    void ClosePeer(PeerSession& peer);
    void CloseAllPeers();
    void SendGpgMessage(const GpgMessage& msg);
    void QueueOrSendLobbyMessage(const GpgMessage& msg);
    void DrainReconnectRequests(std::chrono::steady_clock::time_point now);
    void UpdateSnapshot();
    void QueueRpcOutgoing();
    void FlushTcp(SocketHandle& sock, std::vector<std::uint8_t>& outBuf, std::size_t& outPos);

    PeerSession* EnsurePeer(const std::string& login, std::int64_t remoteId, bool offerer);
    RpcCallbacks BuildRpcCallbacks();

    BridgeOptions mOptions;
    Logger& mLog;

    SocketHandle mRpcListen = kInvalidSocket;
    SocketHandle mRpcClient = kInvalidSocket;
    SocketHandle mGpgListen = kInvalidSocket;
    SocketHandle mGpgClient = kInvalidSocket;

    std::uint16_t mActualRpcPort = 0;
    std::uint16_t mActualGpgnetPort = 0;
    std::uint16_t mLobbyPort = 0;

    std::string mRpcIn;
    std::size_t mRpcInPos = 0;
    std::vector<std::uint8_t> mRpcOut;
    std::size_t mRpcOutPos = 0;
    GpgDecoder mGpgIn;
    std::vector<std::uint8_t> mGpgOut;
    std::size_t mGpgOutPos = 0;

    RpcProtocol mRpc;
    RpcCallbacks mRpcCallbacks;

    std::int32_t mInitMode = 0; // 0 = normal, 1 = auto
    std::string mGameState = "None";
    bool mGameInLobby = false;
    std::vector<GpgMessage> mPendingLobbyMessages;
    std::vector<netlink::IceServerConfig> mIceServers;
    std::int64_t mKeepSessionSeconds = 0;
    std::optional<std::chrono::steady_clock::time_point> mSessionHoldDeadline;

    struct PollTag
    {
      enum class Kind
      {
        Wakeup,
        RpcListen,
        RpcClient,
        GpgListen,
        GpgClient,
        PeerUdp
      };
      Kind kind = Kind::Wakeup;
      std::int64_t remoteId = 0;
    };

    std::map<std::int64_t, std::unique_ptr<PeerSession>> mPeers;
    mutable std::mutex mSnapshotMutex;
    BridgeSnapshot mSnapshot;
    std::chrono::steady_clock::time_point mLastSnapshotAt{};
    std::atomic<bool> mSnapshotEnabled{false};
    std::atomic<bool> mFastSnapshot{false};
    bool mSnapshotDirty = true;
    std::mutex mReconnectMutex;
    std::vector<std::int64_t> mPendingReconnects;
    WakeupChannel mWakeup;
    std::vector<pollfd> mPollFds;
    std::vector<PollTag> mPollTags;
    std::atomic<bool> mQuit{false};
    const std::atomic<bool>* mExternalStop = nullptr;
  };
} // namespace native_ice::bridge
