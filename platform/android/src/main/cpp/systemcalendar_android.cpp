#include <huxerui/android/jni.h>
#include <huxerui/android/platform_registry.h>

#include "../../../../../src/rrule.h"
#include "../../../../../src/systemcalendar_backend.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace huxerui::systemcalendar::detail {

namespace {

constexpr char kAndroidModuleName[] = "systemcalendar/AndroidModule";
constexpr char kAndroidFactoryClass[] = "org.huxerui.lib.systemcalendar.SystemCalendarModule$Factory";

CalendarError MapPlatformError(const PlatformError& err) {
  CalendarErrorCode code = CalendarErrorCode::PlatformFailure;
  if (err.code == "systemcalendar/unsupported") code = CalendarErrorCode::Unsupported;
  else if (err.code == "systemcalendar/permission-required") code = CalendarErrorCode::PermissionRequired;
  else if (err.code == "systemcalendar/permission-denied") code = CalendarErrorCode::PermissionDenied;
  else if (err.code == "systemcalendar/configuration-missing") code = CalendarErrorCode::ConfigurationMissing;
  else if (err.code == "systemcalendar/invalid-argument") code = CalendarErrorCode::InvalidArgument;
  else if (err.code == "systemcalendar/not-found") code = CalendarErrorCode::NotFound;
  else if (err.code == "systemcalendar/read-only") code = CalendarErrorCode::ReadOnly;
  else if (err.code == "systemcalendar/no-default-calendar") code = CalendarErrorCode::NoDefaultCalendar;
  else if (err.code == "systemcalendar/conflict") code = CalendarErrorCode::Conflict;
  return MakeError(code, err.message.empty() ? err.code : err.message);
}

std::int64_t ToEpochMillis(std::chrono::system_clock::time_point tp) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

std::chrono::system_clock::time_point FromEpochMillis(std::int64_t ms) {
  return std::chrono::system_clock::time_point{std::chrono::milliseconds{ms}};
}

std::string AvailabilityToString(EventAvailability availability) {
  switch (availability) {
    case EventAvailability::Busy: return "busy";
    case EventAvailability::Free: return "free";
    case EventAvailability::Tentative: return "tentative";
    case EventAvailability::Unavailable: return "unavailable";
  }
  return "busy";
}

EventAvailability AvailabilityFromString(std::string_view value) {
  if (value == "free") return EventAvailability::Free;
  if (value == "tentative") return EventAvailability::Tentative;
  if (value == "unavailable") return EventAvailability::Unavailable;
  return EventAvailability::Busy;
}

EventStatus StatusFromString(std::string_view value) {
  if (value == "confirmed") return EventStatus::Confirmed;
  if (value == "tentative") return EventStatus::Tentative;
  if (value == "canceled") return EventStatus::Canceled;
  return EventStatus::None;
}

CalendarAccountType AccountTypeFromString(std::string_view value) {
  if (value == "local") return CalendarAccountType::Local;
  if (value == "caldav") return CalendarAccountType::CalDav;
  if (value == "exchange") return CalendarAccountType::Exchange;
  if (value == "subscription") return CalendarAccountType::Subscription;
  if (value == "birthday") return CalendarAccountType::Birthday;
  return CalendarAccountType::Other;
}

std::string SpanToString(RecurrenceSpan span) {
  switch (span) {
    case RecurrenceSpan::ThisEvent: return "this";
    case RecurrenceSpan::ThisAndFutureEvents: return "future";
    case RecurrenceSpan::AllEvents: return "all";
  }
  return "this";
}

void EncodeScheduleFields(PlatformPayload::Object& obj, const EventSchedule& schedule) {
  if (const auto* timed = std::get_if<TimedSchedule>(&schedule)) {
    obj.emplace("allDay", PlatformPayload(false));
    obj.emplace("startMs", PlatformPayload(ToEpochMillis(timed->start)));
    obj.emplace("endMs", PlatformPayload(ToEpochMillis(timed->end)));
    obj.emplace("timeZone", PlatformPayload(timed->time_zone));
    obj.emplace("endTimeZone", PlatformPayload(timed->end_time_zone));
  } else {
    const auto& all_day = std::get<AllDaySchedule>(schedule);
    obj.emplace("allDay", PlatformPayload(true));
    obj.emplace("startDate", PlatformPayload(FormatCompactDate(all_day.start_date)));
    obj.emplace("endDate", PlatformPayload(FormatCompactDate(all_day.end_date)));
  }
}

PlatformPayload EncodeAlarms(const std::vector<EventAlarm>& alarms) {
  PlatformPayload::List list;
  list.reserve(alarms.size());
  for (const auto& alarm : alarms) {
    list.emplace_back(static_cast<std::int64_t>(alarm.minutes_before.count()));
  }
  return PlatformPayload(std::move(list));
}

CalendarInfo DecodeCalendarInfo(const PlatformPayload& payload) {
  const auto& obj = payload.AsObject();
  CalendarInfo info;
  info.id = CalendarId{std::string(obj.at("id").AsString())};
  info.title = std::string(obj.at("title").AsString());
  info.account_name = std::string(obj.at("accountName").AsString());
  info.account_type = AccountTypeFromString(obj.at("accountType").AsString());
  if (const auto it = obj.find("colorArgb"); it != obj.end() && !it->second.IsNull()) {
    const auto argb = static_cast<std::uint32_t>(it->second.AsInteger());
    info.color = huxerui::Color::Argb32(argb);
  }
  info.is_writable = obj.at("isWritable").AsBoolean();
  info.is_primary = obj.at("isPrimary").AsBoolean();
  info.is_visible = obj.at("isVisible").AsBoolean();
  return info;
}

CalendarEvent DecodeEvent(const PlatformPayload& payload) {
  const auto& obj = payload.AsObject();
  CalendarEvent ev;
  ev.id = EventId{std::string(obj.at("id").AsString())};
  ev.calendar_id = CalendarId{std::string(obj.at("calendarId").AsString())};
  if (const auto it = obj.find("occurrenceStartMs"); it != obj.end() && !it->second.IsNull()) {
    ev.occurrence_start = FromEpochMillis(it->second.AsInteger());
  }
  ev.title = std::string(obj.at("title").AsString());
  ev.notes = std::string(obj.at("notes").AsString());
  ev.location = std::string(obj.at("location").AsString());

  const bool all_day = obj.at("allDay").AsBoolean();
  if (all_day) {
    const auto start_ymd = ParseCompactDate(obj.at("startDate").AsString());
    const auto end_ymd = ParseCompactDate(obj.at("endDate").AsString());
    if (start_ymd && end_ymd) {
      ev.schedule = AllDaySchedule{.start_date = *start_ymd, .end_date = *end_ymd};
    }
  } else {
    TimedSchedule timed;
    timed.start = FromEpochMillis(obj.at("startMs").AsInteger());
    timed.end = FromEpochMillis(obj.at("endMs").AsInteger());
    timed.time_zone = std::string(obj.at("timeZone").AsString());
    if (const auto it = obj.find("endTimeZone"); it != obj.end() && !it->second.IsNull()) {
      timed.end_time_zone = std::string(it->second.AsString());
    }
    ev.schedule = std::move(timed);
  }

  ev.availability = AvailabilityFromString(obj.at("availability").AsString());
  ev.status = StatusFromString(obj.at("status").AsString());

  if (const auto it = obj.find("alarms"); it != obj.end() && !it->second.IsNull()) {
    for (const auto& item : it->second.AsList()) {
      const std::int64_t mins = item.AsInteger();
      ev.alarms.push_back(EventAlarm{.minutes_before = std::chrono::minutes{mins > 0 ? mins : 0}});
    }
  }

  ev.is_recurring = obj.at("isRecurring").AsBoolean();
  ev.is_detached = obj.at("isDetached").AsBoolean();
  ev.is_read_only = obj.at("isReadOnly").AsBoolean();

  if (const auto it = obj.find("rrule"); it != obj.end() && !it->second.IsNull()) {
    const std::string_view rrule_str = it->second.AsString();
    if (!rrule_str.empty()) {
      ev.is_recurring = true;
      bool unrepresented = false;
      ev.recurrence = ParseRRule(rrule_str, unrepresented);
      ev.has_unrepresented_recurrence = unrepresented;
    }
  }

  return ev;
}

std::optional<CalendarError> CheckReadPermissionSync(JNIEnv* env, jobject context) {
  if (env == nullptr || context == nullptr) {
    return MakeError(CalendarErrorCode::PlatformFailure, "Android context is unavailable");
  }
  jclass ctx_cls = env->GetObjectClass(context);
  if (ctx_cls == nullptr) return MakeError(CalendarErrorCode::PlatformFailure, "Failed to inspect Android Context");
  jmethodID check_mid = env->GetMethodID(ctx_cls, "checkSelfPermission", "(Ljava/lang/String;)I");
  if (check_mid == nullptr) {
    env->DeleteLocalRef(ctx_cls);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return MakeError(CalendarErrorCode::PlatformFailure, "checkSelfPermission unavailable");
  }
  auto perm = android::Utf8ToJavaString(env, "android.permission.READ_CALENDAR");
  const jint granted = env->CallIntMethod(context, check_mid, perm.Get());
  const bool threw = env->ExceptionCheck() == JNI_TRUE;
  if (threw) env->ExceptionClear();
  env->DeleteLocalRef(ctx_cls);
  if (threw) {
    return MakeError(CalendarErrorCode::PlatformFailure, "Failed to check READ_CALENDAR permission");
  }
  if (granted != 0) { // PackageManager.PERMISSION_GRANTED == 0
    return MakeError(CalendarErrorCode::PermissionRequired,
                     "READ_CALENDAR permission is required; request Permission::CalendarReadWrite");
  }
  return std::nullopt;
}

class AndroidCalendarBackend final : public PlatformBackend {
public:
  AndroidCalendarBackend(Runtime& runtime, PlatformChannel channel)
      : runtime_(&runtime), channel_(std::move(channel)) {
    channel_.On("storeChanged", [this](const PlatformPayload&) {
      std::function<void()> cb;
      {
        std::lock_guard lock(observer_mutex_);
        cb = on_changed_;
      }
      if (cb) cb();
    });
  }

  ~AndroidCalendarBackend() override { Shutdown(); }

  CalendarCapabilities Capabilities() const noexcept override { return StaticPlatformCapabilities(); }

  CancelHandle ListCalendars(BackendCallback<std::vector<CalendarInfo>> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<std::vector<CalendarInfo>>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    const auto req = channel_.Invoke(
        "listCalendars", PlatformPayload{},
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<std::vector<CalendarInfo>>::Failure(MapPlatformError(*err)));
            return;
          }
          try {
            const auto& list = std::get<PlatformPayload>(result).AsList();
            std::vector<CalendarInfo> calendars;
            calendars.reserve(list.size());
            for (const auto& item : list) {
              calendars.push_back(DecodeCalendarInfo(item));
            }
            completion(CalendarResult<std::vector<CalendarInfo>>::Success(std::move(calendars)));
          } catch (const std::exception& ex) {
            completion(CalendarResult<std::vector<CalendarInfo>>::Failure(
                MakeError(CalendarErrorCode::PlatformFailure, ex.what())));
          }
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CancelHandle QueryEvents(EventQuery query, BackendCallback<std::vector<CalendarEvent>> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<std::vector<CalendarEvent>>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    PlatformPayload::List cal_ids;
    cal_ids.reserve(query.calendar_ids.size());
    for (const auto& id : query.calendar_ids) {
      cal_ids.emplace_back(id.value);
    }
    PlatformPayload::Object args;
    args.emplace("startMs", PlatformPayload(ToEpochMillis(query.start)));
    args.emplace("endMs", PlatformPayload(ToEpochMillis(query.end)));
    args.emplace("calendarIds", PlatformPayload(std::move(cal_ids)));

    const auto req = channel_.Invoke(
        "queryEvents", PlatformPayload(std::move(args)),
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<std::vector<CalendarEvent>>::Failure(MapPlatformError(*err)));
            return;
          }
          try {
            const auto& list = std::get<PlatformPayload>(result).AsList();
            std::vector<CalendarEvent> events;
            events.reserve(list.size());
            for (const auto& item : list) {
              events.push_back(DecodeEvent(item));
            }
            completion(CalendarResult<std::vector<CalendarEvent>>::Success(std::move(events)));
          } catch (const std::exception& ex) {
            completion(CalendarResult<std::vector<CalendarEvent>>::Failure(
                MakeError(CalendarErrorCode::PlatformFailure, ex.what())));
          }
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CancelHandle GetEvent(EventReference target, BackendCallback<CalendarEvent> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<CalendarEvent>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    PlatformPayload::Object args;
    args.emplace("eventId", PlatformPayload(target.event_id.value));
    if (target.occurrence_start.has_value()) {
      args.emplace("occurrenceStartMs", PlatformPayload(ToEpochMillis(*target.occurrence_start)));
    } else {
      args.emplace("occurrenceStartMs", PlatformPayload{});
    }

    const auto req = channel_.Invoke(
        "getEvent", PlatformPayload(std::move(args)),
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<CalendarEvent>::Failure(MapPlatformError(*err)));
            return;
          }
          try {
            completion(CalendarResult<CalendarEvent>::Success(DecodeEvent(std::get<PlatformPayload>(result))));
          } catch (const std::exception& ex) {
            completion(CalendarResult<CalendarEvent>::Failure(
                MakeError(CalendarErrorCode::PlatformFailure, ex.what())));
          }
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CancelHandle CreateEvent(EventDraft draft, BackendCallback<EventId> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<EventId>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    const bool is_all_day = std::holds_alternative<AllDaySchedule>(draft.schedule);
    PlatformPayload::Object args;
    if (draft.calendar_id.has_value()) {
      args.emplace("calendarId", PlatformPayload(draft.calendar_id->value));
    } else {
      args.emplace("calendarId", PlatformPayload{});
    }
    args.emplace("title", PlatformPayload(draft.title));
    args.emplace("notes", PlatformPayload(draft.notes));
    args.emplace("location", PlatformPayload(draft.location));
    EncodeScheduleFields(args, draft.schedule);
    args.emplace("availability", PlatformPayload(AvailabilityToString(draft.availability)));
    args.emplace("alarms", EncodeAlarms(draft.alarms));
    if (draft.recurrence.has_value()) {
      args.emplace("rrule", PlatformPayload(FormatRRule(*draft.recurrence, is_all_day)));
    } else {
      args.emplace("rrule", PlatformPayload{});
    }

    const auto req = channel_.Invoke(
        "createEvent", PlatformPayload(std::move(args)),
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<EventId>::Failure(MapPlatformError(*err)));
            return;
          }
          try {
            const std::string id(std::get<PlatformPayload>(result).AsString());
            completion(CalendarResult<EventId>::Success(EventId{id}));
          } catch (const std::exception& ex) {
            completion(CalendarResult<EventId>::Failure(
                MakeError(CalendarErrorCode::PlatformFailure, ex.what())));
          }
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CancelHandle UpdateEvent(EventReference target, EventPatch patch, RecurrenceSpan span,
                           BackendCallback<void> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<void>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    PlatformPayload::Object args;
    args.emplace("eventId", PlatformPayload(target.event_id.value));
    if (target.occurrence_start.has_value()) {
      args.emplace("occurrenceStartMs", PlatformPayload(ToEpochMillis(*target.occurrence_start)));
    } else {
      args.emplace("occurrenceStartMs", PlatformPayload{});
    }
    args.emplace("span", PlatformPayload(SpanToString(span)));

    if (patch.title.has_value()) args.emplace("title", PlatformPayload(*patch.title));
    if (patch.notes.has_value()) args.emplace("notes", PlatformPayload(*patch.notes));
    if (patch.location.has_value()) args.emplace("location", PlatformPayload(*patch.location));
    if (patch.schedule.has_value()) {
      args.emplace("hasSchedule", PlatformPayload(true));
      EncodeScheduleFields(args, *patch.schedule);
    } else {
      args.emplace("hasSchedule", PlatformPayload(false));
    }
    if (patch.availability.has_value()) {
      args.emplace("availability", PlatformPayload(AvailabilityToString(*patch.availability)));
    }
    if (patch.alarms.has_value()) {
      args.emplace("alarms", EncodeAlarms(*patch.alarms));
    }
    if (std::holds_alternative<KeepRecurrence>(patch.recurrence)) {
      args.emplace("recurrenceMode", PlatformPayload("keep"));
    } else if (std::holds_alternative<ClearRecurrence>(patch.recurrence)) {
      args.emplace("recurrenceMode", PlatformPayload("clear"));
    } else if (const auto* rule = std::get_if<RecurrenceRule>(&patch.recurrence)) {
      args.emplace("recurrenceMode", PlatformPayload("replace"));
      const bool all_day_hint =
          patch.schedule.has_value() && std::holds_alternative<AllDaySchedule>(*patch.schedule);
      args.emplace("rrule", PlatformPayload(FormatRRule(*rule, all_day_hint)));
    }

    const auto req = channel_.Invoke(
        "updateEvent", PlatformPayload(std::move(args)),
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<void>::Failure(MapPlatformError(*err)));
            return;
          }
          completion(CalendarResult<void>::Success());
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CancelHandle DeleteEvent(EventReference target, RecurrenceSpan span, BackendCallback<void> completion) override {
    if (!channel_.IsOpen()) {
      completion(CalendarResult<void>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar channel is closed")));
      return {};
    }
    PlatformPayload::Object args;
    args.emplace("eventId", PlatformPayload(target.event_id.value));
    if (target.occurrence_start.has_value()) {
      args.emplace("occurrenceStartMs", PlatformPayload(ToEpochMillis(*target.occurrence_start)));
    } else {
      args.emplace("occurrenceStartMs", PlatformPayload{});
    }
    args.emplace("span", PlatformPayload(SpanToString(span)));

    const auto req = channel_.Invoke(
        "deleteEvent", PlatformPayload(std::move(args)),
        [completion = std::move(completion)](PlatformResult<PlatformPayload> result) mutable {
          if (const auto* err = std::get_if<PlatformError>(&result)) {
            completion(CalendarResult<void>::Failure(MapPlatformError(*err)));
            return;
          }
          completion(CalendarResult<void>::Success());
        });
    return [channel = channel_, req] { channel.Cancel(req); };
  }

  CalendarResult<CancelHandle> StartObservingChanges(std::function<void()> on_changed) override {
    if (!channel_.IsOpen() || runtime_ == nullptr) {
      return CalendarResult<CancelHandle>::Failure(
          MakeError(CalendarErrorCode::Closed, "Android calendar backend is closed"));
    }
    const android::PlatformEnv env = android::GetPlatformEnv(*runtime_);
    if (auto perm_err = CheckReadPermissionSync(env.jni, env.context)) {
      return CalendarResult<CancelHandle>::Failure(std::move(*perm_err));
    }
    {
      std::lock_guard lock(observer_mutex_);
      on_changed_ = std::move(on_changed);
    }
    channel_.Invoke("startObserving", PlatformPayload{}, [](PlatformResult<PlatformPayload>) {});
    return CalendarResult<CancelHandle>::Success([this] {
      {
        std::lock_guard lock(observer_mutex_);
        on_changed_ = nullptr;
      }
      if (channel_.IsOpen()) {
        channel_.Invoke("stopObserving", PlatformPayload{}, [](PlatformResult<PlatformPayload>) {});
      }
    });
  }

  void Shutdown() noexcept override {
    {
      std::lock_guard lock(observer_mutex_);
      on_changed_ = nullptr;
    }
    channel_.Close();
    runtime_ = nullptr;
  }

private:
  Runtime* runtime_ = nullptr;
  PlatformChannel channel_;
  std::mutex observer_mutex_;
  std::function<void()> on_changed_;
};

} // namespace

CalendarCapabilities StaticPlatformCapabilities() noexcept {
  return CalendarCapabilities{
      .can_list_calendars = true,
      .can_read_events = true,
      .can_create_events = true,
      .can_update_events = true,
      .can_delete_events = true,
      .supports_write_only_add = false,
      .supports_recurrence = true,
      .supports_recurrence_span_this = true,
      .supports_recurrence_span_future = false,
      .supports_recurrence_span_all = true,
      .supports_alarms = true,
      .supports_event_url = false,
      .supports_change_observation = true,
      .can_export_ics = true,
  };
}

void RegisterPlatformHooks(ApplicationContext& context) {
  android::JavaPlatformModuleFactory<PlatformChannel> factory;
  factory.class_name = kAndroidFactoryClass;
  factory.create = [](PlatformChannel channel) { return channel; };
  context.RegisterPlatformModule<PlatformChannel>(kAndroidModuleName, std::move(factory));
}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime& runtime) {
  PlatformChannel channel = OpenPlatformModule<PlatformChannel>(kAndroidModuleName);
  return std::make_shared<AndroidCalendarBackend>(runtime, std::move(channel));
}

} // namespace huxerui::systemcalendar::detail
