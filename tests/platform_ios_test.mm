#if !__has_feature(objc_arc)
#error "platform_ios_test.mm requires Objective-C ARC (-fobjc-arc)"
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

View EmptyRoot() { return Text("iOS Calendar Test"); }

void PumpUntil(TestRuntime& runtime, const bool& done) {
  const auto deadline = steady_clock::now() + seconds{10};
  while (!done) {
    runtime.Pump();
    if (done) break;
    Check(steady_clock::now() < deadline, "Timed out waiting for iOS EventKit async task");
    std::this_thread::sleep_for(milliseconds{10});
  }
}

void TestIosCapabilitiesAndEventKit() {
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
  Check(caps.can_list_calendars, "iOS must support listing calendars");
  Check(caps.can_read_events, "iOS must support reading events");
  Check(caps.can_create_events, "iOS must support creating events");
  Check(caps.can_update_events, "iOS must support updating events");
  Check(caps.can_delete_events, "iOS must support deleting events");
  Check(caps.supports_recurrence, "iOS must support recurrence rules");
  Check(caps.supports_recurrence_span_this, "iOS must support RecurrenceSpan::ThisEvent");
  Check(caps.supports_recurrence_span_future, "iOS must support RecurrenceSpan::ThisAndFutureEvents");
  Check(caps.supports_recurrence_span_all, "iOS must support RecurrenceSpan::AllEvents");
  Check(caps.supports_alarms, "iOS must support alarms");
  Check(caps.supports_event_url, "iOS EventKit must support event URLs");
  Check(caps.supports_change_observation, "iOS EventKit must support change observation");
  Check(caps.can_export_ics, "iOS must support RFC 5545 .ics export");

  bool expected_write_only = false;
  if (@available(iOS 17.0, *)) {
    expected_write_only = true;
  }
  Check(caps.supports_write_only_add == expected_write_only,
        "iOS supports_write_only_add must match OS availability");

  // Validation runs before touching EventKit regardless of authorization state.
  bool validation_done = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto bad_create = co_await store->CreateEventAsync(EventDraft{.title = ""});
    Check(!bad_create.Succeeded() && bad_create.Error().code == CalendarErrorCode::InvalidArgument,
          "Empty title must fail validation on iOS");

    const auto bad_all_day = co_await store->CreateEventAsync(EventDraft{
        .title = "Invalid AllDay",
        .schedule = AllDaySchedule{
            .start_date = year{2026} / December / day{26},
            .end_date = year{2026} / December / day{25},
        },
    });
    Check(!bad_all_day.Succeeded() && bad_all_day.Error().code == CalendarErrorCode::InvalidArgument,
          "Inverted AllDaySchedule must fail validation on iOS");

    validation_done = true;
  });
  PumpUntil(runtime, validation_done);

  const EKAuthorizationStatus status = [EKEventStore authorizationStatusForEntityType:EKEntityTypeEvent];
  bool is_full_access = false;
  bool is_write_only = false;
#if defined(__IPHONE_17_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_17_0
  if (@available(iOS 17.0, *)) {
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
      Check(!listed.Succeeded(), "Unauthorized iOS ListCalendarsAsync must fail");
      if (status == EKAuthorizationStatusNotDetermined) {
        Check(listed.Error().code == CalendarErrorCode::PermissionRequired,
              "NotDetermined iOS status must return PermissionRequired");
      } else {
        Check(listed.Error().code == CalendarErrorCode::PermissionDenied,
              "Denied/Restricted/WriteOnly iOS status must return PermissionDenied for reads");
      }

      if (is_write_only) {
        const auto explicit_cal = co_await store->CreateEventAsync(EventDraft{
            .calendar_id = CalendarId{"some-id"},
            .title = "Explicit Calendar Under WriteOnly",
            .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
        });
        Check(!explicit_cal.Succeeded() && explicit_cal.Error().code == CalendarErrorCode::PermissionDenied,
              "Write-only iOS access must reject explicit calendar_id");
      }
      auth_path_done = true;
      co_return;
    }

    const auto calendars = co_await store->ListCalendarsAsync();
    Check(calendars.Succeeded(), "Authorized iOS ListCalendarsAsync must succeed");

    auto observer = store->ObserveChanges([] {});
    Check(observer.Succeeded(), "Authorized iOS ObserveChanges must succeed");
    observer.Value().Stop();

    const auto start = floor<seconds>(system_clock::now()) + hours{48};
    const auto created = co_await store->CreateEventAsync(EventDraft{
        .title = "HuxerUI iOS Integration Test",
        .notes = "Temporary automated test event",
        .location = "Cupertino",
        .url = "https://huxerui.org",
        .schedule = TimedSchedule{.start = start, .end = start + hours{1}, .time_zone = "UTC"},
        .alarms = {{.minutes_before = minutes{15}}},
    });
    if (created.Succeeded()) {
      const EventReference ref{.event_id = created.Value()};
      const auto fetched = co_await store->GetEventAsync(ref);
      Check(fetched.Succeeded() && fetched.Value().title == "HuxerUI iOS Integration Test",
            "iOS GetEventAsync failed to read created event");

      const auto updated = co_await store->UpdateEventAsync(ref, EventPatch{.title = "HuxerUI iOS Updated"});
      Check(updated.Succeeded(), "iOS UpdateEventAsync failed");

      const auto deleted = co_await store->DeleteEventAsync(ref);
      Check(deleted.Succeeded(), "iOS DeleteEventAsync failed to clean up test event");
    } else {
      Check(created.Error().code == CalendarErrorCode::NoDefaultCalendar,
            "Unexpected iOS EventKit create failure");
    }

    auth_path_done = true;
  });
  PumpUntil(runtime, auth_path_done);
}

} // namespace

int main() {
  try {
    TestIosCapabilitiesAndEventKit();
    std::cout << "iOS SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "iOS SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
