package org.huxerui.lib.systemcalendar;

import android.provider.CalendarContract;

import org.junit.Test;

import java.util.TimeZone;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public final class SystemCalendarModuleTest {

    @Test
    public void classifiesCalendarAccountTypes() {
        assertEquals("local", SystemCalendarModule.classifyAccountType(CalendarContract.ACCOUNT_TYPE_LOCAL, "Local"));
        assertEquals("caldav", SystemCalendarModule.classifyAccountType("com.google", "Personal"));
        assertEquals("exchange", SystemCalendarModule.classifyAccountType("com.microsoft.exchange", "Work"));
        assertEquals("birthday", SystemCalendarModule.classifyAccountType("com.example.contacts", "Birthdays"));
        assertEquals("subscription", SystemCalendarModule.classifyAccountType("com.example.holiday", "Holidays"));
        assertEquals("other", SystemCalendarModule.classifyAccountType("com.vendor.custom", "Misc"));
    }

    @Test
    public void parsesAndFormatsDurationsForAllDayAndTimedEvents() {
        assertEquals(86_400_000L, SystemCalendarModule.parseDurationMs("P1D", true));
        assertEquals(3L * 86_400_000L, SystemCalendarModule.parseDurationMs("P3D", true));
        assertEquals(3_600_000L, SystemCalendarModule.parseDurationMs("PT3600S", false));
        assertEquals(5_400_000L, SystemCalendarModule.parseDurationMs("PT1H30M", false));
        assertEquals(7L * 86_400_000L, SystemCalendarModule.parseDurationMs("P1W", true));

        assertEquals("P1D", SystemCalendarModule.formatDuration(86_400_000L, true));
        assertEquals("P3D", SystemCalendarModule.formatDuration(3L * 86_400_000L, true));
        assertEquals("PT3600S", SystemCalendarModule.formatDuration(3_600_000L, false));
    }

    @Test
    public void convertsAllDayDatesToUtcMidnightAndBack() throws Exception {
        long dec25 = SystemCalendarModule.parseCompactDateUtcMidnight("20261225");
        long dec26 = SystemCalendarModule.parseCompactDateUtcMidnight("20261226");
        assertEquals(86_400_000L, dec26 - dec25);
        assertEquals("20261225", SystemCalendarModule.formatDateInZone(dec25, TimeZone.getTimeZone("UTC")));
        assertEquals("20261226", SystemCalendarModule.formatDateInZone(dec26, TimeZone.getTimeZone("UTC")));
    }

    @Test
    public void validatesTimeZoneIdentifiers() {
        assertTrue(SystemCalendarModule.isValidTimeZoneId("UTC"));
        assertTrue(SystemCalendarModule.isValidTimeZoneId("Asia/Shanghai"));
        assertTrue(SystemCalendarModule.isValidTimeZoneId("America/New_York"));
        assertFalse(SystemCalendarModule.isValidTimeZoneId("Mars/Olympus_Mons"));
    }

    @Test
    public void mapsAvailabilityAndStatusConstants() {
        assertEquals(CalendarContract.Events.AVAILABILITY_FREE, SystemCalendarModule.parseAvailability("free"));
        assertEquals(CalendarContract.Events.AVAILABILITY_TENTATIVE, SystemCalendarModule.parseAvailability("tentative"));
        assertEquals(CalendarContract.Events.AVAILABILITY_BUSY, SystemCalendarModule.parseAvailability("busy"));

        assertEquals("free", SystemCalendarModule.formatAvailability(CalendarContract.Events.AVAILABILITY_FREE));
        assertEquals("tentative", SystemCalendarModule.formatAvailability(CalendarContract.Events.AVAILABILITY_TENTATIVE));
        assertEquals("busy", SystemCalendarModule.formatAvailability(CalendarContract.Events.AVAILABILITY_BUSY));

        assertEquals("confirmed", SystemCalendarModule.formatStatus(CalendarContract.Events.STATUS_CONFIRMED));
        assertEquals("tentative", SystemCalendarModule.formatStatus(CalendarContract.Events.STATUS_TENTATIVE));
        assertEquals("canceled", SystemCalendarModule.formatStatus(CalendarContract.Events.STATUS_CANCELED));
    }
}
