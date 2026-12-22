#ifndef MOTOR_CONTROL_MOTION_H
#define MOTOR_CONTROL_MOTION_H

#include <cstdint>

#include "motor_control/move_trace.h"
#include "motor_control/ramp_generator.h"
#include "signals/signals.h"

class Motor;
class Counter;
class Io;
class AdvancedSettings;
enum class Direction : uint8_t;

/**
 * @brief Moves the motor: position, speed zones, ramp, torque zone and trace.
 *        The gate starts and stops it, reads the encoder and calls tick() on every pass while it moves.
 */
class Motion {
public:
    /**
     * @brief How to drive, picked from the gate state: speed zones while opening or closing,
     *        the teach speed in teach, a fixed slow speed in any other state.
     */
    enum class Profile : uint8_t { Teach, Opening, Closing, Slow };

    /**
     * @brief start(): no target, run until the gate stops it (limit switch, safety, ...).
     */
    static constexpr int64_t kNoTarget = INT64_MIN;

    Motion(Motor& motor, Counter& counter, const Io& io, const AdvancedSettings& adv, Events& events);

    /**
     * @brief Start moving and the 10 ms beat; target is the pedestrian position (slow down before it)
     *        or kNoTarget. Does nothing when already moving.
     */
    void start(Direction direction, Profile profile, int64_t target = kNoTarget);
    /**
     * @brief Stop the motor and the beat; hard also flips the direction output (force stop).
     */
    void stop(bool hard = false);
    /**
     * @brief One beat while moving: set speed and torque, step the ramp, record the trace.
     */
    void tick();
    /**
     * @brief Read the encoder: the rpm and/or the position and the actual direction
     *        (encoder part of the old UpdatePositionAndRpm).
     * @return the rpm
     */
    int readEncoder(bool updateRpm = true, bool updatePosition = true);

    /**
     * @brief Change the pedestrian position while moving (pedestrian pressed), or kNoTarget.
     */
    void setTarget(int64_t target);
    /**
     * @brief Set the position, e.g. 0 at LSC or the open position at LSO.
     */
    void setPosition(int64_t position);
    /**
     * @brief The position may be off (power cut while moving): slow down earlier on both sides,
     *        until a limit switch gives the exact position again.
     */
    void setPositionUncertain(bool uncertain);
    bool isPositionUncertain() const;
    /**
     * @brief The taught open position; the slow zone near open is measured from it.
     */
    void setOpenPosition(int64_t openPosition);

    int64_t getPosition() const;      ///< pulses, 0 = closed
    float getRpm() const;
    bool getMoving() const;
    /**
     * @brief Actual direction: the direction pin when wired, else the sign of the last encoder count.
     */
    bool getOpening() const;
    const MoveTrace& getTrace() const;

private:
    static constexpr uint32_t kTickMs = 10;        ///< time between two beats
    static constexpr int64_t kUncertainMargin = 160;   ///< pulses to slow down earlier while the position is uncertain

    /**
     * @brief Pick speed and torque for the profile and position: ramp up, slow down near the end,
     *        low torque zone near closed (was GateController::setMotorSpeed).
     */
    void updateSpeed();

    Motor& motor;
    Counter& counter;
    const Io& io;
    const AdvancedSettings& adv;
    Events& events;                    ///< limit switch levels for the trace
    SpeedRamp ramp;
    MoveTrace trace;
    EventTimer tickTimer;              ///< repeating, sets Event::Tick while moving

    Profile profile = Profile::Slow;
    bool moving = false;
    bool opening = false;              ///< actual direction from the quadrature encoder
    int64_t position = 0;
    bool positionUncertain = false;
    int64_t openPosition = 0;
    int64_t target = kNoTarget;
    float rpm = 0.0f;
    int64_t lastReadMs = 0;
    Profile lastProfile = Profile::Teach;   ///< profile of the last updateSpeed() (kept across stops)
    int64_t safetyZoneStartMs = -1;    ///< start of the 1.5 s full torque in the zone, -1 = not running
    bool loggedLowSpeedClosing = false;
    bool loggedLowSpeedOpening = false;
};

#endif // MOTOR_CONTROL_MOTION_H
