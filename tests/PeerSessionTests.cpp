#include <gtest/gtest.h>
#include "bridge/PeerSession.h"
#include "bridge/Socket.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace native_ice::bridge;
using namespace native_ice::netlink;

namespace
{
  struct UdpRecvResult
  {
    bool ok = false;
    std::string data;
  };

  UdpRecvResult TryRecvUdp(SocketHandle sock)
  {
    char buf[2048]{};
    sockaddr_in from{};
    socklen_t fromLen = sizeof(from);
    const int n = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (n > 0) {
      return {true, std::string(buf, static_cast<std::size_t>(n))};
    }
    return {false, {}};
  }
} // namespace

TEST(PeerSessionTests, EchoPacketEncodingAndDetection)
{
  const auto pkt = EncodeEchoPacket(123456789ULL);
  ASSERT_EQ(pkt.size(), 9u);
  EXPECT_EQ(pkt[0], static_cast<std::uint8_t>('e'));
  EXPECT_TRUE(IsEchoPacket(pkt.data(), pkt.size()));

  const std::uint8_t gamePkt[] = {'d', 1, 2, 3};
  EXPECT_FALSE(IsEchoPacket(gamePkt, sizeof(gamePkt)));
  EXPECT_FALSE(IsEchoPacket(pkt.data(), 8));
}

TEST(PeerSessionTests, TwoLocalPeerSessionsExchangeDataOverUdp)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;

  std::unique_ptr<PeerSession> sessionA;
  std::unique_ptr<PeerSession> sessionB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromA = msg; };

  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

  sessionA = std::make_unique<PeerSession>(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  sessionB = std::make_unique<PeerSession>(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);

  ASSERT_TRUE(sessionA->Start({}));
  ASSERT_TRUE(sessionB->Start({}));

  bool forwardedAtoB = false;
  bool forwardedBtoA = false;

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    sessionA->Tick(now);
    sessionB->Tick(now);

    if (!forwardedAtoB && msgFromA.has_value()) {
      forwardedAtoB = true;
      sessionB->OnRemoteIceMsg(*msgFromA);
    }
    if (!forwardedBtoA && msgFromB.has_value()) {
      forwardedBtoA = true;
      sessionA->OnRemoteIceMsg(*msgFromB);
    }

    if (sessionA->IsConnected() && sessionB->IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  ASSERT_TRUE(sessionA->IsConnected());
  ASSERT_TRUE(sessionB->IsConnected());

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
  dst.sin_port = htons(sessionA->LocalUdpPort());
  const std::string payload = "hello-supcom";
  const int sent = sendto(
    gameSockA,
    payload.data(),
    static_cast<int>(payload.size()),
    0,
    reinterpret_cast<const sockaddr*>(&dst),
    sizeof(dst)
  );
  ASSERT_EQ(sent, static_cast<int>(payload.size()));

  std::string received;
  const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < recvDeadline) {
    sessionA->PollUdpToIce();
    sessionB->PollUdpToIce();
    const auto now = std::chrono::steady_clock::now();
    sessionA->Tick(now);
    sessionB->Tick(now);

    const auto res = TryRecvUdp(gameSockB);
    if (res.ok) {
      received = res.data;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  EXPECT_EQ(received, payload);

  sessionA->Close();
  sessionB->Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(PeerSessionTests, AnswererRestartsWhenOffererSendsNewUfrag)
{
  ASSERT_TRUE(SocketsInit());

  int answererEmissions = 0;
  std::string lastAnswererUfrag;

  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) {
    ++answererEmissions;
    lastAnswererUfrag = msg.ufrag;
  };

  std::uint16_t dummyPort = 0;
  SocketHandle dummySock = BindUdpLoopback("127.0.0.1", dummyPort);
  ASSERT_NE(dummySock, kInvalidSocket);

  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", dummyPort, cbB);
  ASSERT_TRUE(answerer.Start({}));

  CandidatesMessage offer1;
  offer1.srcId = 1;
  offer1.destId = 2;
  offer1.ufrag = "ufrag_initial";
  offer1.password = "pass_initial_1234567890";
  Candidate c1;
  c1.foundation = "1";
  c1.protocol = "udp";
  c1.priority = 2130706431;
  c1.ip = "127.0.0.1";
  c1.port = 50001;
  c1.type = "HOST_CANDIDATE";
  offer1.candidates.push_back(c1);

  answerer.OnRemoteIceMsg(offer1);

  const auto deadline1 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < deadline1 && answererEmissions < 1) {
    answerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(answererEmissions, 1);
  const int countAfterFirst = answererEmissions;

  CandidatesMessage offer2 = offer1;
  offer2.ufrag = "ufrag_restarted";
  offer2.password = "pass_restarted_12345678";
  answerer.OnRemoteIceMsg(offer2);

  const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < deadline2 && answererEmissions <= countAfterFirst) {
    answerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GT(answererEmissions, countAfterFirst);

  answerer.Close();
  CloseSocket(dummySock);
}

TEST(PeerSessionTests, OffererRestartsOnEchoTimeout)
{
  ASSERT_TRUE(SocketsInit());

  int offererEmissions = 0;
  int disconnectCount = 0;
  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) {
    ++offererEmissions;
    msgFromA = msg;
  };
  cbA.onConnectedChanged = [&](bool connected) {
    if (!connected) {
      ++disconnectCount;
    }
  };

  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) {
    msgFromB = msg;
  };

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle sockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle sockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(sockA, kInvalidSocket);
  ASSERT_NE(sockB, kInvalidSocket);

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer.Start({}));

  bool sentA = false;
  bool sentB = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (!sentA && msgFromA.has_value()) {
      sentA = true;
      answerer.OnRemoteIceMsg(*msgFromA);
    }
    if (!sentB && msgFromB.has_value()) {
      sentB = true;
      offerer.OnRemoteIceMsg(*msgFromB);
    }
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(offerer.IsConnected());
  const int emissionsBeforeTimeout = offererEmissions;

  // Simulate 11 seconds without echo replies: offerer should restart IceAgent.
  offerer.Tick(std::chrono::steady_clock::now() + std::chrono::seconds(11));
  EXPECT_FALSE(offerer.IsConnected());
  EXPECT_GE(disconnectCount, 1);

  const auto restartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < restartDeadline && offererEmissions <= emissionsBeforeTimeout) {
    offerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GT(offererEmissions, emissionsBeforeTimeout);

  offerer.Close();
  answerer.Close();
  CloseSocket(sockA);
  CloseSocket(sockB);
}

TEST(PeerSessionTests, RestartUnderActiveUdpTrafficIsThreadSafe)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  ASSERT_NE(gameSockA, kInvalidSocket);

  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromA = msg; };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

  std::uint16_t portB = 0;
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockB, kInvalidSocket);

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer.Start({}));

  bool sentA = false;
  bool sentB = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (!sentA && msgFromA.has_value()) {
      sentA = true;
      answerer.OnRemoteIceMsg(*msgFromA);
    }
    if (!sentB && msgFromB.has_value()) {
      sentB = true;
      offerer.OnRemoteIceMsg(*msgFromB);
    }
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(offerer.IsConnected());

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
  dst.sin_port = htons(offerer.LocalUdpPort());
  const std::string payload = "traffic-during-restart";

  for (int i = 0; i < 10; ++i) {
    sendto(gameSockA, payload.data(), static_cast<int>(payload.size()), 0,
           reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    offerer.PollUdpToIce();
    answerer.PollUdpToIce();
    if (i == 5) {
      msgFromA.reset();
      msgFromB.reset();
      offerer.Tick(std::chrono::steady_clock::now() + std::chrono::seconds(11));
    } else {
      offerer.Tick(std::chrono::steady_clock::now());
    }
    answerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_FALSE(offerer.IsConnected());

  // Re-exchange candidates after restart and verify traffic resumes.
  sentA = false;
  sentB = false;
  const auto reconnectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < reconnectDeadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (!sentA && msgFromA.has_value()) {
      sentA = true;
      answerer.OnRemoteIceMsg(*msgFromA);
    }
    if (!sentB && msgFromB.has_value()) {
      sentB = true;
      offerer.OnRemoteIceMsg(*msgFromB);
    }
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(offerer.IsConnected());
  EXPECT_TRUE(answerer.IsConnected());

  const std::string afterPayload = "after-restart";
  sendto(gameSockA, afterPayload.data(), static_cast<int>(afterPayload.size()), 0,
         reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
  bool gotAfterRestart = false;
  const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < recvDeadline) {
    offerer.PollUdpToIce();
    const auto r = TryRecvUdp(gameSockB);
    if (r.ok && r.data == afterPayload) {
      gotAfterRestart = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(gotAfterRestart);

  offerer.Close();
  answerer.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(PeerSessionTests, OffererDoesNotRestartWhileReceivingGameData)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;
  int offererEmissions = 0;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) {
    msgFromA = msg;
    ++offererEmissions;
  };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer.Start({}));

  bool sentA = false;
  bool sentB = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (!sentA && msgFromA.has_value()) {
      sentA = true;
      answerer.OnRemoteIceMsg(*msgFromA);
    }
    if (!sentB && msgFromB.has_value()) {
      sentB = true;
      offerer.OnRemoteIceMsg(*msgFromB);
    }
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(offerer.IsConnected());
  const int initialEmissions = offererEmissions;

  // Advance to t0 + 6s, deliver game data and Tick(t0 + 6s) to refresh mLastEchoReply,
  // then advance to t0 + 12s (> 10s from t0, < 10s from refresh) to prove game data kept it alive.
  const auto t0 = std::chrono::steady_clock::now();
  offerer.Tick(t0 + std::chrono::seconds(6));
  ASSERT_TRUE(offerer.IsConnected());

  sockaddr_in dstB{};
  dstB.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dstB.sin_addr);
  dstB.sin_port = htons(answerer.LocalUdpPort());
  const std::string keepalivePayload = "keepalive-data";
  sendto(gameSockB, keepalivePayload.data(), static_cast<int>(keepalivePayload.size()), 0,
         reinterpret_cast<const sockaddr*>(&dstB), sizeof(dstB));

  const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool gotKeepalive = false;
  while (std::chrono::steady_clock::now() < recvDeadline) {
    answerer.PollUdpToIce();
    if (TryRecvUdp(gameSockA).ok) {
      gotKeepalive = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(gotKeepalive);

  offerer.Tick(t0 + std::chrono::seconds(6));
  offerer.Tick(t0 + std::chrono::seconds(12));
  EXPECT_TRUE(offerer.IsConnected());
  EXPECT_EQ(offererEmissions, initialEmissions);

  offerer.Close();
  answerer.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(PeerSessionTests, DuplicateMsSendsDelayedCopy)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromA = msg; };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA, 15);
  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer.Start({}));

  bool sentA = false;
  bool sentB = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (!sentA && msgFromA.has_value()) {
      sentA = true;
      answerer.OnRemoteIceMsg(*msgFromA);
    }
    if (!sentB && msgFromB.has_value()) {
      sentB = true;
      offerer.OnRemoteIceMsg(*msgFromB);
    }
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(offerer.IsConnected());

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
  dst.sin_port = htons(offerer.LocalUdpPort());
  const std::string payload = "dup-test";
  sendto(gameSockA, payload.data(), static_cast<int>(payload.size()), 0,
         reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));

  int receivedCount = 0;
  const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < recvDeadline && receivedCount < 2) {
    offerer.PollUdpToIce();
    offerer.Tick(std::chrono::steady_clock::now());
    answerer.Tick(std::chrono::steady_clock::now());
    const auto res = TryRecvUdp(gameSockB);
    if (res.ok && res.data == payload) {
      ++receivedCount;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(receivedCount, 2);

  offerer.Close();
  answerer.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

namespace
{
  int CountDeliveredCopies(int duplicateMs, bool forceRelay, int sendCount, int waitMs)
  {
    std::uint16_t portA = 0;
    std::uint16_t portB = 0;
    SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
    SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
    if (gameSockA == kInvalidSocket || gameSockB == kInvalidSocket) {
      return -1;
    }

    std::optional<CandidatesMessage> msgFromA;
    std::optional<CandidatesMessage> msgFromB;
    PeerSessionCallbacks cbA;
    cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromA = msg; };
    PeerSessionCallbacks cbB;
    cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

    PeerSession offerer(1, 2, "PlayerB", true, forceRelay, "127.0.0.1", "127.0.0.1", portA, cbA, duplicateMs);
    PeerSession answerer(2, 1, "PlayerA", false, forceRelay, "127.0.0.1", "127.0.0.1", portB, cbB);
    if (!offerer.Start({}) || !answerer.Start({})) {
      CloseSocket(gameSockA);
      CloseSocket(gameSockB);
      return -1;
    }

    bool sentA = false;
    bool sentB = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto now = std::chrono::steady_clock::now();
      offerer.Tick(now);
      answerer.Tick(now);
      if (!sentA && msgFromA.has_value()) {
        sentA = true;
        answerer.OnRemoteIceMsg(*msgFromA);
      }
      if (!sentB && msgFromB.has_value()) {
        sentB = true;
        offerer.OnRemoteIceMsg(*msgFromB);
      }
      if (offerer.IsConnected() && answerer.IsConnected()) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!forceRelay && (!offerer.IsConnected() || !answerer.IsConnected())) {
      offerer.Close();
      answerer.Close();
      CloseSocket(gameSockA);
      CloseSocket(gameSockB);
      return -1;
    }

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
    dst.sin_port = htons(offerer.LocalUdpPort());
    const std::string payload = "dup-variant";
    for (int i = 0; i < sendCount; ++i) {
      sendto(gameSockA, payload.data(), static_cast<int>(payload.size()), 0,
             reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    }

    int receivedCount = 0;
    const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    while (std::chrono::steady_clock::now() < recvDeadline) {
      offerer.PollUdpToIce();
      offerer.Tick(std::chrono::steady_clock::now());
      answerer.Tick(std::chrono::steady_clock::now());
      while (true) {
        const auto res = TryRecvUdp(gameSockB);
        if (!res.ok) {
          break;
        }
        if (res.data == payload) {
          ++receivedCount;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    offerer.Close();
    answerer.Close();
    CloseSocket(gameSockA);
    CloseSocket(gameSockB);
    return receivedCount;
  }
} // namespace

TEST(PeerSessionTests, DuplicateMsOffSendsSingleCopy)
{
  ASSERT_TRUE(SocketsInit());
  EXPECT_EQ(CountDeliveredCopies(-1, false, 1, 150), 1);
}

TEST(PeerSessionTests, DuplicateMsZeroSendsImmediateCopy)
{
  ASSERT_TRUE(SocketsInit());
  EXPECT_EQ(CountDeliveredCopies(0, false, 1, 150), 2);
}

TEST(PeerSessionTests, DuplicateMsCapsQueueAt256)
{
  ASSERT_TRUE(SocketsInit());
  // 260 packets sent in one burst with 100ms delay: 260 originals + at most 256 queued duplicates = <= 516
  const int delivered = CountDeliveredCopies(100, false, 260, 400);
  EXPECT_GE(delivered, 260);
  EXPECT_LE(delivered, 516);
}


TEST(PeerSessionTests, OffererReoffersOnHandshakeTimeoutAndConvergesWithoutPingPongOnUfragChange)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::vector<CandidatesMessage> offersA;
  std::vector<CandidatesMessage> answersB;
  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { offersA.push_back(msg); };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { answersB.push_back(msg); };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession answerer(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer.Start({}));

  // Gather initial offer from A, but drop it (do not deliver to B); B must stay silent.
  const auto gatherDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < gatherDeadline && offersA.empty()) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(offersA.size(), 1u);
  EXPECT_TRUE(answersB.empty());

  // Advance simulated clock past the 6s initial handshake timeout -> enters 5s re-offer pause,
  // then advance past the 5s pause -> offerer must re-offer.
  const auto afterTimeout = std::chrono::steady_clock::now() + std::chrono::seconds(7);
  offerer.Tick(afterTimeout);
  const auto afterCooldown = afterTimeout + std::chrono::seconds(6);
  offerer.Tick(afterCooldown);
  const auto reofferDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < reofferDeadline && offersA.size() < 2) {
    offerer.Tick(afterCooldown);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(offersA.size(), 2u);

  // Deliver offer 2 to B -> B now gathers and sends answer 1; deliver it to A.
  answerer.OnRemoteIceMsg(offersA[1]);
  const auto answerDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < answerDeadline && answersB.empty()) {
    answerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(answersB.size(), 1u);
  offerer.OnRemoteIceMsg(answersB[0]);

  CandidatesMessage restartedAnswer = answersB[0];
  restartedAnswer.ufrag = "restarted-ufrag-2";
  offerer.OnRemoteIceMsg(restartedAnswer);

  const auto thirdOfferDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < thirdOfferDeadline && offersA.size() < 3) {
    offerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(offersA.size(), 3u);

  // Answerer receives offer 3, restarts once, sends its new answer; offerer must NOT restart again.
  answerer.OnRemoteIceMsg(offersA[2]);
  const auto secondAnswerDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < secondAnswerDeadline && answersB.size() < 2) {
    answerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(answersB.size(), 2u);

  offerer.OnRemoteIceMsg(answersB[1]);
  const auto settleDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < settleDeadline) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer.Tick(now);
    if (offerer.IsConnected() && answerer.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(offerer.IsConnected());
  EXPECT_TRUE(answerer.IsConnected());
  EXPECT_EQ(offersA.size(), 3u);

  offerer.Close();
  answerer.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(PeerSessionTests, OffererConnectsImmediatelyWhenBrandNewAnswererSendsNewUfrag)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::vector<CandidatesMessage> offersA;
  std::vector<CandidatesMessage> answersB1;
  std::vector<CandidatesMessage> answersB2;
  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { offersA.push_back(msg); };
  PeerSessionCallbacks cbB1;
  cbB1.onLocalCandidates = [&](const CandidatesMessage& msg) { answersB1.push_back(msg); };
  PeerSessionCallbacks cbB2;
  cbB2.onLocalCandidates = [&](const CandidatesMessage& msg) { answersB2.push_back(msg); };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession answerer1(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB1);
  ASSERT_TRUE(offerer.Start({}));
  ASSERT_TRUE(answerer1.Start({}));

  const auto initDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  bool deliveredInitialOffer = false;
  while (std::chrono::steady_clock::now() < initDeadline && (offersA.empty() || answersB1.empty())) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    if (!offersA.empty() && !deliveredInitialOffer) {
      deliveredInitialOffer = true;
      answerer1.OnRemoteIceMsg(offersA[0]);
    }
    answerer1.Tick(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(offersA.size(), 1u);
  ASSERT_EQ(answersB1.size(), 1u);
  offerer.OnRemoteIceMsg(answersB1[0]);

  const auto conn1Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < conn1Deadline && !(offerer.IsConnected() && answerer1.IsConnected())) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer1.Tick(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(offerer.IsConnected());
  answerer1.Close();

  // Brand new answerer starts from scratch and receives the offer, producing a new ufrag.
  PeerSession answerer2(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB2);
  ASSERT_TRUE(answerer2.Start({}));
  answerer2.OnRemoteIceMsg(offersA[0]);
  const auto gather2Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < gather2Deadline && answersB2.empty()) {
    answerer2.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(answersB2.size(), 1u);

  offerer.OnRemoteIceMsg(answersB2[0]);
  const auto reofferDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < reofferDeadline && offersA.size() < 2) {
    offerer.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(offersA.size(), 2u);
  answerer2.OnRemoteIceMsg(offersA[1]);

  // Answerer2 restarts on offerer's new ufrag and sends answersB2[1]; deliver it to offerer.
  const auto answer2Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < answer2Deadline && answersB2.size() < 2) {
    answerer2.Tick(std::chrono::steady_clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(answersB2.size(), 2u);
  offerer.OnRemoteIceMsg(answersB2[1]);

  // Must connect well under the 6s handshake timeout.
  const auto conn2Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < conn2Deadline && !(offerer.IsConnected() && answerer2.IsConnected())) {
    const auto now = std::chrono::steady_clock::now();
    offerer.Tick(now);
    answerer2.Tick(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(offerer.IsConnected());
  EXPECT_TRUE(answerer2.IsConnected());

  offerer.Close();
  answerer2.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(PeerSessionTests, OffererRestartsAfterEarlyFailedCooldown)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t gamePort = 0;
  SocketHandle gameSock = BindUdpLoopback("127.0.0.1", gamePort);
  ASSERT_NE(gameSock, kInvalidSocket);

  std::vector<std::string> logs;
  PeerSessionCallbacks cb;
  cb.onLog = [&](const std::string& msg) { logs.push_back(msg); };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", gamePort, cb);
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(offerer.Start({}));

  // Failed arrives within the 2s restart throttle: must stay Failed until cooldown expires.
  offerer.SimulateIceStateForTesting(IceState::Failed);
  offerer.Tick(t0 + std::chrono::milliseconds(500));
  EXPECT_EQ(offerer.State(), IceState::Failed);
  const auto wakeup = offerer.NextWakeup();
  ASSERT_TRUE(wakeup.has_value());
  EXPECT_GT(*wakeup, t0 + std::chrono::milliseconds(500));

  // Once the 2s cooldown passes, Tick must restart even with no new Failed event.
  offerer.Tick(t0 + std::chrono::milliseconds(2500));
  EXPECT_EQ(offerer.State(), IceState::New);
  EXPECT_TRUE(std::any_of(logs.begin(), logs.end(), [](const std::string& line) {
    return line.find("restarting ICE (ice failed)") != std::string::npos;
  }));

  offerer.Close();
  CloseSocket(gameSock);
}

namespace native_ice::bridge
{
  struct PeerSessionTestAccess
  {
    static void SetBeforeAgentStart(PeerSession& s, std::function<bool()> hook)
    {
      s.mBeforeAgentStart = std::move(hook);
    }
    static bool HasAgent(const PeerSession& s)
    {
      return s.GetAgent() != nullptr;
    }
    static bool HasOfferCooldown(const PeerSession& s)
    {
      return s.mOfferCooldownUntil.has_value();
    }
    static void SetHasLocalOffer(PeerSession& s, bool hasOffer, std::chrono::steady_clock::time_point lastOffer)
    {
      s.mHasLocalOffer = hasOffer;
      s.mLastOfferSent = lastOffer;
    }
  };
} // namespace native_ice::bridge

TEST(PeerSessionTests, OffererDoesNotDoubleRestartWhenFailedDuringCooldown)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t gamePort = 0;
  SocketHandle gameSock = BindUdpLoopback("127.0.0.1", gamePort);
  ASSERT_NE(gameSock, kInvalidSocket);

  std::vector<std::string> logs;
  PeerSessionCallbacks cb;
  cb.onLog = [&](const std::string& msg) { logs.push_back(msg); };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", gamePort, cb);
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(offerer.Start({}));

  PeerSessionTestAccess::SetHasLocalOffer(offerer, true, t0);
  // Enter 5s handshake-timeout cooldown at t0 + 7s.
  offerer.Tick(t0 + std::chrono::seconds(7));
  ASSERT_TRUE(PeerSessionTestAccess::HasOfferCooldown(offerer));
  EXPECT_FALSE(PeerSessionTestAccess::HasAgent(offerer));

  // Failed event arrives during active cooldown: must NOT restart early and must keep single wakeup.
  offerer.SimulateIceStateForTesting(IceState::Failed);
  offerer.Tick(t0 + std::chrono::seconds(10));
  EXPECT_TRUE(PeerSessionTestAccess::HasOfferCooldown(offerer));
  EXPECT_FALSE(PeerSessionTestAccess::HasAgent(offerer));
  const auto wakeup = offerer.NextWakeup();
  ASSERT_TRUE(wakeup.has_value());
  EXPECT_EQ(*wakeup, t0 + std::chrono::seconds(12));

  // After cooldown expires, Tick restarts exactly once.
  offerer.Tick(t0 + std::chrono::seconds(12));
  EXPECT_FALSE(PeerSessionTestAccess::HasOfferCooldown(offerer));
  EXPECT_TRUE(PeerSessionTestAccess::HasAgent(offerer));
  const auto restarts = std::count_if(logs.begin(), logs.end(), [](const std::string& line) {
    return line.find("restarting ICE") != std::string::npos;
  });
  EXPECT_EQ(restarts, 1);

  offerer.Close();
  CloseSocket(gameSock);
}

TEST(PeerSessionTests, OffererRetriesAfterRestartAgentFailure)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t gamePort = 0;
  SocketHandle gameSock = BindUdpLoopback("127.0.0.1", gamePort);
  ASSERT_NE(gameSock, kInvalidSocket);

  std::vector<std::string> logs;
  PeerSessionCallbacks cb;
  cb.onLog = [&](const std::string& msg) { logs.push_back(msg); };

  PeerSession offerer(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", gamePort, cb);
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(offerer.Start({}));

  int startAttempts = 0;
  PeerSessionTestAccess::SetBeforeAgentStart(offerer, [&]() {
    ++startAttempts;
    return startAttempts > 1; // fail first restart, succeed on retry
  });

  offerer.SimulateIceStateForTesting(IceState::Failed);
  offerer.Tick(t0 + std::chrono::seconds(3));
  EXPECT_EQ(startAttempts, 1);
  EXPECT_FALSE(PeerSessionTestAccess::HasAgent(offerer));
  EXPECT_TRUE(PeerSessionTestAccess::HasOfferCooldown(offerer));
  EXPECT_TRUE(std::any_of(logs.begin(), logs.end(), [](const std::string& line) {
    return line.find("failed to restart ICE agent, retrying in 5s") != std::string::npos;
  }));

  // Remote ICE message during cooldown must be ignored (no agent created).
  CandidatesMessage remote;
  remote.srcId = 2;
  remote.destId = 1;
  remote.ufrag = "u";
  remote.password = "p";
  offerer.OnRemoteIceMsg(remote);
  EXPECT_FALSE(PeerSessionTestAccess::HasAgent(offerer));

  // Before cooldown expires: no retry yet.
  offerer.Tick(t0 + std::chrono::seconds(7));
  EXPECT_EQ(startAttempts, 1);
  EXPECT_FALSE(PeerSessionTestAccess::HasAgent(offerer));

  // At cooldown expiry (t0 + 3s + 5s = t0 + 8s): retries and succeeds.
  offerer.Tick(t0 + std::chrono::seconds(8));
  EXPECT_EQ(startAttempts, 2);
  EXPECT_TRUE(PeerSessionTestAccess::HasAgent(offerer));
  EXPECT_FALSE(PeerSessionTestAccess::HasOfferCooldown(offerer));

  offerer.Close();
  CloseSocket(gameSock);
}

TEST(PeerSessionTests, EchoPacketDecodeRoundTripAndInvalid)
{
  const std::uint64_t expected = 0x0102030405060708ULL;
  const auto pkt = EncodeEchoPacket(expected);
  const auto decoded = DecodeEchoPacket(pkt.data(), pkt.size());
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(*decoded, expected);

  EXPECT_FALSE(DecodeEchoPacket(nullptr, 9).has_value());
  EXPECT_FALSE(DecodeEchoPacket(pkt.data(), 8).has_value());
  const std::uint8_t wrongPrefix[] = {'d', 1, 2, 3, 4, 5, 6, 7, 8};
  EXPECT_FALSE(DecodeEchoPacket(wrongPrefix, sizeof(wrongPrefix)).has_value());
}

TEST(PeerSessionTests, ManualReconnectAllowedOnlyForOfferer)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle sockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle sockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(sockA, kInvalidSocket);
  ASSERT_NE(sockB, kInvalidSocket);

  std::vector<std::string> offerLogs;
  PeerSessionCallbacks cbA;
  cbA.onLog = [&](const std::string& line) { offerLogs.push_back(line); };
  PeerSession offerer(1, 2, "B", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  ASSERT_TRUE(offerer.Start({}));

  PeerSessionCallbacks cbB;
  PeerSession answerer(2, 1, "A", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(answerer.Start({}));

  EXPECT_FALSE(answerer.Reconnect());
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(offerer.Reconnect(t0));
  EXPECT_FALSE(offerer.Reconnect(t0 + std::chrono::seconds(1)));
  EXPECT_TRUE(offerer.Reconnect(t0 + std::chrono::seconds(2)));
  EXPECT_EQ(offerer.RestartCount(), 2u);
  ASSERT_NE(offerer.LastRestartReason(), nullptr);
  EXPECT_STREQ(offerer.LastRestartReason(), "manual reconnect");
  EXPECT_TRUE(std::any_of(offerLogs.begin(), offerLogs.end(), [](const std::string& line) {
    return line.find("manual reconnect") != std::string::npos;
  }));

  offerer.Close();
  answerer.Close();
  CloseSocket(sockA);
  CloseSocket(sockB);
}

TEST(PeerSessionTests, MetricsAndRttUpdatedOverLocalIceLink)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t portA = 0;
  std::uint16_t portB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", portA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", portB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::optional<CandidatesMessage> msgFromA;
  std::optional<CandidatesMessage> msgFromB;
  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromA = msg; };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { msgFromB = msg; };

  PeerSession sessionA(1, 2, "PlayerB", true, false, "127.0.0.1", "127.0.0.1", portA, cbA);
  PeerSession sessionB(2, 1, "PlayerA", false, false, "127.0.0.1", "127.0.0.1", portB, cbB);
  ASSERT_TRUE(sessionA.Start({}));
  ASSERT_TRUE(sessionB.Start({}));

  bool forwardedAtoB = false;
  bool forwardedBtoA = false;
  const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < connectDeadline) {
    const auto now = std::chrono::steady_clock::now();
    sessionA.Tick(now);
    sessionB.Tick(now);
    if (!forwardedAtoB && msgFromA.has_value()) {
      forwardedAtoB = true;
      sessionB.OnRemoteIceMsg(*msgFromA);
    }
    if (!forwardedBtoA && msgFromB.has_value()) {
      forwardedBtoA = true;
      sessionA.OnRemoteIceMsg(*msgFromB);
    }
    if (sessionA.IsConnected() && sessionB.IsConnected()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(sessionA.IsConnected());
  ASSERT_TRUE(sessionB.IsConnected());

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
  dst.sin_port = htons(sessionA.LocalUdpPort());
  const std::string payload = "telemetry-metrics-check";
  ASSERT_EQ(
    sendto(gameSockA, payload.data(), static_cast<int>(payload.size()), 0,
      reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)),
    static_cast<int>(payload.size())
  );

  // Wait > 1s on steady_clock so Tick sends an echo packet with current timestamp.
  const auto rttDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  bool gotPayload = false;
  bool echoTriggered = false;
  while (std::chrono::steady_clock::now() < rttDeadline && (!gotPayload || sessionA.RttMs() < 0)) {
    sessionA.PollUdpToIce();
    sessionB.PollUdpToIce();
    const auto now = std::chrono::steady_clock::now();
    sessionA.Tick(now);
    sessionB.Tick(now);
    if (!echoTriggered) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1050));
      sessionA.Tick(std::chrono::steady_clock::now());
      echoTriggered = true;
    }
    if (!gotPayload) {
      const auto res = TryRecvUdp(gameSockB);
      if (res.ok && res.data == payload) {
        gotPayload = true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  EXPECT_TRUE(gotPayload);
  EXPECT_GE(sessionA.TxPackets(), 1u);
  EXPECT_GE(sessionA.TxBytes(), static_cast<std::uint64_t>(payload.size()));
  EXPECT_GE(sessionB.RxPackets(), 1u);
  EXPECT_GE(sessionB.RxBytes(), static_cast<std::uint64_t>(payload.size()));
  EXPECT_GE(sessionA.RttMs(), 0);
  EXPECT_EQ(sessionB.RttMs(), -1);

  sessionA.Close();
  sessionB.Close();
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}
