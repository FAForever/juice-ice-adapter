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

    bool IsPeerFailed(const bridge::PeerSnapshot& peer)
    {
      return peer.state == netlink::IceState::Failed || peer.state == netlink::IceState::Disconnected;
    }

    bool IsPeerStale(const bridge::PeerSnapshot& peer)
    {
      return peer.connected && peer.lastActivityAgeMs > kStaleActivityMs;
    }

    struct PeerSummary
    {
      std::size_t ok = 0;
      std::size_t relay = 0;
      std::size_t fail = 0;
      std::size_t connecting = 0;
    };

    PeerSummary SummarizePeers(const bridge::BridgeSnapshot& snap)
    {
      PeerSummary s;
      for (const auto& peer : snap.peers) {
        if (IsPeerFailed(peer) || IsPeerStale(peer)) {
          ++s.fail;
        } else if (peer.connected) {
          ++s.ok;
          if (peer.usingRelay) {
            ++s.relay;
          }
        } else {
          ++s.connecting;
        }
      }
      return s;
    }
  } // namespace

  PeerSeverity ClassifyPeerSeverity(const bridge::PeerSnapshot& peer)
  {
    if (IsPeerFailed(peer) || IsPeerStale(peer)) {
      return PeerSeverity::Error;
    }
    if (!peer.connected) {
      return PeerSeverity::Warning;
    }
    if (peer.usingRelay || (peer.rttMs >= 0 && peer.rttMs > kHighRttMs)) {
      return PeerSeverity::Warning;
    }
    if (peer.outboundDropped > 0 || peer.dupDropped > 0) {
      return PeerSeverity::Warning;
    }
    return PeerSeverity::Normal;
  }

  PeerSeverity ClassifyCellSeverity(const bridge::PeerSnapshot& peer, PeerColumn col)
  {
    switch (col) {
      case PeerColumn::State:
        if (IsPeerFailed(peer)) {
          return PeerSeverity::Error;
        }
        return peer.connected ? PeerSeverity::Normal : PeerSeverity::Warning;
      case PeerColumn::Path:
        return (peer.connected && peer.usingRelay) ? PeerSeverity::Warning : PeerSeverity::Normal;
      case PeerColumn::Rtt:
        return (peer.rttMs >= 0 && peer.rttMs > kHighRttMs) ? PeerSeverity::Warning : PeerSeverity::Normal;
      case PeerColumn::Age:
        return IsPeerStale(peer) ? PeerSeverity::Error : PeerSeverity::Normal;
      case PeerColumn::Drops:
        return (peer.outboundDropped > 0 || peer.dupDropped > 0) ? PeerSeverity::Warning : PeerSeverity::Normal;
      case PeerColumn::Restarts:
        return peer.restartCount > 0 ? PeerSeverity::Warning : PeerSeverity::Normal;
      default:
        return PeerSeverity::Normal;
    }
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

  std::string FormatPeerTooltip(const bridge::PeerSnapshot& peer)
  {
    std::ostringstream out;
    out << (peer.remoteLogin.empty() ? "-" : peer.remoteLogin)
        << " (" << peer.remoteId << ") — "
        << (peer.offerer ? "Offerer" : "Answerer (waits for remote offer)")
        << "\r\nState: " << netlink::IceStateName(peer.state)
        << "  RTT: " << FormatRtt(peer)
        << "  Age: " << FormatAge(peer.lastActivityAgeMs)
        << "\r\nLocal: " << FormatCandidate(peer.localCandAddr, peer.localCandType)
        << "\r\nRemote: " << FormatCandidate(peer.remoteCandAddr, peer.remoteCandType)
        << "\r\nDup sent: " << peer.dupSent
        << "  Drops (out/dup): " << peer.outboundDropped << " / " << peer.dupDropped
        << "\r\nRestarts: " << FormatRestarts(peer);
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
    const auto s = SummarizePeers(snap);
    std::string user = snap.localLogin.empty() ? "-" : snap.localLogin;
    std::ostringstream out;
    out << "FAF ICE: " << user << " (" << snap.localId << ")";
    if (snap.gameId != 0) {
      out << " #" << snap.gameId;
    }
    if (!snap.peers.empty()) {
      if (s.ok == 0 && s.fail == 0 && s.connecting > 0) {
        out << " - 0/" << snap.peers.size() << " connecting";
      } else {
        out << " - " << s.ok << "/" << snap.peers.size() << " ok";
        if (s.relay > 0) {
          out << ", " << s.relay << " relay";
        }
        if (s.fail > 0) {
          out << ", " << s.fail << " fail";
        }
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

  std::string FormatHeaderText(
    const bridge::BridgeSnapshot& snap,
    const std::string& updatedTime
  )
  {
    const auto s = SummarizePeers(snap);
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
    if (!snap.peers.empty()) {
      hdr << "    Peers: " << s.ok << "/" << snap.peers.size() << " ok";
      if (s.relay > 0) {
        hdr << ", " << s.relay << " relay";
      }
      if (s.fail > 0) {
        hdr << ", " << s.fail << " fail";
      }
    }
    if (!updatedTime.empty()) {
      hdr << "    Updated: " << updatedTime;
    }
    return hdr.str();
  }
} // namespace native_ice::ui
