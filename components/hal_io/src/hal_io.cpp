#include "hal_io/hal_io.h"

#include "board/pins.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "signals/signals.h"

// Open one pin as input, with or without the internal pull-up.
static void openInput(gpio_num_t pin, bool pullUp)
{
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = pullUp ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

// Open one pin as output and set it low.
static void openOutput(gpio_num_t pin)
{
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.mode = GPIO_MODE_OUTPUT;
    cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&cfg));
    gpio_set_level(pin, 0);
}

// The GPIO behind each output.
static gpio_num_t outputPin(Output output)
{
    switch (output) {
    case Output::PassageLight: return pins::kPassageLight;
    case Output::Flash:        return pins::kFlash;
    case Output::Lock:         return pins::kLock;
    case Output::AuxOut:       return pins::kAuxOut;
    case Output::UserLed:      return pins::kUserLed;
    }
    return GPIO_NUM_NC;
}

// An input with an interrupt (all except the direction pin, which is Hall B of the encoder).
// When its pin has settled at a new level: set the level, set the event.
struct Trigger {
    gpio_num_t pin;
    bool pullUp;         // internal pull-up on
    bool activeLow;      // pressed / reached / triggered = low
    uint8_t settleMs;    // wait this long after an edge before reading the pin
    Level level;
    Event onActive;      // pressed / reached / triggered
    Event onInactive;    // released / left / clear; Event::None = nothing
    esp_timer_handle_t timer = nullptr;   // settle timer, made in Io::begin()
};

// LSC/LSO have the pull-up: no gate = high. The Wi-Fi switch needs it too: floating, it reads
// noise, which switched Wi-Fi off and rebooted the device mid-session.
static Trigger triggers[] = {
    // pin              pullUp activeLow settle level                   onActive                        onInactive
    {pins::kLsc,         true,  false, 5,  Level::Lsc,             Event::LscChanged,             Event::LscChanged},
    {pins::kLso,         true,  false, 5,  Level::Lso,             Event::LsoChanged,             Event::LsoChanged},
    {pins::kPhotocell,   false, false, 5,  Level::Photocell,       Event::PhotocellChanged,       Event::PhotocellChanged},
    {pins::kSafetyEdge,  false, true,  5,  Level::SafetyEdge,      Event::SafetyEdgeChanged,      Event::SafetyEdgeChanged},
    {pins::kTorqueLimit, false, false, 5,  Level::TorqueLimit,     Event::TorqueLimitChanged,     Event::TorqueLimitChanged},
    {pins::kOsc,         false, true,  40, Level::OscHeld,         Event::Osc,                    Event::None},
    {pins::kClose,       false, true,  40, Level::CloseHeld,       Event::Close,                  Event::None},
    {pins::kOpen,        false, true,  40, Level::OpenHeld,        Event::Open,                   Event::OpenReleased},
    {pins::kPedestrian,  false, true,  40, Level::PedestrianHeld,  Event::Pedestrian,             Event::PedestrianReleased},
    {pins::kAutoClose,   false, true,  40, Level::AutoCloseSwitch, Event::AutoCloseSwitchChanged, Event::AutoCloseSwitchChanged},
    {pins::kReset,       false, true,  40, Level::LearnHeld,       Event::Learn,                  Event::None},
    {pins::kAuxIn,       false, true,  40, Level::AuxIn,           Event::AuxInChanged,           Event::AuxInChanged},
    {pins::kWifi,        true,  true,  40, Level::WifiSwitch,      Event::WifiSwitchChanged,      Event::WifiSwitchChanged},
};

static Events* gateEvents = nullptr;   // set by Io::begin()

static bool isActive(const Trigger& t)
{
    return (gpio_get_level(t.pin) == 0) == t.activeLow;
}

// Interrupt: ignore the bouncing, read the pin once it has settled.
static void onEdge(void* arg)
{
    Trigger& t = *static_cast<Trigger*>(arg);
    gpio_intr_disable(t.pin);
    if (esp_timer_start_once(t.timer, t.settleMs * 1000) != ESP_OK) {
        gpio_intr_enable(t.pin);   // no settle round coming: keep the pin alive
    }
}

// Pin settled: if it changed, set the level and the event.
static void onSettled(void* arg)
{
    Trigger& t = *static_cast<Trigger*>(arg);
    gpio_intr_enable(t.pin);
    const bool active = isActive(t);
    if (active != gateEvents->getLevel(t.level)) {
        gateEvents->setLevel(t.level, active);
        gateEvents->set(active ? t.onActive : t.onInactive);
    }
}

void Io::begin(bool useQuadratureEncoder, Events& events)
{
    // Inputs first: by the time their levels are read below, the pull-ups have settled.
    for (const Trigger& t : triggers) {
        openInput(t.pin, t.pullUp);
    }

    // Outputs, all low.
    openOutput(pins::kFlash);
    openOutput(pins::kPassageLight);
    openOutput(pins::kLock);
    openOutput(pins::kAuxOut);
    openOutput(pins::kUserLed);

    // Direction feedback; with the quadrature encoder this pin is Hall B.
    feedbackDirection = !useQuadratureEncoder;
    if (feedbackDirection) {
        openInput(pins::kFeedbackDirection, false);
    }

    // Inputs in triggers: level as they are now, then an interrupt on every edge.
    gateEvents = &events;
    gpio_install_isr_service(0);
    for (Trigger& t : triggers) {
        events.setLevel(t.level, isActive(t));
        esp_timer_create_args_t timer = {};
        timer.callback = &onSettled;
        timer.arg = &t;
        ESP_ERROR_CHECK(esp_timer_create(&timer, &t.timer));
        gpio_set_intr_type(t.pin, GPIO_INTR_ANYEDGE);
        ESP_ERROR_CHECK(gpio_isr_handler_add(t.pin, &onEdge, &t));   // also enables the interrupt
        onEdge(&t);   // one settle round now: catches a change before the interrupt was attached
    }
}

bool Io::getFeedbackDirectionHigh() const
{
    return gpio_get_level(pins::kFeedbackDirection) == 1;
}

bool Io::getWifiSwitchHigh() const
{
    return gpio_get_level(pins::kWifi) == 1;
}

bool Io::hasFeedbackDirection() const
{
    return feedbackDirection;
}

void Io::write(Output output, bool high)
{
    gpio_set_level(outputPin(output), high ? 1 : 0);
}


