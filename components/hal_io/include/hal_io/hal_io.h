#ifndef HAL_IO_H
#define HAL_IO_H

#include <cstdint>

class Events;

/**
 * @brief A digital output of the controller board.
 */
enum class Output : uint8_t {
    PassageLight,  ///< was _passageLightOut
    Flash,         ///< beacon (was _flashPinOut)
    Lock,          ///< was _lockPinOut
    AuxOut,        ///< was _AuxPinOut
    UserLed,       ///< was _UserLedPinOut
};

/**
 * @brief The digital inputs and outputs of the board (was the GpioPin fields in Program).
 */
class Io {
public:
    /**
     * @brief Open every input and output pin; outputs start low (was SetDefaultGPIOStateCode).
     *        The gate inputs then set their latch and event in events (call events.begin() first).
     * @param useQuadratureEncoder true: the direction feedback pin belongs to the encoder and stays closed
     */
    void begin(bool useQuadratureEncoder, Events& events);

    /**
     * @brief Read the direction feedback pin now; high = opening (was _feedbackDirectionPinIn.Read()).
     */
    bool getFeedbackDirectionHigh() const;

    /**
     * @brief Read the Wi-Fi switch pin now; low = switch on (was _wifiPinIn.Read()).
     */
    bool getWifiSwitchHigh() const;

    /**
     * @brief Set an output high or low (was _XxxPinOut.Write).
     */
    void write(Output output, bool high);

    /**
     * @brief Whether the direction feedback pin is in use (was _feedbackDirectionPinIn != null).
     */
    bool hasFeedbackDirection() const;

private:
    bool feedbackDirection = false;   ///< true when begin() opened the direction feedback pin
};

#endif // HAL_IO_H
