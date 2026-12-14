#pragma once

/// @file
/// @brief Operating-system calendar store access and RFC 5545 export for HuxerUI.
///
/// Include <huxerui/systemcalendar.h> and link HuxerUI::SystemCalendar, or use `import SystemCalendar;` with mcpp.
/// Register huxerui::systemcalendar::Install in AppOptions::application_hooks, then acquire CalendarStore through
/// UseService<CalendarStore>().
///
/// This library accesses operating-system calendar data stores without providing calendar UI widgets. Applications own
/// platform privacy declarations and interactive authorization flows through UseApplication().CheckPermissionAsync()
/// and UseApplication().RequestPermissionAsync() using Permission::CalendarAdd or Permission::CalendarReadWrite. Store
/// operations never present system permission prompts implicitly.
///
/// Launch and await returned Tasks on the original application thread. Canceling an awaiting Task suppresses result
/// delivery without rolling back writes already accepted by the operating system.
///
/// iOS and macOS use EventKit, and Android uses CalendarContract. Windows, Linux, and Web report no native store
/// capabilities and return CalendarErrorCode::Unsupported from store operations; ExportICalendar() is available on
/// every platform.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <huxerui/app.h>
#include <huxerui/color.h>
#include <huxerui/data.h>
#include <huxerui/task.h>

namespace huxerui::systemcalendar {

namespace detail {
class Service;
} // namespace detail

/// @brief Portable categories for system calendar store and `.ics` export failures.
///
/// Use CalendarError::code for programmatic decisions. Task cancellation suppresses delivery rather than producing an
/// error code.
enum class CalendarErrorCode {
  /// The current platform, backend, or requested recurrence span does not support the operation.
  Unsupported,
  /// Calendar authorization has not been granted yet (`PermissionStatus::NotDetermined`).
  PermissionRequired,
  /// Calendar access was denied by the user, restricted by policy, or limited to write-only access when read access
  /// is required.
  PermissionDenied,
  /// Required application configuration, such as Android manifest permissions, is missing.
  ConfigurationMissing,
  /// A request field, time interval, date, time zone identifier, callback, or recurrence rule is invalid.
  InvalidArgument,
  /// The requested calendar container, event, or recurring occurrence does not exist.
  NotFound,
  /// The target calendar container or event does not allow modifications or deletions.
  ReadOnly,
  /// No default writable calendar is configured on the device.
  NoDefaultCalendar,
  /// A concurrent store mutation or incompatible recurring event state prevented applying the change.
  Conflict,
  /// The owning HuxerUI application runtime has shut down.
  Closed,
  /// The underlying operating-system calendar store failed without a more specific portable category.
  PlatformFailure,
};

/// @brief A calendar operation failure with a portable category and diagnostic text.
struct CalendarError {
  /// Portable category suitable for application error handling.
  CalendarErrorCode code = CalendarErrorCode::PlatformFailure;
  /// Human-readable diagnostic text; wording may vary across platforms and library versions.
  std::string message;

  bool operator==(const CalendarError&) const = default;
};

/// @brief Either a successful calendar operation payload or a CalendarError.
///
/// Uses the SDK Result contract. Check Succeeded() before calling Value() or Error(); accessing the inactive branch
/// throws std::logic_error. Use `std::move(result).Value()` to move ownership out of a successful result. Void
/// operations confirm completion without a payload.
/// @tparam T Owned success value type, or void when success carries no payload.
template <class T> using CalendarResult = huxerui::Result<T, CalendarError>;

/// @brief Opaque platform-assigned identifier for a system calendar container.
///
/// Obtain values from CalendarStore::ListCalendarsAsync(). Their internal format is platform-specific; compare and
/// pass them unchanged.
struct CalendarId {
  /// UTF-8 platform identifier, or an empty string for a default-constructed handle.
  std::string value;

  /// @brief Reports whether this identifier is empty.
  /// @return True when value is empty, otherwise false.
  bool Empty() const noexcept { return value.empty(); }

  bool operator==(const CalendarId&) const = default;
};

/// @brief Opaque platform-assigned identifier for a calendar event or recurring series.
///
/// Obtain values from CalendarStore::CreateEventAsync(), CalendarStore::QueryEventsAsync(), or
/// CalendarStore::GetEventAsync().
struct EventId {
  /// UTF-8 platform identifier, or an empty string for a default-constructed handle.
  std::string value;

  /// @brief Reports whether this identifier is empty.
  /// @return True when value is empty, otherwise false.
  bool Empty() const noexcept { return value.empty(); }

  bool operator==(const EventId&) const = default;
};

/// @brief Identifies either a single event or one occurrence within a recurring series.
///
/// Use CalendarEvent::Reference() to construct a reference directly from a queried occurrence.
struct EventReference {
  /// Non-empty event or series identifier.
  EventId event_id;
  /// Original start instant of a concrete recurring occurrence, obtained from CalendarEvent::occurrence_start.
  /// Supply this when updating or deleting a recurring event with RecurrenceSpan::ThisEvent or
  /// RecurrenceSpan::ThisAndFutureEvents; leave unset for non-recurring events or RecurrenceSpan::AllEvents.
  std::optional<std::chrono::system_clock::time_point> occurrence_start;

  bool operator==(const EventReference&) const = default;
};

/// @brief Snapshot of independently available calendar operations for the current platform backend.
///
/// Obtain through CalendarStore::Capabilities(). These flags describe backend support rather than runtime
/// authorization; query permissions separately through UseApplication().CheckPermissionAsync().
struct CalendarCapabilities {
  /// Whether CalendarStore::ListCalendarsAsync() is supported by this backend.
  bool can_list_calendars = false;
  /// Whether CalendarStore::QueryEventsAsync() and CalendarStore::GetEventAsync() are supported.
  bool can_read_events = false;
  /// Whether CalendarStore::CreateEventAsync() is supported.
  bool can_create_events = false;
  /// Whether CalendarStore::UpdateEventAsync() is supported.
  bool can_update_events = false;
  /// Whether CalendarStore::DeleteEventAsync() is supported.
  bool can_delete_events = false;
  /// Whether CalendarStore::CreateEventAsync() can insert into the default calendar using Permission::CalendarAdd
  /// alone (write-only access on iOS 17+ and macOS 14+). Android requires Permission::CalendarReadWrite.
  bool supports_write_only_add = false;
  /// Whether creating or modifying RecurrenceRule values is supported.
  bool supports_recurrence = false;
  /// Whether RecurrenceSpan::ThisEvent is supported on recurring events.
  bool supports_recurrence_span_this = false;
  /// Whether RecurrenceSpan::ThisAndFutureEvents is supported on recurring events.
  bool supports_recurrence_span_future = false;
  /// Whether RecurrenceSpan::AllEvents is supported on recurring events.
  bool supports_recurrence_span_all = false;
  /// Whether EventAlarm entries are persisted and returned by this backend.
  bool supports_alarms = false;
  /// Whether a dedicated event URL field is stored (EventKit). Android CalendarContract has no standard URL column.
  bool supports_event_url = false;
  /// Whether CalendarStore::ObserveChanges() can receive external store change notifications.
  bool supports_change_observation = false;
  /// Whether ExportICalendar() is available for generating RFC 5545 `.ics` fallback payloads.
  bool can_export_ics = false;

  bool operator==(const CalendarCapabilities&) const = default;
};

/// @brief Schedule for a timed event defined by UTC instants and optional IANA time zone identifiers.
///
/// Validation requires `end >= start` and valid time zone identifier syntax. Backends further validate non-empty IANA
/// identifiers against the system time zone database and return CalendarErrorCode::InvalidArgument for unknown zones.
/// @code{.cpp}
/// using namespace huxerui::systemcalendar;
/// using namespace std::chrono;
///
/// const auto start = sys_days{year{2026} / December / day{20}} + hours{9};
/// const TimedSchedule schedule{
///     .start = start,
///     .end = start + hours{1},
///     .time_zone = "Asia/Shanghai",
/// };
/// @endcode
struct TimedSchedule {
  /// Event start instant on the system UTC clock.
  std::chrono::system_clock::time_point start{};
  /// Event end instant on the system UTC clock. Must not precede start; equal endpoints represent a zero-duration event.
  std::chrono::system_clock::time_point end{};
  /// Optional IANA time zone identifier, such as "Asia/Shanghai", "America/New_York", or "UTC".
  /// On creation, an empty string selects the device's current local time zone. On read, an empty string indicates a
  /// floating time zone reported by the platform.
  std::string time_zone;
  /// Optional end IANA time zone identifier for events that cross time zones, such as flights.
  /// Backends that store a single event time zone retain time_zone and ignore end_time_zone.
  std::string end_time_zone;

  bool operator==(const TimedSchedule&) const = default;
};

/// @brief Schedule for a time-zone-independent all-day event expressed as an inclusive calendar date range.
///
/// Single-day events have `start_date == end_date`. Backends adapt platform storage rules automatically: Android
/// stores UTC midnight half-open bounds `[start_date, end_date + 1 day)` with `ALL_DAY = 1`, while Apple EventKit
/// maps the range to local-calendar all-day boundaries.
/// @code{.cpp}
/// using namespace huxerui::systemcalendar;
/// using namespace std::chrono;
///
/// const AllDaySchedule single_day = AllDaySchedule::SingleDay(year{2026} / December / day{25});
/// const AllDaySchedule multi_day{
///     .start_date = year{2026} / December / day{25},
///     .end_date = year{2026} / December / day{27},
/// };
/// @endcode
struct AllDaySchedule {
  /// First calendar day of the event (inclusive). Must satisfy `start_date.ok()`.
  std::chrono::year_month_day start_date{};
  /// Last calendar day of the event (inclusive). Must satisfy `end_date.ok()` and `end_date >= start_date`.
  std::chrono::year_month_day end_date{};

  /// @brief Creates a single-day all-day schedule for one calendar date.
  /// @param date Valid calendar date used as both start_date and end_date.
  /// @return An AllDaySchedule spanning only the specified calendar date.
  static constexpr AllDaySchedule SingleDay(std::chrono::year_month_day date) noexcept {
    return {.start_date = date, .end_date = date};
  }

  bool operator==(const AllDaySchedule&) const = default;
};

/// @brief Closed schedule representation separating timed instants from floating all-day dates.
using EventSchedule = std::variant<TimedSchedule, AllDaySchedule>;

/// @brief Day of the week ordered Sunday (1) through Saturday (7).
enum class Weekday : std::uint8_t {
  Sunday = 1,
  Monday = 2,
  Tuesday = 3,
  Wednesday = 4,
  Thursday = 5,
  Friday = 6,
  Saturday = 7,
};

/// @brief Portable recurrence frequencies supported consistently by EventKit and Android CalendarContract.
enum class RecurrenceFrequency {
  /// Repeat every N days.
  Daily,
  /// Repeat every N weeks, optionally filtered by RecurrenceRule::days_of_week.
  Weekly,
  /// Repeat every N months, optionally filtered by days_of_week or days_of_month.
  Monthly,
  /// Repeat every N years, optionally filtered by months_of_year, days_of_month, or days_of_week.
  Yearly,
};

/// @brief Weekday filter with an optional ordinal position within a month or year.
struct WeekdayRule {
  /// Target day of the week.
  Weekday weekday = Weekday::Monday;
  /// Optional non-zero ordinal index: `[-5, -1]` or `[1, 5]` for Monthly rules (for example, `1` for first Monday or
  /// `-1` for last Friday), and `[-53, -1]` or `[1, 53]` for Yearly rules. Must be unset for Weekly rules.
  std::optional<std::int8_t> week_number;

  bool operator==(const WeekdayRule&) const = default;
};

/// @brief Terminates recurrence only when explicitly cleared or deleted.
struct RecurrenceNever {
  bool operator==(const RecurrenceNever&) const = default;
};

/// @brief Ends recurrence inclusively on a calendar date interpreted in the event's time zone.
struct RecurrenceUntilDate {
  /// Inclusive final calendar date. Must satisfy `date.ok()`.
  std::chrono::year_month_day date{};

  bool operator==(const RecurrenceUntilDate&) const = default;
};

/// @brief Ends recurrence after a fixed total number of occurrences.
struct RecurrenceCount {
  /// Positive total occurrence count, including the initial occurrence. Must be at least 1.
  std::uint32_t count = 1;

  bool operator==(const RecurrenceCount&) const = default;
};

/// @brief Closed termination condition for a RecurrenceRule.
using RecurrenceEnd = std::variant<RecurrenceNever, RecurrenceUntilDate, RecurrenceCount>;

/// @brief Portable single-rule recurrence specification bounded to the EventKit / CalendarContract intersection.
///
/// Sub-daily frequencies, multiple rules per event, RDATE, BYSETPOS, BYWEEKNO, and BYYEARDAY are intentionally
/// excluded. Existing system events using those native constructs report CalendarEvent::has_unrepresented_recurrence.
/// @code{.cpp}
/// using namespace huxerui::systemcalendar;
///
/// const RecurrenceRule biweekly_standup{
///     .frequency = RecurrenceFrequency::Weekly,
///     .interval = 2,
///     .end = RecurrenceCount{.count = 10},
///     .days_of_week = {{.weekday = Weekday::Monday}, {.weekday = Weekday::Wednesday}},
///     .week_start = Weekday::Monday,
/// };
/// @endcode
struct RecurrenceRule {
  /// Base recurrence cadence.
  RecurrenceFrequency frequency = RecurrenceFrequency::Daily;
  /// Positive repeat interval in `[1, 1000]` (for example, `2` means every other day/week/month/year).
  std::uint32_t interval = 1;
  /// Termination condition; defaults to RecurrenceNever.
  RecurrenceEnd end = RecurrenceNever{};
  /// Optional weekday filters (RFC 5545 BYDAY / EKRecurrenceDayOfWeek). Invalid for Daily rules.
  std::vector<WeekdayRule> days_of_week;
  /// Optional days of the month in `[-31, -1]` or `[1, 31]` (RFC 5545 BYMONTHDAY). Valid for Monthly and Yearly rules.
  std::vector<std::int8_t> days_of_month;
  /// Optional months of the year in `[1, 12]` (RFC 5545 BYMONTH). Valid for Yearly rules only.
  std::vector<std::uint8_t> months_of_year;
  /// Optional first day of the week (RFC 5545 WKST). Unset uses the platform default.
  std::optional<Weekday> week_start;

  bool operator==(const RecurrenceRule&) const = default;
};

/// @brief Scope applied when modifying or deleting a recurring event.
///
/// Check CalendarCapabilities::supports_recurrence_span_future before passing ThisAndFutureEvents.
enum class RecurrenceSpan {
  /// Apply only to the referenced occurrence (equivalent to the whole event for non-recurring events).
  ThisEvent,
  /// Apply to the referenced occurrence and all subsequent occurrences.
  ThisAndFutureEvents,
  /// Apply to the entire recurring series.
  AllEvents,
};

/// @brief Broad classification of the account backing a system calendar container.
enum class CalendarAccountType {
  /// On-device local calendar not backed by a remote sync provider.
  Local,
  /// CalDAV or compatible cloud calendar account (such as iCloud or Google Calendar).
  CalDav,
  /// Microsoft Exchange or ActiveSync account.
  Exchange,
  /// Subscribed read-only calendar feed.
  Subscription,
  /// System-managed birthdays calendar.
  Birthday,
  /// Another provider category not mapped more specifically.
  Other,
};

/// @brief Metadata snapshot of one operating-system calendar container.
struct CalendarInfo {
  /// Opaque identifier to pass in EventDraft::calendar_id or EventQuery::calendar_ids.
  CalendarId id;
  /// Display name presented by the operating system.
  std::string title;
  /// Owning account or source name when available; may be empty.
  std::string account_name;
  /// Broad backing account category.
  CalendarAccountType account_type = CalendarAccountType::Other;
  /// Display color configured for this calendar, when reported by the platform.
  std::optional<huxerui::Color> color;
  /// True when the application can create, update, and delete events in this calendar.
  bool is_writable = false;
  /// True when this calendar is the default or primary calendar reported by the system.
  bool is_primary = false;
  /// True when the calendar is currently visible in the system calendar store.
  bool is_visible = true;

  bool operator==(const CalendarInfo&) const = default;
};

/// @brief Free/busy scheduling availability associated with a calendar event.
enum class EventAvailability {
  /// Time is marked busy.
  Busy,
  /// Time is marked free.
  Free,
  /// Time is marked tentative.
  Tentative,
  /// Time is marked out-of-office or unavailable.
  Unavailable,
};

/// @brief Confirmation status reported by the operating-system calendar store.
enum class EventStatus {
  /// No explicit status is recorded.
  None,
  /// Event is confirmed.
  Confirmed,
  /// Event is tentative.
  Tentative,
  /// Event or occurrence has been canceled.
  Canceled,
};

/// @brief Relative reminder offset before an event starts.
struct EventAlarm {
  /// Non-negative lead time before event start, up to one year (`0min` alerts at event start).
  std::chrono::minutes minutes_before{15};

  bool operator==(const EventAlarm&) const = default;
};

/// @brief Snapshot of a calendar event or an expanded occurrence within a queried range.
struct CalendarEvent {
  /// Platform event or series identifier.
  EventId id;
  /// Owning calendar container identifier.
  CalendarId calendar_id;
  /// Start instant of this expanded occurrence when the event belongs to a recurring series.
  std::optional<std::chrono::system_clock::time_point> occurrence_start;

  /// Event title in UTF-8.
  std::string title;
  /// Event description or notes in UTF-8; empty when absent.
  std::string notes;
  /// Event location text in UTF-8; empty when absent.
  std::string location;
  /// Event URL when present and supported by the backend.
  std::optional<std::string> url;

  /// Timed or all-day schedule for this event or occurrence.
  EventSchedule schedule = TimedSchedule{};
  /// Free/busy availability setting.
  EventAvailability availability = EventAvailability::Busy;
  /// Store-reported confirmation status.
  EventStatus status = EventStatus::None;

  /// Relative reminders attached to the event.
  std::vector<EventAlarm> alarms;
  /// Portable recurrence rule when the event repeats within the RecurrenceRule subset.
  std::optional<RecurrenceRule> recurrence;

  /// True when the event belongs to a recurring series, even if its native rule exceeds RecurrenceRule.
  bool is_recurring = false;
  /// True when this occurrence is a detached exception modified independently of its series.
  bool is_detached = false;
  /// True when the event or its owning calendar does not permit modification.
  bool is_read_only = false;
  /// True when the native store holds a recurrence rule outside the portable RecurrenceRule subset.
  /// Keeping EventPatch::recurrence as KeepRecurrence preserves that native rule during updates.
  bool has_unrepresented_recurrence = false;

  /// @brief Builds an EventReference pointing to this event or recurring occurrence.
  /// @return An EventReference carrying id and occurrence_start for GetEventAsync(), UpdateEventAsync(), or
  /// DeleteEventAsync().
  EventReference Reference() const { return {.event_id = id, .occurrence_start = occurrence_start}; }

  bool operator==(const CalendarEvent&) const = default;
};

/// @brief Input payload for creating a system calendar event or exporting an `.ics` document.
struct EventDraft {
  /// Target calendar container. Leave unset to insert into the system's default writable calendar.
  /// Must remain unset when operating under iOS 17+ or macOS 14+ write-only (Permission::CalendarAdd) access.
  std::optional<CalendarId> calendar_id;

  /// Non-empty UTF-8 title without embedded null characters.
  std::string title;
  /// Optional UTF-8 description or notes without embedded null characters.
  std::string notes;
  /// Optional UTF-8 location string without embedded null characters.
  std::string location;
  /// Optional URL string (persisted on backends with CalendarCapabilities::supports_event_url == true).
  std::optional<std::string> url;

  /// Timed or all-day event schedule.
  EventSchedule schedule = TimedSchedule{};
  /// Free/busy availability setting.
  EventAvailability availability = EventAvailability::Busy;
  /// Relative reminders to attach to the new event.
  std::vector<EventAlarm> alarms;
  /// Optional portable recurrence rule.
  std::optional<RecurrenceRule> recurrence;

  bool operator==(const EventDraft&) const = default;
};

/// @brief Preserves an event's existing recurrence rule during CalendarStore::UpdateEventAsync().
struct KeepRecurrence {
  bool operator==(const KeepRecurrence&) const = default;
};

/// @brief Removes any recurrence rule from an event during CalendarStore::UpdateEventAsync().
struct ClearRecurrence {
  bool operator==(const ClearRecurrence&) const = default;
};

/// @brief Three-state recurrence update directive: preserve existing, clear, or replace with a new RecurrenceRule.
using RecurrencePatch = std::variant<KeepRecurrence, ClearRecurrence, RecurrenceRule>;

/// @brief Partial update payload for CalendarStore::UpdateEventAsync().
///
/// Unset optional fields leave their current values intact in the operating-system store, preventing accidental loss
/// of platform metadata such as attendees or unrepresented recurrence rules.
struct EventPatch {
  /// Replacement UTF-8 title; when set, must be non-empty without embedded null characters.
  std::optional<std::string> title;
  /// Replacement notes; pass an empty string to clear existing notes.
  std::optional<std::string> notes;
  /// Replacement location; pass an empty string to clear existing location.
  std::optional<std::string> location;
  /// Replacement URL; pass an empty string to clear existing URL (when supported by the backend).
  std::optional<std::string> url;
  /// Replacement timed or all-day schedule.
  std::optional<EventSchedule> schedule;
  /// Replacement free/busy availability.
  std::optional<EventAvailability> availability;
  /// Replacement alarm list; pass an empty vector to clear all alarms.
  std::optional<std::vector<EventAlarm>> alarms;
  /// Recurrence update directive; defaults to KeepRecurrence.
  RecurrencePatch recurrence = KeepRecurrence{};

  bool operator==(const EventPatch&) const = default;
};

/// @brief Query window and filters for CalendarStore::QueryEventsAsync().
///
/// Results include concrete expanded occurrences intersecting `[start, end)`, sorted chronologically by start time.
struct EventQuery {
  /// Inclusive beginning of the query window.
  std::chrono::system_clock::time_point start{};
  /// Exclusive end of the query window. Must be later than start.
  std::chrono::system_clock::time_point end{};
  /// Optional list of calendar containers to include. An empty vector queries all visible accessible calendars.
  std::vector<CalendarId> calendar_ids;
  /// Optional case-insensitive UTF-8 substring filter matched against title, location, and notes.
  std::optional<std::string> search_text;

  bool operator==(const EventQuery&) const = default;
};

/// @brief Move-only RAII subscription for external operating-system calendar store changes.
///
/// Obtain from CalendarStore::ObserveChanges(). Manage and destroy on the original application thread. Calling Stop()
/// or destroying the handle immediately suppresses queued notifications. Runtime shutdown stops active subscriptions.
class ChangeSubscription final {
public:
  ChangeSubscription() = default;
  ~ChangeSubscription();
  ChangeSubscription(ChangeSubscription&& other) noexcept;
  ChangeSubscription& operator=(ChangeSubscription&& other) noexcept;
  ChangeSubscription(const ChangeSubscription&) = delete;
  ChangeSubscription& operator=(const ChangeSubscription&) = delete;

  /// @brief Stops delivering notifications immediately. Repeated calls and calls on empty handles are safe.
  void Stop() noexcept;

private:
  ChangeSubscription(std::weak_ptr<detail::Service> service, std::uint64_t id);

  std::weak_ptr<detail::Service> service_;
  std::uint64_t id_ = 0;

  friend class detail::Service;
};

/// @brief Application service for headless operating-system calendar store access.
///
/// Acquire through UseService<CalendarStore>() after registering huxerui::systemcalendar::Install in
/// AppOptions::application_hooks. Launch and await Tasks on the original application thread. Operations never show
/// system authorization prompts; use UseApplication().CheckPermissionAsync() and RequestPermissionAsync() first.
/// After Runtime shutdown, Capabilities() returns all-false and operations report CalendarErrorCode::Closed.
///
/// @code{.cpp}
/// #include <huxerui/huxerui.h>
/// #include <huxerui/systemcalendar.h>
///
/// using namespace huxerui;
/// using namespace huxerui::systemcalendar;
/// using namespace std::chrono;
///
/// Task<CalendarResult<EventId>> ScheduleMeeting(EventDraft draft) {
///   auto store = UseService<CalendarStore>();
///   const auto caps = store->Capabilities();
///   if (!caps.can_create_events) {
///     co_return CalendarResult<EventId>::Failure(
///         {CalendarErrorCode::Unsupported, "No native calendar store on this platform"});
///   }
///   const Permission needed = caps.supports_write_only_add
///                                 ? Permission::CalendarAdd
///                                 : Permission::CalendarReadWrite;
///   auto status = co_await UseApplication().CheckPermissionAsync(needed);
///   if (status == PermissionStatus::NotDetermined) {
///     status = co_await UseApplication().RequestPermissionAsync(needed);
///   }
///   if (status != PermissionStatus::Granted) {
///     co_return CalendarResult<EventId>::Failure(
///         {CalendarErrorCode::PermissionDenied, "Calendar access was not granted"});
///   }
///   co_return co_await store->CreateEventAsync(std::move(draft));
/// }
/// @endcode
/// @see Install(), ExportICalendar(), CalendarCapabilities
class CalendarStore final {
public:
  /// @brief Returns the backend's static capability snapshot without performing I/O or prompting.
  ///
  /// Safe to call during composition. All flags become false after the owning Runtime retires.
  /// @return Capability flags supported by the active platform backend.
  CalendarCapabilities Capabilities() const noexcept;

  /// @brief Enumerates accessible system calendar containers.
  /// @return A Task yielding CalendarInfo snapshots on success, or a CalendarError on failure (for example,
  /// CalendarErrorCode::PermissionRequired, CalendarErrorCode::PermissionDenied, or CalendarErrorCode::Unsupported).
  /// @pre Requires Permission::CalendarReadWrite. Run and await on the application thread.
  Task<CalendarResult<std::vector<CalendarInfo>>> ListCalendarsAsync() const;

  /// @brief Queries expanded event occurrences intersecting `[query.start, query.end)`.
  ///
  /// Results are filtered by query.calendar_ids and query.search_text and sorted chronologically by start time.
  /// EventKit backends transparently chunk ranges longer than four years, and Android adjusts UTC all-day storage
  /// against local calendar boundaries.
  /// @param query Query interval and optional calendar and text filters. `query.end` must be later than `query.start`.
  /// @return A Task yielding matching CalendarEvent snapshots sorted by start time, or a CalendarError on failure.
  /// @pre Requires Permission::CalendarReadWrite. Run and await on the application thread.
  Task<CalendarResult<std::vector<CalendarEvent>>> QueryEventsAsync(EventQuery query) const;

  /// @brief Reads the latest snapshot of one event or recurring occurrence.
  /// @param target Event identifier and, for a concrete recurring occurrence, its occurrence_start timestamp.
  /// @return A Task yielding the current CalendarEvent snapshot, or CalendarErrorCode::NotFound / another error.
  /// @pre Requires Permission::CalendarReadWrite. Run and await on the application thread.
  Task<CalendarResult<CalendarEvent>> GetEventAsync(EventReference target) const;

  /// @brief Inserts a new event into the operating-system calendar store.
  ///
  /// When draft.calendar_id is omitted, Permission::CalendarAdd is sufficient on backends with
  /// CalendarCapabilities::supports_write_only_add == true (iOS 17+ and macOS 14+). Specifying draft.calendar_id or
  /// creating events on Android requires Permission::CalendarReadWrite.
  /// @param draft Validated event fields, schedule, alarms, and optional recurrence rule.
  /// @return A Task yielding the newly assigned EventId on success, or a CalendarError on failure (including
  /// CalendarErrorCode::NoDefaultCalendar when no writable default calendar exists).
  /// @pre Run and await on the application thread.
  Task<CalendarResult<EventId>> CreateEventAsync(EventDraft draft) const;

  /// @brief Applies a partial update to an existing event or recurring occurrence.
  ///
  /// Unset fields in patch retain their current native values. Check CalendarCapabilities::supports_recurrence_span_future
  /// before passing RecurrenceSpan::ThisAndFutureEvents.
  /// @code{.cpp}
  /// auto result = co_await store->UpdateEventAsync(
  ///     event.Reference(),
  ///     EventPatch{.title = "Updated Sync", .location = "Room 402"},
  ///     RecurrenceSpan::ThisEvent);
  /// @endcode
  /// @param target Reference identifying the event or recurring occurrence to update.
  /// @param patch Partial field changes and recurrence directive to apply.
  /// @param span Recurrence scope applied when the target belongs to a recurring series.
  /// @return A Task yielding success without a payload, or a CalendarError such as CalendarErrorCode::NotFound,
  /// CalendarErrorCode::ReadOnly, or CalendarErrorCode::Unsupported.
  /// @pre Requires Permission::CalendarReadWrite. Run and await on the application thread.
  Task<CalendarResult<void>> UpdateEventAsync(
      EventReference target, EventPatch patch, RecurrenceSpan span = RecurrenceSpan::ThisEvent) const;

  /// @brief Deletes an existing event or recurring occurrence from the operating-system calendar store.
  /// @param target Reference identifying the event or recurring occurrence to delete.
  /// @param span Recurrence scope applied when the target belongs to a recurring series.
  /// @return A Task yielding success without a payload, or a CalendarError on failure.
  /// @pre Requires Permission::CalendarReadWrite. Run and await on the application thread.
  Task<CalendarResult<void>> DeleteEventAsync(
      EventReference target, RecurrenceSpan span = RecurrenceSpan::ThisEvent) const;

  /// @brief Subscribes to coarse-grained notifications when the system calendar store changes externally.
  ///
  /// Rapid bursts from the operating system are coalesced and delivered on the application thread. Re-query displayed
  /// intervals inside on_changed to refresh application state.
  /// @code{.cpp}
  /// auto subscription = store->ObserveChanges([reload] { reload(); });
  /// if (subscription.Succeeded()) {
  ///   active_subscription = std::move(subscription).Value();
  /// }
  /// @endcode
  /// @param on_changed Non-empty callback invoked on the application thread after observed store changes.
  /// @return An owning ChangeSubscription on success, or CalendarErrorCode::InvalidArgument,
  /// CalendarErrorCode::Unsupported, CalendarErrorCode::PermissionRequired, CalendarErrorCode::PermissionDenied, or
  /// CalendarErrorCode::Closed on failure.
  /// @pre Requires Permission::CalendarReadWrite. Call on the application thread outside composition.
  CalendarResult<ChangeSubscription> ObserveChanges(std::function<void()> on_changed) const;

private:
  explicit CalendarStore(std::weak_ptr<detail::Service> service);

  std::weak_ptr<detail::Service> service_;

  friend class detail::Service;
};

/// @brief Serializes an EventDraft as a standards-compliant RFC 5545 UTF-8 `.ics` (VCALENDAR/VEVENT) document.
///
/// Runs purely in C++ on every platform without operating-system permissions, providing a portable fallback for
/// Windows, Linux, and Web or event sharing on mobile and macOS. Timed schedules emit UTC timestamps (`Z` suffix) for
/// universal client compatibility; all-day schedules emit `VALUE=DATE` with an exclusive RFC 5545 `DTEND`
/// (`end_date + 1 day`). Lines are folded at 75 octets on UTF-8 code-point boundaries with CRLF line endings.
///
/// @code{.cpp}
/// using namespace huxerui::systemcalendar;
/// using namespace std::chrono;
///
/// const auto ics = ExportICalendar(EventDraft{
///     .title = "Team Offsite",
///     .schedule = AllDaySchedule::SingleDay(year{2026} / December / day{25}),
/// });
/// if (ics.Succeeded()) {
///   SaveOrShareIcsPayload(ics.Value());
/// }
/// @endcode
/// @param draft Event fields to validate and format.
/// @return A CalendarResult containing the UTF-8 `.ics` text on success, or CalendarErrorCode::InvalidArgument when
/// draft validation fails.
CalendarResult<std::string> ExportICalendar(const EventDraft& draft);

/// @brief Installs CalendarStore and the active platform's calendar backend for the lifetime of the application.
///
/// Register once in AppOptions::application_hooks before acquiring CalendarStore with UseService<CalendarStore>().
/// Installation does not touch the operating-system calendar store or request permissions.
/// @code{.cpp}
/// #include <huxerui/huxerui.h>
/// #include <huxerui/systemcalendar.h>
///
/// using namespace huxerui;
///
/// View App() {
///   return Text("SystemCalendar");
/// }
///
/// const Application application{
///     App,
///     {.application_hooks = {huxerui::systemcalendar::Install}},
/// };
/// @endcode
/// @param context Installation context supplied by HuxerUI during application startup.
void Install(ApplicationContext& context);

} // namespace huxerui::systemcalendar
