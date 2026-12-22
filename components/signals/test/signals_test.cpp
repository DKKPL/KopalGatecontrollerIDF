// Host test for the inputs in Events: the pin (Io) and Modbus are two contacts in parallel.
// Build and run from KopalGatecontrollerIDF:
//   c++ -std=gnu++20 -Wall -Wextra -I components/signals/include -I components/signals/test/stubs \
//       components/signals/test/signals_test.cpp components/signals/src/signals.cpp -o /tmp/signals_test && /tmp/signals_test
#include <cassert>
#include <cstdio>

#include "signals/signals.h"

// Clear every event, so a test only sees what it caused itself.
static void clearEvents(Events& events)
{
    events.clearMask(kAllEvents);
}

// A press from either source sets the same level and the same event as the pin.
static void testModbusPressIsSameAsPin()
{
    Events events;
    events.begin();

    events.setInput(Level::OpenHeld, Source::Modbus, true);
    assert(events.getLevel(Level::OpenHeld));
    assert(events.isSet(Event::Open));

    clearEvents(events);
    events.setInput(Level::OpenHeld, Source::Modbus, false);
    assert(!events.getLevel(Level::OpenHeld));
    assert(events.isSet(Event::OpenReleased));
}

// While one source holds the input, the other one turning on or off changes nothing.
static void testParallelContacts()
{
    Events events;
    events.begin();

    events.setInput(Level::PedestrianHeld, Source::Modbus, true);
    clearEvents(events);

    events.setInput(Level::PedestrianHeld, Source::Io, true);   // second contact closes: no new press
    assert(!events.isSet(Event::Pedestrian));
    events.setInput(Level::PedestrianHeld, Source::Io, false);  // and opens again: still held by Modbus
    assert(events.getLevel(Level::PedestrianHeld));
    assert(!events.isSet(Event::PedestrianReleased));

    events.setInput(Level::PedestrianHeld, Source::Modbus, false);   // last contact opens: released
    assert(!events.getLevel(Level::PedestrianHeld));
    assert(events.isSet(Event::PedestrianReleased));
}

// The same value again (a Modbus block write repeats every bit) is no new press.
static void testRepeatIsNoNewPress()
{
    Events events;
    events.begin();

    events.setInput(Level::OpenHeld, Source::Modbus, true);
    clearEvents(events);
    events.setInput(Level::OpenHeld, Source::Modbus, true);
    assert(!events.isSet(Event::Open));
    assert(events.getLevel(Level::OpenHeld));
}

// A switch input sets its Changed event both ways; a button without a release event sets nothing on release.
static void testSwitchAndButtonEvents()
{
    Events events;
    events.begin();

    events.setInput(Level::AutoCloseSwitch, Source::Modbus, true);
    assert(events.isSet(Event::AutoCloseSwitchChanged));
    clearEvents(events);
    events.setInput(Level::AutoCloseSwitch, Source::Modbus, false);
    assert(events.isSet(Event::AutoCloseSwitchChanged));

    events.setInput(Level::CloseHeld, Source::Io, true);
    assert(events.isSet(Event::Close));
    clearEvents(events);
    events.setInput(Level::CloseHeld, Source::Io, false);
    assert(events.get() == 0);
}

// Startup sets the input without an event.
static void testInitSetsNoEvent()
{
    Events events;
    events.begin();

    events.initInput(Level::Lso, Source::Io, true);
    assert(events.getLevel(Level::Lso));
    assert(events.get() == 0);
}

// getInput() reads one source only, e.g. the pin for Modbus registers 1-22.
static void testGetInputPerSource()
{
    Events events;
    events.begin();

    events.setInput(Level::OpenHeld, Source::Modbus, true);
    assert(!events.getInput(Level::OpenHeld, Source::Io));
    assert(events.getInput(Level::OpenHeld, Source::Modbus));
    assert(events.getLevel(Level::OpenHeld));
}

int main()
{
    testModbusPressIsSameAsPin();
    testParallelContacts();
    testRepeatIsNoNewPress();
    testSwitchAndButtonEvents();
    testInitSetsNoEvent();
    testGetInputPerSource();
    std::printf("signals_test: all passed\n");
    return 0;
}
