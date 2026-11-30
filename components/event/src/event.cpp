#include "event/event.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char* TAG = "event";

// Bit of one latch in latches.
static uint32_t latchBit(Latch latch)
{
    return 1u << static_cast<uint8_t>(latch);
}

void Events::begin()
{
    group = xEventGroupCreate();
    if (group == nullptr) {
        ESP_LOGE(TAG, "Event group FAILED");
    }
}

void Events::set(Event event)
{
    if (event != Event::None && group != nullptr) {
        xEventGroupSetBits(group, bit(event));
    }
}

bool Events::clear(Event event)
{
    if (group == nullptr) {
        return false;
    }
    const uint32_t b = bit(event);
    return (xEventGroupClearBits(group, b) & b) != 0;   // returns the bits before clearing
}

uint32_t Events::wait(uint32_t mask, uint32_t timeoutMs, bool clear)
{
    if (group == nullptr) {
        return 0;
    }
    const TickType_t ticks = timeoutMs == kWaitForever ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
    // pdFALSE (4th): any one of the bits is enough.
    return xEventGroupWaitBits(group, mask, clear ? pdTRUE : pdFALSE, pdFALSE, ticks) & mask;
}

uint32_t Events::bit(Event event)
{
    return 1u << static_cast<uint8_t>(event);
}

void Events::setLatch(Latch latch, bool on)
{
    if (on) {
        latches.fetch_or(latchBit(latch));
    } else {
        latches.fetch_and(~latchBit(latch));
    }
}

bool Events::isLatched(Latch latch) const
{
    return (latches.load() & latchBit(latch)) != 0;
}
