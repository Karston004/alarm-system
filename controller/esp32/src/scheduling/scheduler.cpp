#include "scheduling/Scheduler.h"

#include <algorithm>
#include <utility>

// TODO: Deal with non-recurring alarms

namespace
{
    void printTime(const char* label, time_t timestamp)
    {
        tm date;
        char buffer[32];

        if (timestamp == -1 ||
            localtime_r(&timestamp, &date) == nullptr)
        {
            Serial.printf("[Scheduler] %s: INVALID\n", label);
            return;
        }

        strftime(
            buffer,
            sizeof(buffer),
            "%d/%m/%Y %H:%M:%S",
            &date);

        Serial.printf("[Scheduler] %s: %s\n", label, buffer);
    }
}

// ======================================================
// Configuration
// ======================================================

void Scheduler::setTriggerCallback(TriggerCallback callback)
{
    this->callback = std::move(callback);

    Serial.println("[Scheduler] Trigger callback registered");
}

void Scheduler::setAlarmManger(AlarmManager& manager)
{
    alarmManager = &manager;

    Serial.println("[Scheduler] AlarmManager registered");
}

// ======================================================
// Event management
// ======================================================

void Scheduler::setEvents(
    const std::vector<alarm_system_v1_Alarm>& alarms)
{
    Serial.printf(
        "[Scheduler] Received %u alarms\n",
        static_cast<unsigned>(alarms.size()));

    events = unpackAlarms(alarms);

    Serial.printf(
        "[Scheduler] Unpacked %u events\n",
        static_cast<unsigned>(events.size()));

    time_t now = time(nullptr);

    refreshEvents(now);

    wake();
}

std::vector<Scheduler::ScheduledEvent> Scheduler::unpackAlarms(
    const std::vector<alarm_system_v1_Alarm>& alarms)
{
    std::vector<ScheduledEvent> unpacked;

    for (const auto& alarm : alarms)
    {
        Serial.printf(
            "[Scheduler] Alarm: enabled=%s, phases=%u, days=%u\n",
            alarm.is_enabled ? "true" : "false",
            static_cast<unsigned>(alarm.alarm_phases_count),
            static_cast<unsigned>(alarm.days_count));

        if (alarm.is_enabled)
        {
            for (pb_size_t i = 0;
                i < alarm.alarm_phases_count;
                i++)
            {
                unpacked.push_back({
                    &alarm,
                    &alarm.alarm_phases[i],
                    -1
                    });
            }
        }
    }

    return unpacked;
}

void Scheduler::refreshEvents(time_t referenceTime)
{
    calculateNextTriggers(referenceTime);

    sortEvents(events);
}

// ======================================================
// Trigger calculation
// ======================================================

void Scheduler::calculateNextTriggers(time_t referenceTime)
{
    printTime("Reference time", referenceTime);

    for (auto& event : events)
    {
        Serial.printf(
            "[Scheduler] Calculating trigger for %02u:%02u\n",
            event.phase->trigger_time.hour,
            event.phase->trigger_time.min);

        event.nextTrigger = calculateNextTrigger(
            referenceTime,
            event.alarm->days,
            event.alarm->days_count,
            event.phase);

        printTime("Next trigger", event.nextTrigger);
    }
}

time_t Scheduler::calculateNextTrigger(
    time_t now,
    const alarm_system_v1_DayOfWeek* days,
    pb_size_t dayCount,
    const alarm_system_v1_AlarmPhase* phase)
{
    if (dayCount == 0 || days == nullptr || phase == nullptr)
    {
        Serial.println("[Scheduler] Invalid event data");

        return -1;
    }

    // Get current local date and weekday
    tm currentDate;

    if (localtime_r(&now, &currentDate) == nullptr)
    {
        Serial.println("[Scheduler] Failed to obtain local date");

        return -1;
    }

    int currentDay = currentDate.tm_wday;

    // Construct today's trigger time
    tm todayTriggerDate = currentDate;

    todayTriggerDate.tm_hour = phase->trigger_time.hour;
    todayTriggerDate.tm_min = phase->trigger_time.min;
    todayTriggerDate.tm_sec = 0;
    todayTriggerDate.tm_isdst = -1;

    time_t todayTrigger = mktime(&todayTriggerDate);

    // Find closest valid day
    int closestOffset = 8;

    for (pb_size_t i = 0; i < dayCount; i++)
    {
        if (days[i] == alarm_system_v1_DayOfWeek_DAY_UNSPECIFIED)
            continue;

        int dayOffset = (days[i] - currentDay + 7) % 7;

        // If today's trigger has passed, use next week
        if (dayOffset == 0 && todayTrigger <= now)
            dayOffset += 7;

        if (dayOffset < closestOffset)
            closestOffset = dayOffset;
    }

    // No valid days
    if (closestOffset == 8)
    {
        Serial.println("[Scheduler] No valid trigger days");

        return -1;
    }

    Serial.printf(
        "[Scheduler] Closest trigger day offset: %d\n",
        closestOffset);

    // Construct final trigger date
    tm nextDate = currentDate;

    nextDate.tm_mday += closestOffset;
    nextDate.tm_hour = phase->trigger_time.hour;
    nextDate.tm_min = phase->trigger_time.min;
    nextDate.tm_sec = 0;
    nextDate.tm_isdst = -1;

    return mktime(&nextDate);
}

void Scheduler::sortEvents(std::vector<ScheduledEvent>& events)
{
    std::sort(
        events.begin(),
        events.end(),
        [](const ScheduledEvent& a, const ScheduledEvent& b)
        {
            return a.nextTrigger < b.nextTrigger;
        });
}

// ======================================================
// Task management
// ======================================================

void Scheduler::start()
{
    if (schedulerTaskHandle != nullptr)
    {
        Serial.println("[Scheduler] Task already started");
        return;
    }

    if (alarmManager == nullptr)
    {
        Serial.println("[Scheduler] Cannot start: AlarmManager not registered");
        return;
    }

    if (!callback)
    {
        Serial.println("[Scheduler] Cannot start: No trigger callback");
        return;
    }

    Serial.println("[Scheduler] Starting task");

    BaseType_t result = xTaskCreate(
        taskEntry,
        "Scheduler",
        4096,
        this,
        1,
        &schedulerTaskHandle);

    if (result == pdPASS)
    {
        Serial.println("[Scheduler] Task created successfully");
    } else
    {
        Serial.println("[Scheduler] Failed to create task");
    }
}

void Scheduler::taskEntry(void* parameter)
{
    Scheduler* scheduler = static_cast<Scheduler*>(parameter);

    scheduler->run();
}

void Scheduler::wake()
{
    if (schedulerTaskHandle != nullptr)
    {
        Serial.println("[Scheduler] Sending wake notification");

        xTaskNotifyGive(schedulerTaskHandle);
    }
}

// ======================================================
// Main scheduler loop
// ======================================================

void Scheduler::run()
{
    Serial.println("[Scheduler] Run loop started");

    while (true)
    {
        TickType_t waitTicks = portMAX_DELAY;

        // Read lock
        alarmManager->withAlarms(
            [&](const auto& alarms)
            {
                time_t now = time(nullptr);

                printTime("Current time", now);

                Serial.printf(
                    "[Scheduler] Processing %u events\n",
                    static_cast<unsigned>(events.size()));

                size_t stepper = 0;

                while (stepper < events.size() &&
                    events.at(stepper).nextTrigger <= now)
                {
                    const auto& event = events.at(stepper);

                    time_t overdue = now - event.nextTrigger;

                    if (overdue <= MISSED_ALARM_CUTOFF_SECONDS)
                    {
                        Serial.printf(
                            "[Scheduler] Triggering phase (%lld seconds overdue)\n",
                            static_cast<long long>(overdue));

                        callback(*event.phase);
                    } else
                    {
                        Serial.printf(
                            "[Scheduler] Skipping overdue phase (%lld seconds overdue)\n",
                            static_cast<long long>(overdue));
                    }

                    stepper++;
                }

                refreshEvents(now);

                // Calculate next wake-up duration
                if (!events.empty())
                {
                    int64_t seconds =
                        events.front().nextTrigger - time(nullptr);

                    Serial.printf(
                        "[Scheduler] Next wake in %lld seconds\n",
                        static_cast<long long>(seconds));

                    waitTicks = seconds <= 0
                        ? 0
                        : static_cast<TickType_t>(
                            std::min<uint64_t>(
                                uint64_t(seconds) * configTICK_RATE_HZ,
                                portMAX_DELAY - 1ULL));
                } else
                {
                    Serial.println(
                        "[Scheduler] No events - waiting for update");
                }
            });

        // Read lock released

        Serial.printf(
            "[Scheduler] Sleeping for %lu ticks\n",
            static_cast<unsigned long>(waitTicks));

        uint32_t notifications =
            ulTaskNotifyTake(pdTRUE, waitTicks);

        if (notifications > 0)
        {
            Serial.println("[Scheduler] Woke from notification");
        } else
        {
            Serial.println("[Scheduler] Woke from timeout");
        }
    }
}