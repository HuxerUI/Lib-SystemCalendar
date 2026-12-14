#include "rrule.h"
#include "systemcalendar_backend.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

namespace huxerui::systemcalendar::detail {

namespace {

bool IsValidWeekday(Weekday day) noexcept {
  const auto raw = static_cast<std::uint8_t>(day);
  return raw >= static_cast<std::uint8_t>(Weekday::Sunday) && raw <= static_cast<std::uint8_t>(Weekday::Saturday);
}

std::string_view WeekdayToToken(Weekday day) noexcept {
  switch (day) {
    case Weekday::Sunday: return "SU";
    case Weekday::Monday: return "MO";
    case Weekday::Tuesday: return "TU";
    case Weekday::Wednesday: return "WE";
    case Weekday::Thursday: return "TH";
    case Weekday::Friday: return "FR";
    case Weekday::Saturday: return "SA";
  }
  return "MO";
}

std::optional<Weekday> TokenToWeekday(std::string_view token) noexcept {
  if (token == "SU") return Weekday::Sunday;
  if (token == "MO") return Weekday::Monday;
  if (token == "TU") return Weekday::Tuesday;
  if (token == "WE") return Weekday::Wednesday;
  if (token == "TH") return Weekday::Thursday;
  if (token == "FR") return Weekday::Friday;
  if (token == "SA") return Weekday::Saturday;
  return std::nullopt;
}

template <class Int>
std::optional<Int> ParseInteger(std::string_view text) noexcept {
  if (text.empty()) return std::nullopt;
  if (text.front() == '+') text.remove_prefix(1);
  if (text.empty()) return std::nullopt;
  Int value{};
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) return std::nullopt;
  return value;
}

bool IsValidUtf8(std::string_view text) noexcept {
  std::size_t i = 0;
  const std::size_t n = text.size();
  while (i < n) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c == 0) return false; // Embedded null byte is rejected.
    if (c <= 0x7F) {
      ++i;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= n) return false;
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      if ((c1 & 0xC0) != 0x80) return false;
      const std::uint32_t cp = ((c & 0x1FU) << 6U) | (c1 & 0x3FU);
      if (cp < 0x80U) return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= n) return false;
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      const auto c2 = static_cast<unsigned char>(text[i + 2]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
      const std::uint32_t cp = ((c & 0x0FU) << 12U) | ((c1 & 0x3FU) << 6U) | (c2 & 0x3FU);
      if (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) return false;
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= n) return false;
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      const auto c2 = static_cast<unsigned char>(text[i + 2]);
      const auto c3 = static_cast<unsigned char>(text[i + 3]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
      const std::uint32_t cp =
          ((c & 0x07U) << 18U) | ((c1 & 0x3FU) << 12U) | ((c2 & 0x3FU) << 6U) | (c3 & 0x3FU);
      if (cp < 0x10000U || cp > 0x10FFFFU) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

std::string ToUpperAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) {
    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
  }
  return out;
}

} // namespace

std::optional<CalendarError> ValidateText(std::string_view text, std::string_view field_name, bool allow_empty) {
  if (!allow_empty && text.empty()) {
    return MakeError(CalendarErrorCode::InvalidArgument, std::string(field_name) + " must not be empty");
  }
  if (!IsValidUtf8(text)) {
    return MakeError(CalendarErrorCode::InvalidArgument,
                     std::string(field_name) + " must be valid UTF-8 without embedded null characters");
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateTimeZoneId(std::string_view tz_id, std::string_view field_name) {
  if (tz_id.empty()) return std::nullopt;
  if (tz_id.size() > 128) {
    return MakeError(CalendarErrorCode::InvalidArgument, std::string(field_name) + " exceeds maximum length");
  }
  for (char ch : tz_id) {
    const auto u = static_cast<unsigned char>(ch);
    const bool ok = std::isalnum(u) || ch == '/' || ch == '_' || ch == '-' || ch == '+' || ch == ':';
    if (!ok) {
      return MakeError(CalendarErrorCode::InvalidArgument,
                       std::string(field_name) + " contains invalid time zone characters");
    }
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateSchedule(const EventSchedule& schedule) {
  if (const auto* timed = std::get_if<TimedSchedule>(&schedule)) {
    if (timed->end < timed->start) {
      return MakeError(CalendarErrorCode::InvalidArgument, "TimedSchedule end must not precede start");
    }
    if (auto err = ValidateTimeZoneId(timed->time_zone, "time_zone")) return err;
    if (auto err = ValidateTimeZoneId(timed->end_time_zone, "end_time_zone")) return err;
    return std::nullopt;
  }
  const auto& all_day = std::get<AllDaySchedule>(schedule);
  if (!all_day.start_date.ok() || !all_day.end_date.ok()) {
    return MakeError(CalendarErrorCode::InvalidArgument, "AllDaySchedule dates must be valid calendar dates");
  }
  if (std::chrono::sys_days{all_day.end_date} < std::chrono::sys_days{all_day.start_date}) {
    return MakeError(CalendarErrorCode::InvalidArgument, "AllDaySchedule end_date must not precede start_date");
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateAlarm(const EventAlarm& alarm) {
  if (alarm.minutes_before < std::chrono::minutes{0}) {
    return MakeError(CalendarErrorCode::InvalidArgument, "EventAlarm minutes_before must be non-negative");
  }
  if (alarm.minutes_before > std::chrono::minutes{60 * 24 * 365}) {
    return MakeError(CalendarErrorCode::InvalidArgument, "EventAlarm minutes_before exceeds one year");
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateRecurrenceRule(const RecurrenceRule& rule, const EventSchedule* schedule) {
  switch (rule.frequency) {
    case RecurrenceFrequency::Daily:
    case RecurrenceFrequency::Weekly:
    case RecurrenceFrequency::Monthly:
    case RecurrenceFrequency::Yearly:
      break;
    default:
      return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceRule frequency is invalid");
  }
  if (rule.interval == 0 || rule.interval > 1000) {
    return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceRule interval must be in [1, 1000]");
  }
  if (const auto* until = std::get_if<RecurrenceUntilDate>(&rule.end)) {
    if (!until->date.ok()) {
      return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceUntilDate must be a valid calendar date");
    }
    if (schedule != nullptr) {
      if (const auto* all_day = std::get_if<AllDaySchedule>(schedule)) {
        if (std::chrono::sys_days{until->date} < std::chrono::sys_days{all_day->start_date}) {
          return MakeError(CalendarErrorCode::InvalidArgument,
                           "RecurrenceUntilDate must not precede all-day start_date");
        }
      }
    }
  } else if (const auto* count = std::get_if<RecurrenceCount>(&rule.end)) {
    if (count->count == 0) {
      return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceCount must be at least 1");
    }
  }

  if (!rule.days_of_week.empty()) {
    if (rule.frequency == RecurrenceFrequency::Daily) {
      return MakeError(CalendarErrorCode::InvalidArgument, "Daily RecurrenceRule does not support days_of_week");
    }
    for (const auto& entry : rule.days_of_week) {
      if (!IsValidWeekday(entry.weekday)) {
        return MakeError(CalendarErrorCode::InvalidArgument, "WeekdayRule weekday is invalid");
      }
      if (entry.week_number.has_value()) {
        const std::int8_t n = *entry.week_number;
        if (rule.frequency == RecurrenceFrequency::Weekly) {
          return MakeError(CalendarErrorCode::InvalidArgument,
                           "Weekly RecurrenceRule does not support ordinal week_number");
        }
        const std::int8_t limit = (rule.frequency == RecurrenceFrequency::Monthly) ? 5 : 53;
        if (n == 0 || n < -limit || n > limit) {
          return MakeError(CalendarErrorCode::InvalidArgument, "WeekdayRule week_number is out of range");
        }
      }
    }
  }

  if (!rule.days_of_month.empty()) {
    if (rule.frequency != RecurrenceFrequency::Monthly && rule.frequency != RecurrenceFrequency::Yearly) {
      return MakeError(CalendarErrorCode::InvalidArgument,
                       "days_of_month is only valid for Monthly and Yearly recurrence rules");
    }
    for (std::int8_t day : rule.days_of_month) {
      if (day == 0 || day < -31 || day > 31) {
        return MakeError(CalendarErrorCode::InvalidArgument, "days_of_month entries must be in [-31,-1] or [1,31]");
      }
    }
  }

  if (!rule.months_of_year.empty()) {
    if (rule.frequency != RecurrenceFrequency::Yearly) {
      return MakeError(CalendarErrorCode::InvalidArgument, "months_of_year is only valid for Yearly recurrence rules");
    }
    for (std::uint8_t month : rule.months_of_year) {
      if (month < 1 || month > 12) {
        return MakeError(CalendarErrorCode::InvalidArgument, "months_of_year entries must be in [1, 12]");
      }
    }
  }

  if (rule.week_start.has_value() && !IsValidWeekday(*rule.week_start)) {
    return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceRule week_start is invalid");
  }

  return std::nullopt;
}

std::optional<CalendarError> ValidateRecurrenceSpan(RecurrenceSpan span) {
  switch (span) {
    case RecurrenceSpan::ThisEvent:
    case RecurrenceSpan::ThisAndFutureEvents:
    case RecurrenceSpan::AllEvents:
      return std::nullopt;
  }
  return MakeError(CalendarErrorCode::InvalidArgument, "RecurrenceSpan value is invalid");
}

std::optional<CalendarError> ValidateEventDraft(const EventDraft& draft) {
  if (draft.calendar_id.has_value()) {
    if (auto err = ValidateText(draft.calendar_id->value, "calendar_id", false)) return err;
  }
  if (auto err = ValidateText(draft.title, "title", false)) return err;
  if (auto err = ValidateText(draft.notes, "notes", true)) return err;
  if (auto err = ValidateText(draft.location, "location", true)) return err;
  if (draft.url.has_value()) {
    if (auto err = ValidateText(*draft.url, "url", true)) return err;
  }
  if (auto err = ValidateSchedule(draft.schedule)) return err;
  for (const auto& alarm : draft.alarms) {
    if (auto err = ValidateAlarm(alarm)) return err;
  }
  if (draft.recurrence.has_value()) {
    if (auto err = ValidateRecurrenceRule(*draft.recurrence, &draft.schedule)) return err;
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateEventPatch(const EventPatch& patch) {
  if (patch.title.has_value()) {
    if (auto err = ValidateText(*patch.title, "title", false)) return err;
  }
  if (patch.notes.has_value()) {
    if (auto err = ValidateText(*patch.notes, "notes", true)) return err;
  }
  if (patch.location.has_value()) {
    if (auto err = ValidateText(*patch.location, "location", true)) return err;
  }
  if (patch.url.has_value()) {
    if (auto err = ValidateText(*patch.url, "url", true)) return err;
  }
  if (patch.schedule.has_value()) {
    if (auto err = ValidateSchedule(*patch.schedule)) return err;
  }
  if (patch.alarms.has_value()) {
    for (const auto& alarm : *patch.alarms) {
      if (auto err = ValidateAlarm(alarm)) return err;
    }
  }
  if (const auto* rule = std::get_if<RecurrenceRule>(&patch.recurrence)) {
    const EventSchedule* sched = patch.schedule.has_value() ? &(*patch.schedule) : nullptr;
    if (auto err = ValidateRecurrenceRule(*rule, sched)) return err;
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateEventQuery(const EventQuery& query) {
  if (query.end <= query.start) {
    return MakeError(CalendarErrorCode::InvalidArgument, "EventQuery end must be later than start");
  }
  for (const auto& id : query.calendar_ids) {
    if (auto err = ValidateText(id.value, "calendar_ids", false)) return err;
  }
  if (query.search_text.has_value()) {
    if (auto err = ValidateText(*query.search_text, "search_text", true)) return err;
  }
  return std::nullopt;
}

std::optional<CalendarError> ValidateEventReference(const EventReference& target) {
  return ValidateText(target.event_id.value, "event_id", false);
}

std::string FormatCompactDate(std::chrono::year_month_day ymd) {
  const int year = static_cast<int>(ymd.year());
  const unsigned month = static_cast<unsigned>(ymd.month());
  const unsigned day = static_cast<unsigned>(ymd.day());
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d%02u%02u", year, month, day);
  return std::string(buf);
}

std::optional<std::chrono::year_month_day> ParseCompactDate(std::string_view text) {
  if (text.size() != 8) return std::nullopt;
  const auto year = ParseInteger<int>(text.substr(0, 4));
  const auto month = ParseInteger<unsigned>(text.substr(4, 2));
  const auto day = ParseInteger<unsigned>(text.substr(6, 2));
  if (!year || !month || !day) return std::nullopt;
  std::chrono::year_month_day ymd{std::chrono::year{*year}, std::chrono::month{*month}, std::chrono::day{*day}};
  if (!ymd.ok()) return std::nullopt;
  return ymd;
}

std::string FormatUtcTimestamp(std::chrono::system_clock::time_point tp) {
  const auto secs = std::chrono::floor<std::chrono::seconds>(tp);
  const auto days = std::chrono::floor<std::chrono::days>(secs);
  const std::chrono::year_month_day ymd{days};
  const std::chrono::hh_mm_ss hms{secs - days};
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d%02u%02uT%02lld%02lld%02lldZ",
                static_cast<int>(ymd.year()),
                static_cast<unsigned>(ymd.month()),
                static_cast<unsigned>(ymd.day()),
                static_cast<long long>(hms.hours().count()),
                static_cast<long long>(hms.minutes().count()),
                static_cast<long long>(hms.seconds().count()));
  return std::string(buf);
}

std::string FormatRRule(const RecurrenceRule& rule, bool is_all_day) {
  std::string out = "FREQ=";
  switch (rule.frequency) {
    case RecurrenceFrequency::Daily: out += "DAILY"; break;
    case RecurrenceFrequency::Weekly: out += "WEEKLY"; break;
    case RecurrenceFrequency::Monthly: out += "MONTHLY"; break;
    case RecurrenceFrequency::Yearly: out += "YEARLY"; break;
  }

  if (rule.interval > 1) {
    out += ";INTERVAL=";
    out += std::to_string(rule.interval);
  }

  if (const auto* count = std::get_if<RecurrenceCount>(&rule.end)) {
    out += ";COUNT=";
    out += std::to_string(count->count);
  } else if (const auto* until = std::get_if<RecurrenceUntilDate>(&rule.end)) {
    out += ";UNTIL=";
    out += FormatCompactDate(until->date);
    if (!is_all_day) {
      out += "T235959Z";
    }
  }

  if (!rule.months_of_year.empty()) {
    out += ";BYMONTH=";
    for (std::size_t i = 0; i < rule.months_of_year.size(); ++i) {
      if (i > 0) out.push_back(',');
      out += std::to_string(rule.months_of_year[i]);
    }
  }

  if (!rule.days_of_month.empty()) {
    out += ";BYMONTHDAY=";
    for (std::size_t i = 0; i < rule.days_of_month.size(); ++i) {
      if (i > 0) out.push_back(',');
      out += std::to_string(static_cast<int>(rule.days_of_month[i]));
    }
  }

  if (!rule.days_of_week.empty()) {
    out += ";BYDAY=";
    for (std::size_t i = 0; i < rule.days_of_week.size(); ++i) {
      if (i > 0) out.push_back(',');
      if (rule.days_of_week[i].week_number.has_value()) {
        out += std::to_string(static_cast<int>(*rule.days_of_week[i].week_number));
      }
      out += WeekdayToToken(rule.days_of_week[i].weekday);
    }
  }

  if (rule.week_start.has_value()) {
    out += ";WKST=";
    out += WeekdayToToken(*rule.week_start);
  }

  return out;
}

std::optional<RecurrenceRule> ParseRRule(std::string_view rrule, bool& unrepresented) {
  unrepresented = false;
  while (!rrule.empty() && (rrule.front() == ' ' || rrule.front() == '\t' || rrule.front() == '\r' || rrule.front() == '\n')) {
    rrule.remove_prefix(1);
  }
  while (!rrule.empty() && (rrule.back() == ' ' || rrule.back() == '\t' || rrule.back() == '\r' || rrule.back() == '\n')) {
    rrule.remove_suffix(1);
  }
  if (rrule.empty()) return std::nullopt;

  const std::string upper = ToUpperAscii(rrule);
  std::string_view view = upper;
  if (view.starts_with("RRULE:")) {
    view.remove_prefix(6);
  }
  if (view.empty()) return std::nullopt;

  RecurrenceRule parsed;
  bool has_freq = false;
  bool has_end = false;

  std::size_t pos = 0;
  while (pos < view.size()) {
    const std::size_t semi = view.find(';', pos);
    const std::string_view part = (semi == std::string_view::npos) ? view.substr(pos) : view.substr(pos, semi - pos);
    pos = (semi == std::string_view::npos) ? view.size() : semi + 1;
    if (part.empty()) continue;

    const std::size_t eq = part.find('=');
    if (eq == std::string_view::npos || eq == 0 || eq + 1 >= part.size()) {
      unrepresented = true;
      return std::nullopt;
    }
    const std::string_view key = part.substr(0, eq);
    const std::string_view val = part.substr(eq + 1);

    if (key == "FREQ") {
      if (val == "DAILY") parsed.frequency = RecurrenceFrequency::Daily;
      else if (val == "WEEKLY") parsed.frequency = RecurrenceFrequency::Weekly;
      else if (val == "MONTHLY") parsed.frequency = RecurrenceFrequency::Monthly;
      else if (val == "YEARLY") parsed.frequency = RecurrenceFrequency::Yearly;
      else {
        unrepresented = true;
        return std::nullopt;
      }
      has_freq = true;
    } else if (key == "INTERVAL") {
      const auto n = ParseInteger<std::uint32_t>(val);
      if (!n || *n == 0) {
        unrepresented = true;
        return std::nullopt;
      }
      parsed.interval = *n;
    } else if (key == "COUNT") {
      if (has_end) {
        unrepresented = true;
        return std::nullopt;
      }
      const auto n = ParseInteger<std::uint32_t>(val);
      if (!n || *n == 0) {
        unrepresented = true;
        return std::nullopt;
      }
      parsed.end = RecurrenceCount{.count = *n};
      has_end = true;
    } else if (key == "UNTIL") {
      if (has_end || val.size() < 8) {
        unrepresented = true;
        return std::nullopt;
      }
      const auto ymd = ParseCompactDate(val.substr(0, 8));
      if (!ymd) {
        unrepresented = true;
        return std::nullopt;
      }
      parsed.end = RecurrenceUntilDate{.date = *ymd};
      has_end = true;
    } else if (key == "BYDAY") {
      std::size_t cpos = 0;
      while (cpos < val.size()) {
        const std::size_t comma = val.find(',', cpos);
        const std::string_view item = (comma == std::string_view::npos) ? val.substr(cpos) : val.substr(cpos, comma - cpos);
        cpos = (comma == std::string_view::npos) ? val.size() : comma + 1;
        if (item.size() < 2) {
          unrepresented = true;
          return std::nullopt;
        }
        const std::string_view day_tok = item.substr(item.size() - 2);
        const auto wd = TokenToWeekday(day_tok);
        if (!wd) {
          unrepresented = true;
          return std::nullopt;
        }
        WeekdayRule rule_entry{.weekday = *wd};
        if (item.size() > 2) {
          const auto ord = ParseInteger<std::int8_t>(item.substr(0, item.size() - 2));
          if (!ord || *ord == 0) {
            unrepresented = true;
            return std::nullopt;
          }
          rule_entry.week_number = *ord;
        }
        parsed.days_of_week.push_back(rule_entry);
      }
    } else if (key == "BYMONTHDAY") {
      std::size_t cpos = 0;
      while (cpos < val.size()) {
        const std::size_t comma = val.find(',', cpos);
        const std::string_view item = (comma == std::string_view::npos) ? val.substr(cpos) : val.substr(cpos, comma - cpos);
        cpos = (comma == std::string_view::npos) ? val.size() : comma + 1;
        const auto d = ParseInteger<std::int8_t>(item);
        if (!d || *d == 0 || *d < -31 || *d > 31) {
          unrepresented = true;
          return std::nullopt;
        }
        parsed.days_of_month.push_back(*d);
      }
    } else if (key == "BYMONTH") {
      std::size_t cpos = 0;
      while (cpos < val.size()) {
        const std::size_t comma = val.find(',', cpos);
        const std::string_view item = (comma == std::string_view::npos) ? val.substr(cpos) : val.substr(cpos, comma - cpos);
        cpos = (comma == std::string_view::npos) ? val.size() : comma + 1;
        const auto m = ParseInteger<std::uint8_t>(item);
        if (!m || *m < 1 || *m > 12) {
          unrepresented = true;
          return std::nullopt;
        }
        parsed.months_of_year.push_back(*m);
      }
    } else if (key == "WKST") {
      const auto wd = TokenToWeekday(val);
      if (!wd) {
        unrepresented = true;
        return std::nullopt;
      }
      parsed.week_start = *wd;
    } else {
      // Unsupported RFC 5545 clause (e.g., BYSETPOS, BYWEEKNO, BYYEARDAY, BYHOUR, etc.).
      unrepresented = true;
      return std::nullopt;
    }
  }

  if (!has_freq || ValidateRecurrenceRule(parsed).has_value()) {
    unrepresented = true;
    return std::nullopt;
  }

  return parsed;
}

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) return true;
  if (needle.size() > haystack.size()) return false;
  auto lower = [](unsigned char c) -> unsigned char {
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
  };
  const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                              [&](char a, char b) {
                                return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b));
                              });
  return it != haystack.end();
}

} // namespace huxerui::systemcalendar::detail
