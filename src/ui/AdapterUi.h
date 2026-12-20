#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace native_ice::bridge
{
  struct BridgeSnapshot;
} // namespace native_ice::bridge

namespace native_ice::ui
{
  struct AdapterUiOptions
  {
    bool enableTray = true;
    bool showOnStart = false;
    int delayShowMs = 0;
  };

  struct AdapterDiagnosticsSource
  {
    std::function<bridge::BridgeSnapshot()> getSnapshot;
    std::function<void(std::int64_t)> requestReconnect;
    std::function<void(bool)> setFastRefresh;
  };

  class AdapterUi
  {
  public:
    virtual ~AdapterUi() = default;
    virtual void Start() = 0;
    virtual void Stop() = 0;
  };

  std::unique_ptr<AdapterUi> CreateAdapterUi(
    AdapterDiagnosticsSource source,
    const AdapterUiOptions& options
  );
} // namespace native_ice::ui
