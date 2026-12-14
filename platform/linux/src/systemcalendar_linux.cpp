#include "../../../src/systemcalendar_backend.h"

namespace huxerui::systemcalendar::detail {

CalendarCapabilities StaticPlatformCapabilities() noexcept {
  return CalendarCapabilities{.can_export_ics = true};
}

void RegisterPlatformHooks(ApplicationContext&) {}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime&) {
  return CreateUnsupportedBackend();
}

} // namespace huxerui::systemcalendar::detail
