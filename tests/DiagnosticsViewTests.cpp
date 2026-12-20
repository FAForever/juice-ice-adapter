#include <gtest/gtest.h>

#include "ui/DiagnosticsView.h"

using namespace native_ice::bridge;
using namespace native_ice::netlink;
using namespace native_ice::ui;

TEST(DiagnosticsViewTests, ClassifiesAndSortsPeersBySeverityThenId)
{
  PeerSnapshot okDirect;
  okDirect.remoteId = 10;
  okDirect.state = IceState::Connected;
  okDirect.connected = true;
  okDirect.rttMs = 30;
  okDirect.lastActivityAgeMs = 100;

  PeerSnapshot relayPeer;
  relayPeer.remoteId = 5;
  relayPeer.state = IceState::Connected;
  relayPeer.connected = true;
  relayPeer.usingRelay = true;
  relayPeer.rttMs = 50;
  relayPeer.lastActivityAgeMs = 200;

  PeerSnapshot highRttPeer;
  highRttPeer.remoteId = 3;
  highRttPeer.state = IceState::Completed;
  highRttPeer.connected = true;
  highRttPeer.rttMs = 220;
  highRttPeer.lastActivityAgeMs = 200;

  PeerSnapshot stalePeer;
  stalePeer.remoteId = 20;
  stalePeer.state = IceState::Connected;
  stalePeer.connected = true;
  stalePeer.lastActivityAgeMs = 4500;

  PeerSnapshot failedPeer;
  failedPeer.remoteId = 2;
  failedPeer.state = IceState::Failed;
  failedPeer.connected = false;

  EXPECT_EQ(ClassifyPeerSeverity(okDirect), PeerSeverity::Normal);
  EXPECT_EQ(ClassifyPeerSeverity(relayPeer), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyPeerSeverity(highRttPeer), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyPeerSeverity(stalePeer), PeerSeverity::Error);
  EXPECT_EQ(ClassifyPeerSeverity(failedPeer), PeerSeverity::Error);

  std::vector<PeerSnapshot> peers = {okDirect, relayPeer, stalePeer, failedPeer, highRttPeer};
  SortPeers(peers);
  ASSERT_EQ(peers.size(), 5u);
  EXPECT_EQ(peers[0].remoteId, 2);
  EXPECT_EQ(peers[1].remoteId, 20);
  EXPECT_EQ(peers[2].remoteId, 3);
  EXPECT_EQ(peers[3].remoteId, 5);
  EXPECT_EQ(peers[4].remoteId, 10);

  PeerSnapshot dropPeer = okDirect;
  dropPeer.outboundDropped = 2;
  EXPECT_EQ(ClassifyPeerSeverity(dropPeer), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyCellSeverity(dropPeer, PeerColumn::Drops), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyCellSeverity(dropPeer, PeerColumn::Path), PeerSeverity::Normal);

  dropPeer.restartCount = 1;
  EXPECT_EQ(ClassifyCellSeverity(dropPeer, PeerColumn::Restarts), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyCellSeverity(relayPeer, PeerColumn::Path), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyCellSeverity(highRttPeer, PeerColumn::Rtt), PeerSeverity::Warning);
  EXPECT_EQ(ClassifyCellSeverity(stalePeer, PeerColumn::Age), PeerSeverity::Error);
  EXPECT_EQ(ClassifyCellSeverity(failedPeer, PeerColumn::State), PeerSeverity::Error);
}

TEST(DiagnosticsViewTests, FormatsRttAgeRestartsAndDrops)
{
  PeerSnapshot answerer;
  answerer.offerer = false;
  answerer.rttMs = 42;
  EXPECT_EQ(FormatRtt(answerer), "n/a (ans)");

  PeerSnapshot offerer;
  offerer.offerer = true;
  offerer.rttMs = -1;
  EXPECT_EQ(FormatRtt(offerer), "\xE2\x80\x94");
  offerer.rttMs = 27;
  EXPECT_EQ(FormatRtt(offerer), "27 ms");

  EXPECT_EQ(FormatAge(-1), "\xE2\x80\x94");
  EXPECT_EQ(FormatAge(450), "450 ms");
  EXPECT_EQ(FormatAge(2350), "2.4 s");

  EXPECT_EQ(FormatRestarts(offerer), "0");
  offerer.restartCount = 2;
  offerer.lastRestartReason = "echo timeout";
  EXPECT_EQ(FormatRestarts(offerer), "2 (echo timeout)");

  EXPECT_EQ(FormatDrops(offerer), "0");
  offerer.outboundDropped = 3;
  offerer.dupDropped = 1;
  EXPECT_EQ(FormatDrops(offerer), "3 / 1");

  offerer.dupSent = 9;
  offerer.localCandAddr = "1.2.3.4:1000";
  offerer.localCandType = "srflx";
  const std::string tip = FormatPeerTooltip(offerer);
  EXPECT_NE(tip.find("Offerer"), std::string::npos);
  EXPECT_NE(tip.find("1.2.3.4:1000 (srflx)"), std::string::npos);
  EXPECT_NE(tip.find("Dup sent: 9"), std::string::npos);
  EXPECT_NE(tip.find("Drops (out/dup): 3 / 1"), std::string::npos);
  EXPECT_NE(tip.find("2 (echo timeout)"), std::string::npos);

  const std::string ansTip = FormatPeerTooltip(answerer);
  EXPECT_NE(ansTip.find("Answerer (waits for remote offer)"), std::string::npos);
}

TEST(DiagnosticsViewTests, FormatsWindowTitleHeaderTooltipAndDuplicateStatus)
{
  BridgeSnapshot snap;
  snap.localId = 1001;
  snap.localLogin = "Alice";
  snap.gameId = 987654;
  snap.forceRelay = true;
  snap.duplicateMs = 15;
  snap.sessionHoldRemainingSec = 25;
  snap.iceServersSize = 3;
  snap.rpcPort = 1234;
  snap.rpcConnected = true;
  snap.gpgnetPort = 5678;
  snap.gpgnetConnected = false;
  snap.lobbyPort = 6112;
  snap.gameState = "Launching";

  PeerSnapshot p1;
  p1.connected = true;
  p1.usingRelay = true;
  p1.state = IceState::Connected;
  PeerSnapshot p2;
  p2.connected = false;
  p2.state = IceState::Failed;
  snap.peers = {p1, p2};

  EXPECT_EQ(FormatWindowTitle(snap), "FAF ICE - Alice (1001) [game 987654]");
  EXPECT_EQ(FormatDuplicateStatus(snap), "15 ms (off: force relay)");

  const std::string header = FormatHeaderText(snap);
  EXPECT_NE(header.find("[FORCE RELAY]"), std::string::npos);
  EXPECT_NE(header.find("Session hold: 25 s"), std::string::npos);
  EXPECT_NE(header.find("Game: 987654"), std::string::npos);

  const std::string tooltip = FormatTrayTooltip(snap);
  EXPECT_LE(tooltip.size(), 127u);
  EXPECT_EQ(tooltip, "FAF ICE: Alice (1001) #987654 - 1/2 ok, 1 relay, 1 fail");

  // Connected but stale peer counts as failed, not ok.
  snap.peers[0].lastActivityAgeMs = 5000;
  EXPECT_EQ(FormatTrayTooltip(snap), "FAF ICE: Alice (1001) #987654 - 0/2 ok, 2 fail");
  snap.peers[0].lastActivityAgeMs = 100;

  // All peers still connecting should say connecting, not 0/N ok.
  BridgeSnapshot connectingSnap = snap;
  connectingSnap.peers[0].connected = false;
  connectingSnap.peers[0].state = IceState::Checking;
  connectingSnap.peers[1].connected = false;
  connectingSnap.peers[1].state = IceState::New;
  EXPECT_EQ(FormatTrayTooltip(connectingSnap), "FAF ICE: Alice (1001) #987654 - 0/2 connecting");

  // Header with updated timestamp + peer summary.
  const std::string hdr = FormatHeaderText(snap, "12:34:56");
  EXPECT_NE(hdr.find("Peers: 1/2 ok, 1 relay, 1 fail"), std::string::npos);
  EXPECT_NE(hdr.find("Updated: 12:34:56"), std::string::npos);

  // Active duplicate status without forceRelay.
  snap.forceRelay = false;
  snap.peers[0].duplicateActive = true;
  snap.peers[0].dupSent = 7;
  EXPECT_EQ(FormatDuplicateStatus(snap), "15 ms (active, 7 sent)");

  // UTF-8 tooltip truncation must not leave a trailing continuation/orphan lead byte.
  snap.localLogin = std::string(110, 'a') + "\xD0\xAF\xD0\xAF\xD0\xAF\xD0\xAF";
  const std::string utf8Tip = FormatTrayTooltip(snap);
  EXPECT_LE(utf8Tip.size(), 127u);
  ASSERT_FALSE(utf8Tip.empty());
  const unsigned char last = static_cast<unsigned char>(utf8Tip.back());
  EXPECT_FALSE(last >= 0xC0u); // no orphan lead byte
  if ((last & 0xC0u) == 0x80u) {
    ASSERT_GE(utf8Tip.size(), 2u);
    const unsigned char prev = static_cast<unsigned char>(utf8Tip[utf8Tip.size() - 2]);
    EXPECT_EQ(prev & 0xE0u, 0xC0u); // complete 2-byte UTF-8 char
  }
}
