#include "motor_control/motion.h"

#include <cmath>

#include "config/advanced_settings.h"
#include "esp_log.h"
#include "hal_counter/hal_counter.h"
#include "hal_io/hal_io.h"
#include "hal_motor/hal_motor.h"
#include "motor_control/time_util.h"

static const char* TAG = "motion";

Motion::Motion(Motor& motor, Counter& counter, const Io& io, const AdvancedSettings& adv, Events& events)
    : motor(motor), counter(counter), io(io), adv(adv), events(events), ramp(motor), tickTimer(events, Event::Tick)
{
}

void Motion::start(Direction direction, Profile profile, int64_t target)
{
    if (moving) {
        return;
    }

    this->profile = profile;
    this->target = target;
    ramp.clear();   // every movement starts from a clean ramp
    trace.reset();
    loggedLowSpeedClosing = false;
    loggedLowSpeedOpening = false;

    motor.setDirection(direction);
    updateSpeed();
    motor.setRun(true);
    moving = true;
    tickTimer.startPeriodic(kTickMs);
}

void Motion::stop(bool hard)
{
    // Always drop the ramp and the beat, even when not moving.
    ramp.clear();
    tickTimer.stop();

    if (!moving) {
        return;
    }
    motor.setRun(false);
    motor.setSpeed(0.0f);
    motor.setTorque(adv.getTqSfty());
    if (hard) {
        motor.toggleDirection();
    }
    moving = false;
}

bool Motion::getMoving() const
{
    return moving;
}

void Motion::setPosition(int64_t position)
{
    this->position = position;
}

int64_t Motion::getPosition() const
{
    return position;
}

void Motion::setPositionUncertain(bool uncertain)
{
    positionUncertain = uncertain;
}

bool Motion::isPositionUncertain() const
{
    return positionUncertain;
}

void Motion::setOpenPosition(int64_t openPosition)
{
    this->openPosition = openPosition;
}

void Motion::setTarget(int64_t target)
{
    this->target = target;
}

int Motion::readEncoder(bool updateRpm, bool updatePosition)
{
    // Created on first use (quadrature: Hall A + B, else Hall A only).
    if (!counter.isStarted()) {
        counter.begin(adv.getUseQuadratureEncoder());
    }

    // Read the count and set it back to 0.
    const int32_t actualCount = counter.takeCount();

    const int64_t now = nowMs();
    if (updateRpm) {
        const int64_t dtMs = now - lastReadMs;
        if (dtMs > 0 && adv.getEncPpr() > 0.0f) {   // EncPpr 0 (an old saved value) would give infinity
            const float rotationsPerMs = static_cast<float>(actualCount) / adv.getEncPpr() / static_cast<float>(dtMs);
            rpm = std::fabs(rotationsPerMs * 60.0f * 1000.0f);
        }
    }
    lastReadMs = now;

    if (updatePosition) {
        if (adv.getUseQuadratureEncoder()) {
            // Signed count: positive = opening, negative = closing.
            const int64_t delta = adv.getInvertEncoderCount() ? -actualCount : actualCount;
            position += delta;

            // Keep the direction in sync (no feedback pin in quadrature mode).
            if (delta > 0) {
                opening = true;
            } else if (delta < 0) {
                opening = false;
            }
        } else {
            // Single pulse: direction comes from the feedback pin.
            const bool effectiveDirection = getOpening() ^ adv.getInvertEncoderCount();
            if (effectiveDirection) {
                position += actualCount;
            } else {
                position -= actualCount;
            }
        }
    }

    return static_cast<int>(rpm);
}

void Motion::updateSpeed()
{
    const bool pedestrianMode = target != kNoTarget;
    const int64_t margin = positionUncertain ? kUncertainMargin : 0;

    switch (profile) {
    case Profile::Teach:
        // Teach / homing: slow teach speed and the low safety torque.
        motor.setSpeed(static_cast<float>(adv.getSpdTch()));
        motor.setTorque(adv.getTqSfty());
        break;

    case Profile::Opening:
        // Near the end (APP_O pulses before fully open, or before the pedestrian position): slow down.
        // Otherwise: ramp up to the fast opening speed.
        if (position >= openPosition - adv.getAppOPulses() - margin ||
            (pedestrianMode && position >= target - adv.getAppOPulses())) {
            if (!loggedLowSpeedOpening) {
                loggedLowSpeedOpening = true;
                ESP_LOGI(TAG, "[SPEED] Opening low speed activated: counterTotal=%lld, APP_O_Pulses=%d, POS_O=%lld",
                         static_cast<long long>(position), adv.getAppOPulses(),
                         static_cast<long long>(openPosition));
            }
            ramp.tryStartDown(adv.getSpdLoO(), adv.getDecO());
        } else {
            ramp.tryStartUp(adv.getSpdHiO(), adv.getAccO());
        }
        motor.setTorque(adv.getTqOps());   // opening always uses normal torque
        break;

    case Profile::Closing:
        // Near the end (APP_C pulses before fully closed, or before the pedestrian position): slow down.
        // Otherwise: ramp up to the fast closing speed.
        if (position <= adv.getAppCPulses() + margin ||
            (pedestrianMode && position <= target + adv.getAppCPulses())) {
            if (!loggedLowSpeedClosing) {
                loggedLowSpeedClosing = true;
                ESP_LOGI(TAG, "[SPEED] Closing low speed activated: counterTotal=%lld, APP_C_Pulses=%d",
                         static_cast<long long>(position), adv.getAppCPulses());
            }
            ramp.tryStartDown(adv.getSpdLoC(), adv.getDecC());
        } else {
            ramp.tryStartUp(adv.getSpdHiC(), adv.getAccC());
        }

        // Torque safety zone near closed (between TQ_STFY_ZONE_STOP and _STRT): low torque, so the gate pushes softly.
        if (position <= adv.getTqSftyZoneStrtPulses() + margin && position >= adv.getTqSftyZoneStopPulses() - margin) {
            if (lastProfile != Profile::Closing) {
                // The close starts inside the zone: normal torque for 1.5 s to get the gate moving.
                motor.setTorque(adv.getTqOps());
                safetyZoneStartMs = nowMs();   // sftyZoneStopWatch.Restart()
            } else if (safetyZoneStartMs >= 0 && nowMs() - safetyZoneStartMs <= 1500) {
                // Still within those 1.5 s: keep normal torque.
                motor.setTorque(adv.getTqOps());
            } else {
                // Entered the zone while moving, or the 1.5 s are over: low safety torque.
                motor.setTorque(adv.getTqSfty());
                safetyZoneStartMs = -1;        // Stop() + Reset()
            }
        } else {
            motor.setTorque(adv.getTqOps());   // outside the zone: normal torque
        }
        break;

    default:
        // Any other step: fixed slow speed and the low safety torque.
        motor.setSpeed(0.41176f);
        motor.setTorque(adv.getTqSfty());
        break;
    }

    lastProfile = profile;   // lets the next call see whether a close just started
}

void Motion::tick()
{
    if (!moving) {
        return;
    }
    updateSpeed();
    ramp.tick();

    if (trace.due()) {
        const char traceDir = profile == Profile::Closing ? 'C'
                            : profile == Profile::Opening ? 'O' : '?';
        const char traceRamp = ramp.rampingDown() ? 'D' : (ramp.rampingUp() ? 'U' : '-');
        trace.record(position, motor.getSpeed(), rpm, traceDir, traceRamp,
                     events.getLevel(Level::Lso), events.getLevel(Level::Lsc));
    }
}

const MoveTrace& Motion::getTrace() const
{
    return trace;
}

float Motion::getRpm() const
{
    return rpm;
}

bool Motion::getOpening() const
{
    // Direction pin (only wired without the quadrature encoder): high = opening.
    if (io.hasFeedbackDirection()) {
        return io.getFeedbackDirectionHigh();
    }
    return opening;
}
