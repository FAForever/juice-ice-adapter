#include "bridge/RpcProtocol.h"

#include <utility>

namespace native_ice::bridge
{
  namespace
  {
    // JJsonPeer in downlords-faf-client counts '{'/' }' outside string context and
    // decodes each byte as a Latin-1 char, so escape non-ASCII and braces in strings.
    std::string SerializeForJJsonPeer(const nlohmann::json& j)
    {
      const std::string raw = j.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
      std::string out;
      out.reserve(raw.size() + 1);
      bool inString = false;
      bool escaped = false;
      for (const char ch : raw) {
        if (escaped) {
          out.push_back(ch);
          escaped = false;
          continue;
        }
        if (ch == '\\' && inString) {
          out.push_back(ch);
          escaped = true;
          continue;
        }
        if (ch == '"') {
          inString = !inString;
          out.push_back(ch);
          continue;
        }
        if (inString && ch == '{') {
          out.append("\\u007b");
        } else if (inString && ch == '}') {
          out.append("\\u007d");
        } else {
          out.push_back(ch);
        }
      }
      out.push_back('\n');
      return out;
    }
  } // namespace

  void RpcProtocol::OnClientConnected()
  {
    mClientConnected = true;
    for (auto& msg : mPendingNotifications) {
      mOutgoing.push_back(std::move(msg));
    }
    mPendingNotifications.clear();
  }

  void RpcProtocol::OnClientDisconnected()
  {
    mClientConnected = false;
    mOutgoing.clear();
  }

  void RpcProtocol::QueueResult(const nlohmann::json& id, const nlohmann::json& result)
  {
    if (id.is_null() || !mClientConnected) {
      return;
    }
    nlohmann::json resp{
      {"jsonrpc", "2.0"},
      {"id", id},
      {"result", result}
    };
    mOutgoing.push_back(SerializeForJJsonPeer(resp));
  }

  void RpcProtocol::QueueError(const nlohmann::json& id, int code, const std::string& message)
  {
    if (!mClientConnected) {
      return;
    }
    nlohmann::json resp{
      {"jsonrpc", "2.0"},
      {"id", id},
      {"error", {{"code", code}, {"message", message}}}
    };
    mOutgoing.push_back(SerializeForJJsonPeer(resp));
  }

  bool RpcProtocol::HandleLine(const std::string& line, const RpcCallbacks& cb)
  {
    if (line.empty()) {
      return true;
    }

    nlohmann::json req;
    try {
      req = nlohmann::json::parse(line);
    } catch (...) {
      QueueError(nullptr, -32700, "Parse error");
      return false;
    }

    if (!req.is_object() || !req.contains("method") || !req["method"].is_string()) {
      QueueError(req.contains("id") ? req["id"] : nlohmann::json(nullptr), -32600, "Invalid Request");
      return true;
    }

    const nlohmann::json id = req.contains("id") ? req["id"] : nlohmann::json(nullptr);
    const std::string method = req["method"].get<std::string>();
    const nlohmann::json params =
      (req.contains("params") && req["params"].is_array()) ? req["params"] : nlohmann::json::array();

    try {
      if (method == "quit") {
        if (cb.onQuit) cb.onQuit();
        QueueResult(id, nullptr);
      } else if (method == "hostGame") {
        if (params.size() < 1 || !params[0].is_string()) {
          QueueError(id, -32602, "Invalid params for hostGame");
          return true;
        }
        if (cb.onHostGame) cb.onHostGame(params[0].get<std::string>());
        QueueResult(id, nullptr);
      } else if (method == "joinGame") {
        if (params.size() < 2 || !params[0].is_string() || !params[1].is_number_integer()) {
          QueueError(id, -32602, "Invalid params for joinGame");
          return true;
        }
        if (cb.onJoinGame) cb.onJoinGame(params[0].get<std::string>(), params[1].get<std::int64_t>());
        QueueResult(id, nullptr);
      } else if (method == "connectToPeer") {
        if (params.size() < 3 || !params[0].is_string() || !params[1].is_number_integer() || !params[2].is_boolean()) {
          QueueError(id, -32602, "Invalid params for connectToPeer");
          return true;
        }
        if (cb.onConnectToPeer) {
          cb.onConnectToPeer(
            params[0].get<std::string>(),
            params[1].get<std::int64_t>(),
            params[2].get<bool>()
          );
        }
        QueueResult(id, nullptr);
      } else if (method == "disconnectFromPeer") {
        if (params.size() < 1 || !params[0].is_number_integer()) {
          QueueError(id, -32602, "Invalid params for disconnectFromPeer");
          return true;
        }
        if (cb.onDisconnectFromPeer) cb.onDisconnectFromPeer(params[0].get<std::int64_t>());
        QueueResult(id, nullptr);
      } else if (method == "setLobbyInitMode") {
        if (params.size() < 1 || !params[0].is_string()) {
          QueueError(id, -32602, "Invalid params for setLobbyInitMode");
          return true;
        }
        if (cb.onSetLobbyInitMode) cb.onSetLobbyInitMode(params[0].get<std::string>());
        QueueResult(id, nullptr);
      } else if (method == "setIceServers") {
        if (params.size() < 1 || !params[0].is_array()) {
          QueueError(id, -32602, "Invalid params for setIceServers");
          return true;
        }
        if (cb.onSetIceServers) cb.onSetIceServers(params[0]);
        QueueResult(id, nullptr);
      } else if (method == "iceMsg") {
        if (params.size() < 2 || !params[0].is_number_integer()) {
          QueueError(id, -32602, "Invalid params for iceMsg");
          return true;
        }
        nlohmann::json payload;
        if (params[1].is_object()) {
          payload = params[1];
        } else if (params[1].is_string()) {
          try {
            payload = nlohmann::json::parse(params[1].get<std::string>());
          } catch (...) {
            QueueError(id, -32602, "Invalid JSON string in iceMsg");
            return true;
          }
          if (!payload.is_object()) {
            QueueError(id, -32602, "iceMsg payload must be a JSON object");
            return true;
          }
        } else {
          QueueError(id, -32602, "Invalid payload type for iceMsg");
          return true;
        }
        if (cb.onIceMsg) cb.onIceMsg(params[0].get<std::int64_t>(), payload);
        QueueResult(id, nullptr);
      } else if (method == "sendToGpgNet") {
        if (params.size() < 1 || !params[0].is_string()) {
          QueueError(id, -32602, "Invalid params for sendToGpgNet");
          return true;
        }
        const nlohmann::json args =
          (params.size() >= 2 && params[1].is_array()) ? params[1] : nlohmann::json::array();
        if (cb.onSendToGpgNet) cb.onSendToGpgNet(params[0].get<std::string>(), args);
        QueueResult(id, nullptr);
      } else if (method == "status") {
        const nlohmann::json result = cb.onStatus ? cb.onStatus() : nlohmann::json::object();
        QueueResult(id, result.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace));
      } else if (method == "setKeepSessionOnGameExit") {
        if (params.size() < 1 || !params[0].is_number_integer()) {
          QueueError(id, -32602, "Invalid params for setKeepSessionOnGameExit");
          return true;
        }
        if (cb.onSetKeepSessionOnGameExit) cb.onSetKeepSessionOnGameExit(params[0].get<std::int64_t>());
        QueueResult(id, nullptr);
      } else if (method == "peerPorts") {
        const nlohmann::json result = cb.onPeerPorts ? cb.onPeerPorts() : nlohmann::json::object();
        QueueResult(id, result);
      } else {
        QueueError(id, -32601, "Method not found: " + method);
      }
    } catch (const nlohmann::json::exception&) {
      QueueError(id, -32602, "Invalid params for " + method);
    }
    return true;
  }

  void RpcProtocol::Notify(const std::string& method, const nlohmann::json& params)
  {
    nlohmann::json msg{
      {"jsonrpc", "2.0"},
      {"method", method},
      {"params", params}
    };
    std::string line = SerializeForJJsonPeer(msg);
    if (mClientConnected) {
      mOutgoing.push_back(std::move(line));
    } else {
      constexpr std::size_t kMaxPendingNotifications = 4096;
      if (mPendingNotifications.size() >= kMaxPendingNotifications) {
        mPendingNotifications.pop_front();
      }
      mPendingNotifications.push_back(std::move(line));
    }
  }

  std::vector<std::string> RpcProtocol::DrainOutgoing()
  {
    std::vector<std::string> out;
    out.swap(mOutgoing);
    return out;
  }

  void RpcProtocol::NotifyConnectionStateChanged(const std::string& state)
  {
    Notify("onConnectionStateChanged", nlohmann::json::array({state}));
  }

  void RpcProtocol::NotifyGpgNetMessageReceived(const std::string& header, const nlohmann::json& args)
  {
    Notify("onGpgNetMessageReceived", nlohmann::json::array({header, args}));
  }

  void RpcProtocol::NotifyIceMsg(
    std::int64_t localId,
    std::int64_t remoteId,
    const nlohmann::json& candidatesMsg
  )
  {
    const nlohmann::json payload = candidatesMsg.is_string()
      ? candidatesMsg
      : nlohmann::json(candidatesMsg.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace));
    Notify("onIceMsg", nlohmann::json::array({localId, remoteId, payload}));
  }

  void RpcProtocol::NotifyIceConnectionStateChanged(
    std::int64_t localId,
    std::int64_t remoteId,
    const std::string& state
  )
  {
    Notify("onIceConnectionStateChanged", nlohmann::json::array({localId, remoteId, state}));
  }

  void RpcProtocol::NotifyConnected(std::int64_t localId, std::int64_t remoteId, bool connected)
  {
    Notify("onConnected", nlohmann::json::array({localId, remoteId, connected}));
  }
} // namespace native_ice::bridge
