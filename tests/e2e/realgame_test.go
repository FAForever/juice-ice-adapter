package e2e

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

func startRealGameProcess(
	t *testing.T,
	ctx context.Context,
	exe string,
	gpgPort int,
	team int,
	faction int,
	startSpot int,
	color int,
	logPath string,
) *exec.Cmd {
	t.Helper()
	initFile := "init_faf.lua"
	if v := os.Getenv("FAF_GAME_INIT"); v != "" {
		initFile = v
	}
	args := []string{
		"/init", initFile,
		"/gpgnet", fmt.Sprintf("127.0.0.1:%d", gpgPort),
		"/players", "2",
		"/team", fmt.Sprintf("%d", team),
		"/faction", fmt.Sprintf("%d", faction),
		"/startspot", fmt.Sprintf("%d", startSpot),
		"/color", fmt.Sprintf("%d", color),
		"/mean", "1500",
		"/deviation", "500",
		"/nomovie",
		"/nobugreport",
		"/nosound",
		"/RunWithTheWind",
		"/log", logPath,
	}
	if prefs := os.Getenv("FAF_GAME_PREFS"); prefs != "" {
		args = append(args, "/prefs", prefs)
	}
	if size := os.Getenv("FAF_GAME_SIZE"); size != "" {
		parts := strings.Fields(size)
		if len(parts) == 2 {
			args = append(args, "/size", parts[0], parts[1])
		}
	} else {
		args = append(args, "/windowed", "800", "600")
	}
	cmd := exec.CommandContext(ctx, exe, args...)
	cmd.Dir = filepath.Dir(exe)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start game %s: %v", exe, err)
	}
	t.Cleanup(func() {
		if cmd.Process != nil {
			_ = cmd.Process.Kill()
			_ = cmd.Wait()
		}
	})
	return cmd
}

type realGameState struct {
	mu       sync.Mutex
	states   []string
	iceQueue []iceEnvelope
}

func (s *realGameState) hasState(want string) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, st := range s.states {
		if st == want {
			return true
		}
	}
	return false
}

func TestRealGameJarVsJuice(t *testing.T) {
	if testing.Short() {
		t.Skip("skipping real-game test in -short mode")
	}
	gameExeA := os.Getenv("FAF_GAME_EXE")
	if gameExeA == "" {
		t.Skip("FAF_GAME_EXE not set; skipping real-game test")
	}
	gameExeB := os.Getenv("FAF_GAME_EXE_B")
	if gameExeB == "" {
		gameExeB = gameExeA
	}

	hold := 30 * time.Second
	if v := os.Getenv("FAF_REALGAME_HOLD"); v != "" {
		if d, err := time.ParseDuration(v); err == nil && d > 0 {
			hold = d
		}
	}

	rec := NewMetricsRecorder("RealGameJarVsJuice")
	defer rec.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Minute+hold)
	defer cancel()

	var stateA, stateB realGameState
	var pA, pB *playerHarness

	makeHandler := func(uid int64, adapterName string, st *realGameState, peerState *realGameState) func(RpcMessage) {
		return func(msg RpcMessage) {
			switch msg.Method {
			case "onGpgNetMessageReceived":
				if len(msg.Params) < 2 {
					return
				}
				var cmdName string
				_ = json.Unmarshal(msg.Params[0], &cmdName)
				var args []any
				_ = json.Unmarshal(msg.Params[1], &args)
				rec.Record("gpgnet", uid, adapterName, map[string]any{"cmd": cmdName, "args": args}, 0)
				if cmdName == "GameState" && len(args) > 0 {
					gs := fmt.Sprint(args[0])
					st.mu.Lock()
					st.states = append(st.states, gs)
					st.mu.Unlock()
					t.Logf("Player %d (%s) GameState -> %s", uid, adapterName, gs)
				}
			case "onIceConnectionStateChanged":
				var args []any
				for _, p := range msg.Params {
					var v any
					_ = json.Unmarshal(p, &v)
					args = append(args, v)
				}
				rec.Record("ice_state", uid, adapterName, args, 0)
			case "onConnected":
				var remoteID int64
				var conn bool
				if len(msg.Params) >= 3 {
					_ = json.Unmarshal(msg.Params[1], &remoteID)
					_ = json.Unmarshal(msg.Params[2], &conn)
				}
				val := 0.0
				if conn {
					val = 1.0
				}
				rec.Record("connected", uid, adapterName, map[string]any{"remote": remoteID, "connected": conn}, val)
			case "onIceMsg":
				if len(msg.Params) >= 3 && peerState != nil {
					peerState.mu.Lock()
					peerState.iceQueue = append(peerState.iceQueue, iceEnvelope{remoteID: uid, payload: msg.Params[2]})
					peerState.mu.Unlock()
				}
			}
		}
	}

	// Note: startPlayerAdapter registers its own onNotify; for real-game we reuse it for ICE/connected
	// and also start the game processes directly after setLobbyInitMode("auto").
	pA = startPlayerAdapter(t, ctx, kindJar, 1, "Alpha", false, func(_ int64, payload json.RawMessage) {
		stateB.mu.Lock()
		stateB.iceQueue = append(stateB.iceQueue, iceEnvelope{remoteID: 1, payload: payload})
		stateB.mu.Unlock()
	})
	pB = startPlayerAdapter(t, ctx, kindJuice, 2, "Bravo", false, func(_ int64, payload json.RawMessage) {
		stateA.mu.Lock()
		stateA.iceQueue = append(stateA.iceQueue, iceEnvelope{remoteID: 2, payload: payload})
		stateA.mu.Unlock()
	})
	pA.rpc.SetOnNotify(makeHandler(1, "jar", &stateA, &stateB))
	pB.rpc.SetOnNotify(makeHandler(2, "juice", &stateB, &stateA))

	if _, err := pA.rpc.Call("setLobbyInitMode", "auto"); err != nil {
		t.Fatal(err)
	}
	if _, err := pB.rpc.Call("setLobbyInitMode", "auto"); err != nil {
		t.Fatal(err)
	}

	logDir := t.TempDir()
	if mdir := os.Getenv("JUICE_METRICS_DIR"); mdir != "" {
		logDir = mdir
	}
	logA := filepath.Join(logDir, "realgame-1-jar.log")
	logB := filepath.Join(logDir, "realgame-2-juice.log")

	startRealGameProcess(t, ctx, gameExeA, pA.gpgPort, 1, 1, 1, 1, logA)
	startRealGameProcess(t, ctx, gameExeB, pB.gpgPort, 2, 2, 2, 2, logB)

	lobbyDeadline := time.Now().Add(90 * time.Second)
	for time.Now().Before(lobbyDeadline) {
		if stateA.hasState("Lobby") && stateB.hasState("Lobby") {
			break
		}
		time.Sleep(200 * time.Millisecond)
	}
	if !stateA.hasState("Lobby") || !stateB.hasState("Lobby") {
		t.Fatalf("games did not reach Lobby (A=%v, B=%v)", stateA.states, stateB.states)
	}

	if _, err := pA.rpc.Call("hostGame", "SCMP_009"); err != nil {
		t.Fatal(err)
	}
	if _, err := pA.rpc.Call("connectToPeer", pB.login, pB.uid, true); err != nil {
		t.Fatal(err)
	}
	if _, err := pB.rpc.Call("joinGame", pA.login, pA.uid); err != nil {
		t.Fatal(err)
	}

	pumpDone := make(chan struct{})
	go func() {
		defer close(pumpDone)
		nextStatus := time.Now()
		for {
			select {
			case <-ctx.Done():
				return
			default:
			}
			for _, pair := range []struct {
				p  *playerHarness
				st *realGameState
			}{
				{pA, &stateA},
				{pB, &stateB},
			} {
				pair.st.mu.Lock()
				q := pair.st.iceQueue
				pair.st.iceQueue = nil
				pair.st.mu.Unlock()
				for _, env := range q {
					var payloadStr string
					if len(env.payload) > 0 && env.payload[0] == '"' {
						_ = json.Unmarshal(env.payload, &payloadStr)
					} else {
						payloadStr = string(env.payload)
					}
					_, _ = pair.p.rpc.Call("iceMsg", env.remoteID, payloadStr)
				}
			}
			if time.Now().After(nextStatus) {
				nextStatus = time.Now().Add(2 * time.Second)
				for _, p := range []*playerHarness{pA, pB} {
					if resp, err := p.rpc.Call("status"); err == nil {
						var stObj any
						_ = json.Unmarshal(resp.Result, &stObj)
						rec.Record("status", p.uid, string(p.kind), stObj, 0)
					}
				}
			}
			time.Sleep(50 * time.Millisecond)
		}
	}()

	launchDeadline := time.Now().Add(90 * time.Second)
	for time.Now().Before(launchDeadline) {
		if stateA.hasState("Launching") && stateB.hasState("Launching") {
			break
		}
		time.Sleep(250 * time.Millisecond)
	}
	if !stateA.hasState("Launching") || !stateB.hasState("Launching") {
		t.Fatalf("games did not reach Launching (A=%v, B=%v)", stateA.states, stateB.states)
	}

	t.Logf("Both games launched! Holding real simulation for %s...", hold)
	time.Sleep(hold)

	for _, lp := range []string{logA, logB} {
		data, err := os.ReadFile(lp)
		if err != nil {
			t.Logf("could not read game log %s: %v", lp, err)
			continue
		}
		text := string(data)
		for _, bad := range []string{"LOBBY: lost connection", "host disconnected", "we've been ejected", "DESYNC", "desynced"} {
			if strings.Contains(text, bad) {
				t.Fatalf("unexpected error %q in %s", bad, lp)
			}
		}
	}

	rec.Record("summary", 0, "", map[string]any{
		"hold_seconds": hold.Seconds(),
		"game_a":       filepath.Base(gameExeA),
		"game_b":       filepath.Base(gameExeB),
		"launched":     true,
	}, hold.Seconds())

	_, _ = pA.rpc.Call("quit")
	_, _ = pB.rpc.Call("quit")
	cancel()
	<-pumpDone
}

func TestRealGameJuiceDuplicateMsUnderLoss(t *testing.T) {
	if testing.Short() {
		t.Skip("skipping real-game test in -short mode")
	}
	gameExe := os.Getenv("FAF_GAME_EXE")
	if gameExe == "" {
		t.Skip("FAF_GAME_EXE not set; skipping real-game duplicate-ms test")
	}
	t.Setenv("JUICE_E2E_DUPLICATE_MS", "20")

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Minute)
	defer cancel()

	proxy, err := StartImpairProxy(ctx)
	if err != nil {
		t.Fatalf("StartImpairProxy: %v", err)
	}
	defer proxy.Close()
	proxy.SetConfig(ImpairConfig{
		Latency: 50 * time.Millisecond,
		Jitter:  15 * time.Millisecond,
		Loss:    0.05,
	})

	var stateA, stateB realGameState
	var pA, pB *playerHarness

	makeHandler := func(uid int64, st *realGameState, peerState *realGameState, fromA bool) func(RpcMessage) {
		return func(msg RpcMessage) {
			switch msg.Method {
			case "onGpgNetMessageReceived":
				if len(msg.Params) < 2 {
					return
				}
				var cmdName string
				_ = json.Unmarshal(msg.Params[0], &cmdName)
				var args []any
				_ = json.Unmarshal(msg.Params[1], &args)
				if cmdName == "GameState" && len(args) > 0 {
					gs := fmt.Sprint(args[0])
					st.mu.Lock()
					st.states = append(st.states, gs)
					st.mu.Unlock()
					t.Logf("Player %d (juice --duplicate-ms 20) GameState -> %s", uid, gs)
				}
			case "onIceMsg":
				if len(msg.Params) >= 3 && peerState != nil {
					rewritten := proxy.RewriteCandidatesForPeer(fromA, msg.Params[2])
					peerState.mu.Lock()
					peerState.iceQueue = append(peerState.iceQueue, iceEnvelope{remoteID: uid, payload: rewritten})
					peerState.mu.Unlock()
				}
			}
		}
	}

	pA = startPlayerAdapter(t, ctx, kindJuice, 1, "Alpha", false, func(_ int64, payload json.RawMessage) {
		rewritten := proxy.RewriteCandidatesForPeer(true, payload)
		stateB.mu.Lock()
		stateB.iceQueue = append(stateB.iceQueue, iceEnvelope{remoteID: 1, payload: rewritten})
		stateB.mu.Unlock()
	})
	pB = startPlayerAdapter(t, ctx, kindJuice, 2, "Bravo", false, func(_ int64, payload json.RawMessage) {
		rewritten := proxy.RewriteCandidatesForPeer(false, payload)
		stateA.mu.Lock()
		stateA.iceQueue = append(stateA.iceQueue, iceEnvelope{remoteID: 2, payload: rewritten})
		stateA.mu.Unlock()
	})
	pA.rpc.SetOnNotify(makeHandler(1, &stateA, &stateB, true))
	pB.rpc.SetOnNotify(makeHandler(2, &stateB, &stateA, false))

	if _, err := pA.rpc.Call("setLobbyInitMode", "auto"); err != nil {
		t.Fatalf("pA setLobbyInitMode: %v", err)
	}
	if _, err := pB.rpc.Call("setLobbyInitMode", "auto"); err != nil {
		t.Fatalf("pB setLobbyInitMode: %v", err)
	}

	logDir := t.TempDir()
	logA := filepath.Join(logDir, "realgame-dup-1.log")
	logB := filepath.Join(logDir, "realgame-dup-2.log")
	startRealGameProcess(t, ctx, gameExe, pA.gpgPort, 1, 1, 1, 1, logA)
	startRealGameProcess(t, ctx, gameExe, pB.gpgPort, 2, 2, 2, 2, logB)

	lobbyDeadline := time.Now().Add(90 * time.Second)
	for time.Now().Before(lobbyDeadline) && (!stateA.hasState("Lobby") || !stateB.hasState("Lobby")) {
		time.Sleep(200 * time.Millisecond)
	}
	if !stateA.hasState("Lobby") || !stateB.hasState("Lobby") {
		t.Fatalf("games did not reach Lobby (A=%v, B=%v)", stateA.states, stateB.states)
	}

	if _, err := pA.rpc.Call("hostGame", "SCMP_009"); err != nil {
		t.Fatalf("hostGame: %v", err)
	}
	if _, err := pA.rpc.Call("connectToPeer", pB.login, pB.uid, true); err != nil {
		t.Fatalf("connectToPeer: %v", err)
	}
	if _, err := pB.rpc.Call("joinGame", pA.login, pA.uid); err != nil {
		t.Fatalf("joinGame: %v", err)
	}

	pumpDone := make(chan struct{})
	go func() {
		defer close(pumpDone)
		for {
			select {
			case <-ctx.Done():
				return
			default:
			}
			for _, pair := range []struct {
				p  *playerHarness
				st *realGameState
			}{{pA, &stateA}, {pB, &stateB}} {
				pair.st.mu.Lock()
				q := pair.st.iceQueue
				pair.st.iceQueue = nil
				pair.st.mu.Unlock()
				for _, env := range q {
					var payloadStr string
					if len(env.payload) > 0 && env.payload[0] == '"' {
						_ = json.Unmarshal(env.payload, &payloadStr)
					} else {
						payloadStr = string(env.payload)
					}
					_, _ = pair.p.rpc.Call("iceMsg", env.remoteID, payloadStr)
				}
			}
			time.Sleep(50 * time.Millisecond)
		}
	}()

	launchDeadline := time.Now().Add(90 * time.Second)
	for time.Now().Before(launchDeadline) && (!stateA.hasState("Launching") || !stateB.hasState("Launching")) {
		time.Sleep(250 * time.Millisecond)
	}
	if !stateA.hasState("Launching") || !stateB.hasState("Launching") {
		t.Fatalf("games did not reach Launching (A=%v, B=%v)", stateA.states, stateB.states)
	}

	t.Log("Both real games launched under 5% loss with --duplicate-ms 20; holding 15s...")
	time.Sleep(15 * time.Second)

	rec := NewMetricsRecorder("RealGameJuiceDuplicateMsUnderLoss")
	defer rec.Close()

	var totalNetWarnings int
	for _, lp := range []string{logA, logB} {
		data, err := os.ReadFile(lp)
		if err != nil {
			t.Fatalf("expected game log %s: %v", lp, err)
		}
		text := string(data)
		for _, bad := range []string{"LOBBY: lost connection", "host disconnected", "we've been ejected", "DESYNC", "desynced"} {
			if strings.Contains(text, bad) {
				t.Fatalf("unexpected error %q in %s", bad, lp)
			}
		}
		for _, warn := range []string{"sim_stall", "Connection to", "timed out", "stalled"} {
			totalNetWarnings += strings.Count(text, warn)
		}
	}
	st := proxy.Stats()
	rec.Record("summary", 0, "juice+dup20", map[string]any{
		"net_warnings": totalNetWarnings,
		"proxy_in":     st.PktsIn,
		"proxy_out":    st.PktsOut,
		"proxy_drop":   st.PktsDropped,
		"proxy_bytes":  st.BytesIn,
	}, float64(totalNetWarnings))

	_, _ = pA.rpc.Call("quit")
	_, _ = pB.rpc.Call("quit")
	cancel()
	<-pumpDone
}
