#include "modbus/modbus_rtu.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "app_controller/gate_controller.h"
#include "board/pins.h"
#include "config/config_storage.h"
#include "config/public_settings.h"
#include "config/advanced_settings.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "motor_control/time_util.h"
#include "signals/signals.h"

static const char* TAG = "modbus";

// RS485 port: UART2 (COM3 in the C#), 9600 8N1
static constexpr uart_port_t kUart = UART_NUM_2;
static constexpr int kBaud = 9600;
static constexpr int kRxBufferSize = 512;   // driver RX ring buffer (C# ReadBufferSize)
static constexpr int kEventQueueLen = 16;   // UART driver event queue

// Timing
static constexpr uint8_t kRxTimeoutSymbols = 4;   // end of request: line quiet for 4 symbols of ~11 bits
                                                  // = 4.6 ms at 9600, above the Modbus 3.5 chars (3.65 ms)
static constexpr int kTxDoneTimeoutMs = 300;      // largest response (255 bytes) takes 266 ms at 9600

// Task
static constexpr int kTaskStack = 4096;
static constexpr UBaseType_t kTaskPriority = 5;

ModbusSlave::ModbusSlave(GateController& gate, const Io& io, Events& events, PublicSettings& pub,
                         AdvancedSettings& adv, ConfigStorage& store)
    : gate(gate), io(io), events(events), pub(pub), adv(adv), store(store)
{
    this->startMs = nowMs();   // was _modbusStartTime = DateTime.UtcNow
}

// CRC-16 Modbus: polynomial 0xA001, LSB first.
static uint16_t modbusCrc16(const uint8_t* data, int length)
{
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < length; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if ((crc & 0x0001) != 0) {
                crc = static_cast<uint16_t>((crc >> 1) ^ 0xA001);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

// Write the CRC of the first length bytes behind them, low byte first.
static void appendCrc(uint8_t* data, int length)
{
    const uint16_t crc = modbusCrc16(data, length);
    data[length] = static_cast<uint8_t>(crc & 0xFF);
    data[length + 1] = static_cast<uint8_t>(crc >> 8);
}

// True when the last two bytes are the CRC of the bytes before them.
static bool crcValid(const uint8_t* data, int length)
{
    if (length < 4) {
        return false;
    }
    const uint16_t received = static_cast<uint16_t>((data[length - 1] << 8) | data[length - 2]);
    const uint16_t computed = modbusCrc16(data, length - 2);
    return received == computed;
}

// First register or coil number of a request. Official Modbus numbering: the request
// carries number - 1, so wire address 0 is register 1.
static int firstNumber(const uint8_t* req)
{
    return ((req[2] << 8) | req[3]) + 1;
}

// Called at start-up and after the public settings are saved; takes effect at once.
void ModbusSlave::applyAddress()
{
    int addr = pub.getModbusAddress();
    if (addr < 1 || addr > 247) {
        addr = modbus::kDefaultSlaveId;
    }
    if (addr != slaveId) {
        ESP_LOGI(TAG, "Slave address -> %d", addr);
    }
    slaveId = static_cast<uint8_t>(addr);
}

void ModbusSlave::start()
{
    applyAddress();
    ESP_LOGI(TAG, "Init - UART2 GPIO19(TX)/GPIO20(RX) DE=GPIO47");

    uart_config_t cfg = {};
    cfg.baud_rate = kBaud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    // No TX buffer: uart_write_bytes() returns once the bytes are in the hardware FIFO.
    // The event queue wakes the task when data arrives, so it does not poll.
    esp_err_t err = uart_driver_install(kUart, kRxBufferSize, 0, kEventQueueLen, &uartEvents, 0);
    if (err == ESP_OK) {
        err = uart_param_config(kUart, &cfg);
    }
    if (err == ESP_OK) {
        // RS485 half duplex: the UART drives DE (its RTS pin) high while sending, low otherwise.
        // Set before the pins, so DE is low from the start.
        err = uart_set_mode(kUart, UART_MODE_RS485_HALF_DUPLEX);
    }
    if (err == ESP_OK) {
        // A request ends when the line is quiet this long: the UART then sends a data event
        // with timeout_flag set.
        err = uart_set_rx_timeout(kUart, kRxTimeoutSymbols);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(kUart, pins::kModbusTx, pins::kModbusRx, pins::kModbusDe, UART_PIN_NO_CHANGE);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Init FAILED: %s", esp_err_to_name(err));
        return;
    }
    active = true;

    ESP_LOGI(TAG, "Port open - slave %d  %d 8N1", slaveId.load(), kBaud);
    ESP_LOGI(TAG, "Peripherals FC01/FC02/FC04 1-22, Coils FC05/FC15 1-9");
    ESP_LOGI(TAG, "Identification FC04 100-111, CLI FC06 200");

    if (xTaskCreate(&ModbusSlave::taskEntry, "modbus", kTaskStack, this, kTaskPriority, &task) != pdPASS) {
        ESP_LOGE(TAG, "Task start FAILED");
        return;
    }
    ESP_LOGI(TAG, "Thread started");
}

void ModbusSlave::taskEntry(void* arg)
{
    static_cast<ModbusSlave*>(arg)->run();
    vTaskDelete(nullptr);   // a FreeRTOS task must not return
}

// MbLog / DrainMbLog: no log queue. ESP_LOG is fast enough to call from the request loop,
// and the per-frame lines are ESP_LOGD, so a normal build does not print them at all.

void ModbusSlave::run()
{
    ESP_LOGI(TAG, "Thread running");

    while (active) {
        const int rxLen = receiveFrame(rxBuf, kRxBufSize);   // sleeps until a request arrives

        if (rxLen < 4) {
            continue;
        }

        if (rxBuf[0] != slaveId) {
            continue;
        }

        if (!crcValid(rxBuf, rxLen)) {
            ESP_LOGW(TAG, "CRC error - frame discarded");
            continue;
        }

        const uint8_t fc = rxBuf[1];
        switch (static_cast<modbus::FunctionCode>(fc)) {
        case modbus::FunctionCode::ReadCoils:
        case modbus::FunctionCode::ReadDiscreteInputs: handleReadBits(rxBuf, rxLen); break;
        case modbus::FunctionCode::ReadHoldingRegisters:
        case modbus::FunctionCode::ReadInputRegisters: handleReadRegisters(rxBuf, rxLen); break;
        case modbus::FunctionCode::WriteSingleCoil: handleWriteSingleCoil(rxBuf, rxLen); break;
        case modbus::FunctionCode::WriteSingleRegister: handleWriteSingleRegister(rxBuf, rxLen); break;
        case modbus::FunctionCode::WriteMultipleCoils: handleWriteMultipleCoils(rxBuf, rxLen); break;
        default:
            sendException(fc, 0x01);
            ESP_LOGW(TAG, "Unsupported FC: 0x%02X", fc);
            break;
        }
        logFrame(rxBuf, rxLen);   // debug level: off in a normal build

        // A CLI command can only come from a request (FC06 200), so run it after the answer.
        processCli();   // was ProcessModbusCli() in the gate loop
    }

    ESP_LOGI(TAG, "Thread stopped");
}

// Drop everything received so far: the driver buffer and the events that point at it.
static void discardInput(QueueHandle_t events)
{
    uart_flush_input(kUart);
    xQueueReset(events);
}

int ModbusSlave::receiveFrame(uint8_t* buf, int size)
{
    int len = 0;
    bool tooLong = false;   // more bytes than buf holds: drop the request at its end

    uart_event_t ev;
    while (xQueueReceive(uartEvents, &ev, portMAX_DELAY) == pdTRUE) {
        if (ev.type == UART_FIFO_OVF || ev.type == UART_BUFFER_FULL) {
            ESP_LOGW(TAG, "RX overflow - frame discarded");
            discardInput(uartEvents);
            return 0;
        }
        if (ev.type != UART_DATA) {
            continue;   // frame/parity error or break: the CRC check rejects the request
        }

        // Move what the driver has into buf; bytes past the end of buf are read and thrown away.
        size_t avail = 0;
        uart_get_buffered_data_len(kUart, &avail);
        while (avail > 0) {
            uint8_t scratch[32];
            const bool fits = len < size;
            uint8_t* dst = fits ? buf + len : scratch;
            const size_t room = fits ? static_cast<size_t>(size - len) : sizeof(scratch);
            const int read = uart_read_bytes(kUart, dst, std::min(avail, room), 0);
            if (read <= 0) {
                break;
            }
            if (fits) {
                len += read;
            } else {
                tooLong = true;
            }
            avail -= static_cast<size_t>(read);
        }

        // RX timeout: the line was quiet for kRxTimeoutSymbols, so the request is complete.
        if (ev.timeout_flag) {
            if (tooLong) {
                ESP_LOGW(TAG, "Frame longer than %d bytes - discarded", size);
                return 0;
            }
            return len;
        }
    }
    return 0;
}

// FC01 Read Coils and FC02 Read Discrete Inputs: both return input registers 1-22 as bits.
// The coils (FC05/FC15) cannot be read back, so FC01 returns the inputs too, for clients
// that read bits with FC01.
// Wire address N is number N + 1.
void ModbusSlave::handleReadBits(const uint8_t* req, int reqLen)
{
    const uint8_t fc = req[1];
    if (reqLen < 6) {
        sendException(fc, 0x03);
        return;
    }

    const int start = firstNumber(req);
    const int count = (req[4] << 8) | req[5];
    const int last = static_cast<int>(modbus::Register::OnOff);   // input registers 1-22

    if (count < 1 || count > last || start + count > last + 1) {
        sendException(fc, 0x02);
        return;
    }

    const int byteCount = (count + 7) / 8;
    respBuf[0] = slaveId;
    respBuf[1] = fc;
    respBuf[2] = static_cast<uint8_t>(byteCount);
    memset(&respBuf[3], 0, byteCount);

    const GateStatus st = gate.getStatus();
    for (int i = 0; i < count; i++) {
        if (readInputRegister(start + i, st) != 0) {
            respBuf[3 + i / 8] |= static_cast<uint8_t>(1 << (i % 8));
        }
    }

    appendCrc(respBuf, 3 + byteCount);
    send(respBuf, 3 + byteCount + 2);
}

// FC03 Read Holding Registers and FC04 Read Input Registers. Modbus allows at most 125 registers
// per request (250 data bytes), so respBuf (255 bytes) fits any valid request.
void ModbusSlave::handleReadRegisters(const uint8_t* req, int reqLen)
{
    const uint8_t fc = req[1];
    if (reqLen < 6) {
        sendException(fc, 0x03);
        return;
    }

    const int start = firstNumber(req);
    const int count = (req[4] << 8) | req[5];

    if (count < 1 || count > 125) {
        sendException(fc, 0x03);
        return;
    }

    respBuf[0] = slaveId;
    respBuf[1] = fc;
    respBuf[2] = static_cast<uint8_t>(count * 2);

    // FC04 reads the gate snapshot once per request; FC03 does not need it
    const bool input = fc == static_cast<uint8_t>(modbus::FunctionCode::ReadInputRegisters);
    const GateStatus st = input ? gate.getStatus() : GateStatus();
    for (int i = 0; i < count; i++) {
        const int val = input ? readInputRegister(start + i, st) : readHoldingRegister(start + i);
        if (val < 0) {
            sendException(fc, 0x02);   // illegal data address
            return;
        }
        respBuf[3 + i * 2] = static_cast<uint8_t>(val >> 8);
        respBuf[3 + i * 2 + 1] = static_cast<uint8_t>(val & 0xFF);
    }

    appendCrc(respBuf, 3 + count * 2);
    send(respBuf, 3 + count * 2 + 2);
}

// FC05 Write Single Coil: 0xFF00 = on, 0x0000 = off (see writeCoil). Any other value is refused,
// so it cannot release a held button by accident.
void ModbusSlave::handleWriteSingleCoil(const uint8_t* req, int reqLen)
{
    if (reqLen < 6) {
        sendException(0x05, 0x03);
        return;
    }

    const int coil = firstNumber(req);
    const uint16_t value = static_cast<uint16_t>((req[4] << 8) | req[5]);

    if (coil < static_cast<int>(modbus::Coil::PushOpen) || coil > static_cast<int>(modbus::Coil::AuxIn)) {
        sendException(0x05, 0x02);
        return;
    }
    if (value != 0xFF00 && value != 0x0000) {
        sendException(0x05, 0x03);
        return;
    }

    writeCoil(coil, value == 0xFF00);

    // Echo request as response (Modbus FC05 standard)
    send(req, reqLen);
}

// FC15 Write Multiple Coils (the Crouzet em4 "RS485 client outputs (bit)" block): bit 1 = on,
// bit 0 = off, for every coil in the block (see writeCoil). Coils 1-11 only.
void ModbusSlave::handleWriteMultipleCoils(const uint8_t* req, int reqLen)
{
    const uint8_t fc = static_cast<uint8_t>(modbus::FunctionCode::WriteMultipleCoils);
    if (reqLen < 9) {
        sendException(fc, 0x03);
        return;
    }

    const int start = firstNumber(req);
    const int count = (req[4] << 8) | req[5];
    const int byteCount = req[6];
    const int last = static_cast<int>(modbus::Coil::AuxIn);

    // Byte count must match the coil count and the bytes must all be in the frame (+ 2 CRC)
    if (count < 1 || byteCount != (count + 7) / 8 || reqLen < 7 + byteCount + 2) {
        sendException(fc, 0x03);
        return;
    }
    if (start < static_cast<int>(modbus::Coil::PushOpen) || start + count > last + 1) {
        sendException(fc, 0x02);
        return;
    }

    for (int i = 0; i < count; i++) {
        writeCoil(start + i, (req[7 + i / 8] & (1 << (i % 8))) != 0);
    }

    // Response: address, FC, start and count (Modbus FC15 standard)
    memcpy(respBuf, req, 6);
    respBuf[0] = slaveId;
    appendCrc(respBuf, 6);
    send(respBuf, 8);
}

// Coils 1-4 are a second contact next to their button on the board: the same level and events,
// on = held, off = released. Writing the same value again changes nothing.
void ModbusSlave::writeCoil(int coil, bool on)
{
    const auto c = static_cast<modbus::Coil>(coil);
    Level level = Level::OpenHeld;
    if (modbus::coilInput(c, level)) {
        if (events.getInput(level, Source::Modbus) != on) {
            ESP_LOGI(TAG, "Coil %d -> %s %s", coil, coilName(coil), on ? "on" : "off");
        }
        events.setInput(level, Source::Modbus, on);
    } else if (c == modbus::Coil::AutoClose) {
        if (on) {
            gate.post(GateCommand::ToggleAutoClose);
            ESP_LOGI(TAG, "Coil %d -> %s", coil, coilName(coil));
        }
    } else if (on) {
        ESP_LOGD(TAG, "Coil %d (%s) not used - ignored", coil, coilName(coil));
    }
}


// FC06 Write Single Register: 100 test register, 120-124 and 126 public settings,
// 200 CLI command (1-9) or 0 to acknowledge. Any other register is not writable.
void ModbusSlave::handleWriteSingleRegister(const uint8_t* req, int reqLen)
{
    if (reqLen < 6) {
        sendException(0x06, 0x03);
        return;
    }

    const int addr = firstNumber(req);
    const uint16_t val = static_cast<uint16_t>((req[4] << 8) | req[5]);
    bool publicChanged = false;

    // Public settings use the same units as the FC04 read.
    switch (static_cast<modbus::Register>(addr)) {
    case modbus::Register::TestRegister:
        testRegister = val;
        ESP_LOGD(TAG, "TestReg[100] <- 0x%04X  (FC04 reads 0x%04X)", val, static_cast<uint16_t>(~val));
        break;
    case modbus::Register::AutoCloseDelay:
        pub.setAutoCloseDelay(val);
        publicChanged = true;
        ESP_LOGI(TAG, "AutoCloseDelay <- %ds", val);
        break;
    case modbus::Register::PedestrianDistance:
        // Stored as float metres; Modbus unit is centimetres
        pub.setPedestrianModeDistance(val / 100.0f);
        publicChanged = true;
        ESP_LOGI(TAG, "PedestrianModeDistance <- %dcm (%.2fm)", val, val / 100.0);
        break;
    case modbus::Register::PassageLightDelay:
        pub.setPassageLightDelay(val);
        publicChanged = true;
        ESP_LOGI(TAG, "PassageLightDelay <- %ds", val);
        break;
    case modbus::Register::BeaconPreWarningTime:
        pub.setBeaconPreWarningTime(val);
        publicChanged = true;
        ESP_LOGI(TAG, "BeaconPreWaringTime <- %ds", val);
        break;
    case modbus::Register::AutoRedirectEnabled:
        ESP_LOGD(TAG, "Addr 124 reserved - echo only");
        break;
    case modbus::Register::GatePassageMeters:
        ESP_LOGD(TAG, "Addr 126 reserved - echo only");
        break;
    case modbus::Register::Cli:
        if (val == static_cast<uint16_t>(modbus::CliCode::None)) {
            cliStatus = modbus::CliStatus::Idle;
            cliCmd = static_cast<uint8_t>(modbus::CliCode::None);
            ESP_LOGI(TAG, "CLI reg 200 cleared (idle)");
        } else if (val >= static_cast<uint16_t>(modbus::CliCode::Status) && val <= static_cast<uint16_t>(modbus::CliCode::Reset)) {
            if (cliStatus == modbus::CliStatus::Pending) {
                ESP_LOGW(TAG, "CLI busy - command %d rejected", val);
                sendException(0x06, 0x04);
                return;
            }
            cliCmd = static_cast<uint8_t>(val);
            cliStatus = modbus::CliStatus::Pending;
            cliRequested = true;
            ESP_LOGI(TAG, "CLI [%d] queued -> '%s'", val, cliCommandName(cliCmd));
        } else {
            sendException(0x06, 0x03);
            return;
        }
        break;
    default:
        sendException(0x06, 0x02);   // not writable (125 StopCount is read only)
        return;
    }

    // Persist to flash if a setting was changed
    if (publicChanged) {
        store.savePublic(pub);
    }

    send(req, reqLen);
}

// One readable line for every CRC-correct request addressed to this slave, e.g.
//   [MB RX] FC04 InputReg     addr=1 cnt=22
//   [MB RX] FC05 Coil=3 ON  (Push Open Stop Close)
//   [MB RX] FC06 addr=200 val=0x0008 CLI-8(version)
void ModbusSlave::logFrame(const uint8_t* buf, int len)
{
    if (len < 4) {
        return;
    }

    const uint8_t fc = buf[1];
    const int addr = (len >= 6) ? firstNumber(buf) : -1;   // the number, not the wire address
    const int param = (len >= 6) ? ((buf[4] << 8) | buf[5]) : -1;

    switch (static_cast<modbus::FunctionCode>(fc)) {
    case modbus::FunctionCode::ReadCoils:
        ESP_LOGD(TAG, "[MB RX] FC01 Coils        addr=%d cnt=%d", addr, param);
        break;
    case modbus::FunctionCode::ReadDiscreteInputs:
        ESP_LOGD(TAG, "[MB RX] FC02 DiscreteIn   addr=%d cnt=%d", addr, param);
        break;
    case modbus::FunctionCode::ReadHoldingRegisters:
        ESP_LOGD(TAG, "[MB RX] FC03 Holding      addr=%d cnt=%d", addr, param);
        break;
    case modbus::FunctionCode::ReadInputRegisters:
        ESP_LOGD(TAG, "[MB RX] FC04 InputReg     addr=%d cnt=%d", addr, param);
        break;
    case modbus::FunctionCode::WriteSingleCoil: {
        const bool on = (param == 0xFF00);
        ESP_LOGD(TAG, "[MB RX] FC05 Coil=%d %s (%s)", addr, on ? "ON " : "OFF", coilName(addr));
        break;
    }
    case modbus::FunctionCode::WriteSingleRegister: {
        char detail[40] = "";
        const auto reg = static_cast<modbus::Register>(addr);
        if (reg == modbus::Register::TestRegister) {
            snprintf(detail, sizeof(detail), "TestReg");
        } else if (reg == modbus::Register::Cli && param == static_cast<int>(modbus::CliCode::None)) {
            snprintf(detail, sizeof(detail), "CLI-clear");
        } else if (reg == modbus::Register::Cli) {
            snprintf(detail, sizeof(detail), "CLI-%d(%s)", param, cliCommandName(static_cast<uint8_t>(param)));
        }
        ESP_LOGD(TAG, "[MB RX] FC06 addr=%d val=0x%04X %s", addr, param, detail);
        break;
    }
    case modbus::FunctionCode::WriteMultipleCoils:
        ESP_LOGD(TAG, "[MB RX] FC15 Coils        addr=%d cnt=%d", addr, param);
        break;
    default:
        ESP_LOGD(TAG, "[MB RX] FC%02X UNKNOWN addr=%d param=%d", fc, addr, param);
        break;
    }
}

const char* ModbusSlave::coilName(int coil)
{
    const auto c = static_cast<modbus::Coil>(coil);
    switch (c) {
    case modbus::Coil::PushOpen: return "Push Open";
    case modbus::Coil::PushClose: return "Push Close";
    case modbus::Coil::PushOsc: return "Push Open Stop Close";
    case modbus::Coil::Pedestrian: return "Pedestrian";
    case modbus::Coil::AutoClose: return "Autoclose";
    case modbus::Coil::Learn: return "Learn";
    case modbus::Coil::AuxIn: return "Aux In";
    default: return c >= modbus::Coil::ReservedFirst && c <= modbus::Coil::ReservedLast ? "reserved" : "?";
    }
}

const char* ModbusSlave::cliCommandName(uint8_t code)
{
    switch (static_cast<modbus::CliCode>(code)) {
    case modbus::CliCode::Status: return "status";
    case modbus::CliCode::Gpio: return "gpio";
    case modbus::CliCode::Errors: return "errors";
    case modbus::CliCode::Clear: return "clear";
    case modbus::CliCode::Counters: return "counters";
    case modbus::CliCode::Cell: return "cell";
    case modbus::CliCode::Mqtt: return "mqtt";
    case modbus::CliCode::Version: return "version";
    case modbus::CliCode::Reset: return "reset";
    default: return "unknown";
    }
}

// RS485 transmit. The UART raises DE while it sends (RS485 half-duplex mode).
void ModbusSlave::send(const uint8_t* data, int length)
{
    if (!active) {
        return;
    }

    if (uart_write_bytes(kUart, data, length) < 0) {
        ESP_LOGW(TAG, "UART write failed");
    }
    // Wait until the last stop bit is out; the UART drops DE itself (RS485 half duplex).
    if (uart_wait_tx_done(kUart, pdMS_TO_TICKS(kTxDoneTimeoutMs)) != ESP_OK) {
        ESP_LOGW(TAG, "UART send timeout");
    }

    discardInput(uartEvents);   // drop anything received meanwhile
}

void ModbusSlave::sendException(uint8_t fc, uint8_t exceptionCode)
{
    uint8_t resp[5];
    resp[0] = slaveId;
    resp[1] = static_cast<uint8_t>(fc | 0x80);
    resp[2] = exceptionCode;
    appendCrc(resp, 3);
    send(resp, 5);
}
