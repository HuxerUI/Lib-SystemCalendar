#pragma once

#include <optional>
#include <string>
#include <string_view>

#include <huxerui/systemcalendar.h>

namespace huxerui::systemcalendar::detail {

/// Validation helpers shared across all backends and ExportICalendar().
std::optional<CalendarError> ValidateText(std::string_view text, std::string_view field_name, bool allow_empty);
std::optional<CalendarError> ValidateTimeZoneId(std::string_view tz_id, std::string_view field_name);
std::optional<CalendarError> ValidateSchedule(const EventSchedule& schedule);
std::optional<CalendarError> ValidateAlarm(const EventAlarm& alarm);
std::optional<CalendarError> ValidateRecurrenceRule(const RecurrenceRule& rule, const EventSchedule* schedule = nullptr);
std::optional<CalendarError> ValidateRecurrenceSpan(RecurrenceSpan span);
std::optional<CalendarError> ValidateEventDraft(const EventDraft& draft);
std::optional<CalendarError> ValidateEventPatch(const EventPatch& patch);
std::optional<CalendarError> ValidateEventQuery(const EventQuery& query);
std::optional<CalendarError> ValidateEventReference(const EventReference& target);

/// Serializes a validated RecurrenceRule into an RFC 5545 RRULE value (without the "RRULE:" prefix).
std::string FormatRRule(const RecurrenceRule& rule, bool is_all_day);

/// Parses an RFC 5545 RRULE value (with or without leading "RRULE:") into the portable RecurrenceRule subset.
/// If the rule is syntactically valid or present but uses unsupported clauses (e.g., BYSETPOS, HOURLY, BYWEEKNO),
/// returns std::nullopt and sets `unrepresented = true`.
std::optional<RecurrenceRule> ParseRRule(std::string_view rrule, bool& unrepresented);

/// Formats a UTC time_point as YYYYMMDDTHHMMSSZ.
std::string FormatUtcTimestamp(std::chrono::system_clock::time_point tp);

/// Formats a civil date as YYYYMMDD.
std::string FormatCompactDate(std::chrono::year_month_day ymd);

/// Parses YYYYMMDD into a year_month_day.
std::optional<std::chrono::year_month_day> ParseCompactDate(std::string_view text);

/// Case-insensitive ASCII/UTF-8 substring match used for consistent EventQuery::search_text filtering.
bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle);

} // namespace huxerui::systemcalendar::detail
