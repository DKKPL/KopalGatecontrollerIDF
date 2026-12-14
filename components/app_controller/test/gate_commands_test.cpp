#include <cassert>

#include "app_controller/gate_commands.h"
#include "signals/signals.h"

// Events stubs: levels plus a plain bit set for the events, no FreeRTOS.
static uint32_t eventBits = 0;

void Events::setLevel(Level level, bool on)
{
    const uint32_t b = 1u << static_cast<uint8_t>(level);
    if (on) {
        levels.fetch_or(b);
    } else {
        levels.fetch_and(~b);
    }
}

bool Events::getLevel(Level level) const
{
    return (levels.load() & (1u << static_cast<uint8_t>(level))) != 0;
}

uint32_t Events::bit(Event event)
{
    return 1u << static_cast<uint8_t>(event);
}

void Events::set(Event event)
{
    eventBits |= bit(event);
}

bool Events::clear(Event event)
{
    const bool was = (eventBits & bit(event)) != 0;
    eventBits &= ~bit(event);
    return was;
}

bool Events::isSet(Event event) const
{
    return (eventBits & bit(event)) != 0;
}

int main()
{
    Events events;
    GateCommands commands(events);
    events.setLevel(Level::PedestrianHeld, true);
    events.set(Event::Pedestrian);
    commands.update();
    assert(events.isSet(Event::Pedestrian));   // the press stays set until a state clears it

    // While Open is held a new Close, Pedestrian or OSC press is dropped; an Open press stays.
    events.clear(Event::Pedestrian);
    events.setLevel(Level::OpenHeld, true);
    events.set(Event::Open);
    events.set(Event::Close);
    events.set(Event::Pedestrian);
    events.set(Event::Osc);
    commands.update();
    assert(events.isSet(Event::Open));
    assert(!events.isSet(Event::Close));
    assert(!events.isSet(Event::Pedestrian));
    assert(!events.isSet(Event::Osc));
    events.clear(Event::Open);
    events.setLevel(Level::OpenHeld, false);

    // Modbus coil 9 toggles auto-close on top of the switch.
    events.set(Event::AutoCloseToggle);
    commands.update();
    assert(commands.autoClose);
    events.set(Event::AutoCloseToggle);
    commands.update();
    assert(!commands.autoClose);
}
