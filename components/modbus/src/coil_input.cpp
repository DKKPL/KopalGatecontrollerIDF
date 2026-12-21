#include "modbus/modbus_registers.h"

#include "signals/signals.h"

namespace modbus {

bool coilInput(Coil coil, Level& level)
{
    switch (coil) {
    case Coil::PushOpen:   level = Level::OpenHeld; return true;
    case Coil::PushClose:  level = Level::CloseHeld; return true;
    case Coil::PushOsc:    level = Level::OscHeld; return true;
    case Coil::Pedestrian: level = Level::PedestrianHeld; return true;
    case Coil::AutoClose:  level = Level::AutoCloseSwitch; return true;
    default:               return false;
    }
}

} // namespace modbus
