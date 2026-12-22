// Host test for GateCommands, with the real signals code (FreeRTOS and esp_timer stubbed).
// Build and run from KopalGatecontrollerIDF:
//   c++ -std=gnu++20 -Wall -Wextra -I components/app_controller/include -I components/signals/include \
//       -I components/signals/test/stubs components/app_controller/test/gate_commands_test.cpp \
//       components/app_controller/src/gate_commands.cpp components/signals/src/signals.cpp \
//       -o /tmp/gate_commands_test && /tmp/gate_commands_test
#include <cassert>

#include "app_controller/gate_commands.h"
#include "signals/signals.h"

int main()
{
    Events events;
    events.begin();
    GateCommands commands(events);
    events.setInput(Level::PedestrianHeld, Source::Io, true);
    events.set(Event::Pedestrian);
    commands.update();
    assert(events.isSet(Event::Pedestrian));   // the press stays set until a state clears it

    // While Open is held a new Close, Pedestrian or OSC press is dropped; an Open press stays.
    events.clear(Event::Pedestrian);
    events.setInput(Level::OpenHeld, Source::Io, true);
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
    events.setInput(Level::OpenHeld, Source::Io, false);

    // Modbus coil 9 is a second auto-close switch: auto-close is on while the switch or the coil is on.
    events.setInput(Level::AutoCloseSwitch, Source::Modbus, true);
    commands.update();
    assert(commands.autoClose);
    events.setInput(Level::AutoCloseSwitch, Source::Modbus, true);   // the same value again: still on
    commands.update();
    assert(commands.autoClose);
    events.setInput(Level::AutoCloseSwitch, Source::Io, true);
    events.setInput(Level::AutoCloseSwitch, Source::Modbus, false);
    commands.update();
    assert(commands.autoClose);   // the switch on the board still holds it
    events.setInput(Level::AutoCloseSwitch, Source::Io, false);
    commands.update();
    assert(!commands.autoClose);
}
