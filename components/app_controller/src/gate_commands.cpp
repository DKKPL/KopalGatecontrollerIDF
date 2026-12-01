#include "app_controller/gate_commands.h"

#include "signals/signals.h"

GateCommands::GateCommands(Events& events) : events(events)
{
}

void GateCommands::update()
{
    // While Open is held, a new Close, OSC or Pedestrian press does not count (Open wins).
    if (events.getLevel(Level::OpenHeld)) {
        events.clear(Event::Close);
        events.clear(Event::Osc);
        events.clear(Event::Pedestrian);
    }

    if (events.clear(Event::AutoCloseToggle)) {   // Modbus coil 9
        remoteAutoClose = !remoteAutoClose;
    }
    autoClose = events.getLevel(Level::AutoCloseSwitch) || remoteAutoClose;
}
