#if !__has_feature(objc_arc)
#error "systemcalendar_macos.mm requires Objective-C ARC (-fobjc-arc)"
#endif

#import <CoreGraphics/CoreGraphics.h>
#import <EventKit/EventKit.h>
#import <Foundation/Foundation.h>

#include "../../../src/systemcalendar_backend.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace huxerui::systemcalendar::detail {

namespace {

enum class AuthMode {
  FullAccess,
  WriteOnly,
  NotDetermined,
  Denied,
};

AuthMode CurrentAuthMode() {
  const EKAuthorizationStatus status = [EKEventStore authorizationStatusForEntityType:EKEntityTypeEvent];
#if defined(__MAC_14_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_14_0
  if (@available(macOS 14.0, *)) {
    switch (status) {
      case EKAuthorizationStatusFullAccess: return AuthMode::FullAccess;
      case EKAuthorizationStatusWriteOnly: return AuthMode::WriteOnly;
      case EKAuthorizationStatusNotDetermined: return AuthMode::NotDetermined;
      case EKAuthorizationStatusDenied:
      case EKAuthorizationStatusRestricted:
      default:
        return AuthMode::Denied;
    }
  }
#endif
  switch (status) {
    case EKAuthorizationStatusAuthorized: return AuthMode::FullAccess;
    case EKAuthorizationStatusNotDetermined: return AuthMode::NotDetermined;
    case EKAuthorizationStatusDenied:
    case EKAuthorizationStatusRestricted:
    default:
      return AuthMode::Denied;
  }
}

std::optional<CalendarError> CheckFullAccess() {
  switch (CurrentAuthMode()) {
    case AuthMode::FullAccess:
      return std::nullopt;
    case AuthMode::NotDetermined:
      return MakeError(CalendarErrorCode::PermissionRequired,
                       "Calendar read-write authorization has not been granted; request Permission::CalendarReadWrite");
    case AuthMode::WriteOnly:
      return MakeError(CalendarErrorCode::PermissionDenied,
                       "Current macOS authorization is write-only; full access (Permission::CalendarReadWrite) is required");
    case AuthMode::Denied:
      return MakeError(CalendarErrorCode::PermissionDenied, "Calendar access is denied or restricted on macOS");
  }
  return MakeError(CalendarErrorCode::PermissionDenied, "Calendar access is unavailable");
}

std::optional<CalendarError> CheckCreateAccess(bool has_explicit_calendar_id) {
  switch (CurrentAuthMode()) {
    case AuthMode::FullAccess:
      return std::nullopt;
    case AuthMode::WriteOnly:
      if (has_explicit_calendar_id) {
        return MakeError(CalendarErrorCode::PermissionDenied,
                         "Selecting an explicit calendar_id requires Permission::CalendarReadWrite on macOS");
      }
      return std::nullopt;
    case AuthMode::NotDetermined:
      return MakeError(CalendarErrorCode::PermissionRequired,
                       "Calendar authorization has not been granted; request Permission::CalendarAdd or CalendarReadWrite");
    case AuthMode::Denied:
      return MakeError(CalendarErrorCode::PermissionDenied, "Calendar access is denied or restricted on macOS");
  }
  return MakeError(CalendarErrorCode::PermissionDenied, "Calendar access is unavailable");
}

NSString* ToNSString(const std::string& text) {
  return [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
}

std::string FromNSString(NSString* text) {
  if (text == nil) return {};
  const char* utf8 = [text UTF8String];
  return utf8 != nullptr ? std::string(utf8) : std::string{};
}

NSDate* ToNSDate(std::chrono::system_clock::time_point tp) {
  const auto duration = std::chrono::duration_cast<std::chrono::duration<double>>(tp.time_since_epoch());
  return [NSDate dateWithTimeIntervalSince1970:duration.count()];
}

std::chrono::system_clock::time_point FromNSDate(NSDate* date) {
  if (date == nil) return {};
  const double seconds = [date timeIntervalSince1970];
  const auto millis = static_cast<std::int64_t>(std::llround(seconds * 1000.0));
  return std::chrono::system_clock::time_point{std::chrono::milliseconds{millis}};
}

std::optional<huxerui::Color> ConvertCGColor(CGColorRef cg_color) {
  if (cg_color == nullptr) return std::nullopt;
  CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  if (srgb == nullptr) return std::nullopt;
  CGColorRef converted = CGColorCreateCopyByMatchingToColorSpace(srgb, kCGRenderingIntentDefault, cg_color, nullptr);
  CGColorSpaceRelease(srgb);
  if (converted == nullptr) return std::nullopt;

  std::optional<huxerui::Color> result;
  const std::size_t count = CGColorGetNumberOfComponents(converted);
  const CGFloat* components = CGColorGetComponents(converted);
  if (components != nullptr && count >= 4) {
    result = huxerui::Color{
        .red = static_cast<float>(components[0]),
        .green = static_cast<float>(components[1]),
        .blue = static_cast<float>(components[2]),
        .alpha = static_cast<float>(components[3]),
    };
  }
  CGColorRelease(converted);
  return result;
}

CalendarAccountType MapAccountType(EKCalendar* calendar) {
  if (calendar.type == EKCalendarTypeBirthday) return CalendarAccountType::Birthday;
  if (calendar.type == EKCalendarTypeSubscription) return CalendarAccountType::Subscription;
  if (calendar.type == EKCalendarTypeExchange) return CalendarAccountType::Exchange;
  if (calendar.type == EKCalendarTypeCalDAV) return CalendarAccountType::CalDav;
  if (calendar.type == EKCalendarTypeLocal) return CalendarAccountType::Local;
  return CalendarAccountType::Other;
}

CalendarInfo MapCalendarInfo(EKCalendar* calendar, NSString* default_id) {
  CalendarInfo info;
  info.id = CalendarId{FromNSString(calendar.calendarIdentifier)};
  info.title = FromNSString(calendar.title);
  info.account_name = FromNSString(calendar.source.title);
  info.account_type = MapAccountType(calendar);
  info.color = ConvertCGColor(calendar.CGColor);
  info.is_writable = calendar.allowsContentModifications == YES;
  info.is_primary = (default_id != nil && [calendar.calendarIdentifier isEqualToString:default_id]);
  info.is_visible = true;
  return info;
}

EKWeekday ToEKWeekday(Weekday day) {
  switch (day) {
    case Weekday::Sunday: return EKWeekdaySunday;
    case Weekday::Monday: return EKWeekdayMonday;
    case Weekday::Tuesday: return EKWeekdayTuesday;
    case Weekday::Wednesday: return EKWeekdayWednesday;
    case Weekday::Thursday: return EKWeekdayThursday;
    case Weekday::Friday: return EKWeekdayFriday;
    case Weekday::Saturday: return EKWeekdaySaturday;
  }
  return EKWeekdayMonday;
}

Weekday FromEKWeekday(EKWeekday day) {
  switch (day) {
    case EKWeekdaySunday: return Weekday::Sunday;
    case EKWeekdayMonday: return Weekday::Monday;
    case EKWeekdayTuesday: return Weekday::Tuesday;
    case EKWeekdayWednesday: return Weekday::Wednesday;
    case EKWeekdayThursday: return Weekday::Thursday;
    case EKWeekdayFriday: return Weekday::Friday;
    case EKWeekdaySaturday: return Weekday::Saturday;
  }
  return Weekday::Monday;
}

EKEventAvailability ToEKAvailability(EventAvailability availability) {
  switch (availability) {
    case EventAvailability::Busy: return EKEventAvailabilityBusy;
    case EventAvailability::Free: return EKEventAvailabilityFree;
    case EventAvailability::Tentative: return EKEventAvailabilityTentative;
    case EventAvailability::Unavailable: return EKEventAvailabilityUnavailable;
  }
  return EKEventAvailabilityBusy;
}

EventAvailability FromEKAvailability(EKEventAvailability availability) {
  switch (availability) {
    case EKEventAvailabilityFree: return EventAvailability::Free;
    case EKEventAvailabilityTentative: return EventAvailability::Tentative;
    case EKEventAvailabilityUnavailable: return EventAvailability::Unavailable;
    case EKEventAvailabilityBusy:
    case EKEventAvailabilityNotSupported:
    default:
      return EventAvailability::Busy;
  }
}

EventStatus FromEKStatus(EKEventStatus status) {
  switch (status) {
    case EKEventStatusConfirmed: return EventStatus::Confirmed;
    case EKEventStatusTentative: return EventStatus::Tentative;
    case EKEventStatusCanceled: return EventStatus::Canceled;
    case EKEventStatusNone:
    default:
      return EventStatus::None;
  }
}

std::chrono::year_month_day DateComponentsToYmd(NSDate* date, NSCalendar* cal) {
  NSDateComponents* comps = [cal components:(NSCalendarUnitYear | NSCalendarUnitMonth | NSCalendarUnitDay)
                                   fromDate:date];
  return std::chrono::year_month_day{
      std::chrono::year{static_cast<int>(comps.year)},
      std::chrono::month{static_cast<unsigned>(comps.month)},
      std::chrono::day{static_cast<unsigned>(comps.day)},
  };
}

NSDate* YmdToLocalDate(std::chrono::year_month_day ymd, int hour, int minute, int second, NSTimeZone* tz) {
  NSCalendar* cal = [[NSCalendar alloc] initWithCalendarIdentifier:NSCalendarIdentifierGregorian];
  cal.timeZone = tz != nil ? tz : [NSTimeZone localTimeZone];
  NSDateComponents* comps = [[NSDateComponents alloc] init];
  comps.year = static_cast<int>(ymd.year());
  comps.month = static_cast<unsigned>(ymd.month());
  comps.day = static_cast<unsigned>(ymd.day());
  comps.hour = hour;
  comps.minute = minute;
  comps.second = second;
  return [cal dateFromComponents:comps];
}

EKRecurrenceRule* BuildEKRecurrenceRule(const RecurrenceRule& rule, NSTimeZone* event_tz) {
  EKRecurrenceFrequency freq = EKRecurrenceFrequencyDaily;
  switch (rule.frequency) {
    case RecurrenceFrequency::Daily: freq = EKRecurrenceFrequencyDaily; break;
    case RecurrenceFrequency::Weekly: freq = EKRecurrenceFrequencyWeekly; break;
    case RecurrenceFrequency::Monthly: freq = EKRecurrenceFrequencyMonthly; break;
    case RecurrenceFrequency::Yearly: freq = EKRecurrenceFrequencyYearly; break;
  }

  NSMutableArray<EKRecurrenceDayOfWeek*>* days_of_week = nil;
  if (!rule.days_of_week.empty()) {
    days_of_week = [NSMutableArray arrayWithCapacity:rule.days_of_week.size()];
    for (const auto& entry : rule.days_of_week) {
      if (entry.week_number.has_value()) {
        [days_of_week addObject:[EKRecurrenceDayOfWeek dayOfWeek:ToEKWeekday(entry.weekday)
                                                      weekNumber:*entry.week_number]];
      } else {
        [days_of_week addObject:[EKRecurrenceDayOfWeek dayOfWeek:ToEKWeekday(entry.weekday)]];
      }
    }
  }

  NSMutableArray<NSNumber*>* days_of_month = nil;
  if (!rule.days_of_month.empty()) {
    days_of_month = [NSMutableArray arrayWithCapacity:rule.days_of_month.size()];
    for (std::int8_t d : rule.days_of_month) {
      [days_of_month addObject:@(d)];
    }
  }

  NSMutableArray<NSNumber*>* months_of_year = nil;
  if (!rule.months_of_year.empty()) {
    months_of_year = [NSMutableArray arrayWithCapacity:rule.months_of_year.size()];
    for (std::uint8_t m : rule.months_of_year) {
      [months_of_year addObject:@(m)];
    }
  }

  EKRecurrenceEnd* end = nil;
  if (const auto* count = std::get_if<RecurrenceCount>(&rule.end)) {
    end = [EKRecurrenceEnd recurrenceEndWithOccurrenceCount:count->count];
  } else if (const auto* until = std::get_if<RecurrenceUntilDate>(&rule.end)) {
    NSDate* end_date = YmdToLocalDate(until->date, 23, 59, 59, event_tz);
    if (end_date != nil) {
      end = [EKRecurrenceEnd recurrenceEndWithEndDate:end_date];
    }
  }

  return [[EKRecurrenceRule alloc] initRecurrenceWithFrequency:freq
                                                      interval:static_cast<NSInteger>(rule.interval)
                                                 daysOfTheWeek:days_of_week
                                                daysOfTheMonth:days_of_month
                                               monthsOfTheYear:months_of_year
                                                weeksOfTheYear:nil
                                                 daysOfTheYear:nil
                                                  setPositions:nil
                                                           end:end];
}

void ReadRecurrenceRules(EKEvent* event, CalendarEvent& out) {
  NSArray<EKRecurrenceRule*>* rules = event.recurrenceRules;
  if (rules == nil || rules.count == 0) {
    out.is_recurring = event.hasRecurrenceRules == YES || event.isDetached == YES;
    return;
  }
  out.is_recurring = true;
  if (rules.count > 1) {
    out.has_unrepresented_recurrence = true;
    return;
  }
  EKRecurrenceRule* ek = rules.firstObject;
  if (ek.weeksOfTheYear.count > 0 || ek.daysOfTheYear.count > 0 || ek.setPositions.count > 0) {
    out.has_unrepresented_recurrence = true;
    return;
  }

  RecurrenceRule parsed;
  switch (ek.frequency) {
    case EKRecurrenceFrequencyDaily: parsed.frequency = RecurrenceFrequency::Daily; break;
    case EKRecurrenceFrequencyWeekly: parsed.frequency = RecurrenceFrequency::Weekly; break;
    case EKRecurrenceFrequencyMonthly: parsed.frequency = RecurrenceFrequency::Monthly; break;
    case EKRecurrenceFrequencyYearly: parsed.frequency = RecurrenceFrequency::Yearly; break;
    default:
      out.has_unrepresented_recurrence = true;
      return;
  }
  parsed.interval = static_cast<std::uint32_t>(ek.interval > 0 ? ek.interval : 1);

  if (ek.recurrenceEnd != nil) {
    if (ek.recurrenceEnd.occurrenceCount > 0) {
      parsed.end = RecurrenceCount{.count = static_cast<std::uint32_t>(ek.recurrenceEnd.occurrenceCount)};
    } else if (ek.recurrenceEnd.endDate != nil) {
      NSCalendar* cal = [[NSCalendar alloc] initWithCalendarIdentifier:NSCalendarIdentifierGregorian];
      cal.timeZone = event.timeZone != nil ? event.timeZone : [NSTimeZone localTimeZone];
      parsed.end = RecurrenceUntilDate{.date = DateComponentsToYmd(ek.recurrenceEnd.endDate, cal)};
    }
  }

  for (EKRecurrenceDayOfWeek* day in ek.daysOfTheWeek) {
    WeekdayRule entry{.weekday = FromEKWeekday(day.dayOfTheWeek)};
    if (day.weekNumber != 0) {
      entry.week_number = static_cast<std::int8_t>(day.weekNumber);
    }
    parsed.days_of_week.push_back(entry);
  }
  for (NSNumber* dom in ek.daysOfTheMonth) {
    parsed.days_of_month.push_back(static_cast<std::int8_t>(dom.integerValue));
  }
  for (NSNumber* moy in ek.monthsOfTheYear) {
    parsed.months_of_year.push_back(static_cast<std::uint8_t>(moy.unsignedIntegerValue));
  }
  if (ek.firstDayOfTheWeek >= 1 && ek.firstDayOfTheWeek <= 7) {
    parsed.week_start = static_cast<Weekday>(ek.firstDayOfTheWeek);
  }

  out.recurrence = std::move(parsed);
}

CalendarEvent MapEvent(EKEvent* event) {
  CalendarEvent out;
  out.id = EventId{FromNSString(event.eventIdentifier)};
  out.calendar_id = CalendarId{FromNSString(event.calendar.calendarIdentifier)};
  out.title = FromNSString(event.title);
  out.notes = FromNSString(event.notes);
  out.location = FromNSString(event.location);
  if (event.URL != nil && event.URL.absoluteString.length > 0) {
    out.url = FromNSString(event.URL.absoluteString);
  }

  if (event.isAllDay) {
    NSCalendar* cal = [[NSCalendar alloc] initWithCalendarIdentifier:NSCalendarIdentifierGregorian];
    cal.timeZone = [NSTimeZone localTimeZone];
    const auto start_ymd = DateComponentsToYmd(event.startDate, cal);
    auto end_ymd = DateComponentsToYmd(event.endDate != nil ? event.endDate : event.startDate, cal);
    if (std::chrono::sys_days{end_ymd} < std::chrono::sys_days{start_ymd}) {
      end_ymd = start_ymd;
    }
    out.schedule = AllDaySchedule{.start_date = start_ymd, .end_date = end_ymd};
  } else {
    TimedSchedule timed;
    timed.start = FromNSDate(event.startDate);
    timed.end = FromNSDate(event.endDate != nil ? event.endDate : event.startDate);
    if (event.timeZone != nil) {
      timed.time_zone = FromNSString(event.timeZone.name);
    }
    out.schedule = std::move(timed);
  }

  out.availability = FromEKAvailability(event.availability);
  out.status = FromEKStatus(event.status);

  for (EKAlarm* alarm in event.alarms) {
    if (alarm.absoluteDate == nil) {
      const long long mins = std::llround(-alarm.relativeOffset / 60.0);
      out.alarms.push_back(EventAlarm{.minutes_before = std::chrono::minutes{mins > 0 ? mins : 0}});
    }
  }

  ReadRecurrenceRules(event, out);
  out.is_detached = event.isDetached == YES;
  out.is_read_only = event.calendar != nil && event.calendar.allowsContentModifications == NO;
  if (out.is_recurring && event.occurrenceDate != nil) {
    out.occurrence_start = FromNSDate(event.occurrenceDate);
  }
  return out;
}

std::optional<CalendarError> ApplySchedule(EKEvent* event, const EventSchedule& schedule) {
  if (const auto* timed = std::get_if<TimedSchedule>(&schedule)) {
    NSTimeZone* tz = nil;
    if (!timed->time_zone.empty()) {
      tz = [NSTimeZone timeZoneWithName:ToNSString(timed->time_zone)];
      if (tz == nil) {
        return MakeError(CalendarErrorCode::InvalidArgument, "Unknown IANA time_zone: " + timed->time_zone);
      }
    } else {
      tz = [NSTimeZone localTimeZone];
    }
    event.allDay = NO;
    event.timeZone = tz;
    event.startDate = ToNSDate(timed->start);
    event.endDate = ToNSDate(timed->end);
    return std::nullopt;
  }
  const auto& all_day = std::get<AllDaySchedule>(schedule);
  event.allDay = YES;
  event.timeZone = nil;
  event.startDate = YmdToLocalDate(all_day.start_date, 0, 0, 0, [NSTimeZone localTimeZone]);
  event.endDate = YmdToLocalDate(all_day.end_date, 23, 59, 59, [NSTimeZone localTimeZone]);
  return std::nullopt;
}

std::optional<CalendarError> ApplyUrl(EKEvent* event, const std::string& url_str) {
  if (url_str.empty()) {
    event.URL = nil;
    return std::nullopt;
  }
  NSURL* parsed = [NSURL URLWithString:ToNSString(url_str)];
  if (parsed == nil) {
    return MakeError(CalendarErrorCode::InvalidArgument, "Invalid event URL: " + url_str);
  }
  event.URL = parsed;
  return std::nullopt;
}

void ApplyAlarms(EKEvent* event, const std::vector<EventAlarm>& alarms) {
  if (alarms.empty()) {
    event.alarms = @[];
    return;
  }
  NSMutableArray<EKAlarm*>* ek_alarms = [NSMutableArray arrayWithCapacity:alarms.size()];
  for (const auto& alarm : alarms) {
    const NSTimeInterval offset = -static_cast<NSTimeInterval>(alarm.minutes_before.count()) * 60.0;
    [ek_alarms addObject:[EKAlarm alarmWithRelativeOffset:offset]];
  }
  event.alarms = ek_alarms;
}

CalendarError MapNSError(NSError* error, const char* fallback_msg) {
  if (error == nil) {
    return MakeError(CalendarErrorCode::PlatformFailure, fallback_msg);
  }
  const std::string detail = FromNSString(error.localizedDescription);
  if ([error.domain isEqualToString:EKErrorDomain]) {
    switch (error.code) {
      case EKErrorEventNotMutable:
      case EKErrorCalendarReadOnly:
      case EKErrorCalendarDoesNotAllowEvents:
      case EKErrorSourceDoesNotAllowCalendarAddDelete:
        return MakeError(CalendarErrorCode::ReadOnly, detail.empty() ? fallback_msg : detail);
      case EKErrorCalendarHasNoSource:
        return MakeError(CalendarErrorCode::NoDefaultCalendar, detail.empty() ? fallback_msg : detail);
      case EKErrorDatesInverted:
      case EKErrorInvalidSpan:
      case EKErrorNoStartDate:
      case EKErrorNoEndDate:
      case EKErrorStartDateTooFarInFuture:
      case EKErrorRecurrenceIntervalGreaterThanZero:
        return MakeError(CalendarErrorCode::InvalidArgument, detail.empty() ? fallback_msg : detail);
      default:
        break;
    }
  }
  return MakeError(CalendarErrorCode::PlatformFailure, detail.empty() ? fallback_msg : detail);
}

EKEvent* ResolveTargetEvent(EKEventStore* store, const EventReference& target, RecurrenceSpan span) {
  NSString* event_id = ToNSString(target.event_id.value);
  if (span == RecurrenceSpan::AllEvents || !target.occurrence_start.has_value()) {
    return [store eventWithIdentifier:event_id];
  }

  const auto occ = *target.occurrence_start;
  NSDate* window_start = ToNSDate(occ - std::chrono::hours{24});
  NSDate* window_end = ToNSDate(occ + std::chrono::hours{24});
  NSPredicate* predicate = [store predicateForEventsWithStartDate:window_start endDate:window_end calendars:nil];
  NSArray<EKEvent*>* matches = [store eventsMatchingPredicate:predicate];

  EKEvent* best = nil;
  double best_diff = 1e9;
  const double target_sec =
      std::chrono::duration_cast<std::chrono::duration<double>>(occ.time_since_epoch()).count();

  for (EKEvent* candidate in matches) {
    if (![candidate.eventIdentifier isEqualToString:event_id]) continue;
    NSDate* cand_date = candidate.occurrenceDate != nil ? candidate.occurrenceDate : candidate.startDate;
    if (cand_date == nil) continue;
    const double diff = std::fabs([cand_date timeIntervalSince1970] - target_sec);
    if (diff < best_diff) {
      best_diff = diff;
      best = candidate;
    }
  }
  if (best != nil && best_diff <= 1.5) {
    return best;
  }
  return [store eventWithIdentifier:event_id];
}

EKSpan MapEKSpan(RecurrenceSpan span) {
  switch (span) {
    case RecurrenceSpan::ThisEvent: return EKSpanThisEvent;
    case RecurrenceSpan::ThisAndFutureEvents:
    case RecurrenceSpan::AllEvents:
      return EKSpanFutureEvents;
  }
  return EKSpanThisEvent;
}

class MacOsCalendarBackend final : public PlatformBackend {
public:
  MacOsCalendarBackend()
      : store_([[EKEventStore alloc] init]),
        queue_(dispatch_queue_create("org.huxerui.lib.systemcalendar.macos", DISPATCH_QUEUE_SERIAL)) {}

  ~MacOsCalendarBackend() override { Shutdown(); }

  CalendarCapabilities Capabilities() const noexcept override { return StaticPlatformCapabilities(); }

  CancelHandle ListCalendars(BackendCallback<std::vector<CalendarInfo>> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckFullAccess()) {
          completion(CalendarResult<std::vector<CalendarInfo>>::Failure(std::move(*auth_err)));
          return;
        }
        NSString* default_id = store.defaultCalendarForNewEvents.calendarIdentifier;
        NSArray<EKCalendar*>* calendars = [store calendarsForEntityType:EKEntityTypeEvent];
        std::vector<CalendarInfo> result;
        result.reserve(calendars.count);
        for (EKCalendar* calendar in calendars) {
          result.push_back(MapCalendarInfo(calendar, default_id));
        }
        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<std::vector<CalendarInfo>>::Success(std::move(result)));
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CancelHandle QueryEvents(EventQuery query, BackendCallback<std::vector<CalendarEvent>> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    auto query_ptr = std::make_shared<EventQuery>(std::move(query));
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckFullAccess()) {
          completion(CalendarResult<std::vector<CalendarEvent>>::Failure(std::move(*auth_err)));
          return;
        }

        NSArray<EKCalendar*>* calendars = nil;
        if (!query_ptr->calendar_ids.empty()) {
          NSMutableArray<EKCalendar*>* filtered = [NSMutableArray arrayWithCapacity:query_ptr->calendar_ids.size()];
          for (const auto& cid : query_ptr->calendar_ids) {
            EKCalendar* cal = [store calendarWithIdentifier:ToNSString(cid.value)];
            if (cal != nil) [filtered addObject:cal];
          }
          if (filtered.count == 0) {
            completion(CalendarResult<std::vector<CalendarEvent>>::Success({}));
            return;
          }
          calendars = filtered;
        }

        // EventKit truncates single predicates longer than 4 years; chunk in 3-year intervals.
        constexpr auto kChunkSpan = std::chrono::hours{24 * 365 * 3};
        std::vector<CalendarEvent> results;
        std::set<std::pair<std::string, std::int64_t>> seen;

        auto cursor = query_ptr->start;
        while (cursor < query_ptr->end) {
          if (canceled->load(std::memory_order_acquire)) return;
          const auto chunk_end = (query_ptr->end - cursor > kChunkSpan) ? (cursor + kChunkSpan) : query_ptr->end;
          NSPredicate* predicate = [store predicateForEventsWithStartDate:ToNSDate(cursor)
                                                                  endDate:ToNSDate(chunk_end)
                                                                calendars:calendars];
          NSArray<EKEvent*>* events = [store eventsMatchingPredicate:predicate];
          for (EKEvent* ek_event in events) {
            const std::string id = FromNSString(ek_event.eventIdentifier);
            NSDate* occ = ek_event.occurrenceDate != nil ? ek_event.occurrenceDate : ek_event.startDate;
            const auto occ_ms = occ != nil ? static_cast<std::int64_t>(std::llround([occ timeIntervalSince1970] * 1000.0)) : 0;
            if (seen.emplace(id, occ_ms).second) {
              results.push_back(MapEvent(ek_event));
            }
          }
          cursor = chunk_end;
        }

        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<std::vector<CalendarEvent>>::Success(std::move(results)));
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CancelHandle GetEvent(EventReference target, BackendCallback<CalendarEvent> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    auto target_ptr = std::make_shared<EventReference>(std::move(target));
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckFullAccess()) {
          completion(CalendarResult<CalendarEvent>::Failure(std::move(*auth_err)));
          return;
        }
        EKEvent* event = ResolveTargetEvent(store, *target_ptr, RecurrenceSpan::ThisEvent);
        if (event == nil) {
          completion(CalendarResult<CalendarEvent>::Failure(
              MakeError(CalendarErrorCode::NotFound, "Calendar event not found")));
          return;
        }
        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<CalendarEvent>::Success(MapEvent(event)));
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CancelHandle CreateEvent(EventDraft draft, BackendCallback<EventId> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    auto draft_ptr = std::make_shared<EventDraft>(std::move(draft));
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckCreateAccess(draft_ptr->calendar_id.has_value())) {
          completion(CalendarResult<EventId>::Failure(std::move(*auth_err)));
          return;
        }

        EKCalendar* target_calendar = nil;
        if (draft_ptr->calendar_id.has_value()) {
          target_calendar = [store calendarWithIdentifier:ToNSString(draft_ptr->calendar_id->value)];
          if (target_calendar == nil) {
            completion(CalendarResult<EventId>::Failure(
                MakeError(CalendarErrorCode::NotFound, "Target calendar not found")));
            return;
          }
          if (!target_calendar.allowsContentModifications) {
            completion(CalendarResult<EventId>::Failure(
                MakeError(CalendarErrorCode::ReadOnly, "Target calendar is read-only")));
            return;
          }
        } else {
          target_calendar = store.defaultCalendarForNewEvents;
          if (target_calendar == nil) {
            completion(CalendarResult<EventId>::Failure(
                MakeError(CalendarErrorCode::NoDefaultCalendar, "No default writable calendar is configured on macOS")));
            return;
          }
        }

        EKEvent* event = [EKEvent eventWithEventStore:store];
        event.calendar = target_calendar;
        event.title = ToNSString(draft_ptr->title);
        event.notes = draft_ptr->notes.empty() ? nil : ToNSString(draft_ptr->notes);
        event.location = draft_ptr->location.empty() ? nil : ToNSString(draft_ptr->location);
        event.availability = ToEKAvailability(draft_ptr->availability);

        if (draft_ptr->url.has_value()) {
          if (auto err = ApplyUrl(event, *draft_ptr->url)) {
            completion(CalendarResult<EventId>::Failure(std::move(*err)));
            return;
          }
        }
        if (auto err = ApplySchedule(event, draft_ptr->schedule)) {
          completion(CalendarResult<EventId>::Failure(std::move(*err)));
          return;
        }
        ApplyAlarms(event, draft_ptr->alarms);
        if (draft_ptr->recurrence.has_value()) {
          EKRecurrenceRule* rule = BuildEKRecurrenceRule(*draft_ptr->recurrence, event.timeZone);
          event.recurrenceRules = @[ rule ];
        }

        NSError* error = nil;
        if (![store saveEvent:event span:EKSpanThisEvent commit:YES error:&error]) {
          completion(CalendarResult<EventId>::Failure(MapNSError(error, "Failed to save macOS calendar event")));
          return;
        }

        EventId created{FromNSString(event.eventIdentifier)};
        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<EventId>::Success(std::move(created)));
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CancelHandle UpdateEvent(EventReference target, EventPatch patch, RecurrenceSpan span,
                           BackendCallback<void> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    auto target_ptr = std::make_shared<EventReference>(std::move(target));
    auto patch_ptr = std::make_shared<EventPatch>(std::move(patch));
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckFullAccess()) {
          completion(CalendarResult<void>::Failure(std::move(*auth_err)));
          return;
        }

        EKEvent* event = ResolveTargetEvent(store, *target_ptr, span);
        if (event == nil) {
          completion(CalendarResult<void>::Failure(
              MakeError(CalendarErrorCode::NotFound, "Calendar event not found")));
          return;
        }
        if (event.calendar != nil && !event.calendar.allowsContentModifications) {
          completion(CalendarResult<void>::Failure(
              MakeError(CalendarErrorCode::ReadOnly, "Target calendar is read-only")));
          return;
        }

        if (patch_ptr->title.has_value()) {
          event.title = ToNSString(*patch_ptr->title);
        }
        if (patch_ptr->notes.has_value()) {
          event.notes = patch_ptr->notes->empty() ? nil : ToNSString(*patch_ptr->notes);
        }
        if (patch_ptr->location.has_value()) {
          event.location = patch_ptr->location->empty() ? nil : ToNSString(*patch_ptr->location);
        }
        if (patch_ptr->url.has_value()) {
          if (auto err = ApplyUrl(event, *patch_ptr->url)) {
            completion(CalendarResult<void>::Failure(std::move(*err)));
            return;
          }
        }
        if (patch_ptr->schedule.has_value()) {
          if (auto err = ApplySchedule(event, *patch_ptr->schedule)) {
            completion(CalendarResult<void>::Failure(std::move(*err)));
            return;
          }
        }
        if (patch_ptr->availability.has_value()) {
          event.availability = ToEKAvailability(*patch_ptr->availability);
        }
        if (patch_ptr->alarms.has_value()) {
          ApplyAlarms(event, *patch_ptr->alarms);
        }
        if (std::holds_alternative<ClearRecurrence>(patch_ptr->recurrence)) {
          event.recurrenceRules = @[];
        } else if (const auto* rule = std::get_if<RecurrenceRule>(&patch_ptr->recurrence)) {
          EKRecurrenceRule* ek_rule = BuildEKRecurrenceRule(*rule, event.timeZone);
          event.recurrenceRules = @[ ek_rule ];
        }

        NSError* error = nil;
        if (![store saveEvent:event span:MapEKSpan(span) commit:YES error:&error]) {
          completion(CalendarResult<void>::Failure(MapNSError(error, "Failed to update macOS calendar event")));
          return;
        }

        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<void>::Success());
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CancelHandle DeleteEvent(EventReference target, RecurrenceSpan span, BackendCallback<void> completion) override {
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    EKEventStore* store = store_;
    auto target_ptr = std::make_shared<EventReference>(std::move(target));
    dispatch_async(queue_, ^{
      @autoreleasepool {
        if (canceled->load(std::memory_order_acquire)) return;
        if (auto auth_err = CheckFullAccess()) {
          completion(CalendarResult<void>::Failure(std::move(*auth_err)));
          return;
        }

        EKEvent* event = ResolveTargetEvent(store, *target_ptr, span);
        if (event == nil) {
          completion(CalendarResult<void>::Failure(
              MakeError(CalendarErrorCode::NotFound, "Calendar event not found")));
          return;
        }
        if (event.calendar != nil && !event.calendar.allowsContentModifications) {
          completion(CalendarResult<void>::Failure(
              MakeError(CalendarErrorCode::ReadOnly, "Target calendar is read-only")));
          return;
        }

        NSError* error = nil;
        if (![store removeEvent:event span:MapEKSpan(span) commit:YES error:&error]) {
          completion(CalendarResult<void>::Failure(MapNSError(error, "Failed to delete macOS calendar event")));
          return;
        }

        if (!canceled->load(std::memory_order_acquire)) {
          completion(CalendarResult<void>::Success());
        }
      }
    });
    return [canceled] { canceled->store(true, std::memory_order_release); };
  }

  CalendarResult<CancelHandle> StartObservingChanges(std::function<void()> on_changed) override {
    if (auto auth_err = CheckFullAccess()) {
      return CalendarResult<CancelHandle>::Failure(std::move(*auth_err));
    }
    auto cb = std::make_shared<std::function<void()>>(std::move(on_changed));
    id<NSObject> token = [[NSNotificationCenter defaultCenter]
        addObserverForName:EKEventStoreChangedNotification
                    object:store_
                     queue:nil
                usingBlock:^(NSNotification*) {
                  if (*cb) (*cb)();
                }];
    {
      std::lock_guard lock(observer_mutex_);
      observer_token_ = token;
    }
    return CalendarResult<CancelHandle>::Success([this, token] {
      std::lock_guard lock(observer_mutex_);
      if (observer_token_ == token) {
        [[NSNotificationCenter defaultCenter] removeObserver:token];
        observer_token_ = nil;
      }
    });
  }

  void Shutdown() noexcept override {
    std::lock_guard lock(observer_mutex_);
    if (observer_token_ != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:observer_token_];
      observer_token_ = nil;
    }
  }

private:
  EKEventStore* store_;
  dispatch_queue_t queue_;
  std::mutex observer_mutex_;
  id<NSObject> observer_token_ = nil;
};

} // namespace

CalendarCapabilities StaticPlatformCapabilities() noexcept {
  bool write_only = false;
  if (@available(macOS 14.0, *)) {
    write_only = true;
  }
  return CalendarCapabilities{
      .can_list_calendars = true,
      .can_read_events = true,
      .can_create_events = true,
      .can_update_events = true,
      .can_delete_events = true,
      .supports_write_only_add = write_only,
      .supports_recurrence = true,
      .supports_recurrence_span_this = true,
      .supports_recurrence_span_future = true,
      .supports_recurrence_span_all = true,
      .supports_alarms = true,
      .supports_event_url = true,
      .supports_change_observation = true,
      .can_export_ics = true,
  };
}

void RegisterPlatformHooks(ApplicationContext&) {}

std::shared_ptr<PlatformBackend> CreatePlatformBackend(Runtime&) {
  return std::make_shared<MacOsCalendarBackend>();
}

} // namespace huxerui::systemcalendar::detail
