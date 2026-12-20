#include <gtest/gtest.h>
#include "bridge/RpcProtocol.h"

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using namespace native_ice::bridge;

TEST(RpcProtocolTests, QueuesNotificationsUntilFirstClientConnects)
{
  RpcProtocol rpc;
  rpc.NotifyConnectionStateChanged("Listening");
  rpc.NotifyGpgNetMessageReceived("GameState", nlohmann::json::array({"Idle"}));

  EXPECT_TRUE(rpc.DrainOutgoing().empty());

  rpc.OnClientConnected();
  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 2u);

  const auto j0 = nlohmann::json::parse(out[0]);
  EXPECT_EQ(j0["jsonrpc"], "2.0");
  EXPECT_EQ(j0["method"], "onConnectionStateChanged");
  EXPECT_EQ(j0["params"], nlohmann::json::array({"Listening"}));

  const auto j1 = nlohmann::json::parse(out[1]);
  EXPECT_EQ(j1["method"], "onGpgNetMessageReceived");
  EXPECT_EQ(j1["params"][0], "GameState");
  EXPECT_EQ(j1["params"][1], nlohmann::json::array({"Idle"}));

  EXPECT_TRUE(rpc.DrainOutgoing().empty());
}

TEST(RpcProtocolTests, DispatchesAllMethodsAndFormatsResponses)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();

  bool quitCalled = false;
  std::string hostedMap;
  std::string joinedLogin;
  std::int64_t joinedId = 0;
  std::string peerLogin;
  std::int64_t peerId = 0;
  bool peerOfferer = false;
  std::int64_t disconnectedId = 0;
  std::string lobbyMode;
  nlohmann::json iceServers;
  std::string gpgHeader;
  nlohmann::json gpgArgs;

  RpcCallbacks cb;
  cb.onQuit = [&]() { quitCalled = true; };
  cb.onHostGame = [&](const std::string& map) { hostedMap = map; };
  cb.onJoinGame = [&](const std::string& login, std::int64_t id) {
    joinedLogin = login;
    joinedId = id;
  };
  cb.onConnectToPeer = [&](const std::string& login, std::int64_t id, bool offerer) {
    peerLogin = login;
    peerId = id;
    peerOfferer = offerer;
  };
  cb.onDisconnectFromPeer = [&](std::int64_t id) { disconnectedId = id; };
  cb.onSetLobbyInitMode = [&](const std::string& mode) { lobbyMode = mode; };
  cb.onSetIceServers = [&](const nlohmann::json& servers) { iceServers = servers; };
  cb.onSendToGpgNet = [&](const std::string& header, const nlohmann::json& args) {
    gpgHeader = header;
    gpgArgs = args;
  };
  cb.onStatus = [&]() {
    return nlohmann::json{{"version", "juice-ice-adapter"}, {"relays", nlohmann::json::array()}};
  };

  rpc.HandleLine(R"({"jsonrpc":"2.0","id":1,"method":"hostGame","params":["scmp_009"]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":2,"method":"joinGame","params":["HostUser",42]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":3,"method":"connectToPeer","params":["PeerUser",99,true]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":4,"method":"disconnectFromPeer","params":[99]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":5,"method":"setLobbyInitMode","params":["auto"]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":6,"method":"setIceServers","params":[[{"urls":"stun:stun.example.com:3478"}]]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":7,"method":"sendToGpgNet","params":["Chat",["hi"]]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":8,"method":"status","params":[]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":9,"method":"quit","params":[]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":10,"method":"unknownMethod","params":[]})", cb);

  EXPECT_EQ(hostedMap, "scmp_009");
  EXPECT_EQ(joinedLogin, "HostUser");
  EXPECT_EQ(joinedId, 42);
  EXPECT_EQ(peerLogin, "PeerUser");
  EXPECT_EQ(peerId, 99);
  EXPECT_TRUE(peerOfferer);
  EXPECT_EQ(disconnectedId, 99);
  EXPECT_EQ(lobbyMode, "auto");
  ASSERT_TRUE(iceServers.is_array());
  EXPECT_EQ(gpgHeader, "Chat");
  EXPECT_EQ(gpgArgs, nlohmann::json::array({"hi"}));
  EXPECT_TRUE(quitCalled);

  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 10u);

  const auto statusResp = nlohmann::json::parse(out[7]);
  EXPECT_EQ(statusResp["id"], 8);
  ASSERT_TRUE(statusResp["result"].is_string());
  const auto statusObj = nlohmann::json::parse(statusResp["result"].get<std::string>());
  EXPECT_EQ(statusObj["version"], "juice-ice-adapter");

  const auto errResp = nlohmann::json::parse(out[9]);
  EXPECT_EQ(errResp["id"], 10);
  EXPECT_EQ(errResp["error"]["code"], -32601);
}

TEST(RpcProtocolTests, AcceptsIceMsgAsObjectOrJsonString)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();

  std::vector<std::pair<std::int64_t, nlohmann::json>> received;
  RpcCallbacks cb;
  cb.onIceMsg = [&](std::int64_t remoteId, const nlohmann::json& payload) {
    received.emplace_back(remoteId, payload);
  };

  rpc.HandleLine(R"({"jsonrpc":"2.0","id":1,"method":"iceMsg","params":[55,{"ufrag":"u1","password":"p1","candidates":[]}]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":2,"method":"iceMsg","params":[56,"{\"ufrag\":\"u2\",\"password\":\"p2\",\"candidates\":[]}"]})", cb);

  ASSERT_EQ(received.size(), 2u);
  EXPECT_EQ(received[0].first, 55);
  EXPECT_EQ(received[0].second["ufrag"], "u1");
  EXPECT_EQ(received[1].first, 56);
  EXPECT_EQ(received[1].second["ufrag"], "u2");

  rpc.NotifyIceMsg(1, 55, nlohmann::json{{"srcId", 1}, {"destId", 55}, {"ufrag", "u3"}, {"candidates", nlohmann::json::array()}});
  const auto iceOut = rpc.DrainOutgoing();
  ASSERT_EQ(iceOut.size(), 3u);
  const auto iceNotify = nlohmann::json::parse(iceOut[2]);
  EXPECT_EQ(iceNotify["method"], "onIceMsg");
  ASSERT_TRUE(iceNotify["params"][2].is_string());
  EXPECT_EQ(nlohmann::json::parse(iceNotify["params"][2].get<std::string>())["ufrag"], "u3");
}

TEST(RpcProtocolTests, RejectsMalformedRequestsAndHandlesReconnectQueue)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();

  RpcCallbacks cb;
  rpc.HandleLine("{not valid json", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":1})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":2,"method":"connectToPeer","params":["onlyOne"]})", cb);

  const auto errs = rpc.DrainOutgoing();
  ASSERT_EQ(errs.size(), 3u);
  EXPECT_EQ(nlohmann::json::parse(errs[0])["error"]["code"], -32700);
  EXPECT_EQ(nlohmann::json::parse(errs[1])["error"]["code"], -32600);
  EXPECT_EQ(nlohmann::json::parse(errs[2])["error"]["code"], -32602);

  rpc.OnClientDisconnected();
  rpc.NotifyConnectionStateChanged("Disconnected");
  EXPECT_TRUE(rpc.DrainOutgoing().empty());

  rpc.OnClientConnected();
  const auto reconnected = rpc.DrainOutgoing();
  ASSERT_EQ(reconnected.size(), 1u);
  EXPECT_EQ(nlohmann::json::parse(reconnected[0])["method"], "onConnectionStateChanged");
}

TEST(RpcProtocolTests, EscapesBracesAndNonAsciiForJJsonPeer)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();

  // Cyrillic login and braces inside Chat message
  const std::string textWithBraces = "hi {world} \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";
  rpc.NotifyGpgNetMessageReceived("Chat", nlohmann::json::array({textWithBraces}));

  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 1u);
  const std::string& wire = out[0];

  // JJsonPeer requires ASCII-only bytes and no literal '{' or '}' inside string values
  for (const unsigned char c : wire) {
    EXPECT_LT(c, 0x80u);
  }
  EXPECT_EQ(wire.find("{world}"), std::string::npos);
  EXPECT_NE(wire.find("\\u007bworld\\u007d"), std::string::npos);

  const auto parsed = nlohmann::json::parse(wire);
  EXPECT_EQ(parsed["params"][1][0], textWithBraces);
}

TEST(RpcProtocolTests, HandlesNotificationsAndInvalidIceMsgPayloads)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();
  RpcCallbacks cb;
  bool iceCalled = false;
  cb.onIceMsg = [&](std::int64_t, const nlohmann::json&) { iceCalled = true; };

  // Notification without "id" must not produce a response.
  rpc.HandleLine(R"({"jsonrpc":"2.0","method":"status"})", cb);
  EXPECT_TRUE(rpc.DrainOutgoing().empty());

  // Invalid JSON string inside iceMsg params[1] must return invalid params (-32602).
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":10,"method":"iceMsg","params":[2,"{bad-json"]})", cb);
  // Wrong param types must return invalid params (-32602).
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":11,"method":"connectToPeer","params":[123,456,true]})", cb);

  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(nlohmann::json::parse(out[0])["error"]["code"], -32602);
  EXPECT_EQ(nlohmann::json::parse(out[1])["error"]["code"], -32602);
  EXPECT_FALSE(iceCalled);
}

TEST(RpcProtocolTests, CatchesJsonTypeErrorThrownByCallback)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();
  RpcCallbacks cb;
  cb.onIceMsg = [](std::int64_t, const nlohmann::json& payload) {
    // Same access pattern as ParseCandidatesJson on a wrong-typed field.
    (void)payload.value("port", 0);
  };

  EXPECT_NO_THROW(
    rpc.HandleLine(R"({"jsonrpc":"2.0","id":1,"method":"iceMsg","params":[2,{"port":"6112"}]})", cb)
  );
  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(nlohmann::json::parse(out[0])["error"]["code"], -32602);
}

TEST(RpcProtocolTests, CapsPendingNotificationsWhileDisconnected)
{
  RpcProtocol rpc;
  for (int i = 0; i < 4200; ++i) {
    rpc.NotifyConnectionStateChanged(std::to_string(i));
  }

  rpc.OnClientConnected();
  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 4096u);
  EXPECT_EQ(nlohmann::json::parse(out.front())["params"][0], "104");
  EXPECT_EQ(nlohmann::json::parse(out.back())["params"][0], "4199");
}

TEST(RpcProtocolTests, SetKeepSessionOnGameExitAndPeerPorts)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();
  RpcCallbacks cb;

  std::int64_t keepSeconds = -1;
  cb.onSetKeepSessionOnGameExit = [&](std::int64_t s) { keepSeconds = s; };
  cb.onPeerPorts = [&]() {
    return nlohmann::json{
      {"lobbyPort", 20500},
      {"peers", {{"42", 20501}}}
    };
  };

  rpc.HandleLine(R"({"jsonrpc":"2.0","id":1,"method":"setKeepSessionOnGameExit","params":[30]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":2,"method":"setKeepSessionOnGameExit","params":["bad"]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":3,"method":"setKeepSessionOnGameExit","params":[]})", cb);
  rpc.HandleLine(R"({"jsonrpc":"2.0","id":4,"method":"peerPorts","params":[]})", cb);

  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(keepSeconds, 30);

  const auto r1 = nlohmann::json::parse(out[0]);
  EXPECT_TRUE(r1["result"].is_null());

  const auto r2 = nlohmann::json::parse(out[1]);
  EXPECT_EQ(r2["error"]["code"], -32602);

  const auto r3 = nlohmann::json::parse(out[2]);
  EXPECT_EQ(r3["error"]["code"], -32602);

  const auto r4 = nlohmann::json::parse(out[3]);
  ASSERT_TRUE(r4["result"].is_object());
  EXPECT_EQ(r4["result"]["lobbyPort"], 20500);
  EXPECT_EQ(r4["result"]["peers"]["42"], 20501);
}

TEST(RpcProtocolTests, ReplacesInvalidUtf8InsteadOfThrowing)
{
  RpcProtocol rpc;
  rpc.OnClientConnected();

  const std::string badText = "\xC3\xA9\xFF\xFE";
  const std::string badUfrag = "u\x80";
  RpcCallbacks cb;
  cb.onStatus = [&]() {
    return nlohmann::json{{"note", badText}};
  };

  EXPECT_NO_THROW(rpc.NotifyGpgNetMessageReceived("Chat", nlohmann::json::array({badText})));
  EXPECT_NO_THROW(rpc.HandleLine(R"({"jsonrpc":"2.0","id":1,"method":"status"})", cb));
  EXPECT_NO_THROW(rpc.NotifyIceMsg(1, 2, nlohmann::json{{"ufrag", badUfrag}}));

  const auto out = rpc.DrainOutgoing();
  ASSERT_EQ(out.size(), 3u);

  const auto chat = nlohmann::json::parse(out[0]);
  EXPECT_NE(chat["params"][1][0].get<std::string>().find("\xEF\xBF\xBD"), std::string::npos);

  const auto statusResp = nlohmann::json::parse(out[1]);
  const auto statusObj = nlohmann::json::parse(statusResp["result"].get<std::string>());
  EXPECT_NE(statusObj["note"].get<std::string>().find("\xEF\xBF\xBD"), std::string::npos);

  const auto ice = nlohmann::json::parse(out[2]);
  const auto iceObj = nlohmann::json::parse(ice["params"][2].get<std::string>());
  EXPECT_NE(iceObj["ufrag"].get<std::string>().find("\xEF\xBF\xBD"), std::string::npos);
}
