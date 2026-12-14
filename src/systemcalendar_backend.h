#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/systemcalendar.h>

namespace huxerui::systemcalendar::detail {

using CancelHandle = std::function<void()>;

template <class T> using BackendCallback = std::function<void(CalendarResult<T>)>;

/// @brief Platform-specific adapter implemented once per target OS.
///
/// Async methods are initiated on the application thread and may invoke `completion` from any thread.
/// Returned CancelHandle (if non-empty) is invoked at most once on the application thread when the awaiting Task is
/// canceled. `StartObservingChanges` may invoke `on_changed` from any thread; Service coalesces and dispatches it on
/// the application thread.
class PlatformBackend {
public:
  virtual ~PlatformBackend() = default;

  virtual CalendarCapabilities Capabilities() const noexcept = 0;

  virtual CancelHandle ListCalendars(BackendCallback<std::vector<CalendarInfo>> completion) = 0;

  virtual CancelHandle QueryEvents(EventQuery query, BackendCallback<std::vector<CalendarEvent>> completion) = 0;

  virtual CancelHandle GetEvent(EventReference target, BackendCallback<CalendarEvent> completion) = 0;

  virtual CancelHandle CreateEvent(EventDraft draft, BackendCallback<EventId> completion) = 0;

  virtual CancelHandle UpdateEvent(EventReference target, EventPatch patch, RecurrenceSpan span,
                                   BackendCallback<void> completion) = 0;

  virtual CancelHandle DeleteEvent(EventReference target, RecurrenceSpan span,
                                   BackendCallback<void> completion) = 0;

  virtual CalendarResult<CancelHandle> StartObservingChanges(std::function<void()> on_changed) = 0;

  virtual void Shutdown() noexcept {}
};

using PlatformFactory = std::function<std::shared_ptr<PlatformBackend>(Runtime&)>;

CalendarError MakeError(CalendarErrorCode code, std::string message);

/// Installs CalendarStore backed by a custom PlatformFactory (also used by contract tests).
void InstallService(ApplicationContext& context, PlatformFactory factory, CalendarCapabilities static_capabilities);

/// Platform hooks implemented by each platform backend translation unit.
CalendarCapabilities StaticPlatformCapabilities() noexcept;
void RegisterPlatformHooks(ApplicationContext& context);
std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime& runtime);

/// Reusable unsupported backend shared by platforms without a native headless calendar store.
std::shared_ptr<PlatformBackend> CreateUnsupportedBackend();

} // namespace huxerui::systemcalendar::detail
