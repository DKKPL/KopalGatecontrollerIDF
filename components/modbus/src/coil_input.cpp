#include "modbus/modbus_registers.h"

#include "signals/signals.h"

namespace modbus {

bool coilInput(Coil coil, Level& level)
{
    switch (coil) {
    case Coil::PushOpen:   level = Level::Open; return true;
    case Coil::PushClose:  level = Level::Close; return true;
    case Coil::PushOsc:    level = Level::Osc; return true;
    case Coil::Pedestrian: level = Level::Pedestrian; return true;
    case Coil::AutoClose:  level = Level::AutoClose; return true;
    default:               return false;
    }
}

} // namespace modbus
