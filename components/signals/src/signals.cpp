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

// The events of an input: one when it turns on, one when it turns off. The same for every source.
struct InputEvents {
    Event on;
    Event off;
};

static InputEvents inputEvents(Level level)
{
    switch (level) {
    case Level::OpenHeld:        return {Event::Open, Event::OpenReleased};
    case Level::CloseHeld:       return {Event::Close, Event::None};
    case Level::OscHeld:         return {Event::Osc, Event::None};
    case Level::PedestrianHeld:  return {Event::Pedestrian, Event::PedestrianReleased};
    case Level::AutoCloseSwitch: return {Event::AutoCloseSwitchChanged, Event::AutoCloseSwitchChanged};
    case Level::Lso:             return {Event::LsoChanged, Event::LsoChanged};
    case Level::Lsc:             return {Event::LscChanged, Event::LscChanged};
    case Level::Photocell:       return {Event::PhotocellChanged, Event::PhotocellChanged};
    case Level::SafetyEdge:      return {Event::SafetyEdgeChanged, Event::SafetyEdgeChanged};
    case Level::TorqueLimit:     return {Event::TorqueLimitChanged, Event::TorqueLimitChanged};
    case Level::LearnHeld:       return {Event::Learn, Event::None};
    case Level::AuxIn:           return {Event::AuxInChanged, Event::AuxInChanged};
    case Level::WifiSwitch:      return {Event::WifiSwitchChanged, Event::WifiSwitchChanged};
    }
    return {Event::None, Event::None};
}

void Events::setInput(Level level, Source source, bool on)
{
    inputMu.lock();
    if (storeInput(level, source, on)) {
        const InputEvents events = inputEvents(level);
        set(getLevel(level) ? events.on : events.off);
    }
    inputMu.unlock();
}

void Events::initInput(Level level, Source source, bool on)
{
    inputMu.lock();
    storeInput(level, source, on);
    inputMu.unlock();
}

bool Events::getInput(Level level, Source source) const
{
    return (inputs[static_cast<uint8_t>(source)].load() & levelBit(level)) != 0;
}

bool Events::storeInput(Level level, Source source, bool on)
{
    const uint32_t b = levelBit(level);
    std::atomic<uint32_t>& input = inputs[static_cast<uint8_t>(source)];
    if (on) {
        input.fetch_or(b);
    } else {
        input.fetch_and(~b);
    }

    // Contacts in parallel: on while any source is on
    bool any = false;
    for (const std::atomic<uint32_t>& other : inputs) {
        any = any || (other.load() & b) != 0;
    }
    if (any == getLevel(level)) {
        return false;
    }
    setLevel(level, any);
    return true;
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
