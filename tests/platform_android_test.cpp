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

View EmptyRoot() { return Text("Android Calendar Test"); }

void TestAndroidCapabilitiesAndGuards() {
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
  Check(caps.can_list_calendars, "Android must support listing calendars");
  Check(caps.can_read_events, "Android must support reading events");
  Check(caps.can_create_events, "Android must support creating events");
  Check(caps.can_update_events, "Android must support updating events");
  Check(caps.can_delete_events, "Android must support deleting events");
  Check(!caps.supports_write_only_add, "Android must report supports_write_only_add == false");
  Check(caps.supports_recurrence, "Android must support recurrence rules");
  Check(caps.supports_recurrence_span_this, "Android must support RecurrenceSpan::ThisEvent");
  Check(!caps.supports_recurrence_span_future, "Android must report supports_recurrence_span_future == false");
  Check(caps.supports_recurrence_span_all, "Android must support RecurrenceSpan::AllEvents");
  Check(caps.supports_alarms, "Android must support alarms");
  Check(!caps.supports_event_url, "Android must report supports_event_url == false");
  Check(caps.supports_change_observation, "Android must support ContentObserver change observation");
  Check(caps.can_export_ics, "Android must support RFC 5545 .ics export");

  bool finished = false;
  app_tasks.Launch([&]() -> Task<void> {
    const auto unsupported_update = co_await store->UpdateEventAsync(
        {.event_id = {"42"}}, EventPatch{.title = "Split"}, RecurrenceSpan::ThisAndFutureEvents);
    Check(!unsupported_update.Succeeded() && unsupported_update.Error().code == CalendarErrorCode::Unsupported,
          "Android UpdateEventAsync with ThisAndFutureEvents must fail with Unsupported");

    const auto unsupported_delete =
        co_await store->DeleteEventAsync({.event_id = {"42"}}, RecurrenceSpan::ThisAndFutureEvents);
    Check(!unsupported_delete.Succeeded() && unsupported_delete.Error().code == CalendarErrorCode::Unsupported,
          "Android DeleteEventAsync with ThisAndFutureEvents must fail with Unsupported");

    const auto bad_draft = co_await store->CreateEventAsync(EventDraft{.title = ""});
    Check(!bad_draft.Succeeded() && bad_draft.Error().code == CalendarErrorCode::InvalidArgument,
          "Empty title must fail validation on Android");

    const auto ics = ExportICalendar(EventDraft{
        .title = "Android Export Check",
        .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
    });
    Check(ics.Succeeded() && ics.Value().find("SUMMARY:Android Export Check\r\n") != std::string::npos,
          "Android ExportICalendar must succeed");

    finished = true;
  });
  runtime.Pump();
  Check(finished, "Android guard task did not complete");

  runtime.Shutdown();
  Check(!store->Capabilities().can_list_calendars, "Retired store must report empty capabilities");
}

} // namespace

int main() {
  try {
    TestAndroidCapabilitiesAndGuards();
    std::cout << "Android SystemCalendar platform tests passed.\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "Android SystemCalendar test failed: " << ex.what() << "\n";
    return 1;
  }
}
