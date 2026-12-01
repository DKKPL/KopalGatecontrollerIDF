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
    : motor(motor), counter(counter), io(io), adv(adv), ramp(motor), tickTimer(events, Event::Tick)
{
}

void Motion::start(Direction direction, Profile profile, int64_t target)
{
    if (moving) {
        return;
    }
    // Created on first use (quadrature: Hall A + B, else Hall A only).
    if (!counter.isStarted()) {
        counter.begin(adv.getUseQuadratureEncoder());
    }

    this->profile = profile;
    this->target = target;
    closing = direction == Direction::Close;
    ramp.clear();   // every movement starts from a clean ramp
    trace.reset();
    loggedLowSpeed = false;
    lastReadMs = nowMs();

    // A close that starts in the torque zone gets full torque for a moment to get the gate going.
    zoneStartMs = (profile == Profile::Normal && closing && inTorqueZone()) ? nowMs() : -1;

    motor.setDirection(direction);
    updateSpeed();
    updateTorque();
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

void Motion::setOpenPosition(int64_t openPosition)
{
    this->openPosition = openPosition;
}

void Motion::setTarget(int64_t target)
{
    this->target = target;
}

bool Motion::getOpening() const
{
    // Direction pin (only wired without the quadrature encoder): high = opening.
    if (io.hasFeedbackDirection()) {
        return io.isHigh(Input::FeedbackDirection);
    }
    return opening;
}
