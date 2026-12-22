#ifndef APP_CONTROLLER_GATE_CONTROLLER_H
#define APP_CONTROLLER_GATE_CONTROLLER_H

#include <cstdint>
#include <functional>
#include <mutex>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_controller/gate_outputs.h"
#include "app_controller/gate_types.h"
#include "app_controller/teach.h"
#include "motor_control/motion.h"
#include "motor_control/move_trace.h"
#include "motor_control/safety.h"
#include "signals/signals.h"

class Io;
class Motor;
class Counter;
enum class Direction : uint8_t;
class PublicSettings;
class AdvancedSettings;
class TeachSettings;
class ConfigStorage;
class PositionLog;

/**
 * @brief The gate state machine: decides when the gate opens, stops and closes
 *        (was the static partial class Program). Runs in its own FreeRTOS task.
 */
class GateController {
public:
    /**
     * @brief Hardware and settings are created in main.cpp and must outlive the controller.
     */
    GateController(Io& io, Events& events, Motor& motor, Counter& counter,
                   const PublicSettings& pub, AdvancedSettings& adv,
                   TeachSettings& teach, ConfigStorage& store, PositionLog& positionLog);

    /**
     * @brief Start the gate task; from then on the gate runs by itself (was Main).
     */
    void start();
    /**
     * @brief Ask the gate to do something (apply the web settings): sets the matching event. Safe from any task.
     * @return always true (kept for the callers)
     */
    bool post(GateCommand cmd);
    /**
     * @brief A copy of the gate's current state. Safe to call from any task.
     */
    GateStatus getStatus() const;
    /**
     * @brief The recording of the last movement, for the /trace page.
     */
    const MoveTrace& getTrace() const;
    /**
     * @brief Function to call each time the gate is fully closed (wifi uses it to switch off).
     */
    void setCompleteCloseHandler(std::function<void()> handler);
    /**
     * @brief Function to call at every (re)start of the state machine in run() (wifi reads the Wi-Fi switch there).
     */
    void setEntryPointHandler(std::function<void()> handler);

private:
    friend class TeachSequence;

    static constexpr int kTaskStack = 8192;
    static constexpr UBaseType_t kTaskPriority = 10;

    /**
     * @brief Where startMotor() is in starting the motor; each waiting step ends with startTimer.
     */
    enum class StartStep : uint8_t {
        Idle,         ///< no start busy
        PreWarning,   ///< unlocked, beacon on: waiting the pre-warning time
        UnlockMove,   ///< driving briefly toward close to free the solenoid lock
    };

    /**
     * @brief FreeRTOS entry point; calls run() on the controller passed as arg.
     */
    static void taskEntry(void* arg);
    /**
     * @brief The gate task: check the reset button once, then forever teach or find the position
     *        and run normalOperation(), again after each ops-limit restart (was Main + EntryPoint).
     */
    void run();
    /**
     * @brief The main loop: read inputs, handle safeties, run the current state (was State_NormalOperation).
     *        Sleeps until an event; while the motor runs, Event::Tick wakes it every 10 ms.
     */
    void normalOperation();

    /**
     * @brief Go to another state: exit the old one, enter the new one; reason is only for the log
     *        (was SetMainLoopStep). The new state runs right away, without waiting for an event.
     */
    void goTo(MainLoopStep next, const char* reason);
    /**
     * @brief Do the enter work of state (stop the motor, start the run-out timer, reset the wait).
     */
    void enterState(MainLoopStep state);
    /**
     * @brief Call the run function of the current state (once per pass of the loop).
     */
    void runState();
    /**
     * @brief Do the exit work of state (stop the run-out timer, end the safety wait).
     */
    void exitState(MainLoopStep state);

    // Closing / Opening
    /**
     * @brief Opening or Closing: check safeties, stop presses and limits, then drive.
     */
    void runMoving(bool opening);

    // ClosingNormalStop
    /**
     * @brief Stopped after closing: finish the stop, then wait for the next command or auto-close
     *        (was State_Closing_normal_stop).
     */
    void runClosingNormalStop();

    // OpeningNormalStop
    /**
     * @brief Stopped after opening: finish the stop, then wait for the next command or auto-close
     *        (was State_Opening_normal_stop).
     */
    void runOpeningNormalStop();

    // SafetyCloseAfterClosing / SafetyOpenAfterOpening
    /**
     * @brief Photocell or torque limit tripped (SafetyCloseAfterClosing or SafetyOpenAfterOpening):
     *        retry a torque alarm, then reverse or wait as set.
     */
    void runSafetyStop(bool opening);

    // SafetyOpenCloseAfterClosing / SafetyOpenCloseAfterOpening
    /**
     * @brief Safety edge pressed (both SafetyOpenClose states): wait until all safeties are clear;
     *        then a new press decides, else the settings.
     */
    void runSafetyEdgeStop(bool opening);

    /**
     * @brief Which movement the current safety state interrupted (for the back-off direction).
     */
    Interrupted interruptedMovement() const;
    /**
     * @brief The moving state for this direction (Opening or Closing).
     */
    MainLoopStep getMoveStep(bool opening) const;
    /**
     * @brief The stop state for this direction (OpeningNormalStop or ClosingNormalStop).
     */
    MainLoopStep getStopStep(bool opening) const;
    /**
     * @brief Fully open/closed: at the limit the motor goes off; short of it, push on with extra force.
     * @return true while pushing
     */
    bool pushToLimit(bool opening);
    /**
     * @brief True while the motor still runs out after a stop (checked every 10 ms).
     */
    bool untilStandstillAction();
    /**
     * @brief Motor stands still after a stop: lock and light, hold their timers while SF_C blocks auto-close.
     *        Also saves the stop counter once.
     */
    void standstillAction();
    /**
     * @brief What auto-close may do now: the one place for the auto-close and Pedestrian rules.
     */
    AutoCloseMove autoCloseMove() const;
    /**
     * @brief When the auto-close delay ran out: start the move autoCloseMove() allows.
     * @return true when the gate starts closing
     */
    bool startAutoCloseIfDue();
    /**
     * @brief Button presses while stopped (priority: Open, Close, OSC, Pedestrian). OSC goes the other way.
     */
    void handleStopPresses(bool opening);

    /**
     * @brief Unlock if needed, switch the light on and start the motor in direction (was StartMotor).
     *        Does not block: call it on every pass; it goes on after the pre-warning and the unlock move.
     */
    void startMotor(Direction direction);
    /**
     * @brief Stop the motor; forceStop also flips the direction output (was StopMotor).
     */
    void stopMotor(bool forceStop = false);
    /**
     * @brief Restart the state machine when a movement takes longer than the max run time (was CheckOpsLimitReached).
     */
    void checkMaxRunTimeExceeded();
    /**
     * @brief Read the encoder: update the position and/or the RPM, stop at the pedestrian position
     *        (was UpdatePositionAndRpm).
     * @return the RPM.
     */
    int updatePositionAndRpm(bool updateRpm = true, bool updatePosition = true);
    /**
     * @brief Read the open limit switch; at the limit the position is set to the taught open position.
     */
    bool isLsoActivated();
    /**
     * @brief Read the close limit switch; at the limit the position is set to 0.
     */
    bool isLscActivated();

    /**
     * @brief The pedestrian opening in encoder pulses.
     */
    int64_t pedestrianPulses() const;
    /**
     * @brief Which way to go for the pedestrian opening: 1 = close, -1 = open, 0 = already there.
     */
    int checkPedestrianDirection() const;
    /**
     * @brief True when the gate is between closed and the pedestrian opening.
     */
    bool checkPedestrianZone() const;
    /**
     * @brief Switch pedestrian mode on while the button is held, off at the pedestrian opening.
     */
    void updatePedestrianMode();
    /**
     * @brief Pedestrian press: go to the pedestrian position, or close fully when already there.
     */
    void moveToPedestrianPosition();
    /**
     * @brief Opening or Closing in pedestrian mode and the pedestrian position is reached: stop there.
     * @return true when it stopped (the state changed)
     */
    bool stopAtPedestrianPosition();

    /**
     * @brief Read all safety inputs and clear a torque alarm if one is on (was PollSafetyInputs).
     */
    void pollSafetyInputs();
    /**
     * @brief If a safety is tripped: stop, wait until all are clear, start again in direction
     *        (was EnsureSafetyAndResume).
     * @return false when it had to wait.
     */
    bool ensureSafetyAndResume(Direction direction);
    /**
     * @brief Start the safety wait: set waitingForSafeties and drop presses made before it.
     */
    void startSafetyWait();
    /**
     * @brief Wait for all safeties without blocking: the first call starts the wait (only presses after
     *        it count), every call checks again.
     * @return true once all safeties are clear
     */
    bool allSafetiesOkAgain();
    /**
     * @brief Drop Close, OSC and Pedestrian presses while Open is held (Open wins).
     */
    void dropPressesWhileOpenHeld();
    /**
     * @brief Re-apply the motor-disable setting when the web page saved the settings (was PollRemoteCommands).
     */
    void applySettingsIfAsked();
    /**
     * @brief Run the auto-close delay while autoCloseMove() allows a move, else stop it.
     */
    void updateAutoCloseTimer();
    /**
     * @brief Start the lock and passage-light timers again (the motor stopped, or the photocell held auto-close).
     */
    void startIdleTimers();

    /**
     * @brief True while the lock and light must keep their state: the motor runs out, a safety wait
     *        runs, or a start is busy.
     */
    bool holdLockAndLight() const;
    /**
     * @brief Before a start: light on, and release the lock when it is locked (the beacon goes on with it).
     * @return true when it just released the lock (the start then does the pre-warning)
     */
    bool lightOnAndUnlock();
    /**
     * @brief After a stop: lock once still long enough, light off after its delay (both right away when fully closed).
     */
    void updateLockAndLight();

    /**
     * @brief Copy the current state into the snapshot that getStatus() returns.
     */
    void publishStatus();

    // Hardware and settings, owned by main.cpp
    Io& io;
    Events& events;   ///< input levels and events (set by Io and post())
    Motor& motor;
    const PublicSettings& pub;
    AdvancedSettings& adv;
    TeachSettings& teach;
    ConfigStorage& store;
    PositionLog& positionLog;   ///< saved position, to know it after a power cut

    // Parts
    SafetyMonitor safety;
    SafetyActions safetyActions;
    GateOutputs outputs;
    Motion motion;           ///< position, speed zones, ramp and trace of the motor
    TeachSequence teachSeq;

    // Limit switches
    bool lsoActivated = false;
    bool lsoActivatedLatched = false;
    bool lscActivated = false;
    bool lscActivatedLatched = false;

    // Pedestrian
    bool pedestrianMode = false;
    bool atPedestrianPosition = false;

    // State machine
    MainLoopStep step = MainLoopStep::Teach;
    bool stepChanged = false;         ///< goTo() changed the state during this pass: run again right away
    bool completeOpen = false;
    bool completeClose = false;
    bool stopCountSaved = true;
    bool justClosed = false;
    int torqueRetryCounter = 0;
    StartStep startStep = StartStep::Idle;  ///< where startMotor() is in starting the motor
    bool waitingForSafeties = false;  ///< a safety state started waiting until all safeties are clear
    bool closeAfterTeach = false;
    bool restartRequested = false;
    bool skipHomingOnNextEntry = false;
    bool idleHeld = false;            ///< lock and light timers held by SF_C with auto-close on
    int64_t lastProgressLogMs = 0;    ///< runMoving(): last debug progress log

    // Timers: each sets Event::Timer when it runs out
    EventTimer lockTimer;            ///< idle time after a stop before the lock engages (and the beacon pre-warns)
    EventTimer lightTimer;           ///< passage light delay after a stop
    EventTimer maxRunTimer;          ///< longest time one movement may run
    EventTimer simOpenTimer;         ///< duration test: delay before the simulated open
    EventTimer autoCloseTimer;       ///< auto-close delay; counts while autoCloseMove() allows a move
    EventTimer untilStandstillTimer; ///< sets Event::Tick every 10 ms in a NormalStop state until the motor stands still
    EventTimer startTimer;           ///< startMotor(): pre-warning time, then the unlock move time

    // Task plumbing
    TaskHandle_t task = nullptr;
    mutable std::mutex statusMu;
    GateStatus status;
    std::function<void()> onCompleteClose;
    std::function<void()> onEntryPoint;   ///< set by main.cpp: wifi reads the Wi-Fi switch
};

#endif // APP_CONTROLLER_GATE_CONTROLLER_H
