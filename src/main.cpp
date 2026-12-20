#include "bridge/Bridge.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>

#ifndef NATIVE_ICE_VERSION
#define NATIVE_ICE_VERSION "dev"
#endif

namespace
{
  std::atomic<bool> gStopRequested{false};
  static_assert(std::atomic<bool>::is_always_lock_free);

#ifdef _WIN32
  BOOL WINAPI ConsoleCtrlHandler(DWORD /*ctrlType*/)
  {
    gStopRequested.store(true, std::memory_order_relaxed);
    return TRUE;
  }
#else
  void PosixSignalHandler(int /*sig*/)
  {
    gStopRequested.store(true, std::memory_order_relaxed);
  }
#endif
} // namespace

int main(int argc, char** argv)
{
  using namespace native_ice::bridge;

  BridgeOptions options = ParseBridgeArgs(argc, argv);
  if (options.showVersion) {
    std::printf("juice-ice-adapter %s\n", NATIVE_ICE_VERSION);
    return 0;
  }

  if (options.logPath.empty()) {
    if (const char* dir = std::getenv("LOG_DIR"); dir != nullptr && *dir != '\0') {
      options.logPath = std::string(dir) + "/juice-ice-adapter.log";
    }
  }

  Logger log(options.logPath);
  struct IceLogGuard
  {
    explicit IceLogGuard(Logger& logger)
    {
      native_ice::netlink::SetIceLogCallback([&logger](const std::string& msg) {
        logger.Write(msg);
      });
    }
    ~IceLogGuard()
    {
      native_ice::netlink::SetIceLogCallback(nullptr);
    }
  } iceLogGuard(log);

  if (!SocketsInit()) {
    log.Write("Socket initialization failed");
    return 1;
  }

  if (options.rpcPort == 0 || options.gpgnetPort == 0) {
    log.Write("Usage: juice-ice-adapter --id <id> --login <login> --rpc-port <port> --gpgnet-port <port>");
    return 2;
  }

#ifdef _WIN32
  SetConsoleCtrlHandler(&ConsoleCtrlHandler, TRUE);
#else
  std::signal(SIGINT, &PosixSignalHandler);
  std::signal(SIGTERM, &PosixSignalHandler);
#endif

  Bridge bridge(options, log);
  bridge.SetExternalStopFlag(&gStopRequested);
  return bridge.Run();
}
