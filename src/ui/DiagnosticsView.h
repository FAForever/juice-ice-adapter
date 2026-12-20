#pragma once

#include "bridge/Bridge.h"

#include <cstdint>
#include <string>
#include <vector>

namespace native_ice::ui
{
  enum class PeerSeverity
  {
    Normal = 0,
    Warning = 1,
    Error = 2
  };

  enum class PeerColumn
  {
    Id = 0,
    Login,
    Role,
    State,
    Conn,
    Path,
    Rtt,
    Age,
    LocalCand,
    RemoteCand,
    UdpPort,
    Tx,
    Rx,
    Drops,
    Restarts,
    Count
  };

  PeerSeverity ClassifyPeerSeverity(const bridge::PeerSnapshot& peer);
  PeerSeverity ClassifyCellSeverity(const bridge::PeerSnapshot& peer, PeerColumn col);
  void SortPeers(std::vector<bridge::PeerSnapshot>& peers);

  std::string FormatBytes(std::uint64_t bytes);
  std::string FormatTraffic(std::uint64_t packets, std::uint64_t bytes);
  std::string FormatCandidate(const std::string& addr, const std::string& type);
  std::string FormatRtt(const bridge::PeerSnapshot& peer);
  std::string FormatAge(std::int64_t ageMs);
  std::string FormatRestarts(const bridge::PeerSnapshot& peer);
  std::string FormatDrops(const bridge::PeerSnapshot& peer);
  std::string FormatDuplicateStatus(const bridge::BridgeSnapshot& snap);
  std::string FormatPeerTooltip(const bridge::PeerSnapshot& peer);
  std::string FormatWindowTitle(const bridge::BridgeSnapshot& snap);
  std::string FormatTrayTooltip(const bridge::BridgeSnapshot& snap);
  std::string FormatHeaderText(
    const bridge::BridgeSnapshot& snap,
    const std::string& updatedTime = {}
  );
} // namespace native_ice::ui
