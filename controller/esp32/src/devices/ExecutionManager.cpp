#include "devices/ExecutionManager.h"
#include "utils/protobuff/OwnedAction.h"

#include <Arduino.h>
#include <memory>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace
{
    constexpr uint32_t ACTION_TASK_STACK_SIZE = 8192;
    constexpr UBaseType_t ACTION_TASK_PRIORITY = 1;

    struct ActionTaskContext
    {
        DeviceDriver &driver;
        OwnedAction action;

        ActionTaskContext(
            DeviceDriver &driver,
            const alarm_system_v1_Action &source)
            : driver(driver),
            action(source)
        {
        }
    };
};

// TODO: File contents are not deep-copied yet.
bool containsFileParameter(
    const alarm_system_v1_Action &action)
{
    for (pb_size_t i = 0; i < action.parameters_count; ++i)
    {
        const auto &param = action.parameters[i];

        if (param.has_value &&
            param.value.which_value ==
                alarm_system_v1_ActionValue_file_tag)
        {
            return true;
        }
    }

    return false;
}


ExecutionManager::ExecutionManager(
    LocalDeviceRegistry &deviceReg)
    : localDeviceRegistry(deviceReg)
{
}

void ExecutionManager::executePhase(
    const alarm_system_v1_AlarmPhase &phase)
{
    for (pb_size_t i = 0; i < phase.actions_count; ++i)
    {
        const alarm_system_v1_Action &source = phase.actions[i];

        // Find the relevant driver.
        DeviceDriver *driver = localDeviceRegistry.findDevice(source.deviceId.id);
        if (!driver){
            Serial.printf("ExecutionManager: Device not found - %s\n", source.deviceId.id);
        } else {
            
            // Allocate context and independently copy action.
            auto context = std::make_unique<ActionTaskContext>(*driver, source);
            
            // Transfer ownership before creating task.
            ActionTaskContext *raw = context.release();

            BaseType_t result = xTaskCreate(
                actionTask,
                "ActionExec",
                ACTION_TASK_STACK_SIZE,
                raw,
                ACTION_TASK_PRIORITY,
                nullptr);

            if (result != pdPASS)
            {
                delete raw;
                Serial.println("ExecutionManager: Failed to create task");
            }
        }
    }
}

void ExecutionManager::actionTask(void *parameter)
{
    {
        std::unique_ptr<ActionTaskContext> context(
            static_cast<ActionTaskContext *>(parameter));

        if (!context->driver.execute(context->action.get())) {
            Serial.printf("ExecutionManager: Action - %s - Failed\n", context->action.get().label);
        }
    }

    vTaskDelete(nullptr);
}
