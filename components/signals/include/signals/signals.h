#ifndef SIGNALS_SIGNALS_H
#define SIGNALS_SIGNALS_H

#include <atomic>
#include <cstdint>
#include <mutex>

struct EventGroupDef_t;   // FreeRTOS EventGroupHandle_t, kept out of this header
struct esp_timer;         // esp_timer_handle_t, kept out of this header

/**
 * @brief Something that happened. It is latched: it stays set until its handler clears it with
 *        Events::clear(); the gate state functions read it with isSet().
 */
enum class Event : uint8_t {
    Open,                    ///< open asked: Open button pressed, Modbus coil 1, or Open held during a wait (bLatchedOpenPressed)
    Close,                   ///< close asked: Close button pressed, Modbus coil 2, or Close held during a wait (bLatchedClosePressed)
    Osc,                     ///< open-stop-close pressed: button or Modbus coil 3 (bLatchedOSCPressed)
    Pedestrian,              ///< Pedestrian pressed: button or Modbus coil 4 (bPedestrianPressed / bLatchedPedestrianPressed)
    OpenReleased,            ///< Open released: the button and Modbus coil 1 are both off
    PedestrianReleased,      ///< Pedestrian released: the button and Modbus coil 4 are both off
    AutoCloseSwitchChanged,  ///< auto-close switch turned on or off
    AutoCloseToggle,         ///< Modbus coil 9: toggle auto-close
    LsoChanged,              ///< limit switch open reached or left
    LscChanged,              ///< limit switch closed reached or left
    PhotocellChanged,        ///< photocell triggered or clear again
    SafetyEdgeChanged,       ///< safety edge triggered or clear again
    TorqueLimitChanged,      ///< driver torque alarm on or off
    Learn,                   ///< Learn (reset) button pressed
    AuxInChanged,            ///< aux input turned on or off
    WifiSwitchChanged,       ///< Wi-Fi switch turned on or off
    Timer,                   ///< an EventTimer ran out; ask each timer isDue()
    Tick,                    ///< motion beat (every 10 ms while the motor runs)
    ApplySettings,           ///< web saved the settings: re-apply USE_MOTOR_DISABLE
    None,                    ///< no event; set() ignores it. Keep it last.
};

/**
 * @brief How an input is now: on while any Source has it on (Events::setInput()). Anyone may read it.
 */
enum class Level : uint8_t {
    OpenHeld,         ///< Open held: button or Modbus coil 1
    CloseHeld,        ///< Close held: button or Modbus coil 2
    OscHeld,          ///< open-stop-close held: button or Modbus coil 3
    PedestrianHeld,   ///< Pedestrian held: button or Modbus coil 4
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
 * @brief Who reports an input. The sources are contacts in parallel: the input is on while any of them is on.
 */
enum class Source : uint8_t {
    Io,       ///< the pin on the board (after settling)
    Modbus,   ///< Modbus coils 1-4 (FC05/FC15)
    Count,    ///< number of sources. Keep it last.
};

/**
 * @brief All event bits, for Events::wait().
 */
constexpr uint32_t kAllEvents = (1u << static_cast<uint8_t>(Event::None)) - 1;

static_assert(static_cast<uint8_t>(Event::None) <= 24, "a FreeRTOS event group holds 24 events at most");

/**
 * @brief The levels and events shared by Io, Modbus, the timers and the gate. One instance, made in main.cpp.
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
     * @brief Clear every event in mask (Events::bit() values).
     */
    void clearMask(uint32_t mask);
    /**
     * @brief Whether an event is set, without clearing it.
     */
    bool isSet(Event event) const;
    /**
     * @brief All events that are set now.
     */
    uint32_t get() const;
    /**
     * @brief Sleep until one of the events in mask is set, or the timeout ends. The events stay set.
     * @return the events in mask that are set (normally 0 after a timeout)
     */
    uint32_t wait(uint32_t mask, uint32_t timeoutMs = kWaitForever);
    /**
     * @brief Bit of one event, to build the mask for wait().
     */
    static uint32_t bit(Event event);

    /**
     * @brief Report an input from one source. When the input turns on or off, its level changes and its
     *        event is set: the same events for every source.
     */
    void setInput(Level level, Source source, bool on);
    /**
     * @brief Startup: report an input from one source without setting its event.
     */
    void initInput(Level level, Source source, bool on);
    /**
     * @brief The input as one source reports it, e.g. only the pin.
     */
    bool getInput(Level level, Source source) const;

    /**
     * @brief Level of an input now: true when on (button held, switch on, safety triggered, ...).
     */
    bool getLevel(Level level) const;

private:
    /**
     * @brief Store the input of one source and update the level. The caller holds inputMu.
     * @return true when the level changed
     */
    bool storeInput(Level level, Source source, bool on);
    /**
     * @brief Write the level of an input; only storeInput() calls this.
     */
    void setLevel(Level level, bool on);

    EventGroupDef_t* group = nullptr;   ///< one bit per Event
    std::atomic<uint32_t> levels{0};    ///< one bit per Level: any source on
    std::atomic<uint32_t> inputs[static_cast<uint8_t>(Source::Count)]{};   ///< one bit per Level, per source
    std::mutex inputMu;                 ///< Io and Modbus report from different tasks
};

/**
 * @brief Timer: when it runs out it is due and sets its event (Event::Timer by default). Use it from one task.
 */
class EventTimer {
public:
    /**
     * @brief events: where the event is set. The esp_timer is created on the first start.
     */
    explicit EventTimer(Events& events, Event event = Event::Timer);

    /**
     * @brief Start (or restart) the timer once; it is no longer due.
     */
    void start(uint32_t ms);
    /**
     * @brief Start (or restart) the timer so it runs out every ms, until stop().
     */
    void startPeriodic(uint32_t ms);
    /**
     * @brief Stop the timer; it is no longer due.
     */
    void stop();
    /**
     * @brief The timer ran out and was not started or stopped since.
     */
    bool isDue() const;
    /**
     * @brief The timer is counting.
     */
    bool isRunning() const;

private:
    /**
     * @brief Create the esp_timer if needed, stop it and clear due.
     * @return false when the timer could not be created
     */
    bool prepare();
    /**
     * @brief esp_timer callback: mark due and set the event.
     */
    static void onExpired(void* arg);

    Events& events;
    Event event;                 ///< set when the timer runs out
    esp_timer* timer = nullptr;
    std::atomic<bool> due{false};
};

#endif // SIGNALS_SIGNALS_H
