#include "rrule.h"
#include "systemcalendar_backend.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>

namespace huxerui::systemcalendar {

namespace {

std::string EscapeText(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    const char ch = input[i];
    if (ch == '\\') {
      out += "\\\\";
    } else if (ch == ';') {
      out += "\\;";
    } else if (ch == ',') {
      out += "\\,";
    } else if (ch == '\r') {
      if (i + 1 < input.size() && input[i + 1] == '\n') {
        ++i;
      }
      out += "\\n";
    } else if (ch == '\n') {
      out += "\\n";
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

/// Appends one RFC 5545 content line folded at 75 octets on UTF-8 character boundaries, terminated by CRLF.
void AppendFoldedLine(std::string& out, std::string_view line) {
  constexpr std::size_t kMaxOctets = 75;
  std::size_t pos = 0;
  bool first = true;
  while (pos < line.size()) {
    const std::size_t limit = first ? kMaxOctets : (kMaxOctets - 1); // Continuation lines start with a single space.
    std::size_t len = line.size() - pos;
    if (len > limit) {
      len = limit;
      // Back up if we landed on a UTF-8 continuation byte (10xxxxxx).
      while (len > 1 && (static_cast<unsigned char>(line[pos + len]) & 0xC0U) == 0x80U) {
        --len;
      }
    }
    if (!first) {
      out += "\r\n ";
    }
    out.append(line.data() + pos, len);
    pos += len;
    first = false;
  }
  out += "\r\n";
}

std::string NextUid(std::chrono::system_clock::time_point now) {
  static std::atomic<std::uint64_t> counter{1};
  const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  char buf[96];
  std::snprintf(buf, sizeof(buf), "huxerui-%lld-%llu@huxerui.org",
                static_cast<long long>(millis),
                static_cast<unsigned long long>(seq));
  return std::string(buf);
}

std::string FormatTrigger(std::chrono::minutes minutes_before) {
  const auto total_minutes = minutes_before.count();
  if (total_minutes <= 0) {
    return "PT0S";
  }
  if (total_minutes % (60 * 24) == 0) {
    return "-P" + std::to_string(total_minutes / (60 * 24)) + "D";
  }
  if (total_minutes % 60 == 0) {
    return "-PT" + std::to_string(total_minutes / 60) + "H";
  }
  return "-PT" + std::to_string(total_minutes) + "M";
}

} // namespace

CalendarResult<std::string> ExportICalendar(const EventDraft& draft) {
  if (auto err = detail::ValidateEventDraft(draft)) {
    return CalendarResult<std::string>::Failure(std::move(*err));
  }

  const auto now = std::chrono::system_clock::now();
  std::string ics;
  ics.reserve(512);

  AppendFoldedLine(ics, "BEGIN:VCALENDAR");
  AppendFoldedLine(ics, "VERSION:2.0");
  AppendFoldedLine(ics, "PRODID:-//HuxerUI//Lib-SystemCalendar//EN");
  AppendFoldedLine(ics, "CALSCALE:GREGORIAN");
  AppendFoldedLine(ics, "BEGIN:VEVENT");
  AppendFoldedLine(ics, "UID:" + NextUid(now));
  AppendFoldedLine(ics, "DTSTAMP:" + detail::FormatUtcTimestamp(now));
  AppendFoldedLine(ics, "SUMMARY:" + EscapeText(draft.title));

  if (!draft.notes.empty()) {
    AppendFoldedLine(ics, "DESCRIPTION:" + EscapeText(draft.notes));
  }
  if (!draft.location.empty()) {
    AppendFoldedLine(ics, "LOCATION:" + EscapeText(draft.location));
  }
  if (draft.url.has_value() && !draft.url->empty()) {
    AppendFoldedLine(ics, "URL:" + *draft.url);
  }

  bool is_all_day = false;
  if (const auto* timed = std::get_if<TimedSchedule>(&draft.schedule)) {
    AppendFoldedLine(ics, "DTSTART:" + detail::FormatUtcTimestamp(timed->start));
    AppendFoldedLine(ics, "DTEND:" + detail::FormatUtcTimestamp(timed->end));
  } else {
    is_all_day = true;
    const auto& all_day = std::get<AllDaySchedule>(draft.schedule);
    const std::chrono::year_month_day end_exclusive{std::chrono::sys_days{all_day.end_date} + std::chrono::days{1}};
    AppendFoldedLine(ics, "DTSTART;VALUE=DATE:" + detail::FormatCompactDate(all_day.start_date));
    AppendFoldedLine(ics, "DTEND;VALUE=DATE:" + detail::FormatCompactDate(end_exclusive));
  }

  AppendFoldedLine(ics, draft.availability == EventAvailability::Free ? "TRANSP:TRANSPARENT" : "TRANSP:OPAQUE");

  if (draft.recurrence.has_value()) {
    AppendFoldedLine(ics, "RRULE:" + detail::FormatRRule(*draft.recurrence, is_all_day));
  }

  for (const auto& alarm : draft.alarms) {
    AppendFoldedLine(ics, "BEGIN:VALARM");
    AppendFoldedLine(ics, "ACTION:DISPLAY");
    AppendFoldedLine(ics, "DESCRIPTION:" + EscapeText(draft.title));
    AppendFoldedLine(ics, "TRIGGER:" + FormatTrigger(alarm.minutes_before));
    AppendFoldedLine(ics, "END:VALARM");
  }

  AppendFoldedLine(ics, "END:VEVENT");
  AppendFoldedLine(ics, "END:VCALENDAR");

  return CalendarResult<std::string>::Success(std::move(ics));
}

} // namespace huxerui::systemcalendar
