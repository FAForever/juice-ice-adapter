#include <gtest/gtest.h>
#include "netlink/Signal.h"

using namespace native_ice::netlink;

TEST(SignalTests, ParsesLocalSdpAndRoundTripsJson)
{
  const std::string sdp =
    "a=ice-ufrag:u123\r\n"
    "a=ice-pwd:p456\r\n"
    "a=candidate:1 1 UDP 2130706431 192.168.1.10 50001 typ host\r\n"
    "a=candidate:2 1 UDP 1694498815 203.0.113.5 61000 typ srflx raddr 192.168.1.10 rport 50001\r\n";

  const auto parsed = ParseLocalSdp(100, 200, sdp);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->srcId, 100);
  EXPECT_EQ(parsed->destId, 200);
  EXPECT_EQ(parsed->ufrag, "u123");
  EXPECT_EQ(parsed->password, "p456");
  ASSERT_EQ(parsed->candidates.size(), 2u);
  EXPECT_EQ(parsed->candidates[0].type, "HOST_CANDIDATE");
  EXPECT_EQ(parsed->candidates[1].type, "SERVER_REFLEXIVE_CANDIDATE");
  ASSERT_TRUE(parsed->candidates[1].relAddr.has_value());
  EXPECT_EQ(*parsed->candidates[1].relAddr, "192.168.1.10");
  EXPECT_EQ(parsed->candidates[1].relPort, 50001);

  const auto json = SerializeCandidatesJson(*parsed);
  const auto reparsed = ParseCandidatesJson(json);
  ASSERT_TRUE(reparsed.has_value());
  EXPECT_EQ(reparsed->candidates.size(), 2u);
  const std::string rebuiltSdp = BuildRemoteSdp(*reparsed);
  EXPECT_NE(rebuiltSdp.find("a=ice-ufrag:u123"), std::string::npos);
  EXPECT_NE(rebuiltSdp.find("typ srflx raddr 192.168.1.10 rport 50001"), std::string::npos);
}

TEST(SignalTests, ForceRelayFiltersNonRelayedCandidates)
{
  const std::string sdp =
    "a=ice-ufrag:u1\r\n"
    "a=ice-pwd:p1\r\n"
    "a=candidate:1 1 UDP 2130706431 192.168.1.10 50001 typ host\r\n"
    "a=candidate:3 1 UDP 16777215 198.51.100.2 55000 typ relay raddr 203.0.113.5 rport 61000\r\n";

  const auto parsed = ParseLocalSdp(1, 2, sdp, true);
  ASSERT_TRUE(parsed.has_value());
  ASSERT_EQ(parsed->candidates.size(), 1u);
  EXPECT_EQ(parsed->candidates[0].type, "RELAYED_CANDIDATE");
}

TEST(SignalTests, HandlesZeroRelAddrGracefully)
{
  const std::string sdp =
    "a=ice-ufrag:u1\r\n"
    "a=ice-pwd:p1\r\n"
    "a=candidate:2 1 UDP 1694498815 203.0.113.5 61000 typ srflx raddr 0.0.0.0 rport 0\r\n";

  const auto parsed = ParseLocalSdp(1, 2, sdp);
  ASSERT_TRUE(parsed.has_value());
  ASSERT_EQ(parsed->candidates.size(), 1u);
  const std::string rebuilt = BuildRemoteSdp(*parsed);
  EXPECT_NE(rebuilt.find("typ srflx"), std::string::npos);
}

TEST(SignalTests, ParsesStunAndTurnServers)
{
  const auto j = nlohmann::json::parse(R"([
    {"urls": ["stun:stun.example.com:3478"]},
    {"urls": "turn:turn.example.com:3479?transport=udp", "username": "u", "credential": "p"}
  ])");
  const auto servers = ParseIceServersJson(j);
  ASSERT_EQ(servers.size(), 2u);
  EXPECT_EQ(servers[0].stunHost, "stun.example.com");
  EXPECT_EQ(servers[0].stunPort, 3478);
  EXPECT_EQ(servers[1].turnHost, "turn.example.com");
  EXPECT_EQ(servers[1].turnPort, 3479);
  EXPECT_EQ(servers[1].turnUsername, "u");
  EXPECT_EQ(servers[1].turnPassword, "p");
}

TEST(SignalTests, BuildRemoteSdpForceRelayFiltersNonRelayed)
{
  CandidatesMessage msg;
  msg.ufrag = "u1";
  msg.password = "p1";

  Candidate host;
  host.foundation = "1";
  host.protocol = "udp";
  host.priority = 2130706431;
  host.ip = "192.168.1.10";
  host.port = 50001;
  host.type = "HOST_CANDIDATE";

  Candidate relay;
  relay.foundation = "2";
  relay.protocol = "udp";
  relay.priority = 16777215;
  relay.ip = "198.51.100.2";
  relay.port = 55000;
  relay.type = "RELAYED_CANDIDATE";
  relay.relAddr = "203.0.113.5";
  relay.relPort = 61000;

  msg.candidates = {host, relay};

  const std::string sdp = BuildRemoteSdp(msg, true);
  EXPECT_EQ(sdp.find("typ host"), std::string::npos);
  EXPECT_NE(sdp.find("typ relay"), std::string::npos);
}

TEST(SignalTests, ParsesBracketedIpv6IceServerWithPort)
{
  const auto j = nlohmann::json::parse(R"([
    {"urls": ["stun:[::1]:3478", "turn:[2001:db8::1]:3479", "stun:[::2]"]}
  ])");
  const auto servers = ParseIceServersJson(j);
  ASSERT_EQ(servers.size(), 3u);
  EXPECT_EQ(servers[0].stunHost, "::1");
  EXPECT_EQ(servers[0].stunPort, 3478);
  EXPECT_EQ(servers[1].turnHost, "2001:db8::1");
  EXPECT_EQ(servers[1].turnPort, 3479);
  EXPECT_EQ(servers[2].stunHost, "::2");
  EXPECT_EQ(servers[2].stunPort, 3478);
}

TEST(SignalTests, DeduplicatesIceServersAndReportsCount)
{
  const auto j = nlohmann::json::parse(R"([
    {"urls": [
      "stun:stun.example.com:3478",
      "stun:STUN.EXAMPLE.COM",
      "turn:turn.example.com:3478",
      "turn:TURN.EXAMPLE.COM:3478?transport=udp",
      "turns://turn.example.com:5349",
      "turn:turn.example.com:3478?transport=tcp"
    ], "username": "u1", "credential": "p1"},
    {"urls": "turn:turn.example.com:3478", "username": "u2", "credential": "p2"}
  ])");

  std::size_t deduped = 0;
  const auto servers = ParseIceServersJson(j, &deduped);
  ASSERT_EQ(servers.size(), 3u);
  EXPECT_EQ(deduped, 2u);
  EXPECT_EQ(servers[0].stunHost, "stun.example.com");
  EXPECT_EQ(servers[0].stunPort, 3478);
  EXPECT_EQ(servers[1].turnHost, "turn.example.com");
  EXPECT_EQ(servers[1].turnUsername, "u1");
  EXPECT_EQ(servers[2].turnHost, "turn.example.com");
  EXPECT_EQ(servers[2].turnUsername, "u2");
}

TEST(SignalTests, RejectsMalformedCandidatesAndSdpInputs)
{
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json("{not-json")).has_value());
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json::parse(R"({"srcId":1,"destId":2})")).has_value());
  EXPECT_FALSE(ParseLocalSdp(1, 2, "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\n", false).has_value());

  const std::string badCandSdp =
    "a=ice-ufrag:u1\r\n"
    "a=ice-pwd:p1\r\n"
    "a=candidate:malformed\r\n"
    "a=candidate:1 1 UDP 123abc 192.168.1.10 50001 typ host\r\n"
    "a=candidate:2 1 UDP 100 192.168.1.10 5000x typ host\r\n"
    "a=candidate:3 1 UDP 100 192.168.1.10 50002 typ srflx raddr 192.168.1.10 rport 5001y\r\n";
  const auto parsed = ParseLocalSdp(1, 2, badCandSdp, false);
  ASSERT_TRUE(parsed.has_value());
  ASSERT_EQ(parsed->candidates.size(), 1u);
  EXPECT_EQ(parsed->candidates[0].port, 50002);
  EXPECT_EQ(parsed->candidates[0].relPort, 0);

  EXPECT_TRUE(ParseIceServersJson(nlohmann::json::object()).empty());
  EXPECT_TRUE(ParseIceServersJson(nlohmann::json::parse(R"([{"urls":["invalid://host"]}])")).empty());

  // Malformed field types must not throw nlohmann::json::exception.
  std::optional<CandidatesMessage> badMsg;
  EXPECT_NO_THROW(
    badMsg = ParseCandidatesJson(nlohmann::json::parse(
      R"({"srcId":"x","destId":2,"ufrag":"u","password":"p","candidates":[{"ip":"1.2.3.4","port":"6112","type":"HOST_CANDIDATE"}]})"
    ))
  );
  EXPECT_FALSE(badMsg.has_value());

  std::vector<IceServerConfig> badServers;
  EXPECT_NO_THROW(
    badServers = ParseIceServersJson(nlohmann::json::parse(
      R"([{"urls":"turn:turn.example.com:3478","username":123,"credential":["bad"]}])"
    ))
  );
  EXPECT_TRUE(badServers.empty());

  // Port tokens with trailing garbage must not be partially parsed by stoi.
  const auto trailingGarbage = ParseIceServersJson(nlohmann::json::parse(
    R"([{"urls":"stun:stun.example.com:1234abc"}])"
  ));
  ASSERT_EQ(trailingGarbage.size(), 1u);
  EXPECT_EQ(trailingGarbage[0].stunPort, 3478);
}

TEST(SignalTests, SelectIceEndpointsHandlesForceRelayAndTurnFallback)
{
  const IceServerConfig stun1{"stun1.example.com", 3478, "", 3478, "", ""};
  const IceServerConfig stun2{"stun2.example.com", 3479, "", 3478, "", ""};
  const IceServerConfig turn1{"", 3478, "turn1.example.com", 5349, "u", "p"};

  // Explicit STUN + TURN, forceRelay=false: uses first STUN + TURN
  {
    const auto sel = SelectIceEndpoints({stun1, stun2, turn1}, false);
    EXPECT_EQ(sel.stunHost, "stun1.example.com");
    EXPECT_EQ(sel.stunPort, 3478);
    ASSERT_EQ(sel.turnServers.size(), 1u);
    EXPECT_EQ(sel.turnServers[0].turnHost, "turn1.example.com");
  }

  // Explicit STUN + TURN, forceRelay=true: drops STUN, keeps TURN
  {
    const auto sel = SelectIceEndpoints({stun1, turn1}, true);
    EXPECT_TRUE(sel.stunHost.empty());
    ASSERT_EQ(sel.turnServers.size(), 1u);
  }

  // TURN-only, forceRelay=false: falls back to first TURN host/port for STUN
  {
    const auto sel = SelectIceEndpoints({turn1}, false);
    EXPECT_EQ(sel.stunHost, "turn1.example.com");
    EXPECT_EQ(sel.stunPort, 5349);
    ASSERT_EQ(sel.turnServers.size(), 1u);
  }

  // TURN-only, forceRelay=true: no STUN fallback
  {
    const auto sel = SelectIceEndpoints({turn1}, true);
    EXPECT_TRUE(sel.stunHost.empty());
    ASSERT_EQ(sel.turnServers.size(), 1u);
  }

  // STUN-only, forceRelay=true: keeps STUN when no TURN is present
  {
    const auto sel = SelectIceEndpoints({stun1}, true);
    EXPECT_EQ(sel.stunHost, "stun1.example.com");
    EXPECT_TRUE(sel.turnServers.empty());
  }
}

TEST(SignalTests, SanitizesAndValidatesRemoteCandidatesAndSdp)
{
  // Reject empty ufrag or password
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"","password":"p","candidates":[]})"
  )).has_value());
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"u","password":"","candidates":[]})"
  )).has_value());

  // Reject CRLF/control chars/whitespace in ufrag or password
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"u1\r\na=candidate:evil","password":"p","candidates":[]})"
  )).has_value());
  EXPECT_FALSE(ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"u1","password":"p 1","candidates":[]})"
  )).has_value());

  // Valid base64/ICE token characters (+ / = - _) must be preserved
  const auto validTokens = ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"ab+cd/ef=","password":"gh-ij_kl+mn/op=","candidates":[
      {"foundation":"1","protocol":"udp","priority":100,"ip":"192.0.2.1","port":50000,"type":"RELAYED_CANDIDATE","relAddr":"0.0.0.0","relPort":0}
    ]})"
  ));
  ASSERT_TRUE(validTokens.has_value());
  EXPECT_EQ(validTokens->ufrag, "ab+cd/ef=");
  EXPECT_EQ(validTokens->password, "gh-ij_kl+mn/op=");
  ASSERT_EQ(validTokens->candidates.size(), 1u);
  EXPECT_EQ(validTokens->candidates[0].relAddr, "0.0.0.0");
  EXPECT_EQ(validTokens->candidates[0].relPort, 0);

  // Invalid candidate ports (0, 70000) and CRLF/whitespace tokens must be dropped
  const auto filtered = ParseCandidatesJson(nlohmann::json::parse(
    R"({"srcId":1,"destId":2,"ufrag":"u1","password":"p1","candidates":[
      {"foundation":"1","protocol":"udp","priority":1,"ip":"1.2.3.4","port":0,"type":"HOST_CANDIDATE"},
      {"foundation":"2","protocol":"udp","priority":1,"ip":"1.2.3.4","port":70000,"type":"HOST_CANDIDATE"},
      {"foundation":"3\r\nbad","protocol":"udp","priority":1,"ip":"1.2.3.4","port":5000,"type":"HOST_CANDIDATE"},
      {"foundation":"4","protocol":"udp","priority":1,"ip":"1.2.3.4 5","port":5000,"type":"HOST_CANDIDATE"},
      {"foundation":"5","protocol":"udp","priority":1,"ip":"1.2.3.4","port":5001,"type":"HOST_CANDIDATE","relAddr":"1.2.3.4\nbad","relPort":5002},
      {"foundation":"6","protocol":"udp","priority":1,"ip":"1.2.3.4","port":5003,"type":"HOST_CANDIDATE"}
    ]})"
  ));
  ASSERT_TRUE(filtered.has_value());
  ASSERT_EQ(filtered->candidates.size(), 1u);
  EXPECT_EQ(filtered->candidates[0].foundation, "6");

  // Cap candidates at 256
  nlohmann::json many = nlohmann::json::array();
  for (int i = 0; i < 300; ++i) {
    many.push_back({
      {"foundation", std::to_string(i)},
      {"protocol", "udp"},
      {"priority", i},
      {"ip", "1.2.3.4"},
      {"port", 10000 + i},
      {"type", "HOST_CANDIDATE"}
    });
  }
  const auto capped = ParseCandidatesJson(nlohmann::json{
    {"srcId", 1}, {"destId", 2}, {"ufrag", "u"}, {"password", "p"}, {"candidates", many}
  });
  ASSERT_TRUE(capped.has_value());
  EXPECT_LE(capped->candidates.size(), 256u);

  // BuildRemoteSdp must reject dirty ufrag/password and skip bad candidates from direct callers
  CandidatesMessage dirtyCreds;
  dirtyCreds.ufrag = "u1\r\na=injected:1";
  dirtyCreds.password = "p1\np2";
  EXPECT_TRUE(BuildRemoteSdp(dirtyCreds, false).empty());

  CandidatesMessage dirtyCandMsg;
  dirtyCandMsg.ufrag = "u1";
  dirtyCandMsg.password = "p1";
  Candidate badCand;
  badCand.foundation = "1";
  badCand.protocol = "udp";
  badCand.ip = "1.2.3.4\r\na=evil";
  badCand.port = 5000;
  badCand.type = "HOST_CANDIDATE";
  Candidate goodCand;
  goodCand.foundation = "2";
  goodCand.protocol = "udp";
  goodCand.ip = "1.2.3.5";
  goodCand.port = 5001;
  goodCand.type = "HOST_CANDIDATE";
  dirtyCandMsg.candidates = {badCand, goodCand};
  const std::string sdp = BuildRemoteSdp(dirtyCandMsg, false);
  EXPECT_EQ(sdp.find("evil"), std::string::npos);
  EXPECT_NE(sdp.find("1.2.3.5 5001 typ host"), std::string::npos);
}

TEST(SignalTests, SkipsUnsupportedTlsAndTcpIceServerUrls)
{
  const auto j = nlohmann::json::parse(R"([
    {"urls": [
      "turns:turn-tls.example.com:5349",
      "stuns:stun-tls.example.com:5349",
      "turn:turn-tcp.example.com:3478?transport=tcp",
      "TURN:TURN-TCP-UPPER.EXAMPLE.COM:3478?TRANSPORT=TCP",
      "stun:stun-ok.example.com:3478",
      "turn:turn-ok.example.com:3478",
      "turn:turn-udp.example.com:3479?transport=udp"
    ], "username": "u", "credential": "p"}
  ])");
  const auto servers = ParseIceServersJson(j);
  ASSERT_EQ(servers.size(), 3u);
  EXPECT_EQ(servers[0].stunHost, "stun-ok.example.com");
  EXPECT_EQ(servers[0].stunPort, 3478);
  EXPECT_EQ(servers[1].turnHost, "turn-ok.example.com");
  EXPECT_EQ(servers[1].turnPort, 3478);
  EXPECT_EQ(servers[2].turnHost, "turn-udp.example.com");
  EXPECT_EQ(servers[2].turnPort, 3479);
}
