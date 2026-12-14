#include "systemcalendar_test_runtime.h"

#include <huxerui/huxerui.h>
#include <huxerui/systemcalendar.h>

#include <chrono>
#include <iostream>
#include <memory>

namespace {

using namespace huxerui;
using namespace huxerui::systemcalendar;
using namespace huxerui::systemcalendar::testing;
using namespace std::chrono;

View EmptyRoot() { return Text("Windows Calendar Test"); }

void TestWindowsCapabilitiesAndFallback() {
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
  Check(!caps.can_list_calendars, "Windows must report can_list_calendars == false");
  Check(!caps.can_read_events, "Windows must report can_read_events == false");
  Check(!caps.can_create_events, "Windows must report can_create_events == false");
  Check(!caps.can_update_events, "Windows must report can_update_events == false");
  Check(!caps.can_delete_events, "Windows must report can_delete_events == false");
  Check(!caps.supports_write_only_add, "Windows must report supports_write_only_add == false");
  Check(!caps.supports_recurrence, "Windows must report supports_recurrence == false");
  Check(!caps.supports_change_observation, "Windows must report supports_change_observation == false");
  Check(caps.can_export_ics, "Windows must support RFC 5545 .ics export");

  const auto obs = store->ObserveChanges([] {});
  Check(!obs.Succeeded() && obs.Error().code == CalendarErrorCode::Unsupported,
        "Windows ObserveChanges must fail with Unsupported");

  bool finished = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto now = sys_days{year{2026} / December / day{20}} + hours{10};

    const auto listed = co_await store->ListCalendarsAsync();
    Check(!listed.Succeeded() && listed.Error().code == CalendarErrorCode::Unsupported,
          "Windows ListCalendarsAsync must return Unsupported");

    const auto queried = co_await store->QueryEventsAsync({.start = now, .end = now + hours{24}});
    Check(!queried.Succeeded() && queried.Error().code == CalendarErrorCode::Unsupported,
          "Windows QueryEventsAsync must return Unsupported");

    const auto fetched = co_await store->GetEventAsync({.event_id = {"win-1"}});
    Check(!fetched.Succeeded() && fetched.Error().code == CalendarErrorCode::Unsupported,
          "Windows GetEventAsync must return Unsupported");

    const EventDraft draft{
        .title = "Windows ICS Fallback Event",
        .location = "Seattle",
        .schedule = TimedSchedule{.start = now, .end = now + hours{1}, .time_zone = "America/Los_Angeles"},
        .alarms = {{.minutes_before = minutes{15}}},
    };

    const auto created = co_await store->CreateEventAsync(draft);
    Check(!created.Succeeded() && created.Error().code == CalendarErrorCode::Unsupported,
          "Windows CreateEventAsync must return Unsupported");

    const auto updated = co_await store->UpdateEventAsync({.event_id = {"win-1"}}, EventPatch{.title = "Edited"});
    Check(!updated.Succeeded() && updated.Error().code == CalendarErrorCode::Unsupported,
          "Windows UpdateEventAsync must return Unsupported");

    const auto deleted = co_await store->DeleteEventAsync({.event_id = {"win-1"}});
    Check(!deleted.Succeeded() && deleted.Error().code == CalendarErrorCode::Unsupported,
          "Windows DeleteEventAsync must return Unsupported");

    const auto ics = ExportICalendar(draft);
    Check(ics.Succeeded() && ics.Value().find("SUMMARY:Windows ICS Fallback Event\r\n") != std::string::npos,
          "Windows ExportICalendar fallback must succeed");

    finished = true;
  });
  runtime.Pump();
  Check(finished, "Windows fallback task did not complete");

  runtime.Shutdown();
  Check(!store->Capabilities().can_export_ics, "Capabilities must clear after runtime retirement");
}

} // namespace

int main() {
  try {
    TestWindowsCapabilitiesAndFallback();
    std::cout << "Windows SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "Windows SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
