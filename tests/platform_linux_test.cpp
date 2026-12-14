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

View EmptyRoot() { return Text("Linux Calendar Test"); }

void TestLinuxCapabilitiesAndFallback() {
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
  Check(!caps.can_list_calendars, "Linux must report can_list_calendars == false");
  Check(!caps.can_read_events, "Linux must report can_read_events == false");
  Check(!caps.can_create_events, "Linux must report can_create_events == false");
  Check(!caps.can_update_events, "Linux must report can_update_events == false");
  Check(!caps.can_delete_events, "Linux must report can_delete_events == false");
  Check(!caps.supports_write_only_add, "Linux must report supports_write_only_add == false");
  Check(!caps.supports_change_observation, "Linux must report supports_change_observation == false");
  Check(caps.can_export_ics, "Linux must support RFC 5545 .ics export");

  const auto obs = store->ObserveChanges([] {});
  Check(!obs.Succeeded() && obs.Error().code == CalendarErrorCode::Unsupported,
        "Linux ObserveChanges must fail with Unsupported");

  bool finished = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto now = sys_days{year{2026} / December / day{20}} + hours{10};

    const auto listed = co_await store->ListCalendarsAsync();
    Check(!listed.Succeeded() && listed.Error().code == CalendarErrorCode::Unsupported,
          "Linux ListCalendarsAsync must return Unsupported");

    const auto queried = co_await store->QueryEventsAsync({.start = now, .end = now + hours{24}});
    Check(!queried.Succeeded() && queried.Error().code == CalendarErrorCode::Unsupported,
          "Linux QueryEventsAsync must return Unsupported");

    const auto fetched = co_await store->GetEventAsync({.event_id = {"linux-1"}});
    Check(!fetched.Succeeded() && fetched.Error().code == CalendarErrorCode::Unsupported,
          "Linux GetEventAsync must return Unsupported");

    const EventDraft draft{
        .title = "Linux ICS Fallback Event",
        .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
    };

    const auto created = co_await store->CreateEventAsync(draft);
    Check(!created.Succeeded() && created.Error().code == CalendarErrorCode::Unsupported,
          "Linux CreateEventAsync must return Unsupported");

    const auto updated = co_await store->UpdateEventAsync({.event_id = {"linux-1"}}, EventPatch{.title = "Edited"});
    Check(!updated.Succeeded() && updated.Error().code == CalendarErrorCode::Unsupported,
          "Linux UpdateEventAsync must return Unsupported");

    const auto deleted = co_await store->DeleteEventAsync({.event_id = {"linux-1"}});
    Check(!deleted.Succeeded() && deleted.Error().code == CalendarErrorCode::Unsupported,
          "Linux DeleteEventAsync must return Unsupported");

    const auto ics = ExportICalendar(draft);
    Check(ics.Succeeded() && ics.Value().find("DTSTART;VALUE=DATE:20261225\r\n") != std::string::npos,
          "Linux ExportICalendar fallback must succeed");

    finished = true;
  });
  runtime.Pump();
  Check(finished, "Linux fallback task did not complete");
}

} // namespace

int main() {
  try {
    TestLinuxCapabilitiesAndFallback();
    std::cout << "Linux SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "Linux SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
