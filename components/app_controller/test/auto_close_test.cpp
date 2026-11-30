#include <cassert>
#include <initializer_list>

#include "app_controller/auto_close_timer.h"
#include "app_controller/gate_commands.h"
#include "event/event.h"

// Events stubs: only the latches, no FreeRTOS.
void Events::setLatch(Latch latch, bool on)
{
    const uint32_t b = 1u << static_cast<uint8_t>(latch);
    if (on) {
        latches.fetch_or(b);
    } else {
        latches.fetch_and(~b);
    }
}

bool Events::isLatched(Latch latch) const
{
    return (latches.load() & (1u << static_cast<uint8_t>(latch))) != 0;
}

uint32_t Events::bit(Event event)
{
    return 1u << static_cast<uint8_t>(event);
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
    events.setLatch(Latch::PedestrianHeld, true);
    commands.update(Events::bit(Event::Pedestrian));
    assert(commands.pedestrianHold);
    assert(commands.pedestrianPressed);

    // While Open is held a new Pedestrian press is ignored, but the hold level is tracked.
    commands.pedestrianPressed = false;
    events.setLatch(Latch::OpenHeld, true);
    events.setLatch(Latch::PedestrianHeld, false);
    commands.update(0);
    assert(commands.openPressed);
    assert(!commands.pedestrianHold);
    events.setLatch(Latch::PedestrianHeld, true);
    commands.update(Events::bit(Event::Pedestrian));
    assert(commands.pedestrianHold);
    assert(!commands.pedestrianPressed);
}
