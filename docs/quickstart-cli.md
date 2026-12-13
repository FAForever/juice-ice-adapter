# Quick start: CLI Bridge

Start a working [Bridge](learn.md#bridge) process that accepts [JSON-RPC](learn.md#json-rpc) commands and [GPGNet](learn.md#gpgnet) game connections.

## 1. Get the binary

Download the standalone binary for your platform from [GitHub Releases](https://github.com/FAForever/juice-ice-adapter/releases), or build it from source following the [Build instructions](../README.md#build).

## 2. Start the Bridge

Launch `juice-ice-adapter` with player identity and port flags ([`--id`](reference.md#--id), [`--login`](reference.md#--login), [`--rpc-port`](reference.md#--rpc-port), [`--gpgnet-port`](reference.md#--gpgnet-port)):

```powershell
.\juice-ice-adapter.exe `
  --id 1001 `
  --login "Alice" `
  --rpc-port 7236 `
  --gpgnet-port 7237
```

## 3. Query status over JSON-RPC

Connect a TCP client to `127.0.0.1:7236` and send a [`status`](reference.md#status) request terminated by `\n`:

```json
{"jsonrpc":"2.0","id":1,"method":"status","params":[]}
```

The [Bridge](learn.md#bridge) replies with its active ports, [Lobby Port](learn.md#peer-session), and connected [Peer Sessions](learn.md#peer-session):

```json
{"id":1,"jsonrpc":"2.0","result":{"gpgnet":{"connected":false,"game_state":"None","port":7237},"ice_servers_count":0,"id":1001,"lobby_port":20000,"login":"Alice","relays":[]}}
```

## Complete workflow

```powershell
.\juice-ice-adapter.exe --id 1001 --login "Alice" --rpc-port 7236 --gpgnet-port 7237
# Then send {"jsonrpc":"2.0","id":1,"method":"status","params":[]} to 127.0.0.1:7236
```
