package org.huxerui.lib.systemcalendar;

import android.Manifest;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.database.ContentObserver;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.provider.CalendarContract;

import org.huxerui.HuxerUIPlatformChannel;
import org.huxerui.HuxerUIPlatformModule;
import org.huxerui.PlatformPayload;

import java.util.ArrayList;
import java.util.Calendar;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TimeZone;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Headless Android CalendarContract bridge for HuxerUI::SystemCalendar.
 */
public final class SystemCalendarModule implements HuxerUIPlatformModule {

    public static final class Factory implements HuxerUIPlatformModule.Factory {
        @Override
        public HuxerUIPlatformModule create(Context context, PlatformPayload options,
                                            HuxerUIPlatformChannel.Events events) {
            return new SystemCalendarModule(context.getApplicationContext(), events);
        }
    }

    private static final long ONE_DAY_MS = 86_400_000L;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final ExecutorService WORKER = Executors.newFixedThreadPool(2);

    private final Context context;
    private final ContentResolver resolver;
    private final HuxerUIPlatformChannel.Events events;
    private final Object observerLock = new Object();
    private ContentObserver contentObserver;
    private volatile boolean disposed = false;

    private SystemCalendarModule(Context context, HuxerUIPlatformChannel.Events events) {
        this.context = context;
        this.resolver = context.getContentResolver();
        this.events = events;
    }

    @Override
    public HuxerUIPlatformChannel.Cancellation invoke(String method, PlatformPayload arguments,
                                                      HuxerUIPlatformChannel.Result result) {
        if ("startObserving".equals(method)) {
            startObserving(result);
            return null;
        }
        if ("stopObserving".equals(method)) {
            stopObserving();
            result.complete(PlatformPayload.nullValue());
            return null;
        }

        final AtomicBoolean canceled = new AtomicBoolean(false);
        WORKER.execute(() -> {
            if (canceled.get() || disposed) {
                return;
            }
            try {
                if ("listCalendars".equals(method)) {
                    ensurePermissions(true, false);
                    List<PlatformPayload> items = listCalendars();
                    if (!canceled.get()) result.complete(PlatformPayload.list(items));
                } else if ("queryEvents".equals(method)) {
                    ensurePermissions(true, false);
                    List<PlatformPayload> items = queryEvents(arguments.fields());
                    if (!canceled.get()) result.complete(PlatformPayload.list(items));
                } else if ("getEvent".equals(method)) {
                    ensurePermissions(true, false);
                    PlatformPayload event = getEvent(arguments.fields());
                    if (!canceled.get()) result.complete(event);
                } else if ("createEvent".equals(method)) {
                    ensurePermissions(true, true);
                    String id = createEvent(arguments.fields());
                    if (!canceled.get()) result.complete(PlatformPayload.string(id));
                } else if ("updateEvent".equals(method)) {
                    ensurePermissions(true, true);
                    updateEvent(arguments.fields());
                    if (!canceled.get()) result.complete(PlatformPayload.nullValue());
                } else if ("deleteEvent".equals(method)) {
                    ensurePermissions(true, true);
                    deleteEvent(arguments.fields());
                    if (!canceled.get()) result.complete(PlatformPayload.nullValue());
                } else {
                    if (!canceled.get()) {
                        result.fail("systemcalendar/unsupported", "Unknown method: " + method,
                                PlatformPayload.nullValue());
                    }
                }
            } catch (CalendarOpException ex) {
                if (!canceled.get()) {
                    result.fail(ex.code, ex.getMessage(), PlatformPayload.nullValue());
                }
            } catch (SecurityException ex) {
                if (!canceled.get()) {
                    result.fail("systemcalendar/permission-denied",
                            ex.getMessage() != null ? ex.getMessage() : "Calendar permission denied",
                            PlatformPayload.nullValue());
                }
            } catch (IllegalArgumentException ex) {
                if (!canceled.get()) {
                    result.fail("systemcalendar/invalid-argument",
                            ex.getMessage() != null ? ex.getMessage() : "Invalid argument",
                            PlatformPayload.nullValue());
                }
            } catch (RuntimeException ex) {
                if (!canceled.get()) {
                    result.fail("systemcalendar/platform-failure",
                            ex.getMessage() != null ? ex.getMessage() : ex.getClass().getSimpleName(),
                            PlatformPayload.nullValue());
                }
            }
        });
        return () -> canceled.set(true);
    }

    @Override
    public void dispose() {
        disposed = true;
        stopObserving();
    }

    private void startObserving(HuxerUIPlatformChannel.Result result) {
        try {
            ensurePermissions(true, false);
            synchronized (observerLock) {
                if (contentObserver == null && !disposed) {
                    contentObserver = new ContentObserver(MAIN) {
                        @Override
                        public void onChange(boolean selfChange) {
                            if (!disposed) {
                                events.emit("storeChanged", PlatformPayload.nullValue());
                            }
                        }

                        @Override
                        public void onChange(boolean selfChange, Uri uri) {
                            if (!disposed) {
                                events.emit("storeChanged", PlatformPayload.nullValue());
                            }
                        }
                    };
                    resolver.registerContentObserver(CalendarContract.CONTENT_URI, true, contentObserver);
                }
            }
            result.complete(PlatformPayload.nullValue());
        } catch (CalendarOpException ex) {
            result.fail(ex.code, ex.getMessage(), PlatformPayload.nullValue());
        } catch (SecurityException ex) {
            result.fail("systemcalendar/permission-denied",
                    ex.getMessage() != null ? ex.getMessage() : "Calendar permission denied",
                    PlatformPayload.nullValue());
        }
    }

    private void stopObserving() {
        synchronized (observerLock) {
            if (contentObserver != null) {
                try {
                    resolver.unregisterContentObserver(contentObserver);
                } catch (RuntimeException ignored) {
                }
                contentObserver = null;
            }
        }
    }

    private static final class CalendarOpException extends Exception {
        final String code;

        CalendarOpException(String code, String message) {
            super(message);
            this.code = code;
        }
    }

    private void ensurePermissions(boolean needRead, boolean needWrite) throws CalendarOpException {
        if (needRead) {
            checkSinglePermission(Manifest.permission.READ_CALENDAR);
        }
        if (needWrite) {
            checkSinglePermission(Manifest.permission.WRITE_CALENDAR);
        }
    }

    private void checkSinglePermission(String permission) throws CalendarOpException {
        if (context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED) {
            return;
        }
        if (!isPermissionDeclaredInManifest(permission)) {
            throw new CalendarOpException("systemcalendar/configuration-missing",
                    "Missing <uses-permission android:name=\"" + permission + "\"/> in AndroidManifest.xml");
        }
        throw new CalendarOpException("systemcalendar/permission-required",
                "Missing runtime permission " + permission + "; request Permission::CalendarReadWrite first");
    }

    private boolean isPermissionDeclaredInManifest(String permission) {
        try {
            PackageManager pm = context.getPackageManager();
            PackageInfo info = pm.getPackageInfo(context.getPackageName(), PackageManager.GET_PERMISSIONS);
            if (info == null || info.requestedPermissions == null) {
                return false;
            }
            for (String declared : info.requestedPermissions) {
                if (permission.equals(declared)) {
                    return true;
                }
            }
            return false;
        } catch (Exception ignored) {
            return true;
        }
    }

    private List<PlatformPayload> listCalendars() {
        String[] projection = new String[]{
                CalendarContract.Calendars._ID,
                CalendarContract.Calendars.CALENDAR_DISPLAY_NAME,
                CalendarContract.Calendars.ACCOUNT_NAME,
                CalendarContract.Calendars.ACCOUNT_TYPE,
                CalendarContract.Calendars.CALENDAR_COLOR,
                CalendarContract.Calendars.CALENDAR_ACCESS_LEVEL,
                CalendarContract.Calendars.IS_PRIMARY,
                CalendarContract.Calendars.VISIBLE,
        };
        List<PlatformPayload> out = new ArrayList<>();
        try (Cursor c = resolver.query(CalendarContract.Calendars.CONTENT_URI, projection, null, null, null)) {
            if (c == null) return out;
            while (c.moveToNext()) {
                long id = c.getLong(0);
                String title = nonNull(c.getString(1));
                String accountName = nonNull(c.getString(2));
                String accountTypeRaw = nonNull(c.getString(3));
                boolean hasColor = !c.isNull(4);
                int color = hasColor ? c.getInt(4) : 0;
                int access = c.getInt(5);
                boolean isPrimary = !c.isNull(6) && c.getInt(6) != 0;
                boolean isVisible = c.isNull(7) || c.getInt(7) != 0;
                boolean isWritable = access >= CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR;

                Map<String, PlatformPayload> obj = new HashMap<>();
                obj.put("id", PlatformPayload.string(String.valueOf(id)));
                obj.put("title", PlatformPayload.string(title));
                obj.put("accountName", PlatformPayload.string(accountName));
                obj.put("accountType", PlatformPayload.string(classifyAccountType(accountTypeRaw, title)));
                if (hasColor) {
                    obj.put("colorArgb", PlatformPayload.int64(Integer.toUnsignedLong(color | 0xFF000000)));
                } else {
                    obj.put("colorArgb", PlatformPayload.nullValue());
                }
                obj.put("isWritable", PlatformPayload.booleanValue(isWritable));
                obj.put("isPrimary", PlatformPayload.booleanValue(isPrimary));
                obj.put("isVisible", PlatformPayload.booleanValue(isVisible));
                out.add(PlatformPayload.object(obj));
            }
        }
        return out;
    }

    static String classifyAccountType(String accountType, String title) {
        String lower = accountType.toLowerCase(Locale.ROOT);
        if (CalendarContract.ACCOUNT_TYPE_LOCAL.equals(accountType) || lower.contains("local")) {
            return "local";
        }
        if (lower.contains("exchange") || lower.contains("eas") || lower.contains("office365")) {
            return "exchange";
        }
        if (lower.contains("caldav") || lower.contains("google") || lower.contains("dav")) {
            return "caldav";
        }
        if (lower.contains("birthday") || title.toLowerCase(Locale.ROOT).contains("birthday")) {
            return "birthday";
        }
        if (lower.contains("subscr") || lower.contains("holiday")) {
            return "subscription";
        }
        return "other";
    }

    private List<PlatformPayload> queryEvents(Map<String, PlatformPayload> args) {
        long queryStartMs = args.get("startMs").requireInt64();
        long queryEndMs = args.get("endMs").requireInt64();
        Set<Long> filterCalendarIds = new HashSet<>();
        PlatformPayload calIdsPayload = args.get("calendarIds");
        if (calIdsPayload != null && !calIdsPayload.isNull()) {
            for (PlatformPayload item : calIdsPayload.elements()) {
                try {
                    filterCalendarIds.add(Long.parseLong(item.requireString()));
                } catch (NumberFormatException ignored) {
                }
            }
            if (filterCalendarIds.isEmpty()) {
                return new ArrayList<>();
            }
        }

        // Pad by +/-24h so UTC-stored all-day events are never missed for non-UTC local time zones.
        long paddedStart = queryStartMs - ONE_DAY_MS;
        long paddedEnd = queryEndMs + ONE_DAY_MS;

        String localStartDate = formatDateInZone(queryStartMs, TimeZone.getDefault());
        String localEndDate = formatDateInZone(Math.max(queryStartMs, queryEndMs - 1), TimeZone.getDefault());

        String[] projection = new String[]{
                CalendarContract.Instances.EVENT_ID,
                CalendarContract.Instances.CALENDAR_ID,
                CalendarContract.Instances.BEGIN,
                CalendarContract.Instances.END,
                CalendarContract.Instances.TITLE,
                CalendarContract.Instances.DESCRIPTION,
                CalendarContract.Instances.EVENT_LOCATION,
                CalendarContract.Instances.ALL_DAY,
                CalendarContract.Instances.EVENT_TIMEZONE,
                CalendarContract.Instances.EVENT_END_TIMEZONE,
                CalendarContract.Instances.AVAILABILITY,
                CalendarContract.Instances.STATUS,
                CalendarContract.Instances.RRULE,
                CalendarContract.Instances.ORIGINAL_ID,
                CalendarContract.Instances.ORIGINAL_SYNC_ID,
                CalendarContract.Instances.CALENDAR_ACCESS_LEVEL,
                CalendarContract.Instances.VISIBLE,
        };

        List<PlatformPayload> results = new ArrayList<>();
        Map<Long, List<PlatformPayload>> alarmCache = new HashMap<>();

        try (Cursor c = CalendarContract.Instances.query(resolver, projection, paddedStart, paddedEnd)) {
            if (c == null) return results;
            while (c.moveToNext()) {
                long eventId = c.getLong(0);
                long calendarId = c.getLong(1);
                boolean visible = c.isNull(16) || c.getInt(16) != 0;
                if (!filterCalendarIds.isEmpty()) {
                    if (!filterCalendarIds.contains(calendarId)) continue;
                } else if (!visible) {
                    continue;
                }

                long beginMs = c.getLong(2);
                long endMs = c.getLong(3);
                boolean allDay = c.getInt(7) != 0;

                String startDate = null;
                String endDate = null;
                if (allDay) {
                    startDate = formatDateInZone(beginMs, TimeZone.getTimeZone("UTC"));
                    long inclusiveEndMs = (endMs > beginMs) ? (endMs - ONE_DAY_MS) : beginMs;
                    endDate = formatDateInZone(inclusiveEndMs, TimeZone.getTimeZone("UTC"));
                    if (endDate.compareTo(startDate) < 0) endDate = startDate;
                    if (endDate.compareTo(localStartDate) < 0 || startDate.compareTo(localEndDate) > 0) {
                        continue;
                    }
                } else {
                    boolean intersects = (endMs > beginMs)
                            ? (endMs > queryStartMs && beginMs < queryEndMs)
                            : (beginMs >= queryStartMs && beginMs < queryEndMs);
                    if (!intersects) continue;
                }

                String rrule = nonNull(c.getString(12));
                boolean isDetached = !c.isNull(13) || (c.getString(14) != null && !c.getString(14).isEmpty());
                boolean isRecurring = !rrule.isEmpty() || isDetached;
                int access = c.getInt(15);
                boolean isReadOnly = access < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR;

                List<PlatformPayload> alarms = alarmCache.get(eventId);
                if (alarms == null) {
                    alarms = loadAlarms(eventId);
                    alarmCache.put(eventId, alarms);
                }

                results.add(buildEventPayload(
                        eventId,
                        calendarId,
                        isRecurring ? beginMs : null,
                        nonNull(c.getString(4)),
                        nonNull(c.getString(5)),
                        nonNull(c.getString(6)),
                        allDay,
                        beginMs,
                        endMs,
                        startDate,
                        endDate,
                        nonNull(c.getString(8)),
                        nonNull(c.getString(9)),
                        c.getInt(10),
                        c.getInt(11),
                        rrule,
                        isRecurring,
                        isDetached,
                        isReadOnly,
                        alarms
                ));
            }
        }
        return results;
    }

    private PlatformPayload getEvent(Map<String, PlatformPayload> args) throws CalendarOpException {
        long eventId = parseId(args.get("eventId").requireString(), "eventId");
        PlatformPayload occPayload = args.get("occurrenceStartMs");
        Long occurrenceStartMs = (occPayload != null && !occPayload.isNull()) ? occPayload.requireInt64() : null;

        if (occurrenceStartMs != null) {
            long windowStart = occurrenceStartMs - ONE_DAY_MS;
            long windowEnd = occurrenceStartMs + ONE_DAY_MS;
            String[] instProj = new String[]{
                    CalendarContract.Instances.EVENT_ID,
                    CalendarContract.Instances.CALENDAR_ID,
                    CalendarContract.Instances.BEGIN,
                    CalendarContract.Instances.END,
                    CalendarContract.Instances.TITLE,
                    CalendarContract.Instances.DESCRIPTION,
                    CalendarContract.Instances.EVENT_LOCATION,
                    CalendarContract.Instances.ALL_DAY,
                    CalendarContract.Instances.EVENT_TIMEZONE,
                    CalendarContract.Instances.EVENT_END_TIMEZONE,
                    CalendarContract.Instances.AVAILABILITY,
                    CalendarContract.Instances.STATUS,
                    CalendarContract.Instances.RRULE,
                    CalendarContract.Instances.ORIGINAL_ID,
                    CalendarContract.Instances.ORIGINAL_SYNC_ID,
                    CalendarContract.Instances.CALENDAR_ACCESS_LEVEL,
            };
            try (Cursor c = CalendarContract.Instances.query(resolver, instProj, windowStart, windowEnd)) {
                if (c != null) {
                    while (c.moveToNext()) {
                        if (c.getLong(0) != eventId) continue;
                        long beginMs = c.getLong(2);
                        if (Math.abs(beginMs - occurrenceStartMs) <= 1500L) {
                            long endMs = c.getLong(3);
                            boolean allDay = c.getInt(7) != 0;
                            String startDate = null;
                            String endDate = null;
                            if (allDay) {
                                startDate = formatDateInZone(beginMs, TimeZone.getTimeZone("UTC"));
                                long inclusiveEndMs = (endMs > beginMs) ? (endMs - ONE_DAY_MS) : beginMs;
                                endDate = formatDateInZone(inclusiveEndMs, TimeZone.getTimeZone("UTC"));
                                if (endDate.compareTo(startDate) < 0) endDate = startDate;
                            }
                            String rrule = nonNull(c.getString(12));
                            boolean isDetached = !c.isNull(13) || (c.getString(14) != null && !c.getString(14).isEmpty());
                            boolean isRecurring = !rrule.isEmpty() || isDetached;
                            boolean isReadOnly = c.getInt(15) < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR;
                            return buildEventPayload(
                                    eventId, c.getLong(1), isRecurring ? beginMs : null,
                                    nonNull(c.getString(4)), nonNull(c.getString(5)), nonNull(c.getString(6)),
                                    allDay, beginMs, endMs, startDate, endDate,
                                    nonNull(c.getString(8)), nonNull(c.getString(9)),
                                    c.getInt(10), c.getInt(11), rrule, isRecurring, isDetached, isReadOnly,
                                    loadAlarms(eventId));
                        }
                    }
                }
            }
        }

        Uri uri = ContentUris.withAppendedId(CalendarContract.Events.CONTENT_URI, eventId);
        String[] proj = new String[]{
                CalendarContract.Events._ID,
                CalendarContract.Events.CALENDAR_ID,
                CalendarContract.Events.DTSTART,
                CalendarContract.Events.DTEND,
                CalendarContract.Events.DURATION,
                CalendarContract.Events.TITLE,
                CalendarContract.Events.DESCRIPTION,
                CalendarContract.Events.EVENT_LOCATION,
                CalendarContract.Events.ALL_DAY,
                CalendarContract.Events.EVENT_TIMEZONE,
                CalendarContract.Events.EVENT_END_TIMEZONE,
                CalendarContract.Events.AVAILABILITY,
                CalendarContract.Events.STATUS,
                CalendarContract.Events.RRULE,
                CalendarContract.Events.ORIGINAL_ID,
                CalendarContract.Events.ORIGINAL_SYNC_ID,
                CalendarContract.Events.CALENDAR_ACCESS_LEVEL,
                CalendarContract.Events.DELETED,
        };
        try (Cursor c = resolver.query(uri, proj, null, null, null)) {
            if (c == null || !c.moveToFirst()) {
                throw new CalendarOpException("systemcalendar/not-found", "Calendar event not found");
            }
            if (!c.isNull(17) && c.getInt(17) != 0) {
                throw new CalendarOpException("systemcalendar/not-found", "Calendar event was deleted");
            }
            long calendarId = c.getLong(1);
            long startMs = c.getLong(2);
            boolean allDay = c.getInt(8) != 0;
            long endMs = !c.isNull(3) ? c.getLong(3) : startMs + parseDurationMs(c.getString(4), allDay);
            String startDate = null;
            String endDate = null;
            if (allDay) {
                startDate = formatDateInZone(startMs, TimeZone.getTimeZone("UTC"));
                long inclusiveEndMs = (endMs > startMs) ? (endMs - ONE_DAY_MS) : startMs;
                endDate = formatDateInZone(inclusiveEndMs, TimeZone.getTimeZone("UTC"));
                if (endDate.compareTo(startDate) < 0) endDate = startDate;
            }
            String rrule = nonNull(c.getString(13));
            boolean isDetached = !c.isNull(14) || (c.getString(15) != null && !c.getString(15).isEmpty());
            boolean isRecurring = !rrule.isEmpty() || isDetached;
            boolean isReadOnly = c.getInt(16) < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR;
            return buildEventPayload(
                    eventId, calendarId, isRecurring ? startMs : null,
                    nonNull(c.getString(5)), nonNull(c.getString(6)), nonNull(c.getString(7)),
                    allDay, startMs, endMs, startDate, endDate,
                    nonNull(c.getString(9)), nonNull(c.getString(10)),
                    c.getInt(11), c.getInt(12), rrule, isRecurring, isDetached, isReadOnly,
                    loadAlarms(eventId));
        }
    }

    private String createEvent(Map<String, PlatformPayload> args) throws CalendarOpException {
        long calendarId;
        PlatformPayload calPayload = args.get("calendarId");
        if (calPayload != null && !calPayload.isNull()) {
            calendarId = parseId(calPayload.requireString(), "calendarId");
            ensureCalendarWritable(calendarId);
        } else {
            calendarId = findDefaultWritableCalendarId();
        }

        ContentValues values = new ContentValues();
        values.put(CalendarContract.Events.CALENDAR_ID, calendarId);
        values.put(CalendarContract.Events.TITLE, args.get("title").requireString());
        values.put(CalendarContract.Events.DESCRIPTION, args.get("notes").requireString());
        values.put(CalendarContract.Events.EVENT_LOCATION, args.get("location").requireString());
        values.put(CalendarContract.Events.AVAILABILITY, parseAvailability(args.get("availability").requireString()));

        PlatformPayload rrulePayload = args.get("rrule");
        String rrule = (rrulePayload != null && !rrulePayload.isNull()) ? rrulePayload.requireString() : null;
        applyScheduleValues(values, args, rrule != null && !rrule.isEmpty());
        if (rrule != null && !rrule.isEmpty()) {
            values.put(CalendarContract.Events.RRULE, rrule);
        }

        Uri inserted = resolver.insert(CalendarContract.Events.CONTENT_URI, values);
        if (inserted == null) {
            throw new CalendarOpException("systemcalendar/platform-failure", "Failed to insert Android calendar event");
        }
        long eventId = ContentUris.parseId(inserted);
        PlatformPayload alarmsPayload = args.get("alarms");
        if (alarmsPayload != null && !alarmsPayload.isNull()) {
            replaceAlarms(eventId, alarmsPayload.elements());
        }
        return String.valueOf(eventId);
    }

    private void updateEvent(Map<String, PlatformPayload> args) throws CalendarOpException {
        long eventId = parseId(args.get("eventId").requireString(), "eventId");
        String span = args.get("span").requireString();
        if ("future".equals(span)) {
            throw new CalendarOpException("systemcalendar/unsupported",
                    "ThisAndFutureEvents is unsupported on Android CalendarContract");
        }
        EventMeta meta = loadEventMeta(eventId);
        if (meta.isReadOnly) {
            throw new CalendarOpException("systemcalendar/read-only", "Target calendar is read-only");
        }

        PlatformPayload occPayload = args.get("occurrenceStartMs");
        Long occurrenceStartMs = (occPayload != null && !occPayload.isNull()) ? occPayload.requireInt64() : null;

        if (meta.isRecurring && "this".equals(span)) {
            if (occurrenceStartMs == null) {
                throw new CalendarOpException("systemcalendar/invalid-argument",
                        "occurrence_start is required when updating a single recurring instance");
            }
            ContentValues exValues = new ContentValues();
            exValues.put(CalendarContract.Events.ORIGINAL_INSTANCE_TIME, occurrenceStartMs);
            exValues.put(CalendarContract.Events.ORIGINAL_ALL_DAY, meta.allDay ? 1 : 0);
            exValues.put(CalendarContract.Events.TITLE,
                    args.containsKey("title") ? args.get("title").requireString() : meta.title);
            exValues.put(CalendarContract.Events.DESCRIPTION,
                    args.containsKey("notes") ? args.get("notes").requireString() : meta.notes);
            exValues.put(CalendarContract.Events.EVENT_LOCATION,
                    args.containsKey("location") ? args.get("location").requireString() : meta.location);
            if (args.containsKey("availability")) {
                exValues.put(CalendarContract.Events.AVAILABILITY,
                        parseAvailability(args.get("availability").requireString()));
            }
            if (args.get("hasSchedule").requireBoolean()) {
                applyScheduleValues(exValues, args, false);
            } else {
                exValues.put(CalendarContract.Events.DTSTART, occurrenceStartMs);
                exValues.put(CalendarContract.Events.DTEND, occurrenceStartMs + meta.durationMs);
                exValues.put(CalendarContract.Events.ALL_DAY, meta.allDay ? 1 : 0);
                exValues.put(CalendarContract.Events.EVENT_TIMEZONE, meta.timeZone);
            }

            Uri exUri = Uri.withAppendedPath(CalendarContract.Events.CONTENT_EXCEPTION_URI, String.valueOf(eventId));
            Uri createdEx = resolver.insert(exUri, exValues);
            if (createdEx == null) {
                throw new CalendarOpException("systemcalendar/platform-failure",
                        "Failed to create recurring event exception on Android");
            }
            if (args.containsKey("alarms")) {
                long exId = ContentUris.parseId(createdEx);
                if (exId > 0) {
                    replaceAlarms(exId, args.get("alarms").elements());
                }
            }
            return;
        }

        ContentValues values = new ContentValues();
        if (args.containsKey("title")) values.put(CalendarContract.Events.TITLE, args.get("title").requireString());
        if (args.containsKey("notes")) values.put(CalendarContract.Events.DESCRIPTION, args.get("notes").requireString());
        if (args.containsKey("location")) values.put(CalendarContract.Events.EVENT_LOCATION, args.get("location").requireString());
        if (args.containsKey("availability")) {
            values.put(CalendarContract.Events.AVAILABILITY,
                    parseAvailability(args.get("availability").requireString()));
        }

        String recMode = args.get("recurrenceMode").requireString();
        boolean willBeRecurring = meta.isRecurring;
        if ("clear".equals(recMode)) {
            values.putNull(CalendarContract.Events.RRULE);
            willBeRecurring = false;
        } else if ("replace".equals(recMode)) {
            values.put(CalendarContract.Events.RRULE, args.get("rrule").requireString());
            willBeRecurring = true;
        }

        if (args.get("hasSchedule").requireBoolean()) {
            applyScheduleValues(values, args, willBeRecurring);
        } else if ("clear".equals(recMode) && meta.isRecurring) {
            values.putNull(CalendarContract.Events.DURATION);
            values.put(CalendarContract.Events.DTEND, meta.startMs + meta.durationMs);
        } else if ("replace".equals(recMode) && !meta.isRecurring) {
            values.putNull(CalendarContract.Events.DTEND);
            values.put(CalendarContract.Events.DURATION, formatDuration(meta.durationMs, meta.allDay));
        }

        if (values.size() > 0) {
            Uri uri = ContentUris.withAppendedId(CalendarContract.Events.CONTENT_URI, eventId);
            int updated = resolver.update(uri, values, null, null);
            if (updated <= 0) {
                throw new CalendarOpException("systemcalendar/not-found", "Calendar event could not be updated");
            }
        }
        if (args.containsKey("alarms")) {
            replaceAlarms(eventId, args.get("alarms").elements());
        }
    }

    private void deleteEvent(Map<String, PlatformPayload> args) throws CalendarOpException {
        long eventId = parseId(args.get("eventId").requireString(), "eventId");
        String span = args.get("span").requireString();
        if ("future".equals(span)) {
            throw new CalendarOpException("systemcalendar/unsupported",
                    "ThisAndFutureEvents is unsupported on Android CalendarContract");
        }
        EventMeta meta = loadEventMeta(eventId);
        if (meta.isReadOnly) {
            throw new CalendarOpException("systemcalendar/read-only", "Target calendar is read-only");
        }

        PlatformPayload occPayload = args.get("occurrenceStartMs");
        Long occurrenceStartMs = (occPayload != null && !occPayload.isNull()) ? occPayload.requireInt64() : null;

        if (meta.isRecurring && "this".equals(span)) {
            if (occurrenceStartMs == null) {
                throw new CalendarOpException("systemcalendar/invalid-argument",
                        "occurrence_start is required when deleting a single recurring instance");
            }
            ContentValues exValues = new ContentValues();
            exValues.put(CalendarContract.Events.ORIGINAL_INSTANCE_TIME, occurrenceStartMs);
            exValues.put(CalendarContract.Events.ORIGINAL_ALL_DAY, meta.allDay ? 1 : 0);
            exValues.put(CalendarContract.Events.STATUS, CalendarContract.Events.STATUS_CANCELED);
            Uri exUri = Uri.withAppendedPath(CalendarContract.Events.CONTENT_EXCEPTION_URI, String.valueOf(eventId));
            Uri inserted = resolver.insert(exUri, exValues);
            if (inserted == null) {
                throw new CalendarOpException("systemcalendar/platform-failure",
                        "Failed to cancel recurring event instance on Android");
            }
            return;
        }

        Uri uri = ContentUris.withAppendedId(CalendarContract.Events.CONTENT_URI, eventId);
        int deleted = resolver.delete(uri, null, null);
        if (deleted <= 0) {
            throw new CalendarOpException("systemcalendar/not-found", "Calendar event not found");
        }
    }

    private static final class EventMeta {
        boolean isRecurring;
        boolean isReadOnly;
        boolean allDay;
        long startMs;
        long durationMs;
        String title;
        String notes;
        String location;
        String timeZone;
    }

    private EventMeta loadEventMeta(long eventId) throws CalendarOpException {
        Uri uri = ContentUris.withAppendedId(CalendarContract.Events.CONTENT_URI, eventId);
        String[] proj = new String[]{
                CalendarContract.Events.RRULE,
                CalendarContract.Events.CALENDAR_ACCESS_LEVEL,
                CalendarContract.Events.ALL_DAY,
                CalendarContract.Events.DTSTART,
                CalendarContract.Events.DTEND,
                CalendarContract.Events.DURATION,
                CalendarContract.Events.TITLE,
                CalendarContract.Events.DESCRIPTION,
                CalendarContract.Events.EVENT_LOCATION,
                CalendarContract.Events.EVENT_TIMEZONE,
                CalendarContract.Events.DELETED,
        };
        try (Cursor c = resolver.query(uri, proj, null, null, null)) {
            if (c == null || !c.moveToFirst()) {
                throw new CalendarOpException("systemcalendar/not-found", "Calendar event not found");
            }
            if (!c.isNull(10) && c.getInt(10) != 0) {
                throw new CalendarOpException("systemcalendar/not-found", "Calendar event was deleted");
            }
            EventMeta meta = new EventMeta();
            String rrule = nonNull(c.getString(0));
            meta.isRecurring = !rrule.isEmpty();
            meta.isReadOnly = c.getInt(1) < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR;
            meta.allDay = c.getInt(2) != 0;
            meta.startMs = c.getLong(3);
            if (!c.isNull(4)) {
                meta.durationMs = Math.max(0L, c.getLong(4) - meta.startMs);
            } else {
                meta.durationMs = parseDurationMs(c.getString(5), meta.allDay);
            }
            meta.title = nonNull(c.getString(6));
            meta.notes = nonNull(c.getString(7));
            meta.location = nonNull(c.getString(8));
            String tz = c.getString(9);
            meta.timeZone = (tz != null && !tz.isEmpty()) ? tz : TimeZone.getDefault().getID();
            return meta;
        }
    }

    private void ensureCalendarWritable(long calendarId) throws CalendarOpException {
        Uri uri = ContentUris.withAppendedId(CalendarContract.Calendars.CONTENT_URI, calendarId);
        String[] proj = new String[]{CalendarContract.Calendars.CALENDAR_ACCESS_LEVEL};
        try (Cursor c = resolver.query(uri, proj, null, null, null)) {
            if (c == null || !c.moveToFirst()) {
                throw new CalendarOpException("systemcalendar/not-found", "Target calendar not found");
            }
            if (c.getInt(0) < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR) {
                throw new CalendarOpException("systemcalendar/read-only", "Target calendar is read-only");
            }
        }
    }

    private long findDefaultWritableCalendarId() throws CalendarOpException {
        String[] proj = new String[]{
                CalendarContract.Calendars._ID,
                CalendarContract.Calendars.CALENDAR_ACCESS_LEVEL,
                CalendarContract.Calendars.IS_PRIMARY,
                CalendarContract.Calendars.VISIBLE,
        };
        long fallbackWritable = -1;
        long visibleWritable = -1;
        try (Cursor c = resolver.query(CalendarContract.Calendars.CONTENT_URI, proj, null, null, null)) {
            if (c != null) {
                while (c.moveToNext()) {
                    long id = c.getLong(0);
                    int access = c.getInt(1);
                    if (access < CalendarContract.Calendars.CAL_ACCESS_CONTRIBUTOR) continue;
                    boolean primary = !c.isNull(2) && c.getInt(2) != 0;
                    boolean visible = c.isNull(3) || c.getInt(3) != 0;
                    if (primary && visible) return id;
                    if (visible && visibleWritable < 0) visibleWritable = id;
                    if (fallbackWritable < 0) fallbackWritable = id;
                }
            }
        }
        if (visibleWritable >= 0) return visibleWritable;
        if (fallbackWritable >= 0) return fallbackWritable;
        throw new CalendarOpException("systemcalendar/no-default-calendar",
                "No writable calendar is configured on this Android device");
    }

    private void applyScheduleValues(ContentValues values, Map<String, PlatformPayload> args, boolean isRecurring)
            throws CalendarOpException {
        boolean allDay = args.get("allDay").requireBoolean();
        if (allDay) {
            long startUtcMs = parseCompactDateUtcMidnight(args.get("startDate").requireString());
            long endInclusiveUtcMs = parseCompactDateUtcMidnight(args.get("endDate").requireString());
            long dayCount = Math.max(1L, ((endInclusiveUtcMs - startUtcMs) / ONE_DAY_MS) + 1L);
            values.put(CalendarContract.Events.ALL_DAY, 1);
            values.put(CalendarContract.Events.EVENT_TIMEZONE, "UTC");
            values.putNull(CalendarContract.Events.EVENT_END_TIMEZONE);
            values.put(CalendarContract.Events.DTSTART, startUtcMs);
            if (isRecurring) {
                values.putNull(CalendarContract.Events.DTEND);
                values.put(CalendarContract.Events.DURATION, "P" + dayCount + "D");
            } else {
                values.putNull(CalendarContract.Events.DURATION);
                values.put(CalendarContract.Events.DTEND, startUtcMs + dayCount * ONE_DAY_MS);
            }
        } else {
            long startMs = args.get("startMs").requireInt64();
            long endMs = args.get("endMs").requireInt64();
            String tz = args.get("timeZone").requireString();
            String endTz = args.containsKey("endTimeZone") && !args.get("endTimeZone").isNull()
                    ? args.get("endTimeZone").requireString() : "";
            String resolvedTz = tz.isEmpty() ? TimeZone.getDefault().getID() : tz;
            if (!tz.isEmpty() && !isValidTimeZoneId(tz)) {
                throw new CalendarOpException("systemcalendar/invalid-argument", "Unknown IANA time_zone: " + tz);
            }
            if (!endTz.isEmpty() && !isValidTimeZoneId(endTz)) {
                throw new CalendarOpException("systemcalendar/invalid-argument", "Unknown IANA end_time_zone: " + endTz);
            }
            values.put(CalendarContract.Events.ALL_DAY, 0);
            values.put(CalendarContract.Events.EVENT_TIMEZONE, resolvedTz);
            if (!endTz.isEmpty()) {
                values.put(CalendarContract.Events.EVENT_END_TIMEZONE, endTz);
            } else {
                values.putNull(CalendarContract.Events.EVENT_END_TIMEZONE);
            }
            values.put(CalendarContract.Events.DTSTART, startMs);
            if (isRecurring) {
                values.putNull(CalendarContract.Events.DTEND);
                long seconds = Math.max(0L, (endMs - startMs) / 1000L);
                values.put(CalendarContract.Events.DURATION, "PT" + seconds + "S");
            } else {
                values.putNull(CalendarContract.Events.DURATION);
                values.put(CalendarContract.Events.DTEND, endMs);
            }
        }
    }

    private List<PlatformPayload> loadAlarms(long eventId) {
        List<PlatformPayload> out = new ArrayList<>();
        String[] proj = new String[]{CalendarContract.Reminders.MINUTES};
        try (Cursor c = resolver.query(
                CalendarContract.Reminders.CONTENT_URI,
                proj,
                CalendarContract.Reminders.EVENT_ID + "=?",
                new String[]{String.valueOf(eventId)},
                null)) {
            if (c == null) return out;
            while (c.moveToNext()) {
                int mins = c.getInt(0);
                if (mins >= 0) {
                    out.add(PlatformPayload.int64(mins));
                }
            }
        }
        return out;
    }

    private void replaceAlarms(long eventId, List<PlatformPayload> alarms) {
        resolver.delete(
                CalendarContract.Reminders.CONTENT_URI,
                CalendarContract.Reminders.EVENT_ID + "=?",
                new String[]{String.valueOf(eventId)});
        for (PlatformPayload item : alarms) {
            long mins = item.requireInt64();
            ContentValues cv = new ContentValues();
            cv.put(CalendarContract.Reminders.EVENT_ID, eventId);
            cv.put(CalendarContract.Reminders.MINUTES, (int) Math.max(0L, mins));
            cv.put(CalendarContract.Reminders.METHOD, CalendarContract.Reminders.METHOD_ALERT);
            resolver.insert(CalendarContract.Reminders.CONTENT_URI, cv);
        }
    }

    private static PlatformPayload buildEventPayload(
            long eventId, long calendarId, Long occurrenceStartMs,
            String title, String notes, String location,
            boolean allDay, long startMs, long endMs, String startDate, String endDate,
            String timeZone, String endTimeZone, int availability, int status,
            String rrule, boolean isRecurring, boolean isDetached, boolean isReadOnly,
            List<PlatformPayload> alarms) {
        Map<String, PlatformPayload> obj = new HashMap<>();
        obj.put("id", PlatformPayload.string(String.valueOf(eventId)));
        obj.put("calendarId", PlatformPayload.string(String.valueOf(calendarId)));
        obj.put("occurrenceStartMs", occurrenceStartMs != null
                ? PlatformPayload.int64(occurrenceStartMs) : PlatformPayload.nullValue());
        obj.put("title", PlatformPayload.string(title));
        obj.put("notes", PlatformPayload.string(notes));
        obj.put("location", PlatformPayload.string(location));
        obj.put("allDay", PlatformPayload.booleanValue(allDay));
        obj.put("startMs", PlatformPayload.int64(startMs));
        obj.put("endMs", PlatformPayload.int64(endMs));
        obj.put("startDate", startDate != null ? PlatformPayload.string(startDate) : PlatformPayload.nullValue());
        obj.put("endDate", endDate != null ? PlatformPayload.string(endDate) : PlatformPayload.nullValue());
        obj.put("timeZone", PlatformPayload.string(timeZone));
        obj.put("endTimeZone", PlatformPayload.string(endTimeZone));
        obj.put("availability", PlatformPayload.string(formatAvailability(availability)));
        obj.put("status", PlatformPayload.string(formatStatus(status)));
        obj.put("rrule", PlatformPayload.string(rrule));
        obj.put("isRecurring", PlatformPayload.booleanValue(isRecurring));
        obj.put("isDetached", PlatformPayload.booleanValue(isDetached));
        obj.put("isReadOnly", PlatformPayload.booleanValue(isReadOnly));
        obj.put("alarms", PlatformPayload.list(alarms));
        return PlatformPayload.object(obj);
    }

    static int parseAvailability(String availability) {
        if ("free".equals(availability)) return CalendarContract.Events.AVAILABILITY_FREE;
        if ("tentative".equals(availability)) return CalendarContract.Events.AVAILABILITY_TENTATIVE;
        return CalendarContract.Events.AVAILABILITY_BUSY;
    }

    static String formatAvailability(int availability) {
        if (availability == CalendarContract.Events.AVAILABILITY_FREE) return "free";
        if (availability == CalendarContract.Events.AVAILABILITY_TENTATIVE) return "tentative";
        return "busy";
    }

    static String formatStatus(int status) {
        if (status == CalendarContract.Events.STATUS_CONFIRMED) return "confirmed";
        if (status == CalendarContract.Events.STATUS_TENTATIVE) return "tentative";
        if (status == CalendarContract.Events.STATUS_CANCELED) return "canceled";
        return "none";
    }

    private static long parseId(String raw, String field) throws CalendarOpException {
        try {
            return Long.parseLong(raw);
        } catch (NumberFormatException ex) {
            throw new CalendarOpException("systemcalendar/invalid-argument", "Invalid Android " + field + ": " + raw);
        }
    }

    static boolean isValidTimeZoneId(String tzId) {
        if ("UTC".equals(tzId) || "GMT".equals(tzId)) return true;
        for (String known : TimeZone.getAvailableIDs()) {
            if (known.equals(tzId)) return true;
        }
        return false;
    }

    static String formatDateInZone(long epochMs, TimeZone tz) {
        Calendar cal = Calendar.getInstance(tz);
        cal.setTimeInMillis(epochMs);
        return String.format(Locale.ROOT, "%04d%02d%02d",
                cal.get(Calendar.YEAR),
                cal.get(Calendar.MONTH) + 1,
                cal.get(Calendar.DAY_OF_MONTH));
    }

    static long parseCompactDateUtcMidnight(String yyyymmdd) throws CalendarOpException {
        if (yyyymmdd == null || yyyymmdd.length() != 8) {
            throw new CalendarOpException("systemcalendar/invalid-argument", "Invalid date format: " + yyyymmdd);
        }
        try {
            int year = Integer.parseInt(yyyymmdd.substring(0, 4));
            int month = Integer.parseInt(yyyymmdd.substring(4, 6));
            int day = Integer.parseInt(yyyymmdd.substring(6, 8));
            Calendar cal = Calendar.getInstance(TimeZone.getTimeZone("UTC"));
            cal.clear();
            cal.set(year, month - 1, day, 0, 0, 0);
            return cal.getTimeInMillis();
        } catch (NumberFormatException ex) {
            throw new CalendarOpException("systemcalendar/invalid-argument", "Invalid date value: " + yyyymmdd);
        }
    }

    static long parseDurationMs(String duration, boolean allDay) {
        if (duration == null || duration.isEmpty()) {
            return allDay ? ONE_DAY_MS : 0L;
        }
        long totalMs = 0L;
        long number = 0L;
        boolean inTime = false;
        for (int i = 0; i < duration.length(); ++i) {
            char ch = duration.charAt(i);
            if (ch == 'P' || ch == '+') continue;
            if (ch == 'T') {
                inTime = true;
            } else if (ch >= '0' && ch <= '9') {
                number = number * 10L + (ch - '0');
            } else {
                if (ch == 'W') totalMs += number * 7L * ONE_DAY_MS;
                else if (ch == 'D') totalMs += number * ONE_DAY_MS;
                else if (ch == 'H' && inTime) totalMs += number * 3_600_000L;
                else if (ch == 'M' && inTime) totalMs += number * 60_000L;
                else if (ch == 'S' && inTime) totalMs += number * 1_000L;
                number = 0L;
            }
        }
        return totalMs > 0L ? totalMs : (allDay ? ONE_DAY_MS : 0L);
    }

    static String formatDuration(long durationMs, boolean allDay) {
        if (allDay) {
            long days = Math.max(1L, Math.round((double) durationMs / ONE_DAY_MS));
            return "P" + days + "D";
        }
        long seconds = Math.max(0L, durationMs / 1000L);
        return "PT" + seconds + "S";
    }

    private static String nonNull(String value) {
        return value != null ? value : "";
    }
}
