#include "netlink/Signal.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <sstream>
#include <string_view>

namespace native_ice::netlink
{
  namespace
  {
    std::string ToLowerAscii(std::string s)
    {
      for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      }
      return s;
    }

    bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
    {
      if (a.size() != b.size()) {
        return false;
      }
      for (std::size_t i = 0; i < a.size(); ++i) {
        const auto ca = std::tolower(static_cast<unsigned char>(a[i]));
        const auto cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) {
          return false;
        }
      }
      return true;
    }

    std::string SdpTypeToFafType(std::string_view sdpType)
    {
      if (EqualsIgnoreCaseAscii(sdpType, "host"))  return "HOST_CANDIDATE";
      if (EqualsIgnoreCaseAscii(sdpType, "srflx")) return "SERVER_REFLEXIVE_CANDIDATE";
      if (EqualsIgnoreCaseAscii(sdpType, "prflx")) return "PEER_REFLEXIVE_CANDIDATE";
      if (EqualsIgnoreCaseAscii(sdpType, "relay")) return "RELAYED_CANDIDATE";
      return std::string(sdpType);
    }

    template <typename IntT>
    bool ParseStrictInt(std::string_view token, IntT& out)
    {
      if (token.empty()) {
        return false;
      }
      const char* begin = token.data();
      const char* end = begin + token.size();
      const auto [ptr, ec] = std::from_chars(begin, end, out);
      return ec == std::errc{} && ptr == end;
    }

    std::string_view NextToken(std::string_view& rest)
    {
      while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
        rest.remove_prefix(1);
      }
      if (rest.empty()) {
        return {};
      }
      const std::size_t sep = rest.find_first_of(" \t");
      if (sep == std::string_view::npos) {
        std::string_view tok = rest;
        rest = {};
        return tok;
      }
      std::string_view tok = rest.substr(0, sep);
      rest.remove_prefix(sep + 1);
      return tok;
    }

    std::string FafTypeToSdpType(const std::string& fafType)
    {
      if (fafType == "HOST_CANDIDATE")             return "host";
      if (fafType == "SERVER_REFLEXIVE_CANDIDATE") return "srflx";
      if (fafType == "PEER_REFLEXIVE_CANDIDATE")   return "prflx";
      if (fafType == "RELAYED_CANDIDATE")          return "relay";
      return ToLowerAscii(fafType);
    }

    bool IsRelayed(const Candidate& c)
    {
      return c.type == "RELAYED_CANDIDATE" || ToLowerAscii(c.type) == "relay";
    }

    constexpr std::size_t kMaxRemoteCandidates = 256;

    bool IsValidSdpToken(std::string_view s)
    {
      if (s.empty()) {
        return false;
      }
      for (const char ch : s) {
        const auto uc = static_cast<unsigned char>(ch);
        if (uc < 0x21 || uc > 0x7E) {
          return false;
        }
      }
      return true;
    }

    bool IsValidRemoteCandidate(const Candidate& c)
    {
      if (c.port < 1 || c.port > 65535 || c.relPort < 0 || c.relPort > 65535) {
        return false;
      }
      if (!IsValidSdpToken(c.ip) || !IsValidSdpToken(c.type)) {
        return false;
      }
      if (!c.foundation.empty() && !IsValidSdpToken(c.foundation)) {
        return false;
      }
      if (!c.protocol.empty() && !IsValidSdpToken(c.protocol)) {
        return false;
      }
      if (c.relAddr.has_value() && !c.relAddr->empty() && !IsValidSdpToken(*c.relAddr)) {
        return false;
      }
      return true;
    }

    bool HasUnsupportedTransportQuery(std::string_view query)
    {
      while (!query.empty()) {
        const std::size_t amp = query.find('&');
        const std::string_view part = (amp == std::string_view::npos) ? query : query.substr(0, amp);
        if (amp == std::string_view::npos) {
          query = {};
        } else {
          query.remove_prefix(amp + 1);
        }
        const std::size_t eq = part.find('=');
        if (eq == std::string_view::npos) {
          continue;
        }
        const std::string_view key = part.substr(0, eq);
        const std::string_view val = part.substr(eq + 1);
        if (EqualsIgnoreCaseAscii(key, "transport") && !EqualsIgnoreCaseAscii(val, "udp")) {
          return true;
        }
      }
      return false;
    }

    void ParseUrlIntoServer(
      const std::string& rawUrl,
      const std::string& username,
      const std::string& credential,
      std::vector<IceServerConfig>& out
    )
    {
      const auto colonPos = rawUrl.find(':');
      if (colonPos == std::string::npos) {
        return;
      }
      const std::string scheme = ToLowerAscii(rawUrl.substr(0, colonPos));
      if (scheme != "stun" && scheme != "turn") {
        return;
      }
      std::string rest = rawUrl.substr(colonPos + 1);
      if (rest.rfind("//", 0) == 0) {
        rest = rest.substr(2);
      }
      const auto queryPos = rest.find('?');
      if (queryPos != std::string::npos) {
        if (HasUnsupportedTransportQuery(std::string_view(rest).substr(queryPos + 1))) {
          return;
        }
        rest = rest.substr(0, queryPos);
      }

      std::string host = rest;
      std::uint16_t port = 3478;

      auto parsePortStr = [&](const std::string& portStr) {
        int parsedPort = 0;
        if (ParseStrictInt(portStr, parsedPort) && parsedPort > 0 && parsedPort <= 65535) {
          port = static_cast<std::uint16_t>(parsedPort);
        }
      };

      if (!rest.empty() && rest.front() == '[') {
        const auto closeBracket = rest.find(']');
        if (closeBracket != std::string::npos) {
          host = rest.substr(1, closeBracket - 1);
          if (closeBracket + 1 < rest.size() && rest[closeBracket + 1] == ':') {
            parsePortStr(rest.substr(closeBracket + 2));
          }
        }
      } else {
        const auto portColon = rest.rfind(':');
        if (portColon != std::string::npos) {
          host = rest.substr(0, portColon);
          parsePortStr(rest.substr(portColon + 1));
        }
      }

      if (host.empty()) {
        return;
      }

      IceServerConfig cfg;
      if (scheme == "stun") {
        cfg.stunHost = std::move(host);
        cfg.stunPort = port;
        out.push_back(std::move(cfg));
      } else if (scheme == "turn") {
        cfg.turnHost = std::move(host);
        cfg.turnPort = port;
        cfg.turnUsername = username;
        cfg.turnPassword = credential;
        out.push_back(std::move(cfg));
      }
    }
  } // namespace

  std::optional<CandidatesMessage> ParseCandidatesJson(const nlohmann::json& j)
  {
    if (!j.is_object()) {
      return std::nullopt;
    }

    try {
      CandidatesMessage msg;
      msg.srcId = j.value("srcId", std::int64_t{0});
      msg.destId = j.value("destId", std::int64_t{0});
      msg.ufrag = j.value("ufrag", std::string{});
      msg.password = j.value("password", std::string{});

      if (!IsValidSdpToken(msg.ufrag) || !IsValidSdpToken(msg.password)) {
        return std::nullopt;
      }

      if (j.contains("candidates") && j["candidates"].is_array()) {
        for (const auto& item : j["candidates"]) {
          if (msg.candidates.size() >= kMaxRemoteCandidates) {
            break;
          }
          if (!item.is_object()) {
            continue;
          }
          Candidate c;
          c.foundation = item.value("foundation", std::string{});
          c.protocol = item.value("protocol", std::string{"udp"});
          c.priority = item.value("priority", std::int64_t{0});
          c.ip = item.value("ip", std::string{});
          c.port = item.value("port", 0);
          c.type = item.value("type", std::string{});
          c.generation = item.value("generation", 0);
          c.id = item.value("id", std::string{});
          if (item.contains("relAddr") && item["relAddr"].is_string()) {
            const std::string addr = item["relAddr"].get<std::string>();
            if (!addr.empty()) {
              c.relAddr = addr;
            }
          }
          if (item.contains("relPort") && item["relPort"].is_number_integer()) {
            c.relPort = item["relPort"].get<int>();
          }
          if (!IsValidRemoteCandidate(c)) {
            continue;
          }
          msg.candidates.push_back(std::move(c));
        }
      }

      return msg;
    } catch (const nlohmann::json::exception&) {
      return std::nullopt;
    }
  }

  nlohmann::json SerializeCandidatesJson(const CandidatesMessage& msg)
  {
    nlohmann::json candidatesJson = nlohmann::json::array();
    for (const auto& c : msg.candidates) {
      nlohmann::json item{
        {"foundation", c.foundation},
        {"protocol", c.protocol},
        {"priority", c.priority},
        {"ip", c.ip},
        {"port", c.port},
        {"type", c.type},
        {"generation", c.generation},
        {"id", c.id},
        {"relPort", c.relPort}
      };
      if (c.relAddr.has_value()) {
        item["relAddr"] = *c.relAddr;
      } else {
        item["relAddr"] = nullptr;
      }
      candidatesJson.push_back(std::move(item));
    }

    return nlohmann::json{
      {"srcId", msg.srcId},
      {"destId", msg.destId},
      {"ufrag", msg.ufrag},
      {"password", msg.password},
      {"candidates", std::move(candidatesJson)}
    };
  }

  std::string BuildRemoteSdp(const CandidatesMessage& msg, bool forceRelay)
  {
    if (!IsValidSdpToken(msg.ufrag) || !IsValidSdpToken(msg.password)) {
      return {};
    }

    std::ostringstream oss;
    oss << "a=ice-ufrag:" << msg.ufrag << "\r\n";
    oss << "a=ice-pwd:" << msg.password << "\r\n";

    std::size_t emitted = 0;
    for (const auto& c : msg.candidates) {
      if (emitted >= kMaxRemoteCandidates) {
        break;
      }
      if (forceRelay && !IsRelayed(c)) {
        continue;
      }
      if (!IsValidRemoteCandidate(c)) {
        continue;
      }
      const std::string sdpType = FafTypeToSdpType(c.type);
      oss << "a=candidate:" << c.foundation
          << " 1 "
          << (c.protocol.empty() ? "UDP" : c.protocol)
          << " " << c.priority
          << " " << c.ip
          << " " << c.port
          << " typ " << sdpType;

      if (c.relAddr.has_value() && !c.relAddr->empty() &&
          !(*c.relAddr == "0.0.0.0" && c.relPort == 0))
      {
        oss << " raddr " << *c.relAddr << " rport " << c.relPort;
      }
      oss << "\r\n";
      ++emitted;
    }

    return oss.str();
  }

  std::optional<CandidatesMessage> ParseLocalSdp(
    std::int64_t srcId,
    std::int64_t destId,
    const std::string& sdp,
    bool forceRelay
  )
  {
    CandidatesMessage msg;
    msg.srcId = srcId;
    msg.destId = destId;

    std::string_view remaining = sdp;
    int candIndex = 0;

    while (!remaining.empty()) {
      const std::size_t nlPos = remaining.find('\n');
      std::string_view line = nlPos == std::string_view::npos
        ? remaining
        : remaining.substr(0, nlPos);
      if (nlPos == std::string_view::npos) {
        remaining = {};
      } else {
        remaining.remove_prefix(nlPos + 1);
      }
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
      }

      if (line.starts_with("a=ice-ufrag:")) {
        msg.ufrag.assign(line.substr(12));
      } else if (line.starts_with("a=ice-pwd:")) {
        msg.password.assign(line.substr(10));
      } else if (line.starts_with("a=candidate:")) {
        std::string_view body = line.substr(12);
        const std::string_view foundation = NextToken(body);
        const std::string_view component = NextToken(body);
        const std::string_view protocol = NextToken(body);
        const std::string_view priorityStr = NextToken(body);
        const std::string_view ip = NextToken(body);
        const std::string_view portStr = NextToken(body);
        const std::string_view typKw = NextToken(body);
        const std::string_view sdpType = NextToken(body);
        if (foundation.empty() || component.empty() || protocol.empty() ||
            priorityStr.empty() || ip.empty() || portStr.empty() ||
            typKw != "typ" || sdpType.empty()) {
          continue;
        }

        Candidate c;
        if (!ParseStrictInt(priorityStr, c.priority) || !ParseStrictInt(portStr, c.port)) {
          continue;
        }
        c.foundation.assign(foundation);
        c.protocol = ToLowerAscii(std::string(protocol));
        c.type = SdpTypeToFafType(sdpType);
        c.ip.assign(ip);
        c.id = std::to_string(++candIndex);

        while (true) {
          const std::string_view key = NextToken(body);
          if (key.empty()) {
            break;
          }
          const std::string_view val = NextToken(body);
          if (val.empty()) {
            break;
          }
          if (key == "raddr") {
            c.relAddr = std::string(val);
          } else if (key == "rport") {
            int relPort = 0;
            if (ParseStrictInt(val, relPort)) {
              c.relPort = relPort;
            }
          } else if (key == "generation") {
            int gen = 0;
            if (ParseStrictInt(val, gen)) {
              c.generation = gen;
            }
          }
        }

        if (forceRelay && !IsRelayed(c)) {
          continue;
        }
        msg.candidates.push_back(std::move(c));
      }
    }

    if (msg.ufrag.empty() || msg.password.empty()) {
      return std::nullopt;
    }

    return msg;
  }

  std::vector<IceServerConfig> ParseIceServersJson(
    const nlohmann::json& serversArray,
    std::size_t* dedupedCount
  )
  {
    std::vector<IceServerConfig> result;
    if (dedupedCount != nullptr) {
      *dedupedCount = 0;
    }
    if (!serversArray.is_array()) {
      return result;
    }

    for (const auto& entry : serversArray) {
      if (!entry.is_object()) {
        continue;
      }
      try {
        const std::string username = entry.value("username", std::string{});
        const std::string credential = entry.value("credential", std::string{});

        if (entry.contains("urls")) {
          const auto& urls = entry["urls"];
          if (urls.is_string()) {
            ParseUrlIntoServer(urls.get<std::string>(), username, credential, result);
          } else if (urls.is_array()) {
            for (const auto& u : urls) {
              if (u.is_string()) {
                ParseUrlIntoServer(u.get<std::string>(), username, credential, result);
              }
            }
          }
        } else if (entry.contains("url") && entry["url"].is_string()) {
          ParseUrlIntoServer(entry["url"].get<std::string>(), username, credential, result);
        }
      } catch (const nlohmann::json::exception&) {
        continue;
      }
    }

    // Deduplicate preserving first-seen priority order (e.g. turn:host:3478 and ?transport=udp).
    std::vector<IceServerConfig> deduped;
    deduped.reserve(result.size());
    for (auto& s : result) {
      const bool isDup = std::any_of(deduped.begin(), deduped.end(), [&](const IceServerConfig& existing) {
        if (!s.stunHost.empty() && !existing.stunHost.empty()) {
          return EqualsIgnoreCaseAscii(s.stunHost, existing.stunHost) && s.stunPort == existing.stunPort;
        }
        if (s.stunHost.empty() && existing.stunHost.empty()) {
          return EqualsIgnoreCaseAscii(s.turnHost, existing.turnHost) &&
                 s.turnPort == existing.turnPort &&
                 s.turnUsername == existing.turnUsername &&
                 s.turnPassword == existing.turnPassword;
        }
        return false;
      });
      if (isDup) {
        if (dedupedCount != nullptr) {
          ++(*dedupedCount);
        }
      } else {
        deduped.push_back(std::move(s));
      }
    }
    return deduped;
  }
} // namespace native_ice::netlink
