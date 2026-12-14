# Lib-SystemCalendar

Lib-SystemCalendar is a C++20 library for [HuxerUI](https://github.com/HuxerUI/HuxerUI) that provides headless access
to operating-system calendar data stores and portable RFC 5545 `.ics` export. Applications link
`HuxerUI::SystemCalendar` and use the `huxerui::systemcalendar` namespace.

This library accesses operating-system calendar containers and events only; it does not provide calendar UI widgets
(HuxerUI Core supplies `DatePicker` and `TimePicker`).

## Integration

Use CMake 3.20 or later and load the HuxerUI SDK with `find_package(HuxerUI CONFIG REQUIRED)`. Add **one** of the
following calls after creating your application's CMake target.

### CMake

#### Git tag

Set `LIB_SYSTEMCALENDAR_TAG` to an existing
[Lib-SystemCalendar Git tag](https://github.com/HuxerUI/Lib-SystemCalendar/tags), such as a release tag. Pass the plain
tag name without the `refs/tags/` prefix.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::SystemCalendar
    URL "https://github.com/HuxerUI/Lib-SystemCalendar.git"
    TAG "${LIB_SYSTEMCALENDAR_TAG}"
)
```

#### Git commit

Use the full 40-character SHA to pin a specific revision.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::SystemCalendar
    URL "https://github.com/HuxerUI/Lib-SystemCalendar.git"
    COMMIT "${LIB_SYSTEMCALENDAR_COMMIT}"
)
```

Include `<huxerui/systemcalendar.h>` in CMake consumers.

### mcpp

Add the repository dependency to the application's `mcpp.toml` and import the module in C++23 sources.

```toml
[dependencies]
Lib-SystemCalendar = { git = "https://github.com/HuxerUI/Lib-SystemCalendar.git", tag = "v0.1.0" }
```

```cpp
import huxerui;
import SystemCalendar;
```

### Platform permission declarations

Applications own their platform manifests, privacy descriptions, and runtime permission prompts. `CalendarStore`
operations never display system authorization dialogs implicitly.

- **iOS and macOS (`Info.plist`)**:
  - `NSCalendarsWriteOnlyUsageDescription` for `Permission::CalendarAdd` on iOS 17+ and macOS 14+
  - `NSCalendarsFullAccessUsageDescription` for `Permission::CalendarReadWrite` on iOS 17+ and macOS 14+
  - `NSCalendarsUsageDescription` for earlier iOS and macOS versions
- **Android (`AndroidManifest.xml`)**:
  - `<uses-permission android:name="android.permission.READ_CALENDAR" />`
  - `<uses-permission android:name="android.permission.WRITE_CALENDAR" />`

## Quick start

Register `huxerui::systemcalendar::Install` once in `AppOptions::application_hooks`. Acquire `CalendarStore` through
`UseService<CalendarStore>()` and run asynchronous store operations inside a `TaskScope` on the application thread.

```cpp
#include <huxerui/huxerui.h>
#include <huxerui/systemcalendar.h>

#include <chrono>
#include <string>

using namespace huxerui;
using namespace huxerui::systemcalendar;
using namespace std::chrono;

[[huxerui::composable]]
View ScheduleAction() {
  auto app = UseApplication();
  auto store = UseService<CalendarStore>();
  auto tasks = UseTaskScope();
  auto status = UseState(std::string{"Ready"});

  return Column {
      Button("Add Release Day").OnClick([app, store, tasks, status] {
        tasks.Launch([app, store, status]() -> Task<void> {
          EventDraft draft{
              .title = "Release Review",
              .location = "Room 301",
              .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
              .alarms = {{.minutes_before = minutes{30}}},
          };

          const auto caps = store->Capabilities();
          if (!caps.can_create_events) {
            const auto ics = ExportICalendar(draft);
            status = ics.Succeeded()
                         ? "Exported .ics (" + std::to_string(ics.Value().size()) + " bytes)"
                         : ics.Error().message;
            co_return;
          }

          const Permission needed = caps.supports_write_only_add
                                        ? Permission::CalendarAdd
                                        : Permission::CalendarReadWrite;
          auto auth = co_await app.CheckPermissionAsync(needed);
          if (auth == PermissionStatus::NotDetermined) {
            auth = co_await app.RequestPermissionAsync(needed);
          }
          if (auth != PermissionStatus::Granted) {
            status = "Calendar permission was not granted.";
            co_return;
          }

          const auto created = co_await store->CreateEventAsync(std::move(draft));
          status = created.Succeeded()
                       ? "Created event: " + created.Value().value
                       : created.Error().message;
        });
      }),
      Text(status),
  }.With(Spacing(8.0F));
}

View App() {
  return MaterialTheme {ScheduleAction()};
}

const Application application{
    App,
    {.application_hooks = {huxerui::systemcalendar::Install}},
};
```

## Capabilities

| Use case | Public API |
| --- | --- |
| Discover backend support before presenting calendar actions | `CalendarStore::Capabilities()`, `CalendarCapabilities`. [Header](include/huxerui/systemcalendar.h) |
| Enumerate system calendar containers and metadata | `CalendarStore::ListCalendarsAsync()`, `CalendarInfo`, `CalendarId` |
| Query expanded event occurrences in a time window | `CalendarStore::QueryEventsAsync()`, `EventQuery`, `CalendarEvent` |
| Read, create, partially update, or delete events | `GetEventAsync()`, `CreateEventAsync()`, `UpdateEventAsync()`, `DeleteEventAsync()`, `EventDraft`, `EventPatch` |
| Represent timed events with IANA time zones or floating all-day dates | `EventSchedule`, `TimedSchedule`, `AllDaySchedule` |
| Define bounded portable recurrence rules and mutation scopes | `RecurrenceRule`, `RecurrenceEnd`, `RecurrencePatch`, `RecurrenceSpan` |
| Observe external mutations to the system calendar store | `CalendarStore::ObserveChanges()`, `ChangeSubscription` |
| Export RFC 5545 `.ics` fallback documents on any platform | `ExportICalendar()` |

## Platform support

| Platform | Backend | Store CRUD | Write-only `CalendarAdd` | `ThisAndFutureEvents` | Event URL | Change observation | `.ics` export |
| --- | --- | --- | --- | --- | --- | --- | --- |
| iOS | EventKit (`platform/ios`) | Supported | iOS 17+ | Supported | Supported | Supported | Supported |
| macOS | EventKit (`platform/macos`) | Supported | macOS 14+ | Supported | Supported | Supported | Supported |
| Android | `CalendarContract` (`platform/android`) | Supported | Requires `CalendarReadWrite` | `Unsupported` | Unsupported | Supported | Supported |
| Windows | Fallback (`platform/windows`) | `Unsupported` | — | — | — | `Unsupported` | Supported |
| Linux | Fallback (`platform/linux`) | `Unsupported` | — | — | — | `Unsupported` | Supported |
| Web | Fallback (`platform/web`) | `Unsupported` | — | — | — | `Unsupported` | Supported |

### Platform notes

- **iOS and macOS**: EventKit backends run on dedicated serial dispatch queues. On iOS 17+ and macOS 14+, leaving
  `EventDraft::calendar_id` empty allows `CreateEventAsync()` to write directly into the default calendar with
  `Permission::CalendarAdd` alone. Query ranges longer than four years are chunked transparently.
- **Android**: Requires API 23 or later. `CalendarContract` stores all-day events at UTC midnight; the adapter converts
  inclusive `AllDaySchedule` ranges automatically and compensates for local time zone boundaries during queries.
  Recurring events store `DURATION` instead of `DTEND`, and `RecurrenceSpan::ThisEvent` creates exception rows via
  `CONTENT_EXCEPTION_URI`.
- **Windows, Linux, and Web**: No uniform headless OS calendar store is available to standard desktop or browser
  applications. Store operations deterministically return `CalendarErrorCode::Unsupported`, and applications can fall
  back to `ExportICalendar()`.

## Preview

The [preview app](examples/preview) demonstrates capability inspection, runtime permission requests, calendar listing,
30-day event queries, sample event creation, and RFC 5545 `.ics` export.

```sh
cd examples/preview
huxerui run macos --config debug
```

## Automated tests

Enable `HUXERUI_SYSTEMCALENDAR_BUILD_TESTS=ON` to build the cross-platform contract suite together with the active
platform's native test target (Windows, Linux, macOS, iOS, Android, or Web):

```sh
cmake -S . -B build/tests -G Ninja \
    -DHUXERUI_HOME=/path/to/huxerui-sdk \
    -DHUXERUI_SYSTEMCALENDAR_BUILD_TESTS=ON \
    -DCMAKE_BUILD_TYPE=Debug
cmake --build build/tests
ctest --test-dir build/tests --output-on-failure
```

For Android JVM unit tests of `SystemCalendarModule`, run Gradle from `platform/android`:

```sh
cd platform/android
./gradlew :testDebugUnitTest
```

## License

Lib-SystemCalendar is distributed under the [MIT License](LICENSE).
