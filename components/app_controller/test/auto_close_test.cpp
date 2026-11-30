#include <cassert>
#include <initializer_list>

#include "app_controller/auto_close_timer.h"
#include "app_controller/gate_commands.h"
#include "event/event.h"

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
    AutoCloseTimer timer;
    timer.update(false, false, 0);
    timer.update(true, false, 60000);
    assert(!timer.elapsed(80000, 20));
    assert(timer.elapsed(80001, 20));

    // Holding Open or Pedestrian, or a closing safety, restarts the delay on release.
    for (int64_t start : {100000LL, 200000LL, 300000LL}) {
        timer.update(true, true, start);
        timer.update(true, true, start + 30000);
        timer.update(true, false, start + 30010);
        assert(!timer.elapsed(start + 50010, 20));
        assert(timer.elapsed(start + 50011, 20));
    }

    timer.update(false, false, 400000);
    timer.update(true, false, 450000);
    assert(!timer.elapsed(450001, 20));
    timer.reset(460000);
    assert(!timer.elapsed(480000, 20));
    assert(timer.elapsed(480001, 20));
    timer.update(true, true, 490000);
    timer.update(true, false, 500000);
    assert(!timer.elapsed(500000, 0));
    assert(timer.elapsed(500001, 0));

    Events events;
    GateCommands commands(events);
    events.setLevel(Level::PedestrianHeld, true);
    events.set(Event::Pedestrian);
    commands.update();
    assert(commands.pedestrianHold);
    assert(events.isSet(Event::Pedestrian));   // the press stays set until a state clears it

    // While Open is held a new Pedestrian or OSC press is dropped, but the hold level is tracked.
    events.clear(Event::Pedestrian);
    events.setLevel(Level::OpenHeld, true);
    events.setLevel(Level::PedestrianHeld, false);
    commands.update();
    assert(commands.openPressed);
    assert(!commands.pedestrianHold);
    events.setLevel(Level::PedestrianHeld, true);
    events.set(Event::Pedestrian);
    events.set(Event::Osc);
    commands.update();
    assert(commands.pedestrianHold);
    assert(!events.isSet(Event::Pedestrian));
    assert(!events.isSet(Event::Osc));

    // Modbus coil 9 toggles auto-close on top of the switch.
    events.set(Event::AutoCloseToggle);
    commands.update();
    assert(commands.autoClose);
    events.set(Event::AutoCloseToggle);
    commands.update();
    assert(!commands.autoClose);
}
