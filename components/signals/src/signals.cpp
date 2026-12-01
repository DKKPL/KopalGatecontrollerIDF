#include "signals/signals.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char* TAG = "signals";

// Bit of one level in levels.
static uint32_t levelBit(Level level)
{
    return 1u << static_cast<uint8_t>(level);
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

void Events::clearMask(uint32_t mask)
{
    if (group != nullptr) {
        xEventGroupClearBits(group, mask);
    }
}

bool Events::isSet(Event event) const
{
    return (get() & bit(event)) != 0;
}

uint32_t Events::get() const
{
    return group != nullptr ? xEventGroupGetBits(group) : 0;
}

uint32_t Events::wait(uint32_t mask, uint32_t timeoutMs)
{
    if (group == nullptr) {
        return 0;
    }
    const TickType_t ticks = timeoutMs == kWaitForever ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
    // pdFALSE, pdFALSE: leave the bits set; any one of them is enough.
    return xEventGroupWaitBits(group, mask, pdFALSE, pdFALSE, ticks) & mask;
}

uint32_t Events::bit(Event event)
{
    return 1u << static_cast<uint8_t>(event);
}

void Events::setLevel(Level level, bool on)
{
    if (on) {
        levels.fetch_or(levelBit(level));
    } else {
        levels.fetch_and(~levelBit(level));
    }
}

bool Events::getLevel(Level level) const
{
    return (levels.load() & levelBit(level)) != 0;
}

EventTimer::EventTimer(Events& events, Event event) : events(events)
{
    this->event = event;
}

bool EventTimer::prepare()
{
    if (timer == nullptr) {
        esp_timer_create_args_t args = {};
        args.callback = &EventTimer::onExpired;
        args.arg = this;
        args.name = "event_timer";
        if (esp_timer_create(&args, &timer) != ESP_OK) {
            ESP_LOGE(TAG, "Timer FAILED");
            return false;
        }
    }
    esp_timer_stop(timer);   // error when not running: fine
    due = false;
    return true;
}

void EventTimer::start(uint32_t ms)
{
    if (prepare()) {
        esp_timer_start_once(timer, static_cast<uint64_t>(ms) * 1000);
    }
}

void EventTimer::startPeriodic(uint32_t ms)
{
    if (prepare()) {
        esp_timer_start_periodic(timer, static_cast<uint64_t>(ms) * 1000);
    }
}

void EventTimer::stop()
{
    if (timer != nullptr) {
        esp_timer_stop(timer);
    }
    due = false;
}

bool EventTimer::isDue() const
{
    //read the value safely.
    return due.load();
}

bool EventTimer::isRunning() const
{
    return timer != nullptr && esp_timer_is_active(timer);
}

void EventTimer::onExpired(void* arg)
{
    EventTimer* self = static_cast<EventTimer*>(arg);
    self->due = true;
    self->events.set(self->event);
}
