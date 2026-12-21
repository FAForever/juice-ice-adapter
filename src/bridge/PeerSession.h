#pragma once

#include "bridge/Socket.h"
#include "netlink/IceAgent.h"
#include "netlink/Signal.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace native_ice::bridge
{
  struct PeerSessionCallbacks
  {
    std::function<void(const netlink::CandidatesMessage& msg)> onLocalCandidates;
    std::function<void(netlink::IceState state)> onIceStateChanged;
    std::function<void(bool connected)> onConnectedChanged;
    std::function<void()> onWakeup;
    std::function<void(const std::string&)> onLog;
  };

  std::array<std::uint8_t, 9> EncodeEchoPacket(std::uint64_t timestampMs);
  bool IsEchoPacket(const std::uint8_t* data, std::size_t size);
  std::optional<std::uint64_t> DecodeEchoPacket(const std::uint8_t* data, std::size_t size);

  class PeerSession
  {
  public:
    PeerSession(
      std::int64_t localId,
      std::int64_t remoteId,
      std::string remoteLogin,
      bool offerer,
      bool forceRelay,
      std::string bindAddress,
      std::string gameAddress,
      std::uint16_t gameLobbyPort,
      PeerSessionCallbacks callbacks,
      int duplicateMs = -1
    );
    ~PeerSession();

    PeerSession(const PeerSession&) = delete;
    PeerSession& operator=(const PeerSession&) = delete;

    bool Start(const std::vector<netlink::IceServerConfig>& servers);
    void UpdateIceServers(const std::vector<netlink::IceServerConfig>& servers);
    void OnRemoteIceMsg(const netlink::CandidatesMessage& msg);
    void Tick(std::chrono::steady_clock::time_point now);
    void PollUdpToIce();
    std::optional<std::chrono::steady_clock::time_point> NextWakeup() const;

    std::uint16_t LocalUdpPort() const { return mLocalUdpPort; }
    SocketHandle UdpSocket() const { return mUdp; }
    bool IsConnected() const { return mConnected; }
    bool IsUsingRelay() const { return mUsingRelay; }
    bool IsDuplicateActive() const { return mDuplicateMs >= 0 && mConnected && !mUsingRelay; }
    netlink::IceState State() const { return mState; }
    netlink::SelectedCandidatePair SelectedCandidates() const;
    std::int64_t RttMs() const { return mRttMs.load(std::memory_order_relaxed); }
    std::int64_t LastActivityAgeMs(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;
    std::uint32_t RestartCount() const { return mRestartCount.load(std::memory_order_relaxed); }
    const char* LastRestartReason() const { return mLastRestartReason.load(std::memory_order_relaxed); }
    std::uint64_t TxPackets() const { return mTxPackets.load(std::memory_order_relaxed); }
    std::uint64_t TxBytes() const { return mTxBytes.load(std::memory_order_relaxed); }
    std::uint64_t RxPackets() const { return mRxPackets.load(std::memory_order_relaxed); }
    std::uint64_t RxBytes() const { return mRxBytes.load(std::memory_order_relaxed); }
    std::uint64_t OutboundDropped() const { return mOutboundDropped.load(std::memory_order_relaxed); }
    std::uint64_t DupDropped() const { return mDupDropped.load(std::memory_order_relaxed); }
    std::uint64_t DupSent() const { return mDupSent.load(std::memory_order_relaxed); }
    std::int64_t RemoteId() const { return mRemoteId; }
    const std::string& RemoteLogin() const { return mRemoteLogin; }
    bool IsOfferer() const { return mOfferer; }
    bool Reconnect(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void Close();
    void SimulateIceStateForTesting(netlink::IceState state);

  private:
    friend struct PeerSessionTestAccess;

    void ResetAgentAndPendingState(bool clearDuplicates);
    bool CreateAndStartAgent(std::chrono::steady_clock::time_point now);
    void RestartAgent(std::chrono::steady_clock::time_point now, const char* reason);
    void OnIceData(const std::uint8_t* data, std::size_t size);
    std::shared_ptr<netlink::IceAgent> GetAgent() const;
    void ClearPendingDuplicates();
    void ClearPendingOutbound();
    void EnqueueOutbound(std::chrono::steady_clock::time_point now, const std::uint8_t* data, std::size_t size);
    void FlushPendingOutbound(std::chrono::steady_clock::time_point now);
    void Log(const std::string& message) const;

    std::int64_t mLocalId = 0;
    std::int64_t mRemoteId = 0;
    std::string mRemoteLogin;
    bool mOfferer = false;
    bool mForceRelay = false;
    std::string mBindAddress;
    std::string mGameAddress;
    std::uint16_t mGameLobbyPort = 0;
    PeerSessionCallbacks mCallbacks;

    SocketHandle mUdp = kInvalidSocket;
    std::uint16_t mLocalUdpPort = 0;
    sockaddr_in mGameDest{};

    std::vector<netlink::IceServerConfig> mServers;
    mutable std::mutex mAgentMutex;
    std::shared_ptr<netlink::IceAgent> mAgent;

    std::mutex mEventMutex;
    std::vector<netlink::IceState> mPendingStates;
    bool mPendingGatheringDone = false;
    bool mHasPendingEchoReply = false;
    std::array<std::uint8_t, 9> mPendingEchoReply{};
    std::atomic<bool> mSawEchoReply{false};
    std::atomic<std::int64_t> mRttMs{-1};
    std::atomic<std::int64_t> mLastActivityMs{-1};
    std::atomic<std::uint32_t> mRestartCount{0};
    std::atomic<const char*> mLastRestartReason{nullptr};
    std::atomic<std::uint64_t> mTxPackets{0};
    std::atomic<std::uint64_t> mTxBytes{0};
    std::atomic<std::uint64_t> mRxPackets{0};
    std::atomic<std::uint64_t> mRxBytes{0};
    std::atomic<std::uint64_t> mOutboundDropped{0};
    std::atomic<std::uint64_t> mDupDropped{0};
    std::atomic<std::uint64_t> mDupSent{0};

    netlink::IceState mState = netlink::IceState::New;
    netlink::SelectedCandidatePair mSelectedCandidates;
    bool mSelectedCached = false;
    bool mConnected = false;
    bool mHasEverConnected = false;
    bool mUsingRelay = false;
    int mDuplicateMs = -1;
    struct PendingOutbound
    {
      std::chrono::steady_clock::time_point queuedAt{};
      std::vector<std::uint8_t> pkt;
    };
    static constexpr std::size_t kMaxPendingOutbound = 32;
    static constexpr std::size_t kMaxQueuedPacketBytes = 2048;
    static constexpr std::chrono::milliseconds kPendingOutboundTtl{500};
    std::array<PendingOutbound, kMaxPendingOutbound> mPendingOutbound;
    std::size_t mOutboundHead = 0;
    std::size_t mOutboundTail = 0;
    std::size_t mOutboundCount = 0;
    struct PendingDuplicate
    {
      std::chrono::steady_clock::time_point sendAt{};
      std::vector<std::uint8_t> pkt;
    };
    static constexpr std::size_t kMaxPendingDuplicates = 256;
    std::array<PendingDuplicate, kMaxPendingDuplicates> mPendingDuplicates;
    std::size_t mDupHead = 0;
    std::size_t mDupTail = 0;
    std::size_t mDupCount = 0;
    std::array<std::uint8_t, 65536> mRecvBuf;
    std::string mRemoteUfrag;
    bool mHasLocalOffer = false;
    bool mGatheringSoftChecked = false;
    bool mGatheringTimedOut = false;
    bool mAwaitingRestartAnswer = false;
    std::optional<netlink::CandidatesMessage> mDeferredRemoteMsg;
    std::chrono::steady_clock::time_point mGatheringStartedAt{};
    std::chrono::steady_clock::time_point mLastOfferSent{};
    std::chrono::steady_clock::time_point mLastEchoSent{};
    std::chrono::steady_clock::time_point mLastEchoReply{};
    std::chrono::steady_clock::time_point mLastRestart{};
    std::optional<std::chrono::steady_clock::time_point> mLastManualReconnect;
    std::optional<std::chrono::steady_clock::time_point> mOfferCooldownUntil;
    static constexpr std::chrono::milliseconds kGatheringSoftTimeout{1500};
    static constexpr std::chrono::milliseconds kGatheringTimeout{3500};
    static constexpr std::chrono::seconds kInitialHandshakeTimeout{6};
    static constexpr std::chrono::seconds kMaxHandshakeTimeout{24};
    static constexpr std::chrono::seconds kReofferPause{5};
    static constexpr std::chrono::seconds kFailedRestartCooldown{2};
    static constexpr std::chrono::seconds kManualReconnectCooldown{2};
    static constexpr std::chrono::seconds kEchoInterval{1};
    static constexpr std::chrono::seconds kEchoTimeout{10};
    static constexpr std::chrono::milliseconds kDeferredRemoteDelay{300};
    std::chrono::seconds mHandshakeTimeout = kInitialHandshakeTimeout;
    std::function<bool()> mBeforeAgentStart;
  };
} // namespace native_ice::bridge
