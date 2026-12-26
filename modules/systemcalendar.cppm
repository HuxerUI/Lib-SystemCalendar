// Re-export the public header under the stable SystemCalendar module name.

module;

#include <typeinfo>
#include <huxerui/systemcalendar.h>

export module huxerui.systemcalendar;

export import huxerui;

export namespace huxerui::systemcalendar {
    using huxerui::systemcalendar::CalendarErrorCode;
    using huxerui::systemcalendar::CalendarError;
    using huxerui::systemcalendar::CalendarResult;
    using huxerui::systemcalendar::CalendarId;
    using huxerui::systemcalendar::EventId;
    using huxerui::systemcalendar::EventReference;
    using huxerui::systemcalendar::CalendarCapabilities;
    using huxerui::systemcalendar::TimedSchedule;
    using huxerui::systemcalendar::AllDaySchedule;
    using huxerui::systemcalendar::EventSchedule;
    using huxerui::systemcalendar::Weekday;
    using huxerui::systemcalendar::RecurrenceFrequency;
    using huxerui::systemcalendar::WeekdayRule;
    using huxerui::systemcalendar::RecurrenceNever;
    using huxerui::systemcalendar::RecurrenceUntilDate;
    using huxerui::systemcalendar::RecurrenceCount;
    using huxerui::systemcalendar::RecurrenceEnd;
    using huxerui::systemcalendar::RecurrenceRule;
    using huxerui::systemcalendar::RecurrenceSpan;
    using huxerui::systemcalendar::CalendarAccountType;
    using huxerui::systemcalendar::CalendarInfo;
    using huxerui::systemcalendar::EventAvailability;
    using huxerui::systemcalendar::EventStatus;
    using huxerui::systemcalendar::EventAlarm;
    using huxerui::systemcalendar::CalendarEvent;
    using huxerui::systemcalendar::EventDraft;
    using huxerui::systemcalendar::KeepRecurrence;
    using huxerui::systemcalendar::ClearRecurrence;
    using huxerui::systemcalendar::RecurrencePatch;
    using huxerui::systemcalendar::EventPatch;
    using huxerui::systemcalendar::EventQuery;
    using huxerui::systemcalendar::ChangeSubscription;
    using huxerui::systemcalendar::CalendarStore;
    using huxerui::systemcalendar::ExportICalendar;
    using huxerui::systemcalendar::Install;
}
