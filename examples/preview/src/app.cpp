#include <huxerui/huxerui.h>
#include <huxerui/systemcalendar.h>

#include <chrono>
#include <string>

using namespace huxerui;
using namespace huxerui::systemcalendar;
using namespace std::chrono;

namespace {

std::string BoolText(bool value) { return value ? "yes" : "no"; }

std::string PermissionStatusText(PermissionStatus status) {
  switch (status) {
    case PermissionStatus::NotDetermined: return "NotDetermined";
    case PermissionStatus::Granted: return "Granted";
    case PermissionStatus::Denied: return "Denied";
    case PermissionStatus::PermanentlyDenied: return "PermanentlyDenied";
    case PermissionStatus::Restricted: return "Restricted";
    case PermissionStatus::Unavailable: return "Unavailable";
    case PermissionStatus::Provisional: return "Provisional";
    case PermissionStatus::Limited: return "Limited";
    case PermissionStatus::SystemDisabled: return "SystemDisabled";
  }
  return "Unknown";
}

EventDraft MakeSampleDraft() {
  const auto start = floor<seconds>(system_clock::now()) + hours{1};
  return EventDraft{
      .title = "HuxerUI Calendar Demo",
      .notes = "Created with HuxerUI::SystemCalendar",
      .location = "Conference Room A",
      .url = "https://huxerui.org",
      .schedule = TimedSchedule{
          .start = start,
          .end = start + hours{1},
      },
      .availability = EventAvailability::Busy,
      .alarms = {{.minutes_before = minutes{15}}},
  };
}

} // namespace

View App() {
  const auto store = UseService<CalendarStore>();
  const auto app = UseApplication();
  const auto tasks = UseTaskScope();
  const auto caps = store->Capabilities();

  auto status = UseState(std::string{"Ready"});
  auto output = UseState(std::string{});

  const std::string capability_summary =
      "Read: " + BoolText(caps.can_read_events) +
      " | Create: " + BoolText(caps.can_create_events) +
      " | Write-Only Add: " + BoolText(caps.supports_write_only_add) +
      " | Recurrence: " + BoolText(caps.supports_recurrence) +
      " | Observe: " + BoolText(caps.supports_change_observation) +
      " | ICS Export: " + BoolText(caps.can_export_ics);

  return MaterialTheme {
      Column {
          Text("HuxerUI SystemCalendar Preview", TextRole::Title),
          Text(capability_summary),
          Flow {
              Button("Request Read/Write").OnClick([app, tasks, status] {
                tasks.Launch([app, status]() -> Task<void> {
                  const auto perm = co_await app.RequestPermissionAsync(Permission::CalendarReadWrite);
                  status = "CalendarReadWrite: " + PermissionStatusText(perm);
                });
              }),
              Button("List Calendars").OnClick([store, tasks, status, output] {
                tasks.Launch([store, status, output]() -> Task<void> {
                  auto result = co_await store->ListCalendarsAsync();
                  if (!result.Succeeded()) {
                    status = "ListCalendars failed: " + result.Error().message;
                    co_return;
                  }
                  std::string lines;
                  for (const auto& cal : result.Value()) {
                    lines += cal.title + " (" + cal.account_name + ", writable=" + BoolText(cal.is_writable) + ")\n";
                  }
                  status = "Found " + std::to_string(result.Value().size()) + " calendar(s)";
                  output = lines.empty() ? "(none)" : lines;
                });
              }),
              Button("Query 30 Days").OnClick([store, tasks, status, output] {
                tasks.Launch([store, status, output]() -> Task<void> {
                  const auto now = system_clock::now();
                  auto result = co_await store->QueryEventsAsync({
                      .start = now - hours{24},
                      .end = now + hours{24 * 30},
                  });
                  if (!result.Succeeded()) {
                    status = "QueryEvents failed: " + result.Error().message;
                    co_return;
                  }
                  std::string lines;
                  for (const auto& ev : result.Value()) {
                    lines += ev.title + (ev.is_recurring ? " [recurring]" : "") + "\n";
                  }
                  status = "Found " + std::to_string(result.Value().size()) + " event(s)";
                  output = lines.empty() ? "(no events in window)" : lines;
                });
              }),
              Button("Create Sample").OnClick([store, tasks, status, output] {
                tasks.Launch([store, status, output]() -> Task<void> {
                  auto result = co_await store->CreateEventAsync(MakeSampleDraft());
                  if (!result.Succeeded()) {
                    status = "CreateEvent failed: " + result.Error().message;
                    co_return;
                  }
                  status = "Created event";
                  output = "EventId: " + result.Value().value;
                });
              }),
              Button("Export .ics").OnClick([status, output] {
                auto ics = ExportICalendar(MakeSampleDraft());
                if (!ics.Succeeded()) {
                  status = "ExportICalendar failed: " + ics.Error().message;
                  return;
                }
                status = "Exported RFC 5545 .ics (" + std::to_string(ics.Value().size()) + " bytes)";
                output = ics.Value();
              }),
          }.With(Spacing(8.0F)),
          Text(status),
          Text(output),
      }.With(Spacing(12.0F), Padding(16.0F))
  };
}

const Application application{
    App,
    {
        .window = {
            .title = "Lib-SystemCalendar Preview",
            .initial_size = {860.0F, 560.0F},
        },
        .application_hooks = {huxerui::systemcalendar::Install},
    },
};
