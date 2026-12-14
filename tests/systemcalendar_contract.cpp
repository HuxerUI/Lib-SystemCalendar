#include "rrule.h"
#include "systemcalendar_backend.h"
#include "systemcalendar_test_runtime.h"

#include <huxerui/huxerui.h>
#include <huxerui/systemcalendar.h>

#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace huxerui;
using namespace huxerui::systemcalendar;
using namespace huxerui::systemcalendar::testing;
using namespace std::chrono;
namespace sc_detail = huxerui::systemcalendar::detail;

View EmptyRoot() { return Text("Test"); }

class FakeBackend final : public sc_detail::PlatformBackend {
public:
  CalendarCapabilities caps{
      .can_list_calendars = true,
      .can_read_events = true,
      .can_create_events = true,
      .can_update_events = true,
      .can_delete_events = true,
      .supports_write_only_add = true,
      .supports_recurrence = true,
      .supports_recurrence_span_this = true,
      .supports_recurrence_span_future = false,
      .supports_recurrence_span_all = true,
      .supports_alarms = true,
      .supports_event_url = true,
      .supports_change_observation = true,
      .can_export_ics = true,
  };

  std::vector<CalendarInfo> calendars{
      CalendarInfo{
          .id = {"cal-primary"},
          .title = "Personal",
          .account_name = "user@example.com",
          .account_type = CalendarAccountType::CalDav,
          .color = Color::Rgb(0x25, 0x63, 0xEB),
          .is_writable = true,
          .is_primary = true,
          .is_visible = true,
      },
      CalendarInfo{
          .id = {"cal-readonly"},
          .title = "Holidays",
          .account_name = "Subscriptions",
          .account_type = CalendarAccountType::Subscription,
          .is_writable = false,
          .is_primary = false,
          .is_visible = true,
      },
  };

  std::map<std::string, CalendarEvent> events;
  int next_event_id = 1;
  bool hold_next_list = false;
  bool list_canceled = false;
  sc_detail::BackendCallback<std::vector<CalendarInfo>> held_list_completion;

  int observer_starts = 0;
  int observer_stops = 0;
  std::function<void()> active_change_cb;

  CalendarCapabilities Capabilities() const noexcept override { return caps; }

  sc_detail::CancelHandle ListCalendars(sc_detail::BackendCallback<std::vector<CalendarInfo>> completion) override {
    if (hold_next_list) {
      hold_next_list = false;
      held_list_completion = std::move(completion);
      return [this] { list_canceled = true; };
    }
    completion(CalendarResult<std::vector<CalendarInfo>>::Success(calendars));
    return {};
  }

  sc_detail::CancelHandle QueryEvents(EventQuery, sc_detail::BackendCallback<std::vector<CalendarEvent>> completion) override {
    std::vector<CalendarEvent> out;
    for (const auto& [_, ev] : events) {
      out.push_back(ev);
    }
    completion(CalendarResult<std::vector<CalendarEvent>>::Success(std::move(out)));
    return {};
  }

  sc_detail::CancelHandle GetEvent(EventReference target, sc_detail::BackendCallback<CalendarEvent> completion) override {
    const auto it = events.find(target.event_id.value);
    if (it == events.end()) {
      completion(CalendarResult<CalendarEvent>::Failure(
          sc_detail::MakeError(CalendarErrorCode::NotFound, "Not found")));
      return {};
    }
    completion(CalendarResult<CalendarEvent>::Success(it->second));
    return {};
  }

  sc_detail::CancelHandle CreateEvent(EventDraft draft, sc_detail::BackendCallback<EventId> completion) override {
    CalendarId cal_id = draft.calendar_id.value_or(CalendarId{"cal-primary"});
    if (cal_id.value == "cal-readonly") {
      completion(CalendarResult<EventId>::Failure(
          sc_detail::MakeError(CalendarErrorCode::ReadOnly, "Calendar is read-only")));
      return {};
    }
    const std::string id = "evt-" + std::to_string(next_event_id++);
    CalendarEvent ev;
    ev.id = {id};
    ev.calendar_id = cal_id;
    ev.title = std::move(draft.title);
    ev.notes = std::move(draft.notes);
    ev.location = std::move(draft.location);
    ev.url = std::move(draft.url);
    ev.schedule = std::move(draft.schedule);
    ev.availability = draft.availability;
    ev.status = EventStatus::Confirmed;
    ev.alarms = std::move(draft.alarms);
    ev.recurrence = std::move(draft.recurrence);
    ev.is_recurring = ev.recurrence.has_value();
    events.emplace(id, std::move(ev));
    completion(CalendarResult<EventId>::Success(EventId{id}));
    return {};
  }

  sc_detail::CancelHandle UpdateEvent(EventReference target, EventPatch patch, RecurrenceSpan,
                                      sc_detail::BackendCallback<void> completion) override {
    const auto it = events.find(target.event_id.value);
    if (it == events.end()) {
      completion(CalendarResult<void>::Failure(
          sc_detail::MakeError(CalendarErrorCode::NotFound, "Not found")));
      return {};
    }
    auto& ev = it->second;
    if (patch.title) ev.title = *patch.title;
    if (patch.notes) ev.notes = *patch.notes;
    if (patch.location) ev.location = *patch.location;
    if (patch.url) {
      if (patch.url->empty()) ev.url.reset();
      else ev.url = *patch.url;
    }
    if (patch.schedule) ev.schedule = *patch.schedule;
    if (patch.availability) ev.availability = *patch.availability;
    if (patch.alarms) ev.alarms = *patch.alarms;
    if (std::holds_alternative<ClearRecurrence>(patch.recurrence)) {
      ev.recurrence.reset();
      ev.is_recurring = false;
      ev.has_unrepresented_recurrence = false;
    } else if (const auto* rule = std::get_if<RecurrenceRule>(&patch.recurrence)) {
      ev.recurrence = *rule;
      ev.is_recurring = true;
      ev.has_unrepresented_recurrence = false;
    }
    completion(CalendarResult<void>::Success());
    return {};
  }

  sc_detail::CancelHandle DeleteEvent(EventReference target, RecurrenceSpan,
                                      sc_detail::BackendCallback<void> completion) override {
    if (events.erase(target.event_id.value) == 0) {
      completion(CalendarResult<void>::Failure(
          sc_detail::MakeError(CalendarErrorCode::NotFound, "Not found")));
      return {};
    }
    completion(CalendarResult<void>::Success());
    return {};
  }

  CalendarResult<sc_detail::CancelHandle> StartObservingChanges(std::function<void()> on_changed) override {
    ++observer_starts;
    active_change_cb = std::move(on_changed);
    return CalendarResult<sc_detail::CancelHandle>::Success([this] {
      ++observer_stops;
      active_change_cb = nullptr;
    });
  }

  void FireExternalChange() {
    if (active_change_cb) active_change_cb();
  }
};

void TestRRuleRoundTripAndScopeControl() {
  RecurrenceRule weekly{
      .frequency = RecurrenceFrequency::Weekly,
      .interval = 2,
      .end = RecurrenceCount{.count = 10},
      .days_of_week = {{.weekday = Weekday::Monday}, {.weekday = Weekday::Wednesday}, {.weekday = Weekday::Friday}},
      .week_start = Weekday::Monday,
  };
  const std::string formatted = sc_detail::FormatRRule(weekly, false);
  Check(formatted == "FREQ=WEEKLY;INTERVAL=2;COUNT=10;BYDAY=MO,WE,FR;WKST=MO",
        "Unexpected formatted weekly RRULE");

  bool unrepresented = false;
  const auto parsed = sc_detail::ParseRRule(formatted, unrepresented);
  Check(parsed.has_value() && !unrepresented, "Failed to parse formatted weekly RRULE");
  Check(*parsed == weekly, "Round-trip weekly RRULE mismatch");

  RecurrenceRule monthly_last_friday{
      .frequency = RecurrenceFrequency::Monthly,
      .interval = 1,
      .end = RecurrenceUntilDate{.date = year{2027} / December / day{31}},
      .days_of_week = {{.weekday = Weekday::Friday, .week_number = -1}},
  };
  const std::string monthly_str = sc_detail::FormatRRule(monthly_last_friday, true);
  Check(monthly_str == "FREQ=MONTHLY;UNTIL=20271231;BYDAY=-1FR", "Unexpected all-day monthly RRULE");
  const auto parsed_monthly = sc_detail::ParseRRule(monthly_str, unrepresented);
  Check(parsed_monthly.has_value() && !unrepresented && *parsed_monthly == monthly_last_friday,
        "Monthly ordinal weekday RRULE round-trip failed");

  // Unsupported RFC 5545 clauses must flag unrepresented rather than silently dropping semantics.
  const auto complex = sc_detail::ParseRRule("FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", unrepresented);
  Check(!complex.has_value() && unrepresented, "BYSETPOS should be marked unrepresented");

  const auto hourly = sc_detail::ParseRRule("FREQ=HOURLY;INTERVAL=2", unrepresented);
  Check(!hourly.has_value() && unrepresented, "HOURLY frequency should be marked unrepresented");
}

void TestExportICalendar() {
  // 1. Timed event with escaping, alarms, recurrence, and long UTF-8 folding.
  const auto start = sys_days{year{2026} / December / day{20}} + hours{9} + minutes{30};
  const auto end = start + hours{2};
  EventDraft timed{
      .title = "Design Review; Q1, Phase\\2",
      .notes = "Line 1\nLine 2 with UTF-8 multi-byte folding: "
               "\xE4\xBC\x9A\xE8\xAE\xAE\xE5\xAE\xA4\xE9\xA2\x84\xE7\xBA\xA6"
               "\xE4\xBF\xA1\xE6\x81\xAF\xE9\x9C\x80\xE8\xA6\x81\xE8\x87\xAA"
               "\xE5\x8A\xA8\xE6\x8C\x89\xE4\xB8\x83\xE5\x8D\x81\xE4\xBA\x94"
               "\xE5\xAD\x97\xE8\x8A\x82\xE8\xBE\xB9\xE7\x95\x8C\xE6\x8A\x98"
               "\xE5\x8F\xA0\xE4\xB8\x94\xE4\xB8\x8D\xE6\x8B\x86\xE6\x96\xAD",
      .location = "Building A, Room 301",
      .url = "https://huxerui.org/calendar/review",
      .schedule = TimedSchedule{.start = start, .end = end, .time_zone = "Asia/Shanghai"},
      .availability = EventAvailability::Busy,
      .alarms = {{.minutes_before = minutes{0}}, {.minutes_before = minutes{15}}, {.minutes_before = minutes{60}}},
      .recurrence = RecurrenceRule{
          .frequency = RecurrenceFrequency::Weekly,
          .interval = 1,
          .end = RecurrenceCount{.count = 4},
          .days_of_week = {{.weekday = Weekday::Monday}},
      },
  };

  const auto ics_result = ExportICalendar(timed);
  Check(ics_result.Succeeded(), "Timed ExportICalendar should succeed");
  const std::string& ics = ics_result.Value();
  Check(ics.find("BEGIN:VCALENDAR\r\n") == 0, "ICS must begin with VCALENDAR and CRLF");
  Check(ics.find("SUMMARY:Design Review\\; Q1\\, Phase\\\\2\r\n") != std::string::npos,
        "ICS SUMMARY escaping failed");
  Check(ics.find("DTSTART:20261220T093000Z\r\n") != std::string::npos, "ICS DTSTART UTC mismatch");
  Check(ics.find("DTEND:20261220T113000Z\r\n") != std::string::npos, "ICS DTEND UTC mismatch");
  Check(ics.find("TRANSP:OPAQUE\r\n") != std::string::npos, "ICS TRANSP should be OPAQUE");
  Check(ics.find("RRULE:FREQ=WEEKLY;COUNT=4;BYDAY=MO\r\n") != std::string::npos, "ICS RRULE missing");
  Check(ics.find("TRIGGER:PT0S\r\n") != std::string::npos, "0-minute alarm trigger mismatch");
  Check(ics.find("TRIGGER:-PT15M\r\n") != std::string::npos, "15-minute alarm trigger mismatch");
  Check(ics.find("TRIGGER:-PT1H\r\n") != std::string::npos, "60-minute alarm trigger mismatch");
  Check(ics.find("END:VCALENDAR\r\n") != std::string::npos, "ICS must end with VCALENDAR");

  // Verify every physical line respects 75-octet folding limit and valid UTF-8.
  std::size_t pos = 0;
  while (pos < ics.size()) {
    const std::size_t crlf = ics.find("\r\n", pos);
    Check(crlf != std::string::npos, "Every ICS line must end with CRLF");
    const std::string_view line(ics.data() + pos, crlf - pos);
    Check(line.size() <= 75, "ICS line exceeded 75-octet RFC 5545 limit");
    Check(!sc_detail::ValidateText(line, "ics_line", true).has_value(),
          "ICS folding broke UTF-8 sequence");
    pos = crlf + 2;
  }

  // 2. All-day multi-day event: inclusive [2026-12-25, 2026-12-27] -> exclusive DTEND 20261228.
  EventDraft all_day{
      .title = "Winter Break",
      .schedule = AllDaySchedule{
          .start_date = year{2026} / December / day{25},
          .end_date = year{2026} / December / day{27},
      },
      .availability = EventAvailability::Free,
  };
  const auto all_day_ics = ExportICalendar(all_day);
  Check(all_day_ics.Succeeded(), "All-day ExportICalendar should succeed");
  Check(all_day_ics.Value().find("DTSTART;VALUE=DATE:20261225\r\n") != std::string::npos,
        "All-day DTSTART mismatch");
  Check(all_day_ics.Value().find("DTEND;VALUE=DATE:20261228\r\n") != std::string::npos,
        "All-day exclusive DTEND mismatch");
  Check(all_day_ics.Value().find("TRANSP:TRANSPARENT\r\n") != std::string::npos,
        "Free event should be TRANSPARENT");

  // 3. Invalid drafts rejected.
  EventDraft invalid_empty_title{.title = ""};
  const auto bad_title = ExportICalendar(invalid_empty_title);
  Check(!bad_title.Succeeded() && bad_title.Error().code == CalendarErrorCode::InvalidArgument,
        "Empty title must fail validation");

  EventDraft inverted_all_day{
      .title = "Bad Dates",
      .schedule = AllDaySchedule{
          .start_date = year{2026} / December / day{26},
          .end_date = year{2026} / December / day{25},
      },
  };
  const auto bad_dates = ExportICalendar(inverted_all_day);
  Check(!bad_dates.Succeeded() && bad_dates.Error().code == CalendarErrorCode::InvalidArgument,
        "Inverted AllDaySchedule must fail validation");
}

void TestStoreCrudValidationCancellationAndObservers() {
  auto fake = std::make_shared<FakeBackend>();
  TaskScope app_tasks;
  std::shared_ptr<CalendarStore> store;

  const Application app{
      EmptyRoot,
      {.application_hooks = {[&](ApplicationContext& context) {
        sc_detail::InstallService(context, [fake](Runtime&) { return fake; }, fake->caps);
        app_tasks = UseApplicationTaskScope();
        store = UseService<CalendarStore>();
      }}},
  };

  TestRuntime runtime(app);

  // Capabilities snapshot works synchronously before any async call.
  const auto caps = store->Capabilities();
  Check(caps.can_list_calendars && caps.can_create_events && caps.can_export_ics &&
            !caps.supports_recurrence_span_future,
        "Capabilities snapshot mismatch");

  // CRUD flow + search_text filtering + chronological sorting + span gating.
  bool crud_done = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto cals = co_await store->ListCalendarsAsync();
    Check(cals.Succeeded() && cals.Value().size() == 2, "Expected 2 calendars");

    const auto base = sys_days{year{2026} / December / day{20}} + hours{10};
    const auto later_id = co_await store->CreateEventAsync(EventDraft{
        .title = "Beta Sync",
        .location = "Room B",
        .schedule = TimedSchedule{.start = base + hours{2}, .end = base + hours{3}},
    });
    Check(later_id.Succeeded(), "Create later event failed");

    const auto earlier_id = co_await store->CreateEventAsync(EventDraft{
        .title = "Alpha Kickoff",
        .notes = "Bring laptop",
        .schedule = TimedSchedule{.start = base, .end = base + hours{1}},
        .recurrence = RecurrenceRule{.frequency = RecurrenceFrequency::Daily, .interval = 1},
    });
    Check(earlier_id.Succeeded(), "Create earlier event failed");

    // Read-only calendar rejection propagated from backend.
    const auto ro = co_await store->CreateEventAsync(EventDraft{
        .calendar_id = CalendarId{"cal-readonly"},
        .title = "Blocked",
        .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{21}),
    });
    Check(!ro.Succeeded() && ro.Error().code == CalendarErrorCode::ReadOnly,
          "Read-only calendar must return ReadOnly");

    // Query returns sorted order (Alpha before Beta).
    const auto all_events = co_await store->QueryEventsAsync(EventQuery{
        .start = base - hours{1},
        .end = base + hours{10},
    });
    Check(all_events.Succeeded() && all_events.Value().size() == 2, "Expected 2 queried events");
    Check(all_events.Value()[0].title == "Alpha Kickoff" && all_events.Value()[1].title == "Beta Sync",
          "Events must be sorted chronologically");

    // Case-insensitive search_text across notes.
    const auto filtered = co_await store->QueryEventsAsync(EventQuery{
        .start = base - hours{1},
        .end = base + hours{10},
        .search_text = "LAPTOP",
    });
    Check(filtered.Succeeded() && filtered.Value().size() == 1 &&
              filtered.Value()[0].title == "Alpha Kickoff",
          "search_text filtering failed");

    // Unsupported recurrence span returns Unsupported before reaching backend.
    const auto unsupported_span = co_await store->UpdateEventAsync(
        {.event_id = earlier_id.Value()}, EventPatch{.title = "Renamed"}, RecurrenceSpan::ThisAndFutureEvents);
    Check(!unsupported_span.Succeeded() && unsupported_span.Error().code == CalendarErrorCode::Unsupported,
          "Unsupported RecurrenceSpan must fail with Unsupported");

    // Partial update preserves notes and clears recurrence.
    const auto updated = co_await store->UpdateEventAsync(
        {.event_id = earlier_id.Value()},
        EventPatch{.title = "Alpha Updated", .recurrence = ClearRecurrence{}},
        RecurrenceSpan::AllEvents);
    Check(updated.Succeeded(), "UpdateEventAsync failed");

    const auto fetched = co_await store->GetEventAsync({.event_id = earlier_id.Value()});
    Check(fetched.Succeeded() && fetched.Value().title == "Alpha Updated" &&
              fetched.Value().notes == "Bring laptop" && !fetched.Value().is_recurring,
          "Partial update semantics failed");

    // Delete event and confirm NotFound afterwards.
    const auto deleted = co_await store->DeleteEventAsync({.event_id = earlier_id.Value()}, RecurrenceSpan::ThisEvent);
    Check(deleted.Succeeded(), "DeleteEventAsync failed");
    const auto after_delete = co_await store->GetEventAsync({.event_id = earlier_id.Value()});
    Check(!after_delete.Succeeded() && after_delete.Error().code == CalendarErrorCode::NotFound,
          "Deleted event should return NotFound");

    crud_done = true;
  });
  runtime.Pump();
  Check(crud_done, "CRUD task did not complete");

  // Change observation: coalescing, multiple subscribers, RAII Stop().
  const auto bad_obs = store->ObserveChanges({});
  Check(!bad_obs.Succeeded() && bad_obs.Error().code == CalendarErrorCode::InvalidArgument,
        "Empty ObserveChanges callback must fail");

  int count_a = 0;
  int count_b = 0;
  auto sub_a_res = store->ObserveChanges([&] { ++count_a; });
  auto sub_b_res = store->ObserveChanges([&] { ++count_b; });
  Check(sub_a_res.Succeeded() && sub_b_res.Succeeded(), "ObserveChanges failed");
  Check(fake->observer_starts == 1, "Multiple subscribers must share one backend observer");

  auto sub_a = std::move(sub_a_res).Value();
  auto sub_b = std::move(sub_b_res).Value();

  // Burst of 3 external notifications coalesces into 1 dispatch on the application thread.
  fake->FireExternalChange();
  fake->FireExternalChange();
  fake->FireExternalChange();
  runtime.Pump();
  Check(count_a == 1 && count_b == 1, "Coalesced notification should deliver once to each subscriber");

  sub_a.Stop();
  Check(fake->observer_stops == 0, "Backend observer must remain active while sub_b is alive");
  fake->FireExternalChange();
  runtime.Pump();
  Check(count_a == 1 && count_b == 2, "Stopped subscriber must not receive further callbacks");

  sub_b.Stop();
  Check(fake->observer_stops == 1, "Backend observer must stop when last subscriber stops");

  // Task cancellation invokes backend CancelHandle and suppresses completion.
  fake->hold_next_list = true;
  bool canceled_task_resumed = false;
  auto handle = app_tasks.Launch([&]() -> Task<void> {
    const auto calendars_result = co_await store->ListCalendarsAsync();
    canceled_task_resumed = calendars_result.Succeeded() || !calendars_result.Succeeded();
  });
  runtime.Pump();
  handle.Cancel();
  Check(fake->list_canceled, "Canceling awaiting Task must invoke backend CancelHandle");
  if (fake->held_list_completion) {
    fake->held_list_completion(CalendarResult<std::vector<CalendarInfo>>::Success(fake->calendars));
  }
  runtime.Pump();
  Check(!canceled_task_resumed, "Canceled Task must not resume after late completion");

  // Runtime retirement: Capabilities becomes all-false, ObserveChanges returns Closed.
  runtime.Shutdown();
  const auto retired_caps = store->Capabilities();
  Check(!retired_caps.can_list_calendars && !retired_caps.can_export_ics,
        "Retired store must report empty capabilities");
  const auto retired_obs = store->ObserveChanges([] {});
  Check(!retired_obs.Succeeded() && retired_obs.Error().code == CalendarErrorCode::Closed,
        "Retired store must report Closed");
}

void TestDefaultPlatformInstall() {
  TaskScope app_tasks;
  std::shared_ptr<CalendarStore> store;
  const Application app{
      EmptyRoot,
      {.application_hooks = {[&](ApplicationContext& context) {
        systemcalendar::Install(context);
        app_tasks = UseApplicationTaskScope();
        store = UseService<CalendarStore>();
      }}},
  };
  TestRuntime runtime(app);

  const auto caps = store->Capabilities();
  Check(caps.can_export_ics, "ExportICalendar must be supported on every platform");
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__)) || defined(__EMSCRIPTEN__)
  Check(!caps.can_list_calendars && !caps.can_create_events && !caps.supports_change_observation,
        "Desktop/Web fallback must report no native calendar store capabilities");
  bool checked = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto list_res = co_await store->ListCalendarsAsync();
    Check(!list_res.Succeeded() && list_res.Error().code == CalendarErrorCode::Unsupported,
          "Fallback ListCalendarsAsync must return Unsupported");
    const auto create_res = co_await store->CreateEventAsync(EventDraft{
        .title = "Fallback Check",
        .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
    });
    Check(!create_res.Succeeded() && create_res.Error().code == CalendarErrorCode::Unsupported,
          "Fallback CreateEventAsync must return Unsupported");
    checked = true;
  });
  runtime.Pump();
  Check(checked, "Fallback task did not complete");
#endif
}

} // namespace

int main() {
  try {
    TestRRuleRoundTripAndScopeControl();
    TestExportICalendar();
    TestStoreCrudValidationCancellationAndObservers();
    TestDefaultPlatformInstall();
    std::cout << "All SystemCalendar contract tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "Test failed: " << ex.what() << "\n";
    return 1;
  }
}
