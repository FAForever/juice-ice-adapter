#include <gtest/gtest.h>
#include "bridge/Bridge.h"
#include "bridge/GpgNet.h"
#include "bridge/Socket.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace native_ice::bridge;

namespace
{
  SocketHandle ConnectTcpLoopback(std::uint16_t port)
  {
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalidSocket) {
      return kInvalidSocket;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
      CloseSocket(s);
      return kInvalidSocket;
    }
    SetNonBlocking(s);
    return s;
  }

  void SendAllTcp(SocketHandle s, const std::uint8_t* data, std::size_t size)
  {
    std::size_t sent = 0;
    while (sent < size) {
      const int n = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(size - sent), 0);
      if (n > 0) {
        sent += static_cast<std::size_t>(n);
      } else if (WouldBlock()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } else {
        break;
      }
    }
  }

  void SendRpcLine(SocketHandle s, const nlohmann::json& j)
  {
    const std::string line = j.dump() + "\n";
    SendAllTcp(s, reinterpret_cast<const std::uint8_t*>(line.data()), line.size());
  }

  void SendGpg(SocketHandle s, const GpgMessage& msg)
  {
    const auto bytes = EncodeGpgMessage(msg);
    SendAllTcp(s, bytes.data(), bytes.size());
  }

  void DrainRpcLines(SocketHandle s, std::string& buf, std::vector<nlohmann::json>& out)
  {
    char tmp[4096];
    while (true) {
      const int n = recv(s, tmp, sizeof(tmp), 0);
      if (n > 0) {
        buf.append(tmp, static_cast<std::size_t>(n));
      } else {
        break;
      }
    }
    std::size_t pos = 0;
    while ((pos = buf.find('\n')) != std::string::npos) {
      std::string line = buf.substr(0, pos);
      buf.erase(0, pos + 1);
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (!line.empty()) {
        out.push_back(nlohmann::json::parse(line));
      }
    }
  }

  void DrainGpgMessages(SocketHandle s, GpgDecoder& dec, std::vector<GpgMessage>& out)
  {
    std::uint8_t tmp[4096];
    while (true) {
      const int n = recv(s, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
      if (n > 0) {
        dec.Feed(tmp, static_cast<std::size_t>(n));
      } else {
        break;
      }
    }
    GpgMessage msg;
    while (dec.Pop(msg)) {
      out.push_back(std::move(msg));
    }
  }

  std::uint16_t ExtractPortFromAddr(const std::string& addr)
  {
    const auto colon = addr.rfind(':');
    if (colon == std::string::npos) {
      return 0;
    }
    return static_cast<std::uint16_t>(std::stoi(addr.substr(colon + 1)));
  }
} // namespace

TEST(BridgeIntegrationTests, FullEndToEndLobbyConnectAndUdpDelivery)
{
  ASSERT_TRUE(SocketsInit());

  std::uint16_t gamePortA = 0;
  std::uint16_t gamePortB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", gamePortA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", gamePortB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  Logger log("");

  BridgeOptions optA;
  optA.id = 1;
  optA.login = "PlayerA";
  optA.rpcPort = 0;
  optA.gpgnetPort = 0;
  optA.lobbyPort = gamePortA;

  BridgeOptions optB;
  optB.id = 2;
  optB.login = "PlayerB";
  optB.rpcPort = 0;
  optB.gpgnetPort = 0;
  optB.lobbyPort = gamePortB;

  Bridge bridgeA(optA, log);
  Bridge bridgeB(optB, log);
  ASSERT_TRUE(bridgeA.Listen());
  ASSERT_TRUE(bridgeB.Listen());
  ASSERT_NE(bridgeA.RpcPort(), 0);
  ASSERT_NE(bridgeA.GpgnetPort(), 0);
  ASSERT_NE(bridgeB.RpcPort(), 0);
  ASSERT_NE(bridgeB.GpgnetPort(), 0);

  SocketHandle rpcA = ConnectTcpLoopback(bridgeA.RpcPort());
  SocketHandle gpgA = ConnectTcpLoopback(bridgeA.GpgnetPort());
  SocketHandle rpcB = ConnectTcpLoopback(bridgeB.RpcPort());
  SocketHandle gpgB = ConnectTcpLoopback(bridgeB.GpgnetPort());
  ASSERT_NE(rpcA, kInvalidSocket);
  ASSERT_NE(gpgA, kInvalidSocket);
  ASSERT_NE(rpcB, kInvalidSocket);
  ASSERT_NE(gpgB, kInvalidSocket);

  auto pump = [&](int iters = 1) {
    for (int i = 0; i < iters; ++i) {
      bridgeA.PollOnce();
      bridgeB.PollOnce();
    }
  };
  pump(5);

  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "setLobbyInitMode"}, {"params", {"auto"}}});
  SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "setLobbyInitMode"}, {"params", {"normal"}}});
  pump(5);

  SendGpg(gpgA, GpgMessage{"GameState", {std::string{"Idle"}}});
  SendGpg(gpgB, GpgMessage{"GameState", {std::string{"Idle"}}});

  GpgDecoder gpgDecA, gpgDecB;
  std::vector<GpgMessage> gpgMsgsA, gpgMsgsB;
  const auto idleDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < idleDeadline) {
    pump(2);
    DrainGpgMessages(gpgA, gpgDecA, gpgMsgsA);
    DrainGpgMessages(gpgB, gpgDecB, gpgMsgsB);
    if (!gpgMsgsA.empty() && !gpgMsgsB.empty()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  ASSERT_FALSE(gpgMsgsA.empty());
  ASSERT_FALSE(gpgMsgsB.empty());
  EXPECT_EQ(gpgMsgsA[0].command, "CreateLobby");
  EXPECT_EQ(std::get<std::int32_t>(gpgMsgsA[0].args[0]), 1);
  EXPECT_EQ(gpgMsgsB[0].command, "CreateLobby");
  EXPECT_EQ(std::get<std::int32_t>(gpgMsgsB[0].args[0]), 0);

  SendGpg(gpgA, GpgMessage{"GameState", {std::string{"Lobby"}}});
  SendGpg(gpgB, GpgMessage{"GameState", {std::string{"Lobby"}}});
  pump(5);

  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"PlayerB", 2, true}}});
  SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"PlayerA", 1, false}}});

  std::string rpcBufA, rpcBufB;
  std::vector<nlohmann::json> rpcMsgsA, rpcMsgsB;
  bool connectedA = false;
  bool connectedB = false;
  bool sawIceStateA = false;
  bool sawIceStateB = false;
  std::uint16_t peerUdpPortA = 0;

  const auto connDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (std::chrono::steady_clock::now() < connDeadline) {
    pump(2);
    DrainRpcLines(rpcA, rpcBufA, rpcMsgsA);
    DrainRpcLines(rpcB, rpcBufB, rpcMsgsB);
    DrainGpgMessages(gpgA, gpgDecA, gpgMsgsA);
    DrainGpgMessages(gpgB, gpgDecB, gpgMsgsB);

    for (const auto& m : rpcMsgsA) {
      if (m.contains("method")) {
        const std::string method = m["method"].get<std::string>();
        if (method == "onIceMsg") {
          SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 10}, {"method", "iceMsg"}, {"params", {1, m["params"][2]}}});
        } else if (method == "onIceConnectionStateChanged") {
          sawIceStateA = true;
        } else if (method == "onConnected" && m["params"][2].get<bool>()) {
          connectedA = true;
        }
      }
    }
    rpcMsgsA.clear();

    for (const auto& m : rpcMsgsB) {
      if (m.contains("method")) {
        const std::string method = m["method"].get<std::string>();
        if (method == "onIceMsg") {
          SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 10}, {"method", "iceMsg"}, {"params", {2, m["params"][2]}}});
        } else if (method == "onIceConnectionStateChanged") {
          sawIceStateB = true;
        } else if (method == "onConnected" && m["params"][2].get<bool>()) {
          connectedB = true;
        }
      }
    }
    rpcMsgsB.clear();

    for (const auto& gm : gpgMsgsA) {
      if (gm.command == "ConnectToPeer" && !gm.args.empty()) {
        peerUdpPortA = ExtractPortFromAddr(std::get<std::string>(gm.args[0]));
      }
    }

    if (connectedA && connectedB && peerUdpPortA != 0) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  ASSERT_TRUE(sawIceStateA);
  ASSERT_TRUE(sawIceStateB);
  ASSERT_TRUE(connectedA);
  ASSERT_TRUE(connectedB);
  ASSERT_NE(peerUdpPortA, 0);

  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
  dst.sin_port = htons(peerUdpPortA);
  const std::string payload = "e2e-supcom-packet";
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
  const auto udpDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < udpDeadline) {
    pump(2);
    char buf[2048]{};
    sockaddr_in from{};
    socklen_t fromLen = sizeof(from);
    const int n = recvfrom(gameSockB, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (n > 0) {
      received.assign(buf, static_cast<std::size_t>(n));
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  EXPECT_EQ(received, payload);

  CloseSocket(rpcA);
  CloseSocket(gpgA);
  CloseSocket(rpcB);
  CloseSocket(gpgB);
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(BridgeIntegrationTests, HandlesFragmentedTcpStatusAndQuit)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opt;
  opt.id = 77;
  opt.login = "FragPlayer";
  opt.rpcPort = 0;
  opt.gpgnetPort = 0;

  Bridge bridge(opt, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  ASSERT_NE(rpc, kInvalidSocket);
  bridge.PollOnce();

  // Send status request in fragmented 3-byte chunks.
  const std::string statusReq = R"({"jsonrpc":"2.0","id":42,"method":"status","params":[]})" "\n";
  for (std::size_t i = 0; i < statusReq.size(); i += 3) {
    const std::size_t len = (std::min)(std::size_t{3}, statusReq.size() - i);
    SendAllTcp(rpc, reinterpret_cast<const std::uint8_t*>(statusReq.data() + i), len);
    bridge.PollOnce();
  }

  std::string rpcBuf;
  std::vector<nlohmann::json> responses;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline && responses.empty()) {
    bridge.PollOnce();
    DrainRpcLines(rpc, rpcBuf, responses);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  ASSERT_FALSE(responses.empty());
  EXPECT_EQ(responses[0]["id"], 42);
  ASSERT_TRUE(responses[0]["result"].is_string());
  const auto statusObj = nlohmann::json::parse(responses[0]["result"].get<std::string>());
  EXPECT_EQ(statusObj["version"], "juice-ice-adapter");
  EXPECT_TRUE(statusObj.contains("gpgnet"));

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 43}, {"method", "quit"}, {"params", nlohmann::json::array()}});
  bridge.PollOnce();

  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsValidatesPortRange)
{
  const char* argv[] = {
    "juice-ice-adapter",
    "--rpc-port", "99999",
    "--gpgnet-port", "abc",
    "--lobby-port", "20000"
  };
  const BridgeOptions opt = ParseBridgeArgs(7, const_cast<char**>(argv));
  EXPECT_EQ(opt.rpcPort, 0);
  EXPECT_EQ(opt.gpgnetPort, 0);
  EXPECT_EQ(opt.lobbyPort, 20000);
}

TEST(BridgeIntegrationTests, ProcessesFinalQuitBeforeClientClose)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opt;
  opt.id = 88;
  opt.login = "QuitPlayer";
  Bridge bridge(opt, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  ASSERT_NE(rpc, kInvalidSocket);
  bridge.PollOnce();

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "quit"}, {"params", nlohmann::json::array()}});
  CloseSocket(rpc);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline && !bridge.IsStopped()) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(bridge.IsStopped());
}

TEST(BridgeIntegrationTests, DisconnectFromPeerCleansUpAndGpgDisconnectClearsPendingLobby)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opt;
  opt.id = 10;
  opt.login = "Host";
  Bridge bridge(opt, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg1 = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg1, kInvalidSocket);
  bridge.PollOnce();

  // Queue HostGame and ConnectToPeer while GPGNet is not yet in Lobby
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "hostGame"}, {"params", {"scmp_009"}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"Peer1", 20, true}}});
  bridge.PollOnce();

  // Disconnect GPGNet before Lobby -> queued messages must be cleared
  CloseSocket(gpg1);
  for (int i = 0; i < 5; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  // Reconnect GPGNet and enter Lobby -> stale HostGame/ConnectToPeer must NOT arrive
  SocketHandle gpg2 = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(gpg2, kInvalidSocket);
  bridge.PollOnce();
  SendGpg(gpg2, GpgMessage{"GameState", {std::string{"Idle"}}});
  SendGpg(gpg2, GpgMessage{"GameState", {std::string{"Lobby"}}});

  GpgDecoder dec;
  std::vector<GpgMessage> msgs;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < deadline) {
    bridge.PollOnce();
    DrainGpgMessages(gpg2, dec, msgs);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(msgs.size(), 1u);
  EXPECT_EQ(msgs[0].command, "CreateLobby");

  // disconnectFromPeer removes peer from status
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "disconnectFromPeer"}, {"params", {20}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "status"}, {"params", nlohmann::json::array()}});

  std::string rpcBuf;
  std::vector<nlohmann::json> rpcResps;
  const auto rpcDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < rpcDeadline) {
    bridge.PollOnce();
    DrainRpcLines(rpc, rpcBuf, rpcResps);
    const bool hasStatus = std::any_of(rpcResps.begin(), rpcResps.end(), [](const nlohmann::json& j) {
      return j.contains("id") && j["id"] == 4;
    });
    if (hasStatus) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  auto statusIt = std::find_if(rpcResps.begin(), rpcResps.end(), [](const nlohmann::json& j) {
    return j.contains("id") && j["id"] == 4;
  });
  ASSERT_NE(statusIt, rpcResps.end());
  ASSERT_TRUE((*statusIt)["result"].is_string());
  EXPECT_TRUE(nlohmann::json::parse((*statusIt)["result"].get<std::string>())["relays"].empty());

  CloseSocket(gpg2);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, ListenFailsCleanlyWhenPortAlreadyBound)
{
  ASSERT_TRUE(SocketsInit());
  SocketHandle occupied = ListenTcpLoopback(0);
  ASSERT_NE(occupied, kInvalidSocket);

  sockaddr_in addr{};
  socklen_t len = sizeof(addr);
  ASSERT_EQ(getsockname(occupied, reinterpret_cast<sockaddr*>(&addr), &len), 0);
  const std::uint16_t busyPort = ntohs(addr.sin_port);

  Logger log("");
  BridgeOptions opt;
  opt.id = 1;
  opt.login = "BusyPort";
  opt.rpcPort = 0;
  opt.gpgnetPort = busyPort;

  Bridge bridge(opt, log);
  EXPECT_FALSE(bridge.Listen());
  EXPECT_EQ(bridge.RpcPort(), 0);
  EXPECT_EQ(bridge.GpgnetPort(), 0);

  CloseSocket(occupied);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsIgnoresUnknownFlags)
{
  const char* argv[] = {
    "juice-ice-adapter",
    "-XX:+UseZGC",
    "--access-token", "secret-token",
    "--icebreaker-base-url", "https://api.example.com/ice",
    "--rpc-port", "5001",
    "--gpgnet-port", "5002",
    "--force-relay"
  };
  const BridgeOptions opt = ParseBridgeArgs(11, const_cast<char**>(argv));
  EXPECT_EQ(opt.rpcPort, 5001);
  EXPECT_EQ(opt.gpgnetPort, 5002);
  EXPECT_TRUE(opt.forceRelay);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsSupportsJavaAndGoCliAliases)
{
  const char* argv[] = {
    "juice-ice-adapter",
    "--user-id", "4242",
    "--user-name", "AliasPlayer",
    "--rpc-port", "5001",
    "--gpgnet-port", "5002",
    "--force-turn-relay"
  };
  const BridgeOptions opt = ParseBridgeArgs(10, const_cast<char**>(argv));
  EXPECT_EQ(opt.id, 4242);
  EXPECT_EQ(opt.login, "AliasPlayer");
  EXPECT_EQ(opt.rpcPort, 5001);
  EXPECT_EQ(opt.gpgnetPort, 5002);
  EXPECT_TRUE(opt.forceRelay);
}

TEST(BridgeIntegrationTests, ConnectToPeerSkipsFailedPeerStart)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opt;
  opt.id = 1;
  opt.login = "BadBindHost";
  // Unowned TEST-NET-3 address forces libjuice bind failure in IceAgent::Start().
  opt.bindAddress = "203.0.113.99";

  Bridge bridge(opt, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  ASSERT_NE(rpc, kInvalidSocket);
  bridge.PollOnce();

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "connectToPeer"}, {"params", {"Peer", 2, true}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "status"}, {"params", nlohmann::json::array()}});

  std::string rpcBuf;
  std::vector<nlohmann::json> resps;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    bridge.PollOnce();
    DrainRpcLines(rpc, rpcBuf, resps);
    const bool hasStatus = std::any_of(resps.begin(), resps.end(), [](const nlohmann::json& j) {
      return j.contains("id") && j["id"] == 2;
    });
    if (hasStatus) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  auto statusIt = std::find_if(resps.begin(), resps.end(), [](const nlohmann::json& j) {
    return j.contains("id") && j["id"] == 2;
  });
  ASSERT_NE(statusIt, resps.end());
  ASSERT_TRUE((*statusIt)["result"].is_string());
  EXPECT_TRUE(nlohmann::json::parse((*statusIt)["result"].get<std::string>())["relays"].empty());

  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsParsesDuplicateMs)
{
  const char* argvDefault[] = {"juice-ice-adapter"};
  EXPECT_EQ(ParseBridgeArgs(1, const_cast<char**>(argvDefault)).duplicateMs, -1);

  const char* argvValid[] = {"juice-ice-adapter", "--duplicate-ms", "35"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvValid)).duplicateMs, 35);

  const char* argvClamped[] = {"juice-ice-adapter", "--duplicate-ms", "9999"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvClamped)).duplicateMs, 500);

  const char* argvNegative[] = {"juice-ice-adapter", "--duplicate-ms", "-5"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvNegative)).duplicateMs, -1);

  const char* argvOff[] = {"juice-ice-adapter", "--duplicate-ms", "off"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvOff)).duplicateMs, -1);

  const char* argvZero[] = {"juice-ice-adapter", "--duplicate-ms", "0"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvZero)).duplicateMs, 0);

  const char* argvMax[] = {"juice-ice-adapter", "--duplicate-ms", "500"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvMax)).duplicateMs, 500);

  const char* argvInvalid[] = {"juice-ice-adapter", "--duplicate-ms", "abc"};
  EXPECT_EQ(ParseBridgeArgs(3, const_cast<char**>(argvInvalid)).duplicateMs, -1);

  const char* argvTrailing[] = {"juice-ice-adapter", "--duplicate-ms"};
  EXPECT_EQ(ParseBridgeArgs(2, const_cast<char**>(argvTrailing)).duplicateMs, -1);
}

TEST(BridgeIntegrationTests, BridgeRunStartsAndStopsCleanly)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "RunTest";
  Bridge bridge(opts, log);

  std::thread t([&]() {
    EXPECT_EQ(bridge.Run(), 0);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  bridge.RequestStop();
  t.join();
  EXPECT_TRUE(bridge.IsStopped());
}

TEST(BridgeIntegrationTests, GpgReconnectResetsLobbyState)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "ReconnectTest";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg1 = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg1, kInvalidSocket);

  for (int i = 0; i < 20; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendGpg(gpg1, GpgMessage{"GameState", {std::string{"Lobby"}}});
  for (int i = 0; i < 20; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  // New GPGNet connection arrives before gpg1 closes; lobby state must reset.
  SocketHandle gpg2 = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(gpg2, kInvalidSocket);
  for (int i = 0; i < 20; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "hostGame"}, {"params", {"scmp_009"}}});
  GpgDecoder dec2;
  std::vector<GpgMessage> gpgMsgs;
  for (int i = 0; i < 20; ++i) {
    bridge.PollOnce();
    DrainGpgMessages(gpg2, dec2, gpgMsgs);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(gpgMsgs.empty());

  SendGpg(gpg2, GpgMessage{"GameState", {std::string{"Lobby"}}});
  for (int i = 0; i < 30; ++i) {
    bridge.PollOnce();
    DrainGpgMessages(gpg2, dec2, gpgMsgs);
    if (!gpgMsgs.empty()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(gpgMsgs.size(), 1u);
  EXPECT_EQ(gpgMsgs[0].command, "HostGame");

  CloseSocket(gpg1);
  CloseSocket(gpg2);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, DisconnectsRpcClientExceedingInputLimit)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "LimitTest";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  ASSERT_NE(rpc, kInvalidSocket);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  const std::string chunk(65536, 'x');
  for (int i = 0; i < 17; ++i) {
    SendAllTcp(rpc, reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size());
    bridge.PollOnce();
  }

  bool sawEof = false;
  char tmp[64];
  for (int i = 0; i < 20; ++i) {
    bridge.PollOnce();
    const int n = recv(rpc, tmp, sizeof(tmp), 0);
    if (n == 0 || (n < 0 && !WouldBlock())) {
      sawEof = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_TRUE(sawEof);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, RpcDisconnectStopsOutsideMatchButContinuesInMatch)
{
  ASSERT_TRUE(SocketsInit());

  // Outside match: closing RPC stops the bridge.
  {
    Logger log("");
    BridgeOptions opts;
    opts.id = 1;
    opts.login = "IdleRpcExit";
    Bridge bridge(opts, log);
    ASSERT_TRUE(bridge.Listen());

    SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
    ASSERT_NE(rpc, kInvalidSocket);
    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CloseSocket(rpc);
    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_TRUE(bridge.IsStopped());
  }

  // Active match (GPGNet in Launching): closing RPC keeps the bridge running.
  {
    Logger log("");
    BridgeOptions opts;
    opts.id = 2;
    opts.login = "InMatchRpcExit";
    Bridge bridge(opts, log);
    ASSERT_TRUE(bridge.Listen());

    SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
    SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
    ASSERT_NE(rpc, kInvalidSocket);
    ASSERT_NE(gpg, kInvalidSocket);
    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    SendGpg(gpg, GpgMessage{"GameState", {std::string{"Launching"}}});
    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    CloseSocket(rpc);
    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_FALSE(bridge.IsStopped());
    CloseSocket(gpg);
  }
}

TEST(BridgeIntegrationTests, PeerQueuedBeforeInitialGpgConnectSurvivesAcceptGpg)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "EarlyPeer";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  ASSERT_NE(rpc, kInvalidSocket);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "connectToPeer"}, {"params", {"Peer2", 2, true}}});
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  // First GPGNet connection must NOT drop peers created before the game connected.
  SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(gpg, kInvalidSocket);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "status"}, {"params", nlohmann::json::array()}});
  std::string rpcBuf;
  std::vector<nlohmann::json> resps;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    bridge.PollOnce();
    DrainRpcLines(rpc, rpcBuf, resps);
    if (std::any_of(resps.begin(), resps.end(), [](const nlohmann::json& j) { return j.contains("id") && j["id"] == 2; })) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  auto statusIt = std::find_if(resps.begin(), resps.end(), [](const nlohmann::json& j) {
    return j.contains("id") && j["id"] == 2;
  });
  ASSERT_NE(statusIt, resps.end());
  const auto statusObj = nlohmann::json::parse((*statusIt)["result"].get<std::string>());
  EXPECT_EQ(statusObj["relays"].size(), 1u);

  CloseSocket(gpg);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, TwoBridgesConnectReportCandidateTypesAndEmitOnConnectedFalseOnGpgExit)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");

  BridgeOptions optA;
  optA.id = 101;
  optA.login = "Alpha";
  Bridge bridgeA(optA, log);
  ASSERT_TRUE(bridgeA.Listen());

  BridgeOptions optB;
  optB.id = 102;
  optB.login = "Bravo";
  Bridge bridgeB(optB, log);
  ASSERT_TRUE(bridgeB.Listen());

  SocketHandle rpcA = ConnectTcpLoopback(bridgeA.RpcPort());
  SocketHandle rpcB = ConnectTcpLoopback(bridgeB.RpcPort());
  SocketHandle gpgA = ConnectTcpLoopback(bridgeA.GpgnetPort());
  SocketHandle gpgB = ConnectTcpLoopback(bridgeB.GpgnetPort());
  ASSERT_NE(rpcA, kInvalidSocket);
  ASSERT_NE(rpcB, kInvalidSocket);
  ASSERT_NE(gpgA, kInvalidSocket);
  ASSERT_NE(gpgB, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridgeA.PollOnce();
    bridgeB.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "connectToPeer"}, {"params", {"Bravo", 102, true}}});
  SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "joinGame"}, {"params", {"Alpha", 101}}});

  std::string bufA;
  std::string bufB;
  std::vector<nlohmann::json> msgsA;
  std::vector<nlohmann::json> msgsB;
  bool connA = false;
  bool connB = false;

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !(connA && connB)) {
    bridgeA.PollOnce();
    bridgeB.PollOnce();
    DrainRpcLines(rpcA, bufA, msgsA);
    DrainRpcLines(rpcB, bufB, msgsB);

    for (const auto& m : msgsA) {
      if (m.value("method", "") == "onIceMsg") {
        SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "iceMsg"}, {"params", {101, m["params"][2]}}});
      } else if (m.value("method", "") == "onConnected" && m["params"][2] == true) {
        connA = true;
      }
    }
    msgsA.clear();

    for (const auto& m : msgsB) {
      if (m.value("method", "") == "onIceMsg") {
        SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "iceMsg"}, {"params", {102, m["params"][2]}}});
      } else if (m.value("method", "") == "onConnected" && m["params"][2] == true) {
        connB = true;
      }
    }
    msgsB.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(connA);
  ASSERT_TRUE(connB);

  // Verify status reports candidate types for the connected pair.
  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "status"}, {"params", nlohmann::json::array()}});
  nlohmann::json statusObj;
  const auto statusDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < statusDeadline) {
    bridgeA.PollOnce();
    DrainRpcLines(rpcA, bufA, msgsA);
    auto it = std::find_if(msgsA.begin(), msgsA.end(), [](const nlohmann::json& j) {
      return j.contains("id") && j["id"] == 3;
    });
    if (it != msgsA.end()) {
      statusObj = nlohmann::json::parse((*it)["result"].get<std::string>());
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_EQ(statusObj["relays"].size(), 1u);
  EXPECT_EQ(statusObj["relays"][0]["ice"]["loc_cand_type"], "host");
  const auto remCandType = statusObj["relays"][0]["ice"]["rem_cand_type"].get<std::string>();
  // libjuice >= 1.7.6 preserves early prflx if STUN arrives before the peer's iceMsg is pumped.
  EXPECT_TRUE(remCandType == "host" || remCandType == "prflx") << "rem_cand_type=" << remCandType;

  // Closing gpgA must close peers and emit onConnected(101, 102, false).
  msgsA.clear();
  CloseSocket(gpgA);
  bool sawDown = false;
  const auto downDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < downDeadline && !sawDown) {
    bridgeA.PollOnce();
    DrainRpcLines(rpcA, bufA, msgsA);
    for (const auto& m : msgsA) {
      if (m.value("method", "") == "onConnected" && m["params"][1] == 102 && m["params"][2] == false) {
        sawDown = true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(sawDown);

  CloseSocket(gpgB);
  CloseSocket(rpcA);
  CloseSocket(rpcB);
}

TEST(BridgeIntegrationTests, KeepSessionOnGameExitHoldsAndResumesOnReconnect)
{
  ASSERT_TRUE(SocketsInit());
  Logger logA("");
  Logger logB("");

  BridgeOptions optsA;
  optsA.id = 201;
  optsA.login = "Alpha";
  Bridge bridgeA(optsA, logA);
  ASSERT_TRUE(bridgeA.Listen());

  BridgeOptions optsB;
  optsB.id = 202;
  optsB.login = "Bravo";
  Bridge bridgeB(optsB, logB);
  ASSERT_TRUE(bridgeB.Listen());

  SocketHandle rpcA = ConnectTcpLoopback(bridgeA.RpcPort());
  SocketHandle gpgA = ConnectTcpLoopback(bridgeA.GpgnetPort());
  SocketHandle rpcB = ConnectTcpLoopback(bridgeB.RpcPort());
  SocketHandle gpgB = ConnectTcpLoopback(bridgeB.GpgnetPort());
  ASSERT_NE(rpcA, kInvalidSocket);
  ASSERT_NE(gpgA, kInvalidSocket);
  ASSERT_NE(rpcB, kInvalidSocket);
  ASSERT_NE(gpgB, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridgeA.PollOnce();
    bridgeB.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendGpg(gpgA, GpgMessage{"GameState", {std::string{"Launching"}}});
  SendGpg(gpgB, GpgMessage{"GameState", {std::string{"Launching"}}});
  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "setKeepSessionOnGameExit"}, {"params", {5}}});
  SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"Bravo", 202, true}}});
  SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "joinGame"}, {"params", {"Alpha", 201}}});

  std::string bufA, bufB;
  std::vector<nlohmann::json> msgsA, msgsB;
  bool connA = false, connB = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !(connA && connB)) {
    bridgeA.PollOnce();
    bridgeB.PollOnce();
    DrainRpcLines(rpcA, bufA, msgsA);
    DrainRpcLines(rpcB, bufB, msgsB);
    for (const auto& m : msgsA) {
      if (m.value("method", "") == "onIceMsg") {
        SendRpcLine(rpcB, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "iceMsg"}, {"params", {201, m["params"][2]}}});
      } else if (m.value("method", "") == "onConnected" && m["params"][2] == true) {
        connA = true;
      }
    }
    msgsA.clear();
    for (const auto& m : msgsB) {
      if (m.value("method", "") == "onIceMsg") {
        SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "iceMsg"}, {"params", {202, m["params"][2]}}});
      } else if (m.value("method", "") == "onConnected" && m["params"][2] == true) {
        connB = true;
      }
    }
    msgsB.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(connA);
  ASSERT_TRUE(connB);

  auto queryPeerPorts = [&](int rpcId) {
    SendRpcLine(rpcA, {{"jsonrpc", "2.0"}, {"id", rpcId}, {"method", "peerPorts"}, {"params", nlohmann::json::array()}});
    const auto d = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < d) {
      bridgeA.PollOnce();
      DrainRpcLines(rpcA, bufA, msgsA);
      for (const auto& m : msgsA) {
        if (m.contains("id") && m["id"] == rpcId) {
          return m["result"];
        }
      }
      msgsA.clear();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return nlohmann::json{};
  };

  const nlohmann::json portsBefore = queryPeerPorts(10);
  ASSERT_TRUE(portsBefore.is_object());
  const std::uint16_t lobbyPort = portsBefore["lobbyPort"].get<std::uint16_t>();
  const std::uint16_t peerPort = portsBefore["peers"]["202"].get<std::uint16_t>();
  EXPECT_GT(lobbyPort, 0);
  EXPECT_GT(peerPort, 0);

  // Close gpgA while Launching: session must be held, no onConnected(false).
  msgsA.clear();
  CloseSocket(gpgA);
  bool sawGpgDisconnected = false;
  bool sawPeerDown = false;
  const auto holdCheckDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < holdCheckDeadline) {
    bridgeA.PollOnce();
    DrainRpcLines(rpcA, bufA, msgsA);
    for (const auto& m : msgsA) {
      if (m.value("method", "") == "onConnectionStateChanged" && m["params"][0] == "Disconnected") {
        sawGpgDisconnected = true;
      } else if (m.value("method", "") == "onConnected" && m["params"][2] == false) {
        sawPeerDown = true;
      }
    }
    msgsA.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(sawGpgDisconnected);
  EXPECT_FALSE(sawPeerDown);

  const nlohmann::json portsDuringHold = queryPeerPorts(11);
  EXPECT_EQ(portsDuringHold["lobbyPort"], lobbyPort);
  EXPECT_EQ(portsDuringHold["peers"]["202"], peerPort);

  // Reconnect a new game before hold expires: CreateLobby reuses the same lobbyPort.
  SocketHandle gpgA2 = ConnectTcpLoopback(bridgeA.GpgnetPort());
  ASSERT_NE(gpgA2, kInvalidSocket);
  for (int i = 0; i < 10; ++i) {
    bridgeA.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  SendGpg(gpgA2, GpgMessage{"GameState", {std::string{"Idle"}}});

  GpgDecoder decA2;
  std::vector<GpgMessage> gpgMsgsA2;
  bool sawCreateLobby = false;
  const auto gpgDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < gpgDeadline && !sawCreateLobby) {
    bridgeA.PollOnce();
    DrainGpgMessages(gpgA2, decA2, gpgMsgsA2);
    for (const auto& gm : gpgMsgsA2) {
      if (gm.command == "CreateLobby") {
        sawCreateLobby = true;
        ASSERT_GE(gm.args.size(), 2u);
        EXPECT_EQ(std::get<std::int32_t>(gm.args[1]), static_cast<std::int32_t>(lobbyPort));
      }
    }
    gpgMsgsA2.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_TRUE(sawCreateLobby);

  const nlohmann::json portsAfter = queryPeerPorts(12);
  EXPECT_EQ(portsAfter["peers"]["202"], peerPort);

  CloseSocket(gpgA2);
  CloseSocket(gpgB);
  CloseSocket(rpcA);
  CloseSocket(rpcB);
}

TEST(BridgeIntegrationTests, KeepSessionOnGameExitExpiresAndStopsWithoutRpc)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 301;
  opts.login = "HoldExpire";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendGpg(gpg, GpgMessage{"GameState", {std::string{"Launching"}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "setKeepSessionOnGameExit"}, {"params", {1}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"Peer", 302, true}}});
  for (int i = 0; i < 15; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  // Close game (enters hold) and then close RPC (must stay alive during hold).
  CloseSocket(gpg);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  CloseSocket(rpc);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_FALSE(bridge.IsStopped());

  // Wait past the 1s hold timeout -> peers closed and bridge stops since RPC is gone.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < deadline && !bridge.IsStopped()) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(bridge.IsStopped());
}

TEST(BridgeIntegrationTests, KeepSessionOnGameExitIgnoredInLobbyAndCanceledByZero)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 401;
  opts.login = "HoldCancel";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "setKeepSessionOnGameExit"}, {"params", {5}}});
  SendGpg(gpg, GpgMessage{"GameState", {std::string{"Lobby"}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "connectToPeer"}, {"params", {"Peer", 402, true}}});
  for (int i = 0; i < 15; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  // Exit in Lobby must NOT hold peers.
  CloseSocket(gpg);
  for (int i = 0; i < 15; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  std::string buf;
  std::vector<nlohmann::json> msgs;
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "peerPorts"}, {"params", nlohmann::json::array()}});
  nlohmann::json lobbyExitPorts;
  const auto d1 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < d1) {
    bridge.PollOnce();
    DrainRpcLines(rpc, buf, msgs);
    for (const auto& m : msgs) {
      if (m.contains("id") && m["id"] == 3) {
        lobbyExitPorts = m["result"];
        break;
      }
    }
    if (!lobbyExitPorts.is_null()) break;
    msgs.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(lobbyExitPorts["peers"].is_object());
  EXPECT_TRUE(lobbyExitPorts["peers"].empty());

  // Reconnect GPGNet, enter Launching, hold, then cancel via setKeepSessionOnGameExit(0).
  SocketHandle gpg2 = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(gpg2, kInvalidSocket);
  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  SendGpg(gpg2, GpgMessage{"GameState", {std::string{"Launching"}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "connectToPeer"}, {"params", {"Peer", 403, true}}});
  for (int i = 0; i < 15; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CloseSocket(gpg2);
  for (int i = 0; i < 15; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 5}, {"method", "setKeepSessionOnGameExit"}, {"params", {0}}});
  SendRpcLine(rpc, {{"jsonrpc", "2.0"}, {"id", 6}, {"method", "peerPorts"}, {"params", nlohmann::json::array()}});
  nlohmann::json canceledPorts;
  const auto d2 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < d2) {
    bridge.PollOnce();
    DrainRpcLines(rpc, buf, msgs);
    for (const auto& m : msgs) {
      if (m.contains("id") && m["id"] == 6) {
        canceledPorts = m["result"];
        break;
      }
    }
    if (!canceledPorts.is_null()) break;
    msgs.clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(canceledPorts["peers"].is_object());
  EXPECT_TRUE(canceledPorts["peers"].empty());

  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsRejectsTrailingGarbage)
{
  char arg0[] = "juice-ice-adapter";
  char fId[] = "--id";
  char vId[] = "42abc";
  char fRpc[] = "--rpc-port";
  char vRpc[] = "7236x";
  char fDup[] = "--duplicate-ms";
  char vDup[] = "10ms";
  char* argv[] = {arg0, fId, vId, fRpc, vRpc, fDup, vDup};
  const BridgeOptions opts = ParseBridgeArgs(static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv);
  EXPECT_EQ(opts.id, 0);
  EXPECT_EQ(opts.rpcPort, 0);
  EXPECT_EQ(opts.duplicateMs, -1);
}

TEST(BridgeIntegrationTests, ReadRpcHandlesManyPipelinedLinesAndMalformedDisconnect)
{
  ASSERT_TRUE(SocketsInit());
  const auto logPath = std::filesystem::temp_directory_path() /
    ("jia_rpc_pipeline_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log");
  int statusReplies = 0;
  bool sawParseError = false;
  bool stopped = false;
  {
    Logger log(logPath.string());
    BridgeOptions opts;
    opts.id = 1;
    opts.login = "Pipelined";
    Bridge bridge(opts, log);
    ASSERT_TRUE(bridge.Listen());

    SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
    ASSERT_NE(rpc, kInvalidSocket);

    std::string batch;
    for (int i = 1; i <= 50; ++i) {
      batch += R"({"jsonrpc":"2.0","id":)" + std::to_string(i) + R"(,"method":"status","params":[]})" "\n";
    }
    batch += "{malformed\n";
    const int sent = send(rpc, batch.data(), static_cast<int>(batch.size()), 0);
    ASSERT_EQ(sent, static_cast<int>(batch.size()));

    std::string buf;
    std::vector<nlohmann::json> msgs;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline &&
           !(bridge.IsStopped() && statusReplies == 50 && sawParseError))
    {
      if (!bridge.IsStopped()) {
        bridge.PollOnce();
      }
      DrainRpcLines(rpc, buf, msgs);
      for (const auto& m : msgs) {
        if (m.contains("id") && m["id"].is_number_integer() && m.contains("result")) {
          ++statusReplies;
        } else if (m.contains("error") && m["error"].value("code", 0) == -32700) {
          sawParseError = true;
        }
      }
      msgs.clear();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    stopped = bridge.IsStopped();
    CloseSocket(rpc);
  }
  EXPECT_EQ(statusReplies, 50);
  EXPECT_TRUE(sawParseError);
  EXPECT_TRUE(stopped);

  std::ifstream in(logPath);
  std::string line;
  int disconnectLines = 0;
  while (std::getline(in, line)) {
    if (line.find("disconnected") != std::string::npos) {
      ++disconnectLines;
    }
  }
  in.close();
  std::filesystem::remove(logPath);
  EXPECT_EQ(disconnectLines, 1);
}

TEST(BridgeIntegrationTests, SendToGpgNetStringifiesOutOfRangeIntegers)
{
  ASSERT_TRUE(SocketsInit());
  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "GpgIntRange";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  SendRpcLine(rpc, {
    {"jsonrpc", "2.0"},
    {"id", 1},
    {"method", "sendToGpgNet"},
    {"params", {"TestCmd", {42, 3000000000ULL, -3000000000LL}}}
  });

  GpgDecoder dec;
  std::vector<GpgMessage> msgs;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline && msgs.empty()) {
    bridge.PollOnce();
    DrainGpgMessages(gpg, dec, msgs);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  ASSERT_EQ(msgs.size(), 1u);
  EXPECT_EQ(msgs[0].command, "TestCmd");
  ASSERT_EQ(msgs[0].args.size(), 3u);
  ASSERT_TRUE(std::holds_alternative<std::int32_t>(msgs[0].args[0]));
  EXPECT_EQ(std::get<std::int32_t>(msgs[0].args[0]), 42);
  ASSERT_TRUE(std::holds_alternative<std::string>(msgs[0].args[1]));
  EXPECT_EQ(std::get<std::string>(msgs[0].args[1]), "3000000000");
  ASSERT_TRUE(std::holds_alternative<std::string>(msgs[0].args[2]));
  EXPECT_EQ(std::get<std::string>(msgs[0].args[2]), "-3000000000");

  CloseSocket(gpg);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, ParseBridgeArgsUiFlags)
{
  {
    const char* argv[] = {"juice-ice-adapter"};
    const auto opt = ParseBridgeArgs(1, const_cast<char**>(argv));
    EXPECT_TRUE(opt.enableTray);
    EXPECT_FALSE(opt.showUiOnStart);
    EXPECT_EQ(opt.delayUiMs, 0);
  }
  {
    const char* argv[] = {"juice-ice-adapter", "--info-window", "--no-tray", "--delay-ui", "250", "--game-id", "555777"};
    const auto opt = ParseBridgeArgs(7, const_cast<char**>(argv));
    EXPECT_FALSE(opt.enableTray);
    EXPECT_TRUE(opt.showUiOnStart);
    EXPECT_EQ(opt.delayUiMs, 250);
    EXPECT_EQ(opt.gameId, 555777);
  }
  {
    const char* argv[] = {"juice-ice-adapter", "--debug-window", "--delay-ui", "999999"};
    const auto opt = ParseBridgeArgs(4, const_cast<char**>(argv));
    EXPECT_TRUE(opt.enableTray);
    EXPECT_TRUE(opt.showUiOnStart);
    EXPECT_EQ(opt.delayUiMs, 60000);
  }
  {
    const char* argv[] = {"juice-ice-adapter", "--delay-ui", "-5"};
    const auto opt = ParseBridgeArgs(3, const_cast<char**>(argv));
    EXPECT_EQ(opt.delayUiMs, 0);
  }
  {
    const char* argv[] = {"juice-ice-adapter", "--delay-ui", "abc"};
    const auto opt = ParseBridgeArgs(3, const_cast<char**>(argv));
    EXPECT_EQ(opt.delayUiMs, 0);
  }
}

TEST(BridgeIntegrationTests, BridgeSnapshotAndReconnectQueue)
{
  ASSERT_TRUE(SocketsInit());

  const auto logPath = (
    std::filesystem::temp_directory_path() /
    ("juice_snapshot_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log")
  ).string();
  std::filesystem::remove(logPath);
  {
    Logger log(logPath);

    BridgeOptions opts;
    opts.id = 1001;
    opts.login = "LocalHero";
    opts.rpcPort = 0;
    opts.gpgnetPort = 0;
    opts.forceRelay = true;
    opts.duplicateMs = 15;
    opts.logPath = logPath;

    Bridge bridge(opts, log);
    ASSERT_TRUE(bridge.Listen());

    const auto initialSnap = bridge.Snapshot();
    EXPECT_EQ(initialSnap.localId, 1001);
    EXPECT_EQ(initialSnap.localLogin, "LocalHero");
    EXPECT_EQ(initialSnap.rpcPort, bridge.RpcPort());
    EXPECT_EQ(initialSnap.gpgnetPort, bridge.GpgnetPort());
    EXPECT_TRUE(initialSnap.forceRelay);
    EXPECT_EQ(initialSnap.duplicateMs, 15);
    EXPECT_FALSE(initialSnap.rpcConnected);
    EXPECT_FALSE(initialSnap.gpgnetConnected);
    EXPECT_EQ(initialSnap.logPath, logPath);

    SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
    SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
    ASSERT_NE(rpc, kInvalidSocket);
    ASSERT_NE(gpg, kInvalidSocket);

    for (int i = 0; i < 10; ++i) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    SendGpg(gpg, {"GameState", {"Lobby"}});
    SendRpcLine(rpc, {
      {"jsonrpc", "2.0"},
      {"id", 1},
      {"method", "connectToPeer"},
      {"params", {"OfferPeer", 2002, true}}
    });
    SendRpcLine(rpc, {
      {"jsonrpc", "2.0"},
      {"id", 2},
      {"method", "connectToPeer"},
      {"params", {"AnswerPeer", 2003, false}}
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline && bridge.Snapshot().peers.size() < 2) {
      bridge.PollOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const auto snap = bridge.Snapshot();
    EXPECT_TRUE(snap.rpcConnected);
    EXPECT_TRUE(snap.gpgnetConnected);
    EXPECT_EQ(snap.gameState, "Lobby");
    ASSERT_EQ(snap.peers.size(), 2u);
    EXPECT_EQ(snap.peers[0].remoteId, 2002);
    EXPECT_EQ(snap.peers[0].remoteLogin, "OfferPeer");
    EXPECT_TRUE(snap.peers[0].offerer);
    EXPECT_EQ(snap.peers[0].rttMs, -1);
    EXPECT_EQ(snap.peers[1].remoteId, 2003);
    EXPECT_EQ(snap.peers[1].remoteLogin, "AnswerPeer");
    EXPECT_FALSE(snap.peers[1].offerer);

    bridge.RequestReconnect(9999);
    bridge.RequestReconnect(2003);
    bridge.RequestReconnect(2002);
    bridge.PollOnce();

    CloseSocket(gpg);
    CloseSocket(rpc);
  }

  std::string contents;
  {
    std::ifstream ifs(logPath);
    contents.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  }
  EXPECT_NE(contents.find("Manual reconnect ignored: peer 9999 not found"), std::string::npos);
  EXPECT_NE(contents.find("Manual reconnect ignored: peer 2003 is not offerer"), std::string::npos);
  EXPECT_NE(contents.find("Peer 2002 restarting ICE (manual reconnect)"), std::string::npos);
  std::filesystem::remove(logPath);
}

TEST(BridgeIntegrationTests, GpgClientExceedingInputBufferLimitIsDisconnected)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "GpgOverflow";
  Bridge bridge(opts, log);
  ASSERT_TRUE(bridge.Listen());

  SocketHandle rpc = ConnectTcpLoopback(bridge.RpcPort());
  SocketHandle gpg = ConnectTcpLoopback(bridge.GpgnetPort());
  ASSERT_NE(rpc, kInvalidSocket);
  ASSERT_NE(gpg, kInvalidSocket);

  for (int i = 0; i < 10; ++i) {
    bridge.PollOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  // Send a syntactically valid incomplete GPGNet frame whose buffered bytes exceed 8 MiB:
  // cmdLen=4, argCount=3, two 3 MiB strings + 2.5 MiB of a third 3 MiB string.
  auto appendU32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
  };
  std::vector<std::uint8_t> payload;
  payload.reserve(9 * 1024 * 1024);
  appendU32(payload, 4);
  payload.insert(payload.end(), {'T', 'e', 's', 't'});
  appendU32(payload, 3);
  payload.push_back(1);
  appendU32(payload, 3 * 1024 * 1024);
  payload.resize(payload.size() + 3 * 1024 * 1024, 'a');
  payload.push_back(1);
  appendU32(payload, 3 * 1024 * 1024);
  payload.resize(payload.size() + 3 * 1024 * 1024, 'b');
  payload.push_back(1);
  appendU32(payload, 3 * 1024 * 1024);
  payload.resize(payload.size() + 2560 * 1024, 'c');

#ifdef MSG_NOSIGNAL
  constexpr int kSendFlags = MSG_NOSIGNAL;
#else
  constexpr int kSendFlags = 0;
#endif
  std::size_t sent = 0;
  const auto sendDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (sent < payload.size() && std::chrono::steady_clock::now() < sendDeadline) {
    const int chunk = static_cast<int>(std::min<std::size_t>(65536, payload.size() - sent));
    const int n = send(gpg, reinterpret_cast<const char*>(payload.data() + sent), chunk, kSendFlags);
    if (n > 0) {
      sent += static_cast<std::size_t>(n);
    } else if (n == 0 || !IsWouldBlockError(LastSocketError())) {
      break;
    }
    bridge.PollOnce();
  }

  std::string rpcBuf;
  bool gotDisconnected = false;
  const auto waitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < waitDeadline && !gotDisconnected) {
    bridge.PollOnce();
    char tmp[4096];
    const int r = recv(rpc, tmp, sizeof(tmp), 0);
    if (r > 0) {
      rpcBuf.append(tmp, static_cast<std::size_t>(r));
      if (rpcBuf.find("Disconnected") != std::string::npos) {
        gotDisconnected = true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  EXPECT_TRUE(gotDisconnected);

  // Verify GpgDecoder::BufferedBytes() tracks unread bytes accurately.
  GpgDecoder dec;
  EXPECT_EQ(dec.BufferedBytes(), 0u);
  const auto encoded = EncodeGpgMessage(GpgMessage{"Ping", {std::int32_t{7}}});
  dec.Feed(encoded.data(), 4);
  EXPECT_EQ(dec.BufferedBytes(), 4u);
  GpgMessage out;
  EXPECT_FALSE(dec.Pop(out));
  EXPECT_EQ(dec.BufferedBytes(), 4u);
  dec.Feed(encoded.data() + 4, encoded.size() - 4);
  EXPECT_EQ(dec.BufferedBytes(), encoded.size());
  ASSERT_TRUE(dec.Pop(out));
  EXPECT_EQ(dec.BufferedBytes(), 0u);

  CloseSocket(gpg);
  CloseSocket(rpc);
}

TEST(BridgeIntegrationTests, LoggerSupportsUtf8PathAndRotatesKeepingLogSuffix)
{
  const auto stamp = std::to_string(
    std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()
    ).count()
  );
  const auto dir = std::filesystem::temp_directory_path() / ("juice_log_test_" + stamp);
  std::filesystem::create_directories(dir);
  // UTF-8 Cyrillic filename to verify Windows _wfopen support.
  const std::u8string utf8Name = u8"juice_\u0442\u0435\u0441\u0442.log";
  const auto logPath = dir / std::filesystem::path(utf8Name);
  const auto rotatedPath = dir / std::filesystem::path(u8"juice_\u0442\u0435\u0441\u0442.1.log");

  const std::u8string u8Full = logPath.u8string();
  const std::string logPathUtf8(reinterpret_cast<const char*>(u8Full.data()), u8Full.size());
  {
    Logger log(logPathUtf8);
    log.SetMaxBytesForTesting(128);
    for (int i = 0; i < 6; ++i) {
      log.Write("rotation-line-" + std::to_string(i) + "-padding-0123456789abcdef");
    }
  }

  EXPECT_TRUE(std::filesystem::exists(logPath));
  EXPECT_TRUE(std::filesystem::exists(rotatedPath));

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(BridgeIntegrationTests, BridgeRunStopsOnExternalStopFlag)
{
  ASSERT_TRUE(SocketsInit());

  Logger log("");
  BridgeOptions opts;
  opts.id = 1;
  opts.login = "ExtStop";
  Bridge bridge(opts, log);

  std::atomic<bool> stopFlag{false};
  bridge.SetExternalStopFlag(&stopFlag);

  std::thread stopper([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stopFlag.store(true, std::memory_order_relaxed);
  });

  const auto start = std::chrono::steady_clock::now();
  const int rc = bridge.Run();
  const auto elapsed = std::chrono::steady_clock::now() - start;
  stopper.join();

  EXPECT_EQ(rc, 0);
  EXPECT_LT(elapsed, std::chrono::seconds(2));
}
