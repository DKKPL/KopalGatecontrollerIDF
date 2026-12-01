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
 *        The gate starts and stops it; tick() runs on every Event::Tick while it moves.
 */
class Motion {
public:
    /**
     * @brief How to drive: Normal uses the speed zones, Teach the slow teach speed.
     */
    enum class Profile : uint8_t { Normal, Teach };

    /**
     * @brief start(): no target, run until the gate stops it (limit switch, safety, ...).
     */
    static constexpr int64_t kNoTarget = INT64_MIN;

    Motion(Motor& motor, Counter& counter, const Io& io, const AdvancedSettings& adv, Events& events);

    /**
     * @brief Start moving and the 10 ms beat; target is where to stop early (pedestrian) or kNoTarget.
     *        Does nothing when already moving.
     */
    void start(Direction direction, Profile profile, int64_t target = kNoTarget);
    /**
     * @brief Stop the motor and the beat; hard also flips the direction output (force stop).
     */
    void stop(bool hard = false);
    /**
     * @brief One beat: read the encoder, set speed and torque, step the ramp, record the trace.
     * @return true when the target was just reached
     */
    bool tick();

    /**
     * @brief Change where to stop early while moving (pedestrian pressed), or kNoTarget.
     */
    void setTarget(int64_t target);
    /**
     * @brief Set the position, e.g. 0 at LSC or the open position at LSO.
     */
    void setPosition(int64_t position);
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
    static constexpr int64_t kZoneBoostMs = 1500;  ///< full torque when a close starts in the torque zone

    /**
     * @brief Read the encoder: position, rpm and (quadrature) the actual direction (was UpdatePositionAndRpm).
     */
    void readEncoder();
    /**
     * @brief Slow down near the end or the target, else ramp up (was SetMotorSpeed).
     */
    void updateSpeed();
    /**
     * @brief Closing in the torque zone near closed: low torque, after a short boost when the close starts there.
     */
    void updateTorque();
    /**
     * @brief True when the position is in the torque zone near closed.
     */
    bool inTorqueZone() const;
    /**
     * @brief True when the position passed the target in the moving direction.
     */
    bool targetReached() const;

    Motor& motor;
    Counter& counter;
    const Io& io;
    const AdvancedSettings& adv;
    SpeedRamp ramp;
    MoveTrace trace;
    EventTimer tickTimer;              ///< repeating, sets Event::Tick while moving

    Profile profile = Profile::Normal;
    bool closing = false;              ///< commanded direction
    bool moving = false;
    bool opening = false;              ///< actual direction from the quadrature encoder
    int64_t position = 0;
    int64_t openPosition = 0;
    int64_t target = kNoTarget;
    float rpm = 0.0f;
    int64_t lastReadMs = 0;
    int64_t zoneStartMs = -1;          ///< start of the torque boost, -1 = no boost
    bool loggedLowSpeed = false;       ///< slow zone already logged for this movement
};

#endif // MOTOR_CONTROL_MOTION_H
