#include "bridge/PeerSession.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace native_ice::bridge
{
  std::array<std::uint8_t, 9> EncodeEchoPacket(std::uint64_t timestampMs)
  {
    std::array<std::uint8_t, 9> pkt{};
    pkt[0] = static_cast<std::uint8_t>('e');
    for (int i = 0; i < 8; ++i) {
      pkt[1 + i] = static_cast<std::uint8_t>((timestampMs >> (56 - i * 8)) & 0xFFu);
    }
    return pkt;
  }

  bool IsEchoPacket(const std::uint8_t* data, std::size_t size)
  {
    return data != nullptr && size == 9 && data[0] == static_cast<std::uint8_t>('e');
  }

  std::optional<std::uint64_t> DecodeEchoPacket(const std::uint8_t* data, std::size_t size)
  {
    if (!IsEchoPacket(data, size)) {
      return std::nullopt;
    }
    std::uint64_t ms = 0;
    for (int i = 0; i < 8; ++i) {
      ms = (ms << 8) | static_cast<std::uint64_t>(data[1 + i]);
    }
    return ms;
  }

  PeerSession::PeerSession(
    std::int64_t localId,
    std::int64_t remoteId,
    std::string remoteLogin,
    bool offerer,
    bool forceRelay,
    std::string bindAddress,
    std::string gameAddress,
    std::uint16_t gameLobbyPort,
    PeerSessionCallbacks callbacks,
    int duplicateMs
  )
    : mLocalId(localId)
    , mRemoteId(remoteId)
    , mRemoteLogin(std::move(remoteLogin))
    , mOfferer(offerer)
    , mForceRelay(forceRelay)
    , mBindAddress(std::move(bindAddress))
    , mGameAddress(std::move(gameAddress))
    , mGameLobbyPort(gameLobbyPort)
    , mCallbacks(std::move(callbacks))
    , mDuplicateMs(duplicateMs > 500 ? 500 : duplicateMs)
  {
    mRecvBuf[0] = static_cast<std::uint8_t>('d');
    for (auto& slot : mPendingOutbound) {
      slot.pkt.reserve(1500);
    }
    if (mDuplicateMs > 0 && !mForceRelay) {
      for (auto& slot : mPendingDuplicates) {
        slot.pkt.reserve(1500);
      }
    }
    std::uint16_t ephemeralPort = 0;
    mUdp = BindUdpLoopback(mGameAddress, ephemeralPort);
    mLocalUdpPort = ephemeralPort;

    mGameDest.sin_family = AF_INET;
    if (mGameAddress.empty() || inet_pton(AF_INET, mGameAddress.c_str(), &mGameDest.sin_addr) != 1) {
      mGameDest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    mGameDest.sin_port = htons(mGameLobbyPort);
  }

  PeerSession::~PeerSession()
  {
    Close();
  }

  bool PeerSession::Start(const std::vector<netlink::IceServerConfig>& servers)
  {
    if (mUdp == kInvalidSocket || mLocalUdpPort == 0) {
      Log("Peer " + std::to_string(mRemoteId) + " failed to bind local UDP socket");
      return false;
    }
    mServers = servers;
    const auto now = std::chrono::steady_clock::now();
    mLastEchoSent = now;
    mLastEchoReply = now;
    mLastRestart = now;
    if (!mOfferer) {
      return true;
    }
    return CreateAndStartAgent(now);
  }

  void PeerSession::UpdateIceServers(const std::vector<netlink::IceServerConfig>& servers)
  {
    mServers = servers;
  }

  std::shared_ptr<netlink::IceAgent> PeerSession::GetAgent() const
  {
    std::lock_guard lock(mAgentMutex);
    return mAgent;
  }

  namespace
  {
    std::int64_t SteadyNowMs(std::chrono::steady_clock::time_point tp)
    {
      return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
    }
  } // namespace

  netlink::SelectedCandidatePair PeerSession::SelectedCandidates() const
  {
    if (mSelectedCached) {
      return mSelectedCandidates;
    }
    if (const auto agent = GetAgent()) {
      return agent->SelectedCandidates();
    }
    return {};
  }

  std::int64_t PeerSession::LastActivityAgeMs(std::chrono::steady_clock::time_point now) const
  {
    const std::int64_t last = mLastActivityMs.load(std::memory_order_relaxed);
    if (last < 0) {
      return -1;
    }
    const std::int64_t cur = SteadyNowMs(now);
    return cur >= last ? (cur - last) : 0;
  }

  void PeerSession::ResetAgentAndPendingState(bool clearDuplicates)
  {
    std::shared_ptr<netlink::IceAgent> oldAgent;
    {
      std::lock_guard lock(mAgentMutex);
      oldAgent = std::move(mAgent);
    }
    if (oldAgent) {
      oldAgent->Close();
      oldAgent.reset();
    }

    {
      std::lock_guard lock(mEventMutex);
      mPendingStates.clear();
      mPendingGatheringDone = false;
      mHasPendingEchoReply = false;
    }
    if (clearDuplicates) {
      ClearPendingDuplicates();
    }
    mHasLocalOffer = false;
    mGatheringSoftChecked = false;
    mGatheringTimedOut = false;
    mSawEchoReply.store(false);
    mRttMs.store(-1, std::memory_order_relaxed);
    mLastActivityMs.store(-1, std::memory_order_relaxed);
    mSelectedCached = false;
    mSelectedCandidates = {};
    mUsingRelay = false;
  }

  bool PeerSession::CreateAndStartAgent(std::chrono::steady_clock::time_point now)
  {
    ResetAgentAndPendingState(false);
    mGatheringStartedAt = now;
    if (mBeforeAgentStart && !mBeforeAgentStart()) {
      return false;
    }

    netlink::IceAgentCallbacks cb;
    cb.onStateChanged = [this](netlink::IceState state) {
      {
        std::lock_guard lock(mEventMutex);
        mPendingStates.push_back(state);
      }
      if (mCallbacks.onWakeup) {
        mCallbacks.onWakeup();
      }
    };
    cb.onGatheringDone = [this]() {
      {
        std::lock_guard lock(mEventMutex);
        mPendingGatheringDone = true;
      }
      if (mCallbacks.onWakeup) {
        mCallbacks.onWakeup();
      }
    };
    cb.onData = [this](const std::uint8_t* data, std::size_t size) {
      OnIceData(data, size);
    };

    auto newAgent = std::make_shared<netlink::IceAgent>(mBindAddress, std::move(cb));
    {
      std::lock_guard lock(mAgentMutex);
      mAgent = newAgent;
    }
    if (!newAgent->Start(mServers, mForceRelay, mOfferer)) {
      std::lock_guard lock(mAgentMutex);
      if (mAgent == newAgent) {
        mAgent.reset();
      }
      return false;
    }
    return true;
  }

  void PeerSession::Log(const std::string& message) const
  {
    if (mCallbacks.onLog) {
      mCallbacks.onLog(message);
    }
  }

  void PeerSession::RestartAgent(std::chrono::steady_clock::time_point now, const char* reason)
  {
    const char* safeReason = reason ? reason : "unknown";
    mRestartCount.fetch_add(1, std::memory_order_relaxed);
    mLastRestartReason.store(safeReason, std::memory_order_relaxed);
    Log("Peer " + std::to_string(mRemoteId) + " restarting ICE (" + safeReason + ")");
    mOfferCooldownUntil.reset();
    mLastRestart = now;
    mLastEchoSent = now;
    mLastEchoReply = now;
    mAwaitingRestartAnswer = mOfferer;
    mDeferredRemoteMsg.reset();
    ClearPendingDuplicates();
    mState = netlink::IceState::New;
    if (mConnected) {
      mConnected = false;
      if (mCallbacks.onConnectedChanged) {
        mCallbacks.onConnectedChanged(false);
      }
    }
    if (!CreateAndStartAgent(now)) {
      if (mOfferer) {
        Log("Peer " + std::to_string(mRemoteId) + " failed to restart ICE agent, retrying in 5s");
        mOfferCooldownUntil = now + kReofferPause;
      } else {
        Log("Peer " + std::to_string(mRemoteId) + " failed to restart ICE agent");
      }
    }
  }

  bool PeerSession::Reconnect(std::chrono::steady_clock::time_point now)
  {
    if (!mOfferer) {
      return false;
    }
    if (mLastManualReconnect.has_value() && (now - *mLastManualReconnect < kManualReconnectCooldown)) {
      Log("Peer " + std::to_string(mRemoteId) + " manual reconnect skipped (cooldown)");
      return false;
    }
    mLastManualReconnect = now;
    RestartAgent(now, "manual reconnect");
    return true;
  }

  void PeerSession::OnRemoteIceMsg(const netlink::CandidatesMessage& msg)
  {
    if (mOfferer && mOfferCooldownUntil.has_value()) {
      return;
    }
    if (!mOfferer && !GetAgent()) {
      if (!CreateAndStartAgent(std::chrono::steady_clock::now())) {
        Log("Peer " + std::to_string(mRemoteId) + " failed to start ICE agent on initial offer");
        return;
      }
    }
    const bool ufragChanged = !mRemoteUfrag.empty() && !msg.ufrag.empty() && msg.ufrag != mRemoteUfrag;
    if (ufragChanged) {
      if (!mOfferer) {
        RestartAgent(std::chrono::steady_clock::now(), "remote ufrag changed");
      } else if (mAwaitingRestartAnswer) {
        mAwaitingRestartAnswer = false;
        mDeferredRemoteMsg.reset();
      } else {
        mRemoteUfrag = msg.ufrag;
        RestartAgent(std::chrono::steady_clock::now(), "remote ufrag changed");
        mDeferredRemoteMsg = msg;
        return;
      }
    } else if (mOfferer && mAwaitingRestartAnswer && !msg.ufrag.empty()) {
      mAwaitingRestartAnswer = false;
      mDeferredRemoteMsg.reset();
    }
    if (!msg.ufrag.empty()) {
      mRemoteUfrag = msg.ufrag;
    }
    const auto agent = GetAgent();
    if (!agent) {
      return;
    }
    const std::string sdp = netlink::BuildRemoteSdp(msg, mForceRelay);
    if (sdp.empty() || !agent->SetRemoteDescription(sdp)) {
      Log("Peer " + std::to_string(mRemoteId) + " SetRemoteDescription failed");
      return;
    }
    agent->SetRemoteGatheringDone();
  }

  void PeerSession::OnIceData(const std::uint8_t* data, std::size_t size)
  {
    if (data == nullptr || size == 0) {
      return;
    }
    if (IsEchoPacket(data, size)) {
      mLastActivityMs.store(SteadyNowMs(std::chrono::steady_clock::now()), std::memory_order_relaxed);
      if (!mOfferer) {
        {
          std::lock_guard lock(mEventMutex);
          std::memcpy(mPendingEchoReply.data(), data, mPendingEchoReply.size());
          mHasPendingEchoReply = true;
        }
        if (mCallbacks.onWakeup) {
          mCallbacks.onWakeup();
        }
      } else {
        mSawEchoReply.store(true);
        if (const auto sentMs = DecodeEchoPacket(data, size)) {
          const auto nowMs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now().time_since_epoch()
            ).count()
          );
          if (nowMs >= *sentMs && (nowMs - *sentMs) <= 60000) {
            mRttMs.store(static_cast<std::int64_t>(nowMs - *sentMs), std::memory_order_relaxed);
          }
        }
      }
      return;
    }

    if (size > 1 && data[0] == static_cast<std::uint8_t>('d') && mUdp != kInvalidSocket) {
      mLastActivityMs.store(SteadyNowMs(std::chrono::steady_clock::now()), std::memory_order_relaxed);
      if (mOfferer) {
        mSawEchoReply.store(true);
      }
      const int sent = sendto(
        mUdp,
        reinterpret_cast<const char*>(data + 1),
        static_cast<int>(size - 1),
        0,
        reinterpret_cast<const sockaddr*>(&mGameDest),
        sizeof(mGameDest)
      );
      if (sent > 0) {
        mRxPackets.fetch_add(1, std::memory_order_relaxed);
        mRxBytes.fetch_add(static_cast<std::uint64_t>(size - 1), std::memory_order_relaxed);
      }
    }
  }

  void PeerSession::PollUdpToIce()
  {
    if (mUdp == kInvalidSocket) {
      return;
    }
    const auto agent = GetAgent();
    const auto now = std::chrono::steady_clock::now();
    constexpr int kMaxPacketsPerPoll = 128;
    int processed = 0;
    while (processed < kMaxPacketsPerPoll) {
      sockaddr_in from{};
      socklen_t fromLen = sizeof(from);
      const int n = recvfrom(
        mUdp,
        reinterpret_cast<char*>(mRecvBuf.data() + 1),
        static_cast<int>(mRecvBuf.size() - 1),
        0,
        reinterpret_cast<sockaddr*>(&from),
        &fromLen
      );
      if (n < 0) {
        const int err = LastSocketError();
        if (IsWouldBlockError(err)) {
          break;
        }
        if (IsTransientUdpError(err)) {
          continue;
        }
        Log("Peer " + std::to_string(mRemoteId) + " UDP recvfrom failed, err=" + std::to_string(err));
        break;
      }
      ++processed;
      if (n > 0) {
        if (mGameDest.sin_addr.s_addr != htonl(INADDR_ANY) &&
            fromLen >= sizeof(sockaddr_in) &&
            from.sin_family == AF_INET &&
            from.sin_addr.s_addr != mGameDest.sin_addr.s_addr)
        {
          continue;
        }
        const std::size_t pktSize = static_cast<std::size_t>(n) + 1;
        if (mConnected && agent && mOutboundCount > 0) {
          FlushPendingOutbound(now);
        }
        const bool sent = (mConnected && agent && mOutboundCount == 0 && agent->Send(mRecvBuf.data(), pktSize));
        if (sent) {
          mTxPackets.fetch_add(1, std::memory_order_relaxed);
          mTxBytes.fetch_add(static_cast<std::uint64_t>(n), std::memory_order_relaxed);
        } else if (mHasEverConnected) {
          EnqueueOutbound(now, mRecvBuf.data(), pktSize);
        }
        if (sent && mDuplicateMs >= 0 && mConnected && !mUsingRelay) {
          if (mDuplicateMs == 0) {
            if (agent->Send(mRecvBuf.data(), pktSize)) {
              mTxPackets.fetch_add(1, std::memory_order_relaxed);
              mTxBytes.fetch_add(static_cast<std::uint64_t>(n), std::memory_order_relaxed);
              mDupSent.fetch_add(1, std::memory_order_relaxed);
            }
          } else if (pktSize <= kMaxQueuedPacketBytes && mDupCount < kMaxPendingDuplicates) {
            auto& slot = mPendingDuplicates[mDupTail];
            slot.sendAt = now + std::chrono::milliseconds(mDuplicateMs);
            slot.pkt.assign(mRecvBuf.data(), mRecvBuf.data() + pktSize);
            mDupTail = (mDupTail + 1) % kMaxPendingDuplicates;
            ++mDupCount;
          } else {
            mDupDropped.fetch_add(1, std::memory_order_relaxed);
          }
        }
      }
    }
    if (processed == kMaxPacketsPerPoll && mCallbacks.onWakeup) {
      mCallbacks.onWakeup();
    }
  }

  void PeerSession::Tick(std::chrono::steady_clock::time_point now)
  {
    std::vector<netlink::IceState> states;
    bool gatheringDone = false;
    bool sendEchoReply = false;
    std::array<std::uint8_t, 9> echoReply{};
    {
      std::lock_guard lock(mEventMutex);
      states.swap(mPendingStates);
      gatheringDone = mPendingGatheringDone;
      mPendingGatheringDone = false;
      if (mHasPendingEchoReply) {
        echoReply = mPendingEchoReply;
        mHasPendingEchoReply = false;
        sendEchoReply = true;
      }
    }

    for (const auto state : states) {
      mState = state;
      if (mCallbacks.onIceStateChanged) {
        mCallbacks.onIceStateChanged(state);
      }
      const bool nowConnected = (state == netlink::IceState::Connected || state == netlink::IceState::Completed);
      if (nowConnected != mConnected) {
        mConnected = nowConnected;
        if (mConnected) {
          mHasEverConnected = true;
          mLastEchoSent = now;
          mLastEchoReply = now;
          mLastActivityMs.store(SteadyNowMs(now), std::memory_order_relaxed);
          mHandshakeTimeout = kInitialHandshakeTimeout;
          const auto agent = GetAgent();
          mUsingRelay = mForceRelay || (agent && agent->IsUsingRelay());
          mSelectedCandidates = agent ? agent->SelectedCandidates() : netlink::SelectedCandidatePair{};
          mSelectedCached = true;
          Log("Peer " + std::to_string(mRemoteId) + " path: " + (mUsingRelay ? "relay" : "direct"));
        } else {
          mUsingRelay = false;
          mSelectedCached = false;
          mSelectedCandidates = {};
          mRttMs.store(-1, std::memory_order_relaxed);
        }
        if (mCallbacks.onConnectedChanged) {
          mCallbacks.onConnectedChanged(mConnected);
        }
      } else if (nowConnected && state == netlink::IceState::Completed) {
        // libjuice may reach Connected on a fast TURN relay pair first and later nominate a direct pair at Completed.
        const auto agent = GetAgent();
        const bool nowRelay = mForceRelay || (agent && agent->IsUsingRelay());
        mSelectedCandidates = agent ? agent->SelectedCandidates() : netlink::SelectedCandidatePair{};
        mSelectedCached = true;
        if (nowRelay != mUsingRelay) {
          mUsingRelay = nowRelay;
          Log("Peer " + std::to_string(mRemoteId) + " path: " + (mUsingRelay ? "relay" : "direct"));
        }
      }
    }

    if (sendEchoReply && mConnected) {
      if (const auto agent = GetAgent()) {
        agent->Send(echoReply.data(), echoReply.size());
      }
    }

    if (mOfferer && mOfferCooldownUntil.has_value()) {
      if (now >= *mOfferCooldownUntil) {
        mOfferCooldownUntil.reset();
        RestartAgent(now, "handshake timeout");
      }
      return;
    }

    if (mOfferer && mState == netlink::IceState::Failed &&
        (now - mLastRestart >= kFailedRestartCooldown))
    {
      RestartAgent(now, "ice failed");
      return;
    }

    const auto agentForGather = GetAgent();
    const bool gatheringDeadlineReached =
      !mHasLocalOffer && !mGatheringTimedOut && agentForGather && (now - mGatheringStartedAt >= kGatheringTimeout);
    const bool gatheringSoftDue =
      !mHasLocalOffer && !mGatheringTimedOut && !mGatheringSoftChecked && !gatheringDone && !gatheringDeadlineReached &&
      agentForGather && (now - mGatheringStartedAt >= kGatheringSoftTimeout);
    if (!mHasLocalOffer && agentForGather && (gatheringDone || gatheringDeadlineReached || gatheringSoftDue)) {
      if (gatheringSoftDue) {
        mGatheringSoftChecked = true;
      } else if (!gatheringDone) {
        mGatheringTimedOut = true;
      }
      const std::string localSdp = agentForGather->LocalDescription();
      const auto msg = netlink::ParseLocalSdp(mLocalId, mRemoteId, localSdp, mForceRelay);
      if (!msg.has_value()) {
        if (!gatheringSoftDue) {
          Log("Peer " + std::to_string(mRemoteId) + " failed to parse local SDP");
        }
      } else {
        const bool hasNonHost = std::any_of(
          msg->candidates.begin(),
          msg->candidates.end(),
          [](const netlink::Candidate& c) {
            return c.type == "SERVER_REFLEXIVE_CANDIDATE" || c.type == "RELAYED_CANDIDATE";
          }
        );
        const bool readyOnSoft = !msg->candidates.empty() && (mForceRelay || hasNonHost);
        const bool shouldSend = gatheringSoftDue ? readyOnSoft : (!msg->candidates.empty() || gatheringDone);
        if (shouldSend) {
          mHasLocalOffer = true;
          if (gatheringSoftDue) {
            mGatheringTimedOut = true;
          }
          mLastOfferSent = now;
          Log(
            "Peer " + std::to_string(mRemoteId) + " gathered " +
            std::to_string(msg->candidates.size()) + " local candidate(s)" +
            (mForceRelay ? " (forceRelay)" : "") +
            (gatheringDone ? "" : (gatheringSoftDue ? " (soft timeout)" : " (partial, slow server timed out)"))
          );
          if (mCallbacks.onLocalCandidates) {
            mCallbacks.onLocalCandidates(*msg);
          }
        }
      }
      if (mOfferer && !mHasLocalOffer && (gatheringDone || gatheringDeadlineReached)) {
        Log("Peer " + std::to_string(mRemoteId) + " empty/invalid local offer after gathering, retrying in 5s");
        ResetAgentAndPendingState(true);
        mAwaitingRestartAnswer = false;
        mDeferredRemoteMsg.reset();
        mState = netlink::IceState::New;
        mOfferCooldownUntil = now + kReofferPause;
        return;
      }
    }

    if (mOfferer && !mConnected && mHasLocalOffer && mDeferredRemoteMsg.has_value() &&
        (now - mLastOfferSent >= kDeferredRemoteDelay))
    {
      auto deferred = std::move(*mDeferredRemoteMsg);
      mDeferredRemoteMsg.reset();
      if (const auto agent = GetAgent()) {
        const std::string sdp = netlink::BuildRemoteSdp(deferred, mForceRelay);
        if (sdp.empty() || !agent->SetRemoteDescription(sdp)) {
          Log("Peer " + std::to_string(mRemoteId) + " SetRemoteDescription failed");
        } else {
          agent->SetRemoteGatheringDone();
        }
      }
    }

    if (mOfferer && !mConnected && mHasLocalOffer &&
        (mState == netlink::IceState::New || mState == netlink::IceState::Checking) &&
        (now - mLastOfferSent >= mHandshakeTimeout))
    {
      Log("Peer " + std::to_string(mRemoteId) + " handshake timeout, re-offering in 5s");
      ResetAgentAndPendingState(true);
      mAwaitingRestartAnswer = false;
      mDeferredRemoteMsg.reset();
      mState = netlink::IceState::New;
      mHandshakeTimeout = std::min(mHandshakeTimeout * 2, kMaxHandshakeTimeout);
      mOfferCooldownUntil = now + kReofferPause;
      return;
    }

    if (mSawEchoReply.exchange(false)) {
      mLastEchoReply = now;
    }

    if (const auto agent = GetAgent(); mConnected && agent && mOutboundCount > 0) {
      FlushPendingOutbound(now);
    }

    if (const auto agent = GetAgent(); mOfferer && mConnected && agent) {
      if (now - mLastEchoSent >= kEchoInterval) {
        mLastEchoSent = now;
        const auto ms = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()
        );
        const auto echo = EncodeEchoPacket(ms);
        agent->Send(echo.data(), echo.size());
      }
      if (now - mLastEchoReply >= kEchoTimeout) {
        RestartAgent(now, "echo timeout");
      }
    }

    if (const auto agent = GetAgent(); mConnected && !mUsingRelay && agent) {
      while (mDupCount > 0 && mPendingDuplicates[mDupHead].sendAt <= now) {
        const auto& dup = mPendingDuplicates[mDupHead];
        if (agent->Send(dup.pkt.data(), dup.pkt.size()) && dup.pkt.size() > 1) {
          mTxPackets.fetch_add(1, std::memory_order_relaxed);
          mTxBytes.fetch_add(static_cast<std::uint64_t>(dup.pkt.size() - 1), std::memory_order_relaxed);
          mDupSent.fetch_add(1, std::memory_order_relaxed);
        }
        mDupHead = (mDupHead + 1) % kMaxPendingDuplicates;
        --mDupCount;
      }
    } else if (!mConnected || mUsingRelay) {
      ClearPendingDuplicates();
    }
  }

  std::optional<std::chrono::steady_clock::time_point> PeerSession::NextWakeup() const
  {
    std::optional<std::chrono::steady_clock::time_point> earliest;
    auto consider = [&](std::chrono::steady_clock::time_point tp) {
      if (!earliest.has_value() || tp < *earliest) {
        earliest = tp;
      }
    };

    if (mDupCount > 0 && mConnected && !mUsingRelay) {
      consider(mPendingDuplicates[mDupHead].sendAt);
    }
    if (mOfferer && mConnected) {
      consider(mLastEchoSent + kEchoInterval);
      consider(mLastEchoReply + kEchoTimeout);
    }
    if (mOfferer && mState == netlink::IceState::Failed && !mOfferCooldownUntil.has_value()) {
      consider(mLastRestart + kFailedRestartCooldown);
    }
    if (mOfferer && !mConnected && mHasLocalOffer && mDeferredRemoteMsg.has_value()) {
      consider(mLastOfferSent + kDeferredRemoteDelay);
    }
    if (mOfferer && mOfferCooldownUntil.has_value()) {
      consider(*mOfferCooldownUntil);
    }
    if (!mHasLocalOffer && !mGatheringTimedOut && GetAgent()) {
      consider(mGatheringStartedAt + (mGatheringSoftChecked ? kGatheringTimeout : kGatheringSoftTimeout));
    }
    if (mOfferer && !mConnected && mHasLocalOffer &&
        (mState == netlink::IceState::New || mState == netlink::IceState::Checking))
    {
      consider(mLastOfferSent + mHandshakeTimeout);
    }
    return earliest;
  }

  void PeerSession::ClearPendingOutbound()
  {
    mOutboundHead = 0;
    mOutboundTail = 0;
    mOutboundCount = 0;
  }

  void PeerSession::EnqueueOutbound(
    std::chrono::steady_clock::time_point now,
    const std::uint8_t* data,
    std::size_t size
  )
  {
    if (data == nullptr || size == 0 || size > kMaxQueuedPacketBytes) {
      return;
    }
    if (mOutboundCount == kMaxPendingOutbound) {
      mOutboundHead = (mOutboundHead + 1) % kMaxPendingOutbound;
      --mOutboundCount;
      mOutboundDropped.fetch_add(1, std::memory_order_relaxed);
    }
    auto& slot = mPendingOutbound[mOutboundTail];
    slot.queuedAt = now;
    slot.pkt.assign(data, data + size);
    mOutboundTail = (mOutboundTail + 1) % kMaxPendingOutbound;
    ++mOutboundCount;
  }

  void PeerSession::FlushPendingOutbound(std::chrono::steady_clock::time_point now)
  {
    const auto agent = GetAgent();
    if (!agent || !mConnected) {
      return;
    }
    while (mOutboundCount > 0) {
      const auto& slot = mPendingOutbound[mOutboundHead];
      if (now - slot.queuedAt > kPendingOutboundTtl) {
        mOutboundHead = (mOutboundHead + 1) % kMaxPendingOutbound;
        --mOutboundCount;
        mOutboundDropped.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (!agent->Send(slot.pkt.data(), slot.pkt.size())) {
        break;
      }
      if (slot.pkt.size() > 1) {
        mTxPackets.fetch_add(1, std::memory_order_relaxed);
        mTxBytes.fetch_add(static_cast<std::uint64_t>(slot.pkt.size() - 1), std::memory_order_relaxed);
      }
      mOutboundHead = (mOutboundHead + 1) % kMaxPendingOutbound;
      --mOutboundCount;
    }
  }

  void PeerSession::ClearPendingDuplicates()
  {
    mDupHead = 0;
    mDupTail = 0;
    mDupCount = 0;
  }

  void PeerSession::Close()
  {
    ClearPendingDuplicates();
    ClearPendingOutbound();
    // Destroy IceAgent first so libjuice's worker thread stops before closing mUdp or destroying queues.
    std::shared_ptr<netlink::IceAgent> agent;
    {
      std::lock_guard lock(mAgentMutex);
      agent = std::move(mAgent);
    }
    if (agent) {
      agent->Close();
      agent.reset();
    }
    CloseSocket(mUdp);
  }

  void PeerSession::SimulateIceStateForTesting(netlink::IceState state)
  {
    std::lock_guard lock(mEventMutex);
    mPendingStates.push_back(state);
  }
} // namespace native_ice::bridge
