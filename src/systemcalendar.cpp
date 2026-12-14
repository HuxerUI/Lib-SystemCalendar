#include "rrule.h"
#include "systemcalendar_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <huxerui/platform_registry.h>

namespace huxerui::systemcalendar::detail {

namespace {

constexpr char kBackendModuleName[] = "systemcalendar/Backend";

std::chrono::system_clock::time_point EventSortKey(const CalendarEvent& event) noexcept {
  if (const auto* timed = std::get_if<TimedSchedule>(&event.schedule)) {
    return timed->start;
  }
  const auto& all_day = std::get<AllDaySchedule>(event.schedule);
  return std::chrono::sys_days{all_day.start_date};
}

void FilterAndSortEvents(std::vector<CalendarEvent>& events, const std::optional<std::string>& search_text) {
  if (search_text.has_value() && !search_text->empty()) {
    const std::string_view needle = *search_text;
    std::erase_if(events, [&](const CalendarEvent& event) {
      return !ContainsCaseInsensitive(event.title, needle) &&
             !ContainsCaseInsensitive(event.location, needle) &&
             !ContainsCaseInsensitive(event.notes, needle);
    });
  }
  std::stable_sort(events.begin(), events.end(), [](const CalendarEvent& a, const CalendarEvent& b) {
    const auto ka = EventSortKey(a);
    const auto kb = EventSortKey(b);
    if (ka != kb) return ka < kb;
    return a.id.value < b.id.value;
  });
}

class UnsupportedBackend final : public PlatformBackend {
public:
  CalendarCapabilities Capabilities() const noexcept override {
    return CalendarCapabilities{.can_export_ics = true};
  }

  CancelHandle ListCalendars(BackendCallback<std::vector<CalendarInfo>> completion) override {
    completion(CalendarResult<std::vector<CalendarInfo>>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CancelHandle QueryEvents(EventQuery, BackendCallback<std::vector<CalendarEvent>> completion) override {
    completion(CalendarResult<std::vector<CalendarEvent>>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CancelHandle GetEvent(EventReference, BackendCallback<CalendarEvent> completion) override {
    completion(CalendarResult<CalendarEvent>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CancelHandle CreateEvent(EventDraft, BackendCallback<EventId> completion) override {
    completion(CalendarResult<EventId>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CancelHandle UpdateEvent(EventReference, EventPatch, RecurrenceSpan, BackendCallback<void> completion) override {
    completion(CalendarResult<void>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CancelHandle DeleteEvent(EventReference, RecurrenceSpan, BackendCallback<void> completion) override {
    completion(CalendarResult<void>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "No native system calendar store on this platform")));
    return {};
  }

  CalendarResult<CancelHandle> StartObservingChanges(std::function<void()>) override {
    return CalendarResult<CancelHandle>::Failure(
        MakeError(CalendarErrorCode::Unsupported, "System calendar change observation is unsupported on this platform"));
  }
};

} // namespace

CalendarError MakeError(CalendarErrorCode code, std::string message) {
  return CalendarError{.code = code, .message = std::move(message)};
}

std::shared_ptr<PlatformBackend> CreateUnsupportedBackend() {
  return std::make_shared<UnsupportedBackend>();
}

class Service final : public std::enable_shared_from_this<Service> {
public:
  Service(TaskScope tasks, CalendarCapabilities static_capabilities)
      : tasks_(std::move(tasks)), static_capabilities_(static_capabilities) {}

  ~Service() {
    StopBackendObserver();
    subscribers_.clear();
    if (backend_) {
      backend_->Shutdown();
      backend_.reset();
    }
  }

  static std::shared_ptr<CalendarStore> MakeStore(const std::shared_ptr<Service>& service) {
    return std::shared_ptr<CalendarStore>(new CalendarStore(service));
  }

  CalendarCapabilities Capabilities() const noexcept {
    if (backend_) {
      CalendarCapabilities caps = backend_->Capabilities();
      caps.can_export_ics = true;
      return caps;
    }
    CalendarCapabilities caps = static_capabilities_;
    caps.can_export_ics = true;
    return caps;
  }

  std::shared_ptr<PlatformBackend> EnsureBackend() {
    if (!backend_) {
      backend_ = OpenPlatformModule<std::shared_ptr<PlatformBackend>>(kBackendModuleName);
      if (!backend_) {
        backend_ = CreateUnsupportedBackend();
      }
    }
    return backend_;
  }

  CalendarResult<ChangeSubscription> AddObserver(std::function<void()> on_changed) {
    if (!on_changed) {
      return CalendarResult<ChangeSubscription>::Failure(
          MakeError(CalendarErrorCode::InvalidArgument, "ObserveChanges callback must not be empty"));
    }
    const auto caps = Capabilities();
    if (!caps.supports_change_observation) {
      return CalendarResult<ChangeSubscription>::Failure(
          MakeError(CalendarErrorCode::Unsupported, "System calendar change observation is unsupported on this platform"));
    }
    auto backend = EnsureBackend();
    if (!observer_stop_) {
      auto started = backend->StartObservingChanges([weak = weak_from_this()] {
        if (auto service = weak.lock()) {
          service->NotifyExternalChange();
        }
      });
      if (!started.Succeeded()) {
        return CalendarResult<ChangeSubscription>::Failure(std::move(started).Error());
      }
      observer_stop_ = std::move(started).Value();
    }
    const std::uint64_t id = next_observer_id_++;
    subscribers_.emplace(id, std::move(on_changed));
    return CalendarResult<ChangeSubscription>::Success(ChangeSubscription(weak_from_this(), id));
  }

  void RemoveObserver(std::uint64_t id) noexcept {
    subscribers_.erase(id);
    if (subscribers_.empty()) {
      StopBackendObserver();
    }
  }

private:
  void NotifyExternalChange() {
    if (notify_pending_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    tasks_.Post([weak = weak_from_this()] {
      if (auto service = weak.lock()) {
        service->DispatchChangeNotifications();
      }
    });
  }

  void DispatchChangeNotifications() {
    notify_pending_.store(false, std::memory_order_release);
    if (subscribers_.empty()) return;
    std::vector<std::uint64_t> ids;
    ids.reserve(subscribers_.size());
    for (const auto& [id, _] : subscribers_) {
      ids.push_back(id);
    }
    for (std::uint64_t id : ids) {
      const auto it = subscribers_.find(id);
      if (it == subscribers_.end()) continue;
      auto callback = it->second;
      callback();
    }
  }

  void StopBackendObserver() noexcept {
    if (auto stop = std::exchange(observer_stop_, {})) {
      try {
        stop();
      } catch (...) {
      }
    }
    notify_pending_.store(false, std::memory_order_release);
  }

  TaskScope tasks_;
  CalendarCapabilities static_capabilities_;
  std::shared_ptr<PlatformBackend> backend_;
  CancelHandle observer_stop_;
  std::map<std::uint64_t, std::function<void()>> subscribers_;
  std::uint64_t next_observer_id_ = 1;
  std::atomic<bool> notify_pending_{false};
};

namespace {

template <class T, class StartFn>
Task<CalendarResult<T>> RunBackendTask(std::weak_ptr<Service> weak, StartFn start_fn) {
  co_return co_await AwaitCallback<CalendarResult<T>>(
      [weak = std::move(weak), start_fn = std::move(start_fn)](CallbackCompletion<CalendarResult<T>> done) mutable
      -> std::function<void()> {
        auto service = weak.lock();
        if (!service) {
          done.Complete(CalendarResult<T>::Failure(
              MakeError(CalendarErrorCode::Closed, "HuxerUI application runtime has retired")));
          return {};
        }
        return start_fn(*service, std::move(done));
      });
}

} // namespace

void InstallService(ApplicationContext& context, PlatformFactory factory, CalendarCapabilities static_capabilities) {
  context.RegisterPlatformModule<std::shared_ptr<PlatformBackend>>(kBackendModuleName, std::move(factory));
  static_capabilities.can_export_ics = true;
  auto service = std::make_shared<Service>(UseApplicationTaskScope(), static_capabilities);
  auto store = Service::MakeStore(service);
  context.Provide(std::move(service));
  context.Provide(std::move(store));
}

} // namespace huxerui::systemcalendar::detail

namespace huxerui::systemcalendar {

ChangeSubscription::ChangeSubscription(std::weak_ptr<detail::Service> service, std::uint64_t id)
    : service_(std::move(service)), id_(id) {}

ChangeSubscription::~ChangeSubscription() { Stop(); }

ChangeSubscription::ChangeSubscription(ChangeSubscription&& other) noexcept
    : service_(std::move(other.service_)), id_(std::exchange(other.id_, 0)) {}

ChangeSubscription& ChangeSubscription::operator=(ChangeSubscription&& other) noexcept {
  if (this != &other) {
    Stop();
    service_ = std::move(other.service_);
    id_ = std::exchange(other.id_, 0);
  }
  return *this;
}

void ChangeSubscription::Stop() noexcept {
  const auto id = std::exchange(id_, 0);
  if (id != 0) {
    if (auto service = service_.lock()) {
      service->RemoveObserver(id);
    }
    service_.reset();
  }
}

CalendarStore::CalendarStore(std::weak_ptr<detail::Service> service) : service_(std::move(service)) {}

CalendarCapabilities CalendarStore::Capabilities() const noexcept {
  if (auto service = service_.lock()) {
    return service->Capabilities();
  }
  return CalendarCapabilities{};
}

Task<CalendarResult<std::vector<CalendarInfo>>> CalendarStore::ListCalendarsAsync() const {
  return detail::RunBackendTask<std::vector<CalendarInfo>>(
      service_, [](detail::Service& service, auto done) -> std::function<void()> {
        if (!service.Capabilities().can_list_calendars) {
          done.Complete(CalendarResult<std::vector<CalendarInfo>>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Listing calendars is unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        return backend->ListCalendars([done](auto result) { done.Complete(std::move(result)); });
      });
}

Task<CalendarResult<std::vector<CalendarEvent>>> CalendarStore::QueryEventsAsync(EventQuery query) const {
  return detail::RunBackendTask<std::vector<CalendarEvent>>(
      service_, [query = std::move(query)](detail::Service& service, auto done) mutable -> std::function<void()> {
        if (auto err = detail::ValidateEventQuery(query)) {
          done.Complete(CalendarResult<std::vector<CalendarEvent>>::Failure(std::move(*err)));
          return {};
        }
        if (!service.Capabilities().can_read_events) {
          done.Complete(CalendarResult<std::vector<CalendarEvent>>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Reading calendar events is unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        auto search_text = query.search_text;
        return backend->QueryEvents(
            std::move(query),
            [done, search_text = std::move(search_text)](CalendarResult<std::vector<CalendarEvent>> result) {
              if (result.Succeeded()) {
                auto events = std::move(result).Value();
                detail::FilterAndSortEvents(events, search_text);
                done.Complete(CalendarResult<std::vector<CalendarEvent>>::Success(std::move(events)));
              } else {
                done.Complete(std::move(result));
              }
            });
      });
}

Task<CalendarResult<CalendarEvent>> CalendarStore::GetEventAsync(EventReference target) const {
  return detail::RunBackendTask<CalendarEvent>(
      service_, [target = std::move(target)](detail::Service& service, auto done) mutable -> std::function<void()> {
        if (auto err = detail::ValidateEventReference(target)) {
          done.Complete(CalendarResult<CalendarEvent>::Failure(std::move(*err)));
          return {};
        }
        if (!service.Capabilities().can_read_events) {
          done.Complete(CalendarResult<CalendarEvent>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Reading calendar events is unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        return backend->GetEvent(std::move(target), [done](auto result) { done.Complete(std::move(result)); });
      });
}

Task<CalendarResult<EventId>> CalendarStore::CreateEventAsync(EventDraft draft) const {
  return detail::RunBackendTask<EventId>(
      service_, [draft = std::move(draft)](detail::Service& service, auto done) mutable -> std::function<void()> {
        if (auto err = detail::ValidateEventDraft(draft)) {
          done.Complete(CalendarResult<EventId>::Failure(std::move(*err)));
          return {};
        }
        const auto caps = service.Capabilities();
        if (!caps.can_create_events) {
          done.Complete(CalendarResult<EventId>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Creating calendar events is unsupported on this platform")));
          return {};
        }
        if (draft.recurrence.has_value() && !caps.supports_recurrence) {
          done.Complete(CalendarResult<EventId>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Recurring events are unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        return backend->CreateEvent(std::move(draft), [done](auto result) { done.Complete(std::move(result)); });
      });
}

Task<CalendarResult<void>> CalendarStore::UpdateEventAsync(EventReference target, EventPatch patch,
                                                           RecurrenceSpan span) const {
  return detail::RunBackendTask<void>(
      service_,
      [target = std::move(target), patch = std::move(patch), span](detail::Service& service, auto done) mutable
      -> std::function<void()> {
        if (auto err = detail::ValidateEventReference(target)) {
          done.Complete(CalendarResult<void>::Failure(std::move(*err)));
          return {};
        }
        if (auto err = detail::ValidateEventPatch(patch)) {
          done.Complete(CalendarResult<void>::Failure(std::move(*err)));
          return {};
        }
        if (auto err = detail::ValidateRecurrenceSpan(span)) {
          done.Complete(CalendarResult<void>::Failure(std::move(*err)));
          return {};
        }
        const auto caps = service.Capabilities();
        if (!caps.can_update_events) {
          done.Complete(CalendarResult<void>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Updating calendar events is unsupported on this platform")));
          return {};
        }
        if (span == RecurrenceSpan::ThisAndFutureEvents && !caps.supports_recurrence_span_future) {
          done.Complete(CalendarResult<void>::Failure(detail::MakeError(
              CalendarErrorCode::Unsupported, "Updating this-and-future recurring instances is unsupported on this platform")));
          return {};
        }
        if (span == RecurrenceSpan::AllEvents && !caps.supports_recurrence_span_all) {
          done.Complete(CalendarResult<void>::Failure(detail::MakeError(
              CalendarErrorCode::Unsupported, "Updating entire recurring series is unsupported on this platform")));
          return {};
        }
        if (std::holds_alternative<RecurrenceRule>(patch.recurrence) && !caps.supports_recurrence) {
          done.Complete(CalendarResult<void>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Recurring events are unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        return backend->UpdateEvent(std::move(target), std::move(patch), span,
                                    [done](auto result) { done.Complete(std::move(result)); });
      });
}

Task<CalendarResult<void>> CalendarStore::DeleteEventAsync(EventReference target, RecurrenceSpan span) const {
  return detail::RunBackendTask<void>(
      service_, [target = std::move(target), span](detail::Service& service, auto done) mutable -> std::function<void()> {
        if (auto err = detail::ValidateEventReference(target)) {
          done.Complete(CalendarResult<void>::Failure(std::move(*err)));
          return {};
        }
        if (auto err = detail::ValidateRecurrenceSpan(span)) {
          done.Complete(CalendarResult<void>::Failure(std::move(*err)));
          return {};
        }
        const auto caps = service.Capabilities();
        if (!caps.can_delete_events) {
          done.Complete(CalendarResult<void>::Failure(
              detail::MakeError(CalendarErrorCode::Unsupported, "Deleting calendar events is unsupported on this platform")));
          return {};
        }
        if (span == RecurrenceSpan::ThisAndFutureEvents && !caps.supports_recurrence_span_future) {
          done.Complete(CalendarResult<void>::Failure(detail::MakeError(
              CalendarErrorCode::Unsupported, "Deleting this-and-future recurring instances is unsupported on this platform")));
          return {};
        }
        if (span == RecurrenceSpan::AllEvents && !caps.supports_recurrence_span_all) {
          done.Complete(CalendarResult<void>::Failure(detail::MakeError(
              CalendarErrorCode::Unsupported, "Deleting entire recurring series is unsupported on this platform")));
          return {};
        }
        auto backend = service.EnsureBackend();
        return backend->DeleteEvent(std::move(target), span,
                                    [done](auto result) { done.Complete(std::move(result)); });
      });
}

CalendarResult<ChangeSubscription> CalendarStore::ObserveChanges(std::function<void()> on_changed) const {
  if (auto service = service_.lock()) {
    return service->AddObserver(std::move(on_changed));
  }
  return CalendarResult<ChangeSubscription>::Failure(
      detail::MakeError(CalendarErrorCode::Closed, "HuxerUI application runtime has retired"));
}

void Install(ApplicationContext& context) {
  detail::RegisterPlatformHooks(context);
  detail::InstallService(context, detail::CreatePlatformBackend, detail::StaticPlatformCapabilities());
}

} // namespace huxerui::systemcalendar
