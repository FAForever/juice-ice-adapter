#pragma once

#include "netlink/IceAgent.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace native_ice::netlink
{
  struct Candidate
  {
    std::string foundation;
    std::string protocol;
    std::int64_t priority = 0;
    std::string ip;
    int port = 0;
    std::string type;
    int generation = 0;
    std::string id;
    std::optional<std::string> relAddr;
    int relPort = 0;
  };

  struct CandidatesMessage
  {
    std::int64_t srcId = 0;
    std::int64_t destId = 0;
    std::string ufrag;
    std::string password;
    std::vector<Candidate> candidates;
  };

  std::optional<CandidatesMessage> ParseCandidatesJson(const nlohmann::json& j);
  nlohmann::json SerializeCandidatesJson(const CandidatesMessage& msg);

  std::string BuildRemoteSdp(const CandidatesMessage& msg, bool forceRelay = false);
  std::optional<CandidatesMessage> ParseLocalSdp(
    std::int64_t srcId,
    std::int64_t destId,
    const std::string& sdp,
    bool forceRelay = false
  );

  std::vector<IceServerConfig> ParseIceServersJson(
    const nlohmann::json& serversArray,
    std::size_t* dedupedCount = nullptr
  );
} // namespace native_ice::netlink
