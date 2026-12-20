#include "ui/AdapterUi.h"

namespace native_ice::ui
{
  namespace
  {
    class StubAdapterUi final : public AdapterUi
    {
    public:
      void Start() override {}
      void Stop() override {}
    };
  } // namespace

  std::unique_ptr<AdapterUi> CreateAdapterUi(
    AdapterDiagnosticsSource /*source*/,
    const AdapterUiOptions& /*options*/
  )
  {
    return std::make_unique<StubAdapterUi>();
  }
} // namespace native_ice::ui
