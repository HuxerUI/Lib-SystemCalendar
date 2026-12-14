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

View EmptyRoot() { return Text("Web Calendar Test"); }

void TestWebCapabilitiesAndFallback() {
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
  Check(!caps.can_list_calendars, "Web must report can_list_calendars == false");
  Check(!caps.can_read_events, "Web must report can_read_events == false");
  Check(!caps.can_create_events, "Web must report can_create_events == false");
  Check(!caps.can_update_events, "Web must report can_update_events == false");
  Check(!caps.can_delete_events, "Web must report can_delete_events == false");
  Check(!caps.supports_write_only_add, "Web must report supports_write_only_add == false");
  Check(!caps.supports_change_observation, "Web must report supports_change_observation == false");
  Check(caps.can_export_ics, "Web must support RFC 5545 .ics export");

  const auto obs = store->ObserveChanges([] {});
  Check(!obs.Succeeded() && obs.Error().code == CalendarErrorCode::Unsupported,
        "Web ObserveChanges must fail with Unsupported");

  bool finished = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto now = sys_days{year{2026} / December / day{20}} + hours{10};

    const auto listed = co_await store->ListCalendarsAsync();
    Check(!listed.Succeeded() && listed.Error().code == CalendarErrorCode::Unsupported,
          "Web ListCalendarsAsync must return Unsupported");

    const auto queried = co_await store->QueryEventsAsync({.start = now, .end = now + hours{24}});
    Check(!queried.Succeeded() && queried.Error().code == CalendarErrorCode::Unsupported,
          "Web QueryEventsAsync must return Unsupported");

    const EventDraft draft{
        .title = "Web ICS Download Event",
        .schedule = TimedSchedule{.start = now, .end = now + hours{2}},
    };

    const auto created = co_await store->CreateEventAsync(draft);
    Check(!created.Succeeded() && created.Error().code == CalendarErrorCode::Unsupported,
          "Web CreateEventAsync must return Unsupported");

    const auto updated = co_await store->UpdateEventAsync({.event_id = {"web-1"}}, EventPatch{.title = "Edited"});
    Check(!updated.Succeeded() && updated.Error().code == CalendarErrorCode::Unsupported,
          "Web UpdateEventAsync must return Unsupported");

    const auto deleted = co_await store->DeleteEventAsync({.event_id = {"web-1"}});
    Check(!deleted.Succeeded() && deleted.Error().code == CalendarErrorCode::Unsupported,
          "Web DeleteEventAsync must return Unsupported");

    const auto ics = ExportICalendar(draft);
    Check(ics.Succeeded() && ics.Value().find("SUMMARY:Web ICS Download Event\r\n") != std::string::npos,
          "Web ExportICalendar fallback must succeed");

    finished = true;
  });
  runtime.Pump();
  Check(finished, "Web fallback task did not complete");
}

} // namespace

int main() {
  try {
    TestWebCapabilitiesAndFallback();
    std::cout << "Web SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "Web SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
