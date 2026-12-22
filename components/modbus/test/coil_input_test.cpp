// Host test: which input each Modbus coil drives, as a second contact next to the pin on the board.
// Build and run from KopalGatecontrollerIDF:
//   c++ -std=gnu++20 -Wall -Wextra -I components/modbus/include -I components/signals/include \
//       components/modbus/test/coil_input_test.cpp components/modbus/src/coil_input.cpp \
//       -o /tmp/coil_input_test && /tmp/coil_input_test
#include <cassert>
#include <cstdio>

#include "modbus/modbus_registers.h"
#include "signals/signals.h"

// Coil number -> the input it holds, or false.
static bool inputOf(int coil, Level& level)
{
    return modbus::coilInput(static_cast<modbus::Coil>(coil), level);
}

// Coils 1-4 hold the same input as their button on the board.
static void testButtonCoils()
{
    Level level = Level::WifiSwitch;
    assert(inputOf(1, level) && level == Level::OpenHeld);
    assert(inputOf(2, level) && level == Level::CloseHeld);
    assert(inputOf(3, level) && level == Level::OscHeld);
    assert(inputOf(4, level) && level == Level::PedestrianHeld);
}

// Coil 9 is a second auto-close switch, next to the switch on the board.
static void testAutoCloseCoil()
{
    Level level = Level::WifiSwitch;
    assert(inputOf(9, level) && level == Level::AutoCloseSwitch);
}

// The other coils hold no input: 5-8 are reserved, 10 and 11 are not used yet.
static void testOtherCoils()
{
    Level level = Level::WifiSwitch;
    for (int coil : {5, 6, 7, 8, 10, 11}) {
        assert(!inputOf(coil, level));
    }
}

int main()
{
    testButtonCoils();
    testAutoCloseCoil();
    testOtherCoils();
    std::printf("coil_input_test: all passed\n");
    return 0;
}
