# Reference

Hand-written reference for all public CLI flags, JSON-RPC 2.0 methods and notifications, and C++20 exports in `native_ice_core`.

## CLI flags

Parsed by [`ParseBridgeArgs`](#parsebridgeargs) into [`BridgeOptions`](#bridgeoptions). Unknown flags are ignored for compatibility with FAF client launchers. See [Bridge](learn.md#bridge).

### --id

```text
--id <player_id>
```

Sets the local numeric player ID (`std::int64_t`, default `0`). Used in [Bridge](learn.md#bridge) and [Signalling](learn.md#signalling).

### --user-id

```text
--user-id <player_id>
```

Alias for `--id` for CLI compatibility with `java-ice-adapter`. See [Bridge](learn.md#bridge).

### --login

```text
--login <login>
```

Sets the local player login name (`std::string`, default `""`). Sent in `CreateLobby` over [GPGNet](learn.md#gpgnet).

### --user-name

```text
--user-name <login>
```

Alias for `--login` for CLI compatibility with `java-ice-adapter`. See [GPGNet](learn.md#gpgnet).

### --rpc-port

```text
--rpc-port <port>
```

Sets the TCP port for the [JSON-RPC](learn.md#json-rpc) server (`1..65535`; `0` binds an ephemeral port).

### --gpgnet-port

```text
--gpgnet-port <port>
```

Sets the TCP port for the [GPGNet](learn.md#gpgnet) server (`1..65535`; `0` binds an ephemeral port).

### --lobby-port

```text
--lobby-port <port>
```

Sets the local UDP **Lobby Port** (`1..65535`; `0` picks an OS ephemeral port, falling back to `20000..20999`). Used by [Peer Session](learn.md#peer-session).

### --force-relay

```text
--force-relay
```

Enables **Force Relay** mode so only TURN `relay` **Candidates** are exchanged during [Signalling](learn.md#signalling).

### --force-turn-relay

```text
--force-turn-relay
```

Alias for `--force-relay` for CLI compatibility with `java-ice-adapter`. See [Signalling](learn.md#signalling).

### --duplicate-ms

```text
--duplicate-ms <ms|off>
```

Delay in milliseconds (`0`–`500`, default `-1` / `off`) to send a second copy of each outgoing game UDP datagram over direct ICE links to reduce lockstep stalls on lossy networks. Disabled by default to avoid multiplying traffic (`4x`) when paired with engines that already perform packet duplication (e.g. `net_DuplicateGapMs`). Automatically disabled when the selected ICE pair uses a TURN `relay` candidate so relay servers are not loaded with duplicate traffic. Pass `-1` or `off` to disable explicitly. See [Peer Session](learn.md#peer-session).

### --bind-address

```text
--bind-address <ip>
```

Optional local IP address passed to [`IceAgent`](#iceagent) for ICE socket binding. See [Peer Session](learn.md#peer-session).

### --game-address

```text
--game-address <ip>
```

IPv4 address where Forged Alliance listens for UDP traffic (default `127.0.0.1`). See [Peer Session](learn.md#peer-session).

### --log-file

```text
--log-file <path>
```

Optional file path for [`Logger`](#logger) output in addition to `stderr`. See [Bridge](learn.md#bridge).

### --game-id

```text
--game-id <id>
```

Sets the numeric game ID (`std::int64_t`, default `0`) stored in [`BridgeOptions`](#bridgeoptions) and displayed in the diagnostics window title and tray tooltip for distinguishing multiple adapter instances. See [Bridge](learn.md#bridge).

### --info-window

```text
--info-window
```

Opens the unified Windows diagnostics window on startup (compatibility alias with `java-ice-adapter`). No-op on Linux where the UI backend is a headless stub. See [Bridge](learn.md#bridge).

### --debug-window

```text
--debug-window
```

Opens the unified Windows diagnostics window on startup (same behavior as [`--info-window`](#--info-window)). No-op on Linux. See [Bridge](learn.md#bridge).

### --delay-ui

```text
--delay-ui <ms>
```

Delays the initial window show by `ms` milliseconds (`0`–`60000`, default `0`) when [`--info-window`](#--info-window) or [`--debug-window`](#--debug-window) is set. See [Bridge](learn.md#bridge).

### --no-tray

```text
--no-tray
```

Disables the Windows system tray icon. Without [`--info-window`](#--info-window) or [`--debug-window`](#--debug-window), runs completely headless; combined with them, shows the diagnostics window without a tray icon. See [Bridge](learn.md#bridge).

### --version

```text
--version
```

Prints `juice-ice-adapter <version>` (from CMake `NATIVE_ICE_VERSION`, default `dev`; alias `-V`) to `stdout` and exits `0`. Does not change the JSON-RPC [`status`](#status) `"version"` field. See [Bridge](learn.md#bridge).

## JSON-RPC methods

Handled by [`RpcProtocol::HandleLine`](#rpcprotocol) over [JSON-RPC](learn.md#json-rpc). Requests return `{"jsonrpc":"2.0","id":<id>,"result":...}` or `"error"`.

### quit

```json
{"jsonrpc":"2.0","id":1,"method":"quit","params":[]}
```

Requests the [Bridge](learn.md#bridge) to stop its event loop. Returns `null`.

### hostGame

```json
{"jsonrpc":"2.0","id":1,"method":"hostGame","params":["<map>"]}
```

Instructs Forged Alliance to host `map` via [GPGNet](learn.md#gpgnet) `HostGame`. Returns `-32602` if `params[0]` is not a string.

### joinGame

```json
{"jsonrpc":"2.0","id":1,"method":"joinGame","params":["<login>", 1002]}
```

Creates or reuses a [Peer Session](learn.md#peer-session) as answerer (`offerer = false`) and sends `JoinGame` over [GPGNet](learn.md#gpgnet). Returns `-32602` on invalid parameters.

### connectToPeer

```json
{"jsonrpc":"2.0","id":1,"method":"connectToPeer","params":["<login>", 1002, true]}
```

Starts a [Peer Session](learn.md#peer-session) for `(login, id, offerer)` and queues `ConnectToPeer` over [GPGNet](learn.md#gpgnet) pointing at the session's local UDP loopback port.

### disconnectFromPeer

```json
{"jsonrpc":"2.0","id":1,"method":"disconnectFromPeer","params":[1002]}
```

Closes the [Peer Session](learn.md#peer-session) for `id` and sends `DisconnectFromPeer` over [GPGNet](learn.md#gpgnet).

### setLobbyInitMode

```json
{"jsonrpc":"2.0","id":1,"method":"setLobbyInitMode","params":["auto"]}
```

Sets the lobby init mode (`"auto"` -> `1`, otherwise `0`) sent in `CreateLobby` over [GPGNet](learn.md#gpgnet).

### setKeepSessionOnGameExit

```json
{"jsonrpc":"2.0","id":1,"method":"setKeepSessionOnGameExit","params":[30]}
```

Keeps active peer sessions and their local UDP ports alive for `seconds` (clamped to `[0, 86400]`) when the [GPGNet](learn.md#gpgnet) connection drops while `GameState` is `"Launching"`, allowing a restarted game to resume over the same `lobbyPort` and peer links. `0` (the default) closes peers immediately on exit.

### peerPorts

```json
{"jsonrpc":"2.0","id":1,"method":"peerPorts","params":[]}
```

Returns a JSON object `{"lobbyPort": <int>, "peers": {"<id>": <localUdpPort>, ...}}` with the adapter's lobby UDP port and each active [Peer Session](learn.md#peer-session)'s local UDP port.

### setIceServers

```json
{"jsonrpc":"2.0","id":1,"method":"setIceServers","params":[[...]]}
```

Stores STUN/TURN server definitions parsed via [`ParseIceServersJson`](#parseiceserversjson) for subsequent [Signalling](learn.md#signalling).

### iceMsg

```json
{"jsonrpc":"2.0","id":1,"method":"iceMsg","params":[1002, {"srcId":1002,"destId":1001,"ufrag":"...","password":"...","candidates":[]}]}
```

Delivers a remote [`CandidatesMessage`](#candidatesmessage) (JSON object or JSON-encoded string) to the [Peer Session](learn.md#peer-session) for `params[0]`. See [Signalling](learn.md#signalling).

### sendToGpgNet

```json
{"jsonrpc":"2.0","id":1,"method":"sendToGpgNet","params":["<header>", [...]]}
```

Encodes and sends an arbitrary [GPGNet](learn.md#gpgnet) message (`header` and optional `args` array) to the connected game client.

### status

```json
{"jsonrpc":"2.0","id":1,"method":"status","params":[]}
```

Returns a JSON-encoded string describing the [Bridge](learn.md#bridge) state (`lobby_port`, `ice_servers_size`, `gpgnet`, and `relays`, including `loc_cand_addr`, `loc_cand_type`, `rem_cand_addr`, and `rem_cand_type` per relay).

## JSON-RPC notifications

Emitted by [`RpcProtocol`](#rpcprotocol) over [JSON-RPC](learn.md#json-rpc) with no `id` field.

### onConnectionStateChanged

```json
{"jsonrpc":"2.0","method":"onConnectionStateChanged","params":["Connected"]}
```

Emitted when the [GPGNet](learn.md#gpgnet) game client connects (`"Connected"`) or disconnects (`"Disconnected"`).

### onGpgNetMessageReceived

```json
{"jsonrpc":"2.0","method":"onGpgNetMessageReceived","params":["GameState", ["Idle"]]}
```

Emitted when the [Bridge](learn.md#bridge) receives a [GPGNet](learn.md#gpgnet) frame from Forged Alliance.

### onIceMsg

```json
{"jsonrpc":"2.0","method":"onIceMsg","params":[1001, 1002, "{\"srcId\":1001,...}"]}
```

Emitted when a [Peer Session](learn.md#peer-session) finishes gathering local ICE candidates during [Signalling](learn.md#signalling), serialized as a JSON-encoded string.

### onIceConnectionStateChanged

```json
{"jsonrpc":"2.0","method":"onIceConnectionStateChanged","params":[1001, 1002, "CONNECTED"]}
```

Emitted when an [`IceAgent`](#iceagent) transitions between [`IceState`](#icestate) values. See [Peer Session](learn.md#peer-session).

### onConnected

```json
{"jsonrpc":"2.0","method":"onConnected","params":[1001, 1002, true]}
```

Emitted when a [Peer Session](learn.md#peer-session) confirms bidirectional connectivity via [Echo Packets](learn.md#peer-session) or disconnects (`false`).

## C++20 API (`native_ice_core`)

### BridgeOptions

```cpp
namespace native_ice::bridge {
  struct BridgeOptions {
    std::int64_t id = 0;
    std::int64_t gameId = 0;
    std::string login;
    std::uint16_t rpcPort = 0;
    std::uint16_t gpgnetPort = 0;
    std::uint16_t lobbyPort = 0;
    bool forceRelay = false;
    bool showVersion = false;
    int duplicateMs = -1;
    std::string bindAddress;
    std::string gameAddress = "127.0.0.1";
    std::string logPath;
    bool enableTray = true;
    bool showUiOnStart = false;
    int delayUiMs = 0;
  };
}
```

Configuration struct for [`Bridge`](#bridge). See [Bridge](learn.md#bridge).

### PeerSnapshot

```cpp
namespace native_ice::bridge {
  struct PeerSnapshot {
    std::int64_t remoteId = 0;
    std::string remoteLogin;
    bool offerer = false;
    netlink::IceState state = netlink::IceState::New;
    bool connected = false;
    bool usingRelay = false;
    bool duplicateActive = false;
    std::uint16_t localUdpPort = 0;
    std::int64_t rttMs = -1;
    std::int64_t lastActivityAgeMs = -1;
    std::uint32_t restartCount = 0;
    std::string lastRestartReason;
    std::uint64_t txPackets = 0;
    std::uint64_t txBytes = 0;
    std::uint64_t rxPackets = 0;
    std::uint64_t rxBytes = 0;
    std::uint64_t outboundDropped = 0;
    std::uint64_t dupDropped = 0;
    std::uint64_t dupSent = 0;
    std::string localCandAddr;
    std::string localCandType;
    std::string remoteCandAddr;
    std::string remoteCandType;
  };
}
```

Thread-safe value copy of one [`PeerSession`](#peersession)'s diagnostics state inside [`BridgeSnapshot`](#bridgesnapshot). See [Peer Session](learn.md#peer-session).

### BridgeSnapshot

```cpp
namespace native_ice::bridge {
  struct BridgeSnapshot {
    std::int64_t localId = 0;
    std::int64_t gameId = 0;
    std::string localLogin;
    std::uint16_t rpcPort = 0;
    bool rpcConnected = false;
    std::uint16_t gpgnetPort = 0;
    bool gpgnetConnected = false;
    std::uint16_t lobbyPort = 0;
    std::string gameState = "None";
    bool forceRelay = false;
    int duplicateMs = -1;
    std::int64_t sessionHoldRemainingSec = -1;
    std::size_t iceServersSize = 0;
    std::string logPath;
    std::vector<PeerSnapshot> peers;
  };
}
```

Thread-safe value copy of the [`Bridge`](#bridge) state returned by [`Bridge::Snapshot`](#bridge). See [Bridge](learn.md#bridge).

### ParseBridgeArgs

```cpp
namespace native_ice::bridge {
  BridgeOptions ParseBridgeArgs(int argc, char** argv);
}
```

Parses CLI flags into [`BridgeOptions`](#bridgeoptions). Unknown flags are skipped. See [Bridge](learn.md#bridge).

### Logger

```cpp
namespace native_ice::bridge {
  class Logger {
  public:
    explicit Logger(const std::string& path);
    ~Logger();
    void Write(const std::string& line);
  };
}
```

Thread-safe line logger writing to `stderr` and optionally appending to `path`. See [Bridge](learn.md#bridge).

### Bridge

```cpp
namespace native_ice::bridge {
  class Bridge {
  public:
    Bridge(BridgeOptions options, Logger& log);
    ~Bridge();
    bool Listen();
    int Run();
    void PollOnce();
    void RequestStop();
    void SetExternalStopFlag(const std::atomic<bool>* flag);
    void RequestReconnect(std::int64_t remoteId);
    void SetSnapshotEnabled(bool enabled);
    void SetFastSnapshot(bool fast);
    BridgeSnapshot Snapshot() const;
    bool IsStopped() const;
    std::uint16_t RpcPort() const;
    std::uint16_t GpgnetPort() const;
  };
}
```

Main coordinator owning TCP listeners and all [`PeerSession`](#peersession) instances. `Listen()` binds TCP ports and selects the **Lobby Port**; `Run()` drives an event-driven `poll`/`WSAPoll` loop with a wakeup channel and dynamic timeout until `RequestStop()`, while `PollOnce()` runs a single synchronous pass for tests. See [Bridge](learn.md#bridge).

### RpcCallbacks

```cpp
namespace native_ice::bridge {
  struct RpcCallbacks {
    std::function<void()> onQuit;
    std::function<void(const std::string& map)> onHostGame;
    std::function<void(const std::string& login, std::int64_t id)> onJoinGame;
    std::function<void(const std::string& login, std::int64_t id, bool offerer)> onConnectToPeer;
    std::function<void(std::int64_t id)> onDisconnectFromPeer;
    std::function<void(const std::string& mode)> onSetLobbyInitMode;
    std::function<void(const nlohmann::json& servers)> onSetIceServers;
    std::function<void(std::int64_t remoteId, const nlohmann::json& msg)> onIceMsg;
    std::function<void(const std::string& header, const nlohmann::json& args)> onSendToGpgNet;
    std::function<nlohmann::json()> onStatus;
  };
}
```

Callback table invoked by [`RpcProtocol::HandleLine`](#rpcprotocol). See [JSON-RPC](learn.md#json-rpc).

### RpcProtocol

```cpp
namespace native_ice::bridge {
  class RpcProtocol {
  public:
    void OnClientConnected();
    void OnClientDisconnected();
    void HandleLine(const std::string& line, const RpcCallbacks& cb);
    void Notify(const std::string& method, const nlohmann::json& params);
    std::vector<std::string> DrainOutgoing();
    void NotifyConnectionStateChanged(const std::string& state);
    void NotifyGpgNetMessageReceived(const std::string& header, const nlohmann::json& args);
    void NotifyIceMsg(std::int64_t localId, std::int64_t remoteId, const nlohmann::json& candidatesMsg);
    void NotifyIceConnectionStateChanged(std::int64_t localId, std::int64_t remoteId, const std::string& state);
    void NotifyConnected(std::int64_t localId, std::int64_t remoteId, bool connected);
  };
}
```

Stateless/queued JSON-RPC 2.0 line parser and notification formatter. Buffers notifications while disconnected and flushes them in `OnClientConnected()`. See [JSON-RPC](learn.md#json-rpc).

### GpgArg

```cpp
namespace native_ice::bridge {
  using GpgArg = std::variant<std::int32_t, std::string>;
}
```

Tagged argument value inside a [`GpgMessage`](#gpgmessage). See [GPGNet](learn.md#gpgnet).

### GpgMessage

```cpp
namespace native_ice::bridge {
  struct GpgMessage {
    std::string command;
    std::vector<GpgArg> args;
  };
}
```

Decoded or outgoing [GPGNet](learn.md#gpgnet) frame payload.

### GpgDecoder

```cpp
namespace native_ice::bridge {
  class GpgDecoder {
  public:
    void Feed(const std::uint8_t* data, std::size_t size);
    bool Pop(GpgMessage& out, bool* invalid = nullptr);
    std::size_t BufferedBytes() const;
  };
}
```

Incremental binary [GPGNet](learn.md#gpgnet) decoder. Sets `*invalid = true` and clears internal storage if a frame exceeds length limits (`1024` for command, `4096` arguments, `1 MiB` for strings, `4 MiB` total frame). `BufferedBytes()` reports unread bytes currently buffered. See [GPGNet](learn.md#gpgnet).

### EncodeGpgMessage

```cpp
namespace native_ice::bridge {
  std::vector<std::uint8_t> EncodeGpgMessage(const GpgMessage& msg);
}
```

Serializes a [`GpgMessage`](#gpgmessage) into little-endian [GPGNet](learn.md#gpgnet) wire bytes.

### PeerSessionCallbacks

```cpp
namespace native_ice::bridge {
  struct PeerSessionCallbacks {
    std::function<void(const netlink::CandidatesMessage& msg)> onLocalCandidates;
    std::function<void(netlink::IceState state)> onIceStateChanged;
    std::function<void(bool connected)> onConnectedChanged;
    std::function<void()> onWakeup;
    std::function<void(const std::string&)> onLog;
  };
}
```

Event callbacks emitted by [`PeerSession`](#peersession). See [Peer Session](learn.md#peer-session).

### PeerSession

```cpp
namespace native_ice::bridge {
  class PeerSession {
  public:
    PeerSession(
      std::int64_t localId,
      std::int64_t remoteId,
      std::string remoteLogin,
      bool offerer,
      bool forceRelay,
      std::string bindAddress,
      std::string gameAddress,
      std::uint16_t gameLobbyPort,
      PeerSessionCallbacks callbacks,
      int duplicateMs = -1
    );
    ~PeerSession();
    bool Start(const std::vector<netlink::IceServerConfig>& servers);
    void UpdateIceServers(const std::vector<netlink::IceServerConfig>& servers);
    void OnRemoteIceMsg(const netlink::CandidatesMessage& msg);
    void Tick(std::chrono::steady_clock::time_point now);
    void PollUdpToIce();
    std::optional<std::chrono::steady_clock::time_point> NextWakeup() const;
    std::uint16_t LocalUdpPort() const;
    SocketHandle UdpSocket() const;
    bool IsConnected() const;
    bool IsUsingRelay() const;
    bool IsDuplicateActive() const;
    netlink::IceState State() const;
    netlink::SelectedCandidatePair SelectedCandidates() const;
    std::int64_t RttMs() const;
    std::int64_t LastActivityAgeMs(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;
    std::uint32_t RestartCount() const;
    const char* LastRestartReason() const;
    std::uint64_t TxPackets() const;
    std::uint64_t TxBytes() const;
    std::uint64_t RxPackets() const;
    std::uint64_t RxBytes() const;
    std::uint64_t OutboundDropped() const;
    std::uint64_t DupDropped() const;
    std::uint64_t DupSent() const;
    std::int64_t RemoteId() const;
    const std::string& RemoteLogin() const;
    bool IsOfferer() const;
    bool Reconnect(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void Close();
  };
}
```

Pairs a local UDP loopback socket (`LocalUdpPort()`) with an [`IceAgent`](#iceagent) for one remote peer. Emits local candidates as soon as gathering finishes—or after `3.5 s` once at least one usable candidate is ready so an unreachable STUN/TURN server cannot stall handshakes—and re-checks [`IceAgent::IsUsingRelay`](#iceagent) on `IceState::Completed` so [`--duplicate-ms`](#--duplicate-ms) activates when a link upgrades from TURN `relay` to direct P2P. See [Peer Session](learn.md#peer-session).

### EncodeEchoPacket

```cpp
namespace native_ice::bridge {
  std::array<std::uint8_t, 9> EncodeEchoPacket(std::uint64_t timestampMs);
}
```

Builds a 9-byte **Echo Packet** (`'e'` / `0x65` prefix + big-endian `timestampMs`). See [Peer Session](learn.md#peer-session).

### IsEchoPacket

```cpp
namespace native_ice::bridge {
  bool IsEchoPacket(const std::uint8_t* data, std::size_t size);
}
```

Returns `true` when `size == 9` and `data[0] == 'e'` (`0x65`). Used to intercept **Echo Packets** before forwarding UDP payloads to the game. See [Peer Session](learn.md#peer-session).

### DecodeEchoPacket

```cpp
namespace native_ice::bridge {
  std::optional<std::uint64_t> DecodeEchoPacket(const std::uint8_t* data, std::size_t size);
}
```

Extracts the big-endian `timestampMs` from a 9-byte **Echo Packet**, returning `std::nullopt` if invalid. Used by offerer [`PeerSession`](#peersession) instances to compute `RttMs()`. See [Peer Session](learn.md#peer-session).

### IceState

```cpp
namespace native_ice::netlink {
  enum class IceState {
    New = 0,
    Checking,
    Connected,
    Completed,
    Failed,
    Disconnected
  };
}
```

Lifecycle states reported by [`IceAgent`](#iceagent). See [Peer Session](learn.md#peer-session).

### IceStateName

```cpp
namespace native_ice::netlink {
  const char* IceStateName(IceState state);
  void SetIceLogCallback(std::function<void(const std::string&)> cb);
  using DnsResolverFn = std::function<std::string(const std::string& host)>;
  void SetDnsResolverForTesting(DnsResolverFn resolver);
  void ClearDnsCacheForTesting();
}
```

Maps [`IceState`](#icestate) values to title-case strings (`"New"`, `"Checking"`, `"Connected"`, `"Completed"`, `"Failed"`, `"Disconnected"`), registers an optional `libjuice` log callback (`JUICE_LOG_LEVEL_WARN`), and exposes test hooks (`SetDnsResolverForTesting`, `ClearDnsCacheForTesting`) for overriding or resetting the internal DNS cache in unit tests. See [Peer Session](learn.md#peer-session).

### IceServerConfig

```cpp
namespace native_ice::netlink {
  struct IceServerConfig {
    std::string stunHost;
    std::uint16_t stunPort = 3478;
    std::string turnHost;
    std::uint16_t turnPort = 3478;
    std::string turnUsername;
    std::string turnPassword;
  };

  struct SelectedIceEndpoints {
    std::string stunHost;
    std::uint16_t stunPort = 3478;
    std::vector<IceServerConfig> turnServers;
  };

  SelectedIceEndpoints SelectIceEndpoints(const std::vector<IceServerConfig>& servers, bool forceRelay);
  void PrefetchIceServers(const std::vector<IceServerConfig>& servers);
}
```

STUN/TURN server configuration passed to [`IceAgent::Start`](#iceagent). `SelectIceEndpoints()` omits STUN when `forceRelay` is `true` and TURN servers are present, and falls back to the first TURN server as STUN when `forceRelay` is `false` and no explicit STUN is given. `PrefetchIceServers()` warms the non-blocking 300 s (`stale-if-error`) DNS cache in the background (invoked automatically on [`setIceServers`](#seticeservers)) so peer startup never blocks on `getaddrinfo`. See [Signalling](learn.md#signalling).

### IceAgentCallbacks

```cpp
namespace native_ice::netlink {
  struct IceAgentCallbacks {
    std::function<void(IceState state)> onStateChanged;
    std::function<void()> onGatheringDone;
    std::function<void(const std::uint8_t* data, std::size_t size)> onData;
  };
}
```

Callback table for [`IceAgent`](#iceagent). See [Peer Session](learn.md#peer-session).

### IceAgent

```cpp
namespace native_ice::netlink {
  class IceAgent {
  public:
    IceAgent(std::string bindAddress, IceAgentCallbacks callbacks);
    ~IceAgent();
    bool Start(const std::vector<IceServerConfig>& servers, bool forceRelay = false, bool controlling = true);
    bool SetRemoteDescription(const std::string& sdp);
    void SetRemoteGatheringDone();
    std::string LocalDescription() const;
    SelectedCandidatePair SelectedCandidates() const;
    bool IsUsingRelay() const;
    bool Send(const std::uint8_t* data, std::size_t size);
    void Close();
  };
}
```

RAII wrapper around `libjuice`'s `juice_agent_t`. `Start()` pre-initializes `libjuice`'s CRC32 lookup table via `std::call_once`, sets `ice_role` (`JUICE_ICE_ROLE_CONTROLLING` when `controlling` is `true`, `JUICE_ICE_ROLE_CONTROLLED` when `false`, matching RFC 8445 / `java-ice-adapter` offerer/answerer roles), resolves STUN/TURN hostnames through the non-blocking DNS cache, enables peer-request consent renewal (`consent_from_requests`) to survive asymmetric packet loss, and returns `false` (destroying the agent) if gathering fails. `Close()` (and `~IceAgent()`) sends a zero-lifetime TURN `Refresh` to release active TURN allocations before tearing down the socket. See [Peer Session](learn.md#peer-session).

### Candidate

```cpp
namespace native_ice::netlink {
  struct Candidate {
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
}
```

Single ICE **Candidate** record inside [`CandidatesMessage`](#candidatesmessage). See [Signalling](learn.md#signalling).

### CandidatesMessage

```cpp
namespace native_ice::netlink {
  struct CandidatesMessage {
    std::int64_t srcId = 0;
    std::int64_t destId = 0;
    std::string ufrag;
    std::string password;
    std::vector<Candidate> candidates;
  };
}
```

ICE credentials and **Candidates** exchanged between peers during [Signalling](learn.md#signalling).

### ParseCandidatesJson

```cpp
namespace native_ice::netlink {
  std::optional<CandidatesMessage> ParseCandidatesJson(const nlohmann::json& j);
}
```

Parses a JSON payload into [`CandidatesMessage`](#candidatesmessage), returning `std::nullopt` on invalid structure or invalid/empty ICE credentials (`ufrag`/`password`). Drops invalid candidates (bad ports, control chars, or whitespace) and caps candidate count at `256`. See [Signalling](learn.md#signalling).

### SerializeCandidatesJson

```cpp
namespace native_ice::netlink {
  nlohmann::json SerializeCandidatesJson(const CandidatesMessage& msg);
}
```

Serializes a [`CandidatesMessage`](#candidatesmessage) to JSON for [`onIceMsg`](#onicemsg). See [Signalling](learn.md#signalling).

### BuildRemoteSdp

```cpp
namespace native_ice::netlink {
  std::string BuildRemoteSdp(const CandidatesMessage& msg, bool forceRelay = false);
}
```

Formats a [`CandidatesMessage`](#candidatesmessage) into an SDP string for [`IceAgent::SetRemoteDescription`](#iceagent). Returns an empty string if `ufrag`/`password` contain invalid characters, drops invalid candidates (bad ports, control chars, or whitespace), caps output at `256` candidates, and drops non-`relay` candidates when `forceRelay` is `true`. See [Signalling](learn.md#signalling).

### ParseLocalSdp

```cpp
namespace native_ice::netlink {
  std::optional<CandidatesMessage> ParseLocalSdp(
    std::int64_t srcId,
    std::int64_t destId,
    const std::string& sdp,
    bool forceRelay = false
  );
}
```

Extracts `ufrag`, `password`, and [`Candidate`](#candidate) entries from [`IceAgent::LocalDescription`](#iceagent). Drops non-`relay` candidates when `forceRelay` is `true`. See [Signalling](learn.md#signalling).

### ParseIceServersJson

```cpp
namespace native_ice::netlink {
  std::vector<IceServerConfig> ParseIceServersJson(
    const nlohmann::json& serversArray,
    std::size_t* dedupedCount = nullptr
  );
}
```

Parses STUN/TURN URLs and credentials from a JSON array into [`IceServerConfig`](#iceserverconfig) records. Skips unsupported `turns:`, `stuns:`, and non-UDP `?transport=` URLs (e.g. `transport=tcp`). Deduplicates entries preserving first-seen order (STUN by case-insensitive host + port; TURN by case-insensitive host + port + credentials) and optionally reports the number removed via `dedupedCount`. See [Signalling](learn.md#signalling).


## Java ICE Adapter compatibility

Wire and lifecycle rules required for drop-in parity with `faf-ice-adapter.jar` and `downlords-faf-client`:

- **JSON-string payloads:** `status` (`result`) and `onIceMsg` (`params[2]`) are serialized as JSON-encoded strings on the wire; `iceMsg` (`params[1]`) accepts both a JSON object and a JSON-encoded string.
- **Candidate telemetry in `status`:** Each entry in `relays[].ice` reports `loc_cand_addr`, `loc_cand_type`, `rem_cand_addr`, and `rem_cand_type` (`host`, `srflx`, `prflx`, `relay`, or `""` before selection).
- **Peer & GPGNet lifecycle:** Disconnecting or replacing an active GPGNet client closes all peers and emits `onConnected(localId, remoteId, false)` and `onIceConnectionStateChanged(..., "Disconnected")`. Disconnecting a peer via `disconnectFromPeer` emits the same down notifications when applicable.
- **Session hold on game exit:** When `setKeepSessionOnGameExit(seconds)` is set to `> 0` and GPGNet disconnects while `GameState` is `"Launching"` with active peers, peers and `lobbyPort` are retained until a new game connects or the timeout expires (and `peerPorts()` exposes those ports as a JSON object).
- **RPC disconnect:** Closing or failing the RPC client stops the adapter unless a GPGNet game is in an active match (`mGpgClient != kInvalidSocket` and `GameState` is `"Launching"`, or a session hold is active).
