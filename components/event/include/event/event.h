#ifndef EVENT_EVENT_H
#define EVENT_EVENT_H

#include <atomic>
#include <cstdint>

struct EventGroupDef_t;   // FreeRTOS EventGroupHandle_t, kept out of this header

/**
 * @brief Something that happened. Set by Io (later also Modbus, motion, timers), cleared by its
 *        handler with Events::clear().
 */
enum class Event : uint8_t {
    Open,                    ///< Open pressed (button, later also Modbus coil 1)
    Close,                   ///< Close pressed (button, later also Modbus coil 2)
    Osc,                     ///< open-stop-close pressed (button, later also Modbus coil 3)
    Pedestrian,              ///< Pedestrian pressed (button, later also Modbus coil 4)
    OpenReleased,            ///< Open button released
    PedestrianReleased,      ///< Pedestrian button released
    AutoCloseSwitchChanged,  ///< auto-close switch turned on or off
    AutoCloseToggle,         ///< Modbus coil 9: toggle auto-close (set by Modbus in step 4)
    LsoChanged,              ///< limit switch open reached or left
    LscChanged,              ///< limit switch closed reached or left
    PhotocellChanged,        ///< photocell triggered or clear again
    SafetyEdgeChanged,       ///< safety edge triggered or clear again
    TorqueLimitChanged,      ///< driver torque alarm on or off
    Learn,                   ///< Learn (reset) button pressed
    AuxInChanged,            ///< aux input turned on or off
    WifiSwitchChanged,       ///< Wi-Fi switch turned on or off
    Remote,                  ///< a Modbus or web command waits in the gate queue
    None,                    ///< no event; set() ignores it. Keep it last.
};

/**
 * @brief How an input is now. Only Io sets and clears a latch; anyone may read it.
 */
enum class Latch : uint8_t {
    OpenHeld,         ///< Open button held
    CloseHeld,        ///< Close button held
    OscHeld,          ///< open-stop-close button held
    PedestrianHeld,   ///< Pedestrian button held
    AutoCloseSwitch,  ///< auto-close switch on
    Lso,              ///< limit switch open reached
    Lsc,              ///< limit switch closed reached
    Photocell,        ///< photocell triggered
    SafetyEdge,       ///< safety edge triggered
    TorqueLimit,      ///< driver torque alarm on
    LearnHeld,        ///< Learn (reset) button held
    AuxIn,            ///< aux input on
    WifiSwitch,       ///< Wi-Fi switch on
};

/**
 * @brief All event bits, for Events::wait().
 */
constexpr uint32_t kAllEvents = (1u << static_cast<uint8_t>(Event::None)) - 1;

static_assert(static_cast<uint8_t>(Event::None) <= 24, "a FreeRTOS event group holds 24 events at most");

/**
 * @brief The events and latches shared by Io, Modbus and the gate. One instance, made in main.cpp.
 */
class Events {
public:
    /**
     * @brief wait() timeout that never ends.
     */
    static constexpr uint32_t kWaitForever = UINT32_MAX;

    /**
     * @brief Create the event group; call before Io::begin().
     */
    void begin();

    /**
     * @brief Set an event; it stays set until its handler clears it. Event::None is ignored.
     */
    void set(Event event);
    /**
     * @brief Clear an event for its handler.
     * @return true when it was set
     */
    bool clear(Event event);
    /**
     * @brief Sleep until one of the events in mask is set, or the timeout ends.
     *        clear = false: the events stay set, and the handler must clear() each one it handles,
     *        or wait() returns at once again. clear = true: the returned events are cleared.
     * @return the events in mask that are set (normally 0 after a timeout)
     */
    uint32_t wait(uint32_t mask, uint32_t timeoutMs = kWaitForever, bool clear = false);
    /**
     * @brief Bit of one event, to build the mask for wait().
     */
    static uint32_t bit(Event event);

    /**
     * @brief Turn a latch on or off; only Io calls this.
     */
    void setLatch(Latch latch, bool on);
    /**
     * @brief Whether a latch is on now (button held, switch on, safety triggered, ...).
     */
    bool isLatched(Latch latch) const;

private:
    EventGroupDef_t* group = nullptr;   ///< one bit per Event
    std::atomic<uint32_t> latches{0};   ///< one bit per Latch
};

#endif // EVENT_EVENT_H
