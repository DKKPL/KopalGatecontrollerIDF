#include "modbus/modbus_registers.h"

#include <algorithm>
#include <cinttypes>

#include "app_controller/gate_controller.h"
#include "config/advanced_settings.h"
#include "config/config_storage.h"
#include "config/public_settings.h"
#include "esp_log.h"
#include "signals/signals.h"
#include "hal_io/hal_io.h"
#include "modbus/modbus_rtu.h"
#include "motor_control/time_util.h"

static const char* TAG = "modbus";

// APP_VERSION_MAJOR and APP_VERSION_MINOR come from the root CMakeLists.txt (last git tag,
// also written to the VERSION file).

// The CLI prints bools like C# did.
static const char* boolText(bool v)
{
    return v ? "True" : "False";
}

// Gate position in hundredths of a distance in pulses: % of the open position, or cm of one meter.
// 65535 = not known: before or during teach, during homing, or when the distance is not set.
static int positionInHundredths(const GateStatus& st, double pulses)
{
    if (st.step == MainLoopStep::Teach || st.openPosition <= 0 || pulses <= 0.0) {
        return 0xFFFF;
    }
    const int64_t position = std::clamp<int64_t>(st.position, 0, st.openPosition);
    return static_cast<int>(position * 100 / pulses);
}

// FC04 input register: 1-22 peripherals, 100 test register (inverted), 130-131 gate position, 200 CLI status;
// the identification and the settings are shared with FC03.
int ModbusSlave::readInputRegister(int addr, const GateStatus& st)
{
    using modbus::Register;

    // A bool returns as 1 or 0.
    switch (static_cast<Register>(addr)) {
    // PCB input LEDs, 1 = LED on. The LED is on when the pin is low, except the safety strip.
    // The inputs read their debounced pin only, not the Modbus coils; the LED meaning stays the
    // same, so inputs whose level is active-high (limit switches, photocell, torque) read !level.
    case Register::PushOpen: return events.getInput(Level::OpenHeld, Source::Io);           // GPIO10
    case Register::PushClose: return events.getInput(Level::CloseHeld, Source::Io);         // GPIO12
    case Register::PushOsc: return events.getInput(Level::OscHeld, Source::Io);             // GPIO11
    case Register::Pedestrian: return events.getInput(Level::PedestrianHeld, Source::Io);   // GPIO13
    case Register::LimitOpen: return !events.getInput(Level::Lso, Source::Io);              // GPIO8
    case Register::LimitClose: return !events.getInput(Level::Lsc, Source::Io);             // GPIO9
    case Register::Photocell: return !events.getInput(Level::Photocell, Source::Io);        // GPIO48
    case Register::SafetyStrip: return !events.getInput(Level::SafetyEdge, Source::Io);     // GPIO1, LED on when high
    case Register::AutoClose: return events.getInput(Level::AutoCloseSwitch, Source::Io);   // GPIO14
    case Register::Learn: return events.getInput(Level::LearnHeld, Source::Io);             // GPIO2
    case Register::AuxIn: return events.getInput(Level::AuxIn, Source::Io);                 // GPIO35

    // PCB output LEDs. Reading an output pin back was unreliable on nanoFramework
    // (it reads the pad, not the latch), so the gate's own state is used.
    case Register::PassageLight: return st.passageLight;   // GPIO4
    case Register::Flash: return st.flash;                 // GPIO5
    case Register::Lock: return !st.locked;                // GPIO7, inverted: unlocked = LED on
    case Register::AuxOut: return 0x0000;                  // GPIO6, not used

    // PCB motor LEDs. Pulses (GPIO36), torque PWM (GPIO42) and speed PWM (GPIO38)
    // have no pin to read and stay 0.
    case Register::Pulses: return 0x0000;
    case Register::Direction: return io.hasFeedbackDirection() && io.getFeedbackDirectionHigh();  // GPIO37
    case Register::TorqueLimit: return !events.getInput(Level::TorqueLimit, Source::Io);   // GPIO34, LED on when low
    case Register::Torque: return 0x0000;
    case Register::Speed: return 0x0000;
    case Register::DirectionReq: return st.actualDirectionOpening;       // GPIO40
    case Register::OnOff: return st.moving;                              // GPIO41

    case Register::PositionPercent: return positionInHundredths(st, static_cast<double>(st.openPosition));
    case Register::PositionCm: return positionInHundredths(st, adv.getPulsesPerMeter());

    case Register::TestRegister: return static_cast<uint16_t>(~testRegister & 0xFFFF);
    case Register::Cli: return static_cast<uint16_t>(cliStatus);   // CLI status
    default: return readSharedRegister(addr);
    }
}

// FC03 holding register: reads back what FC06 writes (100 raw, 200 last CLI code);
// the identification and the settings are shared with FC04.
int ModbusSlave::readHoldingRegister(int addr)
{
    using modbus::Register;
    switch (static_cast<Register>(addr)) {
    case Register::TestRegister: return testRegister;   // raw test register
    case Register::Cli: return cliCmd;
    default: return readSharedRegister(addr);
    }
}

// Read the same by FC03 and FC04: identification 101-111 and public settings 120-126.
int ModbusSlave::readSharedRegister(int addr)
{
    using modbus::Register;
    const auto reg = static_cast<Register>(addr);
    if (reg >= Register::ReservedFirst && reg <= Register::ReservedLast) {
        return 0x0000;   // reserved (formerly IMEI)
    }

    switch (reg) {
    case Register::ModbusAddress: return slaveId;
    case Register::FwMajor: return APP_VERSION_MAJOR;
    case Register::FwMinor: return APP_VERSION_MINOR;

    // Public settings, same units as the FC06 write
    case Register::AutoCloseDelay: return static_cast<uint16_t>(pub.getAutoCloseDelay());
    case Register::PedestrianDistance: return static_cast<uint16_t>(pub.getPedestrianModeDistance() * 100 + 0.5f);   // m -> cm
    case Register::PassageLightDelay: return static_cast<uint16_t>(pub.getPassageLightDelay());
    case Register::BeaconPreWarningTime: return static_cast<uint16_t>(pub.getBeaconPreWarningTime());
    case Register::AutoRedirectEnabled: return 0x0000;   // not implemented
    case Register::StopCount: return static_cast<uint16_t>(adv.getStopCount());
    case Register::GatePassageMeters: return 0x0000;     // not implemented

    default: return -1;   // not in the mapping: the handler answers exception 02
    }
}

// Runs the CLI command queued through register 200 (FC06). Output goes to the log.
void ModbusSlave::processCli()
{
    if (!cliRequested) {
        return;
    }
    cliRequested = false;

    const auto code = static_cast<modbus::CliCode>(cliCmd);
    if (code < modbus::CliCode::Status || code > modbus::CliCode::Reset) {
        ESP_LOGW(TAG, "Unknown CLI code: %d (valid: 1-9)", cliCmd);
        cliStatus = modbus::CliStatus::Idle;
        return;
    }

    ESP_LOGI(TAG, "CLI [%d] -> '%s'", cliCmd, cliCommandName(cliCmd));
    cliStatus = modbus::CliStatus::Pending;
    cliExecute(code);
    cliStatus = modbus::CliStatus::Done;
    ESP_LOGI(TAG, "CLI [%d] done - write 0 to reg 200 to clear", cliCmd);
}

// One short line of output per command, through the log.
void ModbusSlave::cliExecute(modbus::CliCode code)
{
    switch (code) {
    case modbus::CliCode::Status: {
        const GateStatus st = gate.getStatus();
        ESP_LOGI(TAG, "[CLI] moving=%s dir=%s locked=%s flash=%s light=%s autoclose=%s "
                 "lso=%s lsc=%s photo=%s safety=%s torqueLim=%s",
                 boolText(st.moving), boolText(st.actualDirectionOpening), boolText(st.locked),
                 boolText(st.flash), boolText(st.passageLight), boolText(st.autoClose),
                 boolText(st.lsoActivated), boolText(st.lscActivated), boolText(st.photocellTriggered),
                 boolText(st.safetyEdgeTriggered), boolText(st.torqueLimitTriggered));
        break;
    }
    case modbus::CliCode::Gpio: {
        const GateStatus st = gate.getStatus();
        char bits[23];
        for (int i = 1; i <= 22; i++) {
            bits[i - 1] = readInputRegister(i, st) != 0 ? '1' : '0';
        }
        bits[22] = '\0';
        ESP_LOGI(TAG, "[CLI] Peripherals 1-22: %s", bits);
        break;
    }
    case modbus::CliCode::Errors:
        ESP_LOGI(TAG, "[CLI] No error log available");
        break;
    case modbus::CliCode::Clear:
        ESP_LOGI(TAG, "[CLI] Error log cleared");
        break;
    case modbus::CliCode::Counters: {
        const GateStatus st = gate.getStatus();
        const int upSeconds = static_cast<int>((nowMs() - startMs) / 1000);
        ESP_LOGI(TAG, "[CLI] pulses=%" PRId64 " uptime=%ds", st.position, upSeconds);
        break;
    }
    case modbus::CliCode::Version:
        ESP_LOGI(TAG, "[CLI] FW:%d.%d Build:%s", APP_VERSION_MAJOR, APP_VERSION_MINOR, ConfigStorage::getFirmwareBuildStamp());
        break;
    case modbus::CliCode::Cell:
    case modbus::CliCode::Mqtt:
    case modbus::CliCode::Reset:
        ESP_LOGI(TAG, "[CLI] '%s' not available", cliCommandName(static_cast<uint8_t>(code)));
        break;
    case modbus::CliCode::None:
        break;
    }
}
