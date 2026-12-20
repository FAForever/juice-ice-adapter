#include "ui/DiagnosticsView.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace native_ice::ui
{
  namespace
  {
    constexpr std::int64_t kStaleActivityMs = 3000;
    constexpr std::int64_t kHighRttMs = 150;
    constexpr std::size_t kMaxTrayTooltipChars = 127;
  } // namespace

  PeerSeverity ClassifyPeerSeverity(const bridge::PeerSnapshot& peer)
  {
    if (peer.state == netlink::IceState::Failed || peer.state == netlink::IceState::Disconnected) {
      return PeerSeverity::Error;
    }
    if (peer.connected && peer.lastActivityAgeMs > kStaleActivityMs) {
      return PeerSeverity::Error;
    }
    if (!peer.connected) {
      return PeerSeverity::Warning;
    }
    if (peer.usingRelay || (peer.rttMs >= 0 && peer.rttMs > kHighRttMs)) {
      return PeerSeverity::Warning;
    }
    return PeerSeverity::Normal;
  }

  void SortPeers(std::vector<bridge::PeerSnapshot>& peers)
  {
    std::sort(peers.begin(), peers.end(), [](const bridge::PeerSnapshot& a, const bridge::PeerSnapshot& b) {
      const int sevA = static_cast<int>(ClassifyPeerSeverity(a));
      const int sevB = static_cast<int>(ClassifyPeerSeverity(b));
      if (sevA != sevB) {
        return sevA > sevB;
      }
      return a.remoteId < b.remoteId;
    });
  }

  std::string FormatBytes(std::uint64_t bytes)
  {
    char buf[64]{};
    if (bytes < 1024) {
      std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ull * 1024ull) {
      std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else if (bytes < 1024ull * 1024ull * 1024ull) {
      std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
      std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
  }

  std::string FormatTraffic(std::uint64_t packets, std::uint64_t bytes)
  {
    return std::to_string(packets) + " / " + FormatBytes(bytes);
  }

  std::string FormatCandidate(const std::string& addr, const std::string& type)
  {
    if (addr.empty() && type.empty()) {
      return "\xE2\x80\x94";
    }
    if (type.empty()) {
      return addr;
    }
    if (addr.empty()) {
      return type;
    }
    return addr + " (" + type + ")";
  }

  std::string FormatRtt(const bridge::PeerSnapshot& peer)
  {
    if (!peer.offerer) {
      return "n/a (ans)";
    }
    if (peer.rttMs >= 0) {
      return std::to_string(peer.rttMs) + " ms";
    }
    return "\xE2\x80\x94";
  }

  std::string FormatAge(std::int64_t ageMs)
  {
    if (ageMs < 0) {
      return "\xE2\x80\x94";
    }
    if (ageMs < 1000) {
      return std::to_string(ageMs) + " ms";
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f s", static_cast<double>(ageMs) / 1000.0);
    return buf;
  }

  std::string FormatRestarts(const bridge::PeerSnapshot& peer)
  {
    if (peer.restartCount == 0) {
      return "0";
    }
    if (peer.lastRestartReason.empty()) {
      return std::to_string(peer.restartCount);
    }
    return std::to_string(peer.restartCount) + " (" + peer.lastRestartReason + ")";
  }

  std::string FormatDrops(const bridge::PeerSnapshot& peer)
  {
    const std::uint64_t total = peer.outboundDropped + peer.dupDropped;
    if (total == 0) {
      return "0";
    }
    return std::to_string(peer.outboundDropped) + " / " + std::to_string(peer.dupDropped);
  }

  std::string FormatDuplicateStatus(const bridge::BridgeSnapshot& snap)
  {
    if (snap.duplicateMs < 0) {
      return "off";
    }
    std::uint64_t totalDupSent = 0;
    bool anyActive = false;
    bool anyConnected = false;
    for (const auto& peer : snap.peers) {
      totalDupSent += peer.dupSent;
      if (peer.connected) {
        anyConnected = true;
      }
      if (peer.duplicateActive) {
        anyActive = true;
      }
    }
    std::ostringstream out;
    out << snap.duplicateMs << " ms";
    if (snap.forceRelay) {
      out << " (off: force relay)";
    } else if (anyActive) {
      out << " (active, " << totalDupSent << " sent)";
    } else if (anyConnected) {
      out << " (paused on relay)";
    }
    return out.str();
  }

  std::string FormatWindowTitle(const bridge::BridgeSnapshot& snap)
  {
    std::string user = snap.localLogin.empty() ? "-" : snap.localLogin;
    std::string title = "FAF ICE - " + user + " (" + std::to_string(snap.localId) + ")";
    if (snap.gameId != 0) {
      title += " [game " + std::to_string(snap.gameId) + "]";
    }
    return title;
  }

  std::string FormatTrayTooltip(const bridge::BridgeSnapshot& snap)
  {
    std::size_t connectedCount = 0;
    std::size_t relayCount = 0;
    std::size_t failedCount = 0;
    for (const auto& peer : snap.peers) {
      const bool isFailed = (peer.state == netlink::IceState::Failed || peer.state == netlink::IceState::Disconnected);
      const bool isStale = (peer.connected && peer.lastActivityAgeMs > kStaleActivityMs);
      if (isFailed || isStale) {
        ++failedCount;
      } else if (peer.connected) {
        ++connectedCount;
        if (peer.usingRelay) {
          ++relayCount;
        }
      }
    }
    std::string user = snap.localLogin.empty() ? "-" : snap.localLogin;
    std::ostringstream out;
    out << "FAF ICE: " << user << " (" << snap.localId << ")";
    if (snap.gameId != 0) {
      out << " #" << snap.gameId;
    }
    if (!snap.peers.empty()) {
      out << " - " << connectedCount << "/" << snap.peers.size() << " ok";
      if (relayCount > 0) {
        out << ", " << relayCount << " relay";
      }
      if (failedCount > 0) {
        out << ", " << failedCount << " fail";
      }
    } else if (snap.sessionHoldRemainingSec >= 0) {
      out << " - hold " << snap.sessionHoldRemainingSec << "s";
    }
    std::string text = out.str();
    if (text.size() > kMaxTrayTooltipChars) {
      std::size_t cut = kMaxTrayTooltipChars;
      while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
      }
      text.resize(cut);
    }
    return text;
  }

  std::string FormatHeaderText(const bridge::BridgeSnapshot& snap)
  {
    std::ostringstream hdr;
    hdr << "User: " << (snap.localLogin.empty() ? "-" : snap.localLogin)
        << " (" << snap.localId << ")";
    if (snap.gameId != 0) {
      hdr << "    Game: " << snap.gameId;
    }
    if (snap.forceRelay) {
      hdr << "    [FORCE RELAY]";
    }
    hdr << "    Dup: " << FormatDuplicateStatus(snap)
        << "    ICE Servers: " << snap.iceServersSize;
    if (snap.sessionHoldRemainingSec >= 0) {
      hdr << "    Session hold: " << snap.sessionHoldRemainingSec << " s";
    }
    hdr << "\r\n";
    hdr << "RPC: " << snap.rpcPort << (snap.rpcConnected ? " (connected)" : " (waiting)")
        << "    GPGNet: " << snap.gpgnetPort << (snap.gpgnetConnected ? " (connected)" : " (waiting)")
        << "    Lobby UDP: " << snap.lobbyPort
        << "    GameState: " << snap.gameState;
    return hdr.str();
  }
} // namespace native_ice::ui
