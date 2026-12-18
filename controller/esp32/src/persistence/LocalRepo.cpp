#include "persistence/LocalRepo.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <pb_encode.h>
#include <pb_decode.h>
#include <utility>

// TODO: Clean up memory management
// TODO: Reference invalidation
// TODO: Ownership semantics

namespace
{
    constexpr const char* ALARMS_FILE = "/alarms.bin";
    constexpr const char* CONTROLLER_FILE = "/controller.bin";

    bool writeToFile(
        pb_ostream_t* stream,
        const pb_byte_t* buf,
        size_t count)
    {
        File* file = static_cast<File*>(stream->state);

        return file->write(buf, count) == count;
    }
}

// ======================================================
// Alarm persistence
// ======================================================

const std::vector<alarm_system_v1_Alarm>& LocalRepo::getAlarms()
{
    std::lock_guard<std::mutex> lock(alarmsMutex);

    if (!alarmsLoaded)
    {
        alarms = loadAlarmsFromStorage();
        alarmsLoaded = true;
    }

    return alarms;
}

void LocalRepo::saveAlarms(
    std::vector<alarm_system_v1_Alarm>& newAlarms)
{
    std::lock_guard<std::mutex> lock(alarmsMutex);

    alarms = std::move(newAlarms);
    alarmsLoaded = true;

    saveAlarmsToStorage(alarms);
}

// ======================================================
// Controller persistence
// ======================================================

alarm_system_v1_Controller LocalRepo::getController()
{
    alarm_system_v1_Controller controller =
        alarm_system_v1_Controller_init_zero;

    File file = LittleFS.open(CONTROLLER_FILE, "r");

    if (!file)
    {
        Serial.println("[LocalRepo] No saved controller");
        return controller;
    }

    size_t messageSize = file.size();

    std::vector<pb_byte_t> buffer(messageSize);

    if (file.read(buffer.data(), messageSize) != messageSize)
    {
        Serial.println("[LocalRepo] Failed to read controller");
        file.close();
        return controller;
    }

    file.close();

    pb_istream_t stream = pb_istream_from_buffer(
        buffer.data(),
        buffer.size());

    if (!pb_decode(
        &stream,
        alarm_system_v1_Controller_fields,
        &controller))
    {
        Serial.printf(
            "[LocalRepo] Failed to decode controller: %s\n",
            PB_GET_ERROR(&stream));

        return alarm_system_v1_Controller_init_zero;
    }

    Serial.println("[LocalRepo] Controller loaded");

    return controller;
}

void LocalRepo::saveController(
    alarm_system_v1_Controller controller)
{
    size_t encodedSize = 0;

    if (!pb_get_encoded_size(
        &encodedSize,
        alarm_system_v1_Controller_fields,
        &controller))
    {
        Serial.println("[LocalRepo] Failed to calculate controller size");
        return;
    }

    File file = LittleFS.open(CONTROLLER_FILE, "w");

    if (!file)
    {
        Serial.println("[LocalRepo] Failed to open controller file");
        return;
    }

    pb_ostream_t stream = {
        writeToFile,
        &file,
        encodedSize,
        0 };

    if (!pb_encode(
        &stream,
        alarm_system_v1_Controller_fields,
        &controller))
    {
        Serial.printf(
            "[LocalRepo] Failed to encode controller: %s\n",
            PB_GET_ERROR(&stream));

        file.close();
        return;
    }

    file.close();

    Serial.println("[LocalRepo] Controller saved");
}

// ======================================================
// Alarm storage - Reading
// ======================================================

std::vector<alarm_system_v1_Alarm> LocalRepo::loadAlarmsFromStorage()
{
    std::vector<alarm_system_v1_Alarm> loadedAlarms;

    File file = LittleFS.open(ALARMS_FILE, "r");

    if (!file)
    {
        Serial.println("[LocalRepo] No saved alarms");
        return loadedAlarms;
    }

    // --------------------------------------------------
    // Read alarm count
    // --------------------------------------------------

    uint32_t alarmCount = 0;

    if (file.read(
        reinterpret_cast<uint8_t*>(&alarmCount),
        sizeof(alarmCount)) != sizeof(alarmCount))
    {
        Serial.println("[LocalRepo] Failed to read alarm count");
        file.close();
        return {};
    }

    Serial.printf(
        "[LocalRepo] Loading %u alarms\n",
        static_cast<unsigned>(alarmCount));

    // --------------------------------------------------
    // Read alarms
    // --------------------------------------------------

    for (uint32_t i = 0; i < alarmCount; ++i)
    {
        uint32_t messageSize = 0;

        if (file.read(
            reinterpret_cast<uint8_t*>(&messageSize),
            sizeof(messageSize)) != sizeof(messageSize))
        {
            Serial.println("[LocalRepo] Failed to read alarm size");
            file.close();
            return {};
        }

        if (messageSize > file.available())
        {
            Serial.println("[LocalRepo] Corrupted alarm file");
            file.close();
            return {};
        }

        std::vector<pb_byte_t> buffer(messageSize);

        if (file.read(
            buffer.data(),
            messageSize) != messageSize)
        {
            Serial.println("[LocalRepo] Failed to read alarm");
            file.close();
            return {};
        }

        alarm_system_v1_Alarm alarm =
            alarm_system_v1_Alarm_init_zero;

        pb_istream_t stream = pb_istream_from_buffer(
            buffer.data(),
            buffer.size());

        if (!pb_decode(
            &stream,
            alarm_system_v1_Alarm_fields,
            &alarm))
        {
            Serial.printf(
                "[LocalRepo] Failed to decode alarm: %s\n",
                PB_GET_ERROR(&stream));

            file.close();
            return {};
        }

        loadedAlarms.push_back(std::move(alarm));
    }

    file.close();

    Serial.printf(
        "[LocalRepo] Successfully loaded %u alarms\n",
        static_cast<unsigned>(loadedAlarms.size()));

    return loadedAlarms;
}

// ======================================================
// Alarm storage - Writing
// ======================================================

void LocalRepo::saveAlarmsToStorage(
    const std::vector<alarm_system_v1_Alarm>& alarms)
{
    File file = LittleFS.open(ALARMS_FILE, "w");

    if (!file)
    {
        Serial.println("[LocalRepo] Failed to open alarm file");
        return;
    }

    uint32_t alarmCount = static_cast<uint32_t>(alarms.size());

    if (file.write(
        reinterpret_cast<const uint8_t*>(&alarmCount),
        sizeof(alarmCount)) != sizeof(alarmCount))
    {
        Serial.println("[LocalRepo] Failed to write alarm count");
        file.close();
        return;
    }

    for (const auto& alarm : alarms)
    {
        size_t encodedSize = 0;

        if (!pb_get_encoded_size(
            &encodedSize,
            alarm_system_v1_Alarm_fields,
            &alarm))
        {
            Serial.println("[LocalRepo] Failed to calculate alarm size");
            file.close();
            return;
        }

        uint32_t messageSize =
            static_cast<uint32_t>(encodedSize);

        if (file.write(
            reinterpret_cast<const uint8_t*>(&messageSize),
            sizeof(messageSize)) != sizeof(messageSize))
        {
            Serial.println("[LocalRepo] Failed to write alarm size");
            file.close();
            return;
        }

        pb_ostream_t stream = {
            writeToFile,
            &file,
            encodedSize,
            0 };

        if (!pb_encode(
            &stream,
            alarm_system_v1_Alarm_fields,
            &alarm))
        {
            Serial.printf(
                "[LocalRepo] Failed to encode alarm: %s\n",
                PB_GET_ERROR(&stream));

            file.close();
            return;
        }
    }

    file.close();

    Serial.printf(
        "[LocalRepo] Successfully saved %u alarms\n",
        static_cast<unsigned>(alarmCount));
}