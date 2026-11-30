#include "app_controller/gate_commands.h"

#include "event/event.h"

GateCommands::GateCommands(Events& events) : events(events)
{
}

void GateCommands::update()
{
    openPressed = events.getLevel(Level::OpenHeld);
    closePressed = events.getLevel(Level::CloseHeld) && !openPressed;   // Open wins over Close
    pedestrianHold = events.getLevel(Level::PedestrianHeld);

    // While Open is held, a new Close, OSC or Pedestrian press does not count (Open wins).
    if (openPressed) {
        events.clear(Event::Close);
        events.clear(Event::Osc);
        events.clear(Event::Pedestrian);
    }

    if (events.clear(Event::AutoCloseToggle)) {   // Modbus coil 9
        remoteAutoClose = !remoteAutoClose;
    }
    autoClose = events.getLevel(Level::AutoCloseSwitch) || remoteAutoClose;
}
