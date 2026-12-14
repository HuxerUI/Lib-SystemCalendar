#if !__has_feature(objc_arc)
#error "platform_macos_test.mm requires Objective-C ARC (-fobjc-arc)"
#endif

#import <EventKit/EventKit.h>
#import <Foundation/Foundation.h>

#include "systemcalendar_test_runtime.h"

#include <huxerui/huxerui.h>
#include <huxerui/systemcalendar.h>

#include <chrono>
#include <iostream>
#include <memory>
#include <thread>

namespace {

using namespace huxerui;
using namespace huxerui::systemcalendar;
using namespace huxerui::systemcalendar::testing;
using namespace std::chrono;

View EmptyRoot() { return Text("macOS Calendar Test"); }

void PumpUntil(TestRuntime& runtime, const bool& done) {
  const auto deadline = steady_clock::now() + seconds{10};
  while (!done) {
    runtime.Pump();
    if (done) break;
    Check(steady_clock::now() < deadline, "Timed out waiting for macOS EventKit async task");
    std::this_thread::sleep_for(milliseconds{10});
  }
}

void TestMacOsCapabilitiesAndEventKit() {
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
  Check(caps.can_list_calendars, "macOS must support listing calendars");
  Check(caps.can_read_events, "macOS must support reading events");
  Check(caps.can_create_events, "macOS must support creating events");
  Check(caps.can_update_events, "macOS must support updating events");
  Check(caps.can_delete_events, "macOS must support deleting events");
  Check(caps.supports_recurrence, "macOS must support recurrence rules");
  Check(caps.supports_recurrence_span_this, "macOS must support RecurrenceSpan::ThisEvent");
  Check(caps.supports_recurrence_span_future, "macOS must support RecurrenceSpan::ThisAndFutureEvents");
  Check(caps.supports_recurrence_span_all, "macOS must support RecurrenceSpan::AllEvents");
  Check(caps.supports_alarms, "macOS must support alarms");
  Check(caps.supports_event_url, "macOS EventKit must support event URLs");
  Check(caps.supports_change_observation, "macOS EventKit must support change observation");
  Check(caps.can_export_ics, "macOS must support RFC 5545 .ics export");

  bool expected_write_only = false;
  if (@available(macOS 14.0, *)) {
    expected_write_only = true;
  }
  Check(caps.supports_write_only_add == expected_write_only,
        "macOS supports_write_only_add must match OS availability");

  // Validation runs before touching EventKit regardless of authorization state.
  bool validation_done = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto bad_create = co_await store->CreateEventAsync(EventDraft{.title = ""});
    Check(!bad_create.Succeeded() && bad_create.Error().code == CalendarErrorCode::InvalidArgument,
          "Empty title must fail validation on macOS");

    const auto now = system_clock::now();
    const auto bad_query = co_await store->QueryEventsAsync({.start = now, .end = now});
    Check(!bad_query.Succeeded() && bad_query.Error().code == CalendarErrorCode::InvalidArgument,
          "Zero-length EventQuery must fail validation on macOS");

    validation_done = true;
  });
  PumpUntil(runtime, validation_done);

  const EKAuthorizationStatus status = [EKEventStore authorizationStatusForEntityType:EKEntityTypeEvent];
  bool is_full_access = false;
  bool is_write_only = false;
#if defined(__MAC_14_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_14_0
  if (@available(macOS 14.0, *)) {
    is_full_access = (status == EKAuthorizationStatusFullAccess);
    is_write_only = (status == EKAuthorizationStatusWriteOnly);
  } else {
    is_full_access = (status == EKAuthorizationStatusAuthorized);
  }
#else
  is_full_access = (status == EKAuthorizationStatusAuthorized);
#endif

  bool auth_path_done = false;
  app_tasks.Launch([&]() -> Task<void> {
    if (!is_full_access) {
      const auto listed = co_await store->ListCalendarsAsync();
      Check(!listed.Succeeded(), "Unauthorized macOS ListCalendarsAsync must fail");
      if (status == EKAuthorizationStatusNotDetermined) {
        Check(listed.Error().code == CalendarErrorCode::PermissionRequired,
              "NotDetermined macOS status must return PermissionRequired");
      } else {
        Check(listed.Error().code == CalendarErrorCode::PermissionDenied,
              "Denied/Restricted/WriteOnly macOS status must return PermissionDenied for reads");
      }

      if (is_write_only) {
        const auto explicit_cal = co_await store->CreateEventAsync(EventDraft{
            .calendar_id = CalendarId{"some-id"},
            .title = "Explicit Calendar Under WriteOnly",
            .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
        });
        Check(!explicit_cal.Succeeded() && explicit_cal.Error().code == CalendarErrorCode::PermissionDenied,
              "Write-only macOS access must reject explicit calendar_id");
      }
      auth_path_done = true;
      co_return;
    }

    // Live EventKit round-trip when full access is already granted on this macOS host.
    const auto calendars = co_await store->ListCalendarsAsync();
    Check(calendars.Succeeded(), "Authorized macOS ListCalendarsAsync must succeed");

    auto observer = store->ObserveChanges([] {});
    Check(observer.Succeeded(), "Authorized macOS ObserveChanges must succeed");
    observer.Value().Stop();

    const auto start = floor<seconds>(system_clock::now()) + hours{48};
    const auto created = co_await store->CreateEventAsync(EventDraft{
        .title = "HuxerUI macOS Integration Test",
        .notes = "Temporary automated test event",
        .location = "Cupertino",
        .url = "https://huxerui.org",
        .schedule = TimedSchedule{.start = start, .end = start + hours{1}, .time_zone = "UTC"},
        .alarms = {{.minutes_before = minutes{10}}},
    });
    if (created.Succeeded()) {
      const EventReference ref{.event_id = created.Value()};
      const auto fetched = co_await store->GetEventAsync(ref);
      Check(fetched.Succeeded() && fetched.Value().title == "HuxerUI macOS Integration Test",
            "macOS GetEventAsync failed to read created event");

      const auto updated = co_await store->UpdateEventAsync(ref, EventPatch{.title = "HuxerUI macOS Updated"});
      Check(updated.Succeeded(), "macOS UpdateEventAsync failed");

      const auto queried = co_await store->QueryEventsAsync({
          .start = start - hours{1},
          .end = start + hours{2},
          .search_text = "macOS Updated",
      });
      Check(queried.Succeeded() && !queried.Value().empty(),
            "macOS QueryEventsAsync did not return updated event");

      const auto deleted = co_await store->DeleteEventAsync(ref);
      Check(deleted.Succeeded(), "macOS DeleteEventAsync failed to clean up test event");
    } else {
      Check(created.Error().code == CalendarErrorCode::NoDefaultCalendar,
            "Unexpected macOS EventKit create failure");
    }

    auth_path_done = true;
  });
  PumpUntil(runtime, auth_path_done);
}

} // namespace

int main() {
  try {
    TestMacOsCapabilitiesAndEventKit();
    std::cout << "macOS SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "macOS SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
