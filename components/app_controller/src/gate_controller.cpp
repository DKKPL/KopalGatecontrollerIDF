#include "app_controller/gate_controller.h"

#include <cstdlib>

#include "config/advanced_settings.h"
#include "config/config_storage.h"
#include "config/position_log.h"
#include "config/public_settings.h"
#include "config/teach_settings.h"
#include "esp_log.h"
#include "signals/signals.h"
#include "hal_io/hal_io.h"
#include "hal_motor/hal_motor.h"
#include "motor_control/time_util.h"

static const char* TAG = "gate";

static constexpr int64_t kPositionSavePulses = 20;   // while moving: save the position after this distance

// Presses that wait (set) until a state function handles and clears them.
static const uint32_t kStatePresses = Events::bit(Event::Osc) | Events::bit(Event::Pedestrian) |
                                      Events::bit(Event::Open) | Events::bit(Event::Close);
// Everything else except the one that applySettingsIfAsked() clears: only wakes the gate.
static const uint32_t kWakeOnly = kAllEvents & ~kStatePresses & ~Events::bit(Event::ApplySettings);

GateController::GateController(Io& io, Events& events, Motor& motor, Counter& counter,
                               const PublicSettings& pub, AdvancedSettings& adv,
                               TeachSettings& teach, ConfigStorage& store, PositionLog& positionLog)
    : io(io), events(events), motor(motor), pub(pub), adv(adv), teach(teach), store(store), positionLog(positionLog),
      safety(events, adv), safetyActions(motor, io, safety, adv), outputs(io, adv),
      motion(motor, counter, io, adv, events), teachSeq(*this), lockTimer(events), lightTimer(events), maxRunTimer(events),
      simOpenTimer(events), autoCloseTimer(events), untilStandstillTimer(events, Event::Tick), startTimer(events)
{
    // New: blocking waits in these parts refresh the status first, so Modbus sees the outputs change.
    safetyActions.setWaitHandler([this] { publishStatus(); });
}

void GateController::applySettingsIfAsked()
{
    if (events.clear(Event::ApplySettings)) {
        motor.applyUseMotorDisableSetting();   // web saved the settings (was Program.ApplyUseMotorDisableSetting)
    }
}

const MoveTrace& GateController::getTrace() const
{
    return motion.getTrace();
}

void GateController::setCompleteCloseHandler(std::function<void()> handler)
{
    onCompleteClose = std::move(handler);
}

void GateController::setEntryPointHandler(std::function<void()> handler)
{
    onEntryPoint = std::move(handler);
}

void GateController::start()
{
    outputs.engageLock();  // the pins start low: set the lock pin to match locked = true (a magnet lock needs High)
    startIdleTimers();     // count the idle time from startup

    xTaskCreate(&GateController::taskEntry, "gate", kTaskStack, this, kTaskPriority, &task);
}

void GateController::taskEntry(void* arg)
{
    static_cast<GateController*>(arg)->run();
}

// Any task: queue a command for the gate task.
bool GateController::post(GateCommand cmd)
{
    switch (cmd) {
    case GateCommand::ApplySettings: events.set(Event::ApplySettings); break;
    }
    return true;
}

// Any task: copy of the latest status.
GateStatus GateController::getStatus() const
{
    statusMu.lock();
    const GateStatus copy = status;
    statusMu.unlock();
    return copy;
}

// Gate task: refresh the snapshot.
void GateController::publishStatus()
{
    GateStatus s;
    s.step = step;
    s.teachPhase = teachSeq.getPhase();
    s.position = motion.getPosition();
    s.openPosition = teach.getPosO();
    s.rpm = motion.getRpm();
    s.speedDuty = motor.getSpeed();
    s.torqueDuty = motor.getTorque();
    s.moving = motion.getMoving();
    s.locked = outputs.isLocked();
    s.flash = outputs.isFlashOn();
    s.passageLight = outputs.isPassageLightOn();
    s.autoClose = events.getLevel(Level::AutoCloseSwitch);
    s.pedestrianMode = pedestrianMode;
    s.completeOpen = completeOpen;
    s.completeClose = completeClose;
    s.photocellTriggered = safety.isPhotocellTriggered();
    s.safetyEdgeTriggered = safety.isSafetyEdgeTriggered();
    s.torqueLimitTriggered = safety.isTorqueLimitTriggered();
    s.actualDirectionOpening = motion.getOpening();
    s.lsoActivated = lsoActivated;
    s.lscActivated = lscActivated;

    statusMu.lock();
    status = s;
    statusMu.unlock();
}

void GateController::run()
{
    teachSeq.checkResetButton();   // State_CheckLearn()

    // Each pass is one (re)start of the state machine: at boot, and after an ops-limit restart.
    while (true) {
        restartRequested = false;

        ESP_LOGI(TAG, "TeachPhase: %s", toString(teachSeq.getPhase()));

        if (onEntryPoint) {
            onEntryPoint();   // wifi: read the Wi-Fi switch (was PollWifiButton())
        }

        if (skipHomingOnNextEntry) {
            skipHomingOnNextEntry = false;
            ESP_LOGI(TAG, "Max run time restart: stopping motor before resuming (skipping teach/re-homing).");
            stopMotor();

            if (step == MainLoopStep::Opening) {
                goTo(MainLoopStep::OpeningNormalStop, "Max run time restart");
            } else if (step == MainLoopStep::Closing) {
                goTo(MainLoopStep::ClosingNormalStop, "Max run time restart");
            }
        } else {
            goTo(MainLoopStep::Teach, "EntryPoint initialization");
            teachSeq.run();
        }

        normalOperation();   // returns only when restartRequested is set
    }
}

void GateController::normalOperation()
{
    // Presses during teach or homing are not commands (the old polling did not see them either).
    // Web settings stay: they are handled after teach. Held buttons and switches are levels, not events.
    events.clearMask(kAllEvents & ~Events::bit(Event::ApplySettings));

    // Main operation loop: read inputs, update state, dispatch the state handler, sleep until an event.
    while (!restartRequested) {
        // Inputs: button levels; presses stay set as events until a state clears them
        dropPressesWhileOpenHeld();
        applySettingsIfAsked();   // was PollRemoteCommands(); ProcessModbusCli/DrainMbLog -> Modbus task
        events.clearMask(kWakeOnly);   // these only wake the gate; but are not handles really

        isLsoActivated();
        isLscActivated();

        safety.pollSafetyEdge();
        if (!waitingForSafeties) {   // not during a safety wait (the old wait loop did not do it either)
            safetyActions.handleSafetyEdgeIfNeeded(adv.getBtAftSe(), interruptedMovement(), motion.getOpening());
        }

        updateAutoCloseTimer();

        const uint32_t pressesBefore = events.get() & kStatePresses;   // the presses this state run sees
        runState();         // Opening and Closing also tick Motion (speed zones, ramp, trace)

        // The state changed: run the new state right away instead of waiting for an event.
        if (stepChanged) {
            stepChanged = false;
            continue;
        }

        publishStatus();    // snapshot for Modbus / web, once the state is settled

        // Sleep until something new happens: while the motor runs Motion sets Event::Tick every 10 ms,
        // the timers set Event::Timer. Presses still waiting for a state are left out of the mask,
        // so they do not wake it again. Events that are already there do not trigger a new wake.
        // Only presses the state already saw count as waiting: one that came during this pass still wakes it.
        const uint32_t waiting = pressesBefore & events.get();
        events.wait(kAllEvents & ~waiting);
    }
}

void GateController::goTo(MainLoopStep next, const char* reason)
{
    if (step == next) {
        return;
    }
    exitState(step);
    ESP_LOGI(TAG, "State: %s | Reason: %s", toString(next), reason);
    step = next;
    enterState(next);
    stepChanged = true;   // the loop runs the new state right away
}

void GateController::enterState(MainLoopStep state)
{
    switch (state) {
    case MainLoopStep::ClosingNormalStop:
    case MainLoopStep::OpeningNormalStop:
        stopMotor();                                  // also clears the ramp
        torqueRetryCounter = 0;                       // reset the torque retry counter
        untilStandstillTimer.start(kPollIntervalMs);  // first run-out check 10 ms after the stop (as before)
        break;
    case MainLoopStep::SafetyCloseAfterClosing:
    case MainLoopStep::SafetyOpenAfterOpening:
        stopMotor();
        positionLog.write(motion.getPosition(), true);   // not certain: the gate may still roll on or back off
        waitingForSafeties = false;
        break;
    case MainLoopStep::SafetyOpenCloseAfterClosing:
    case MainLoopStep::SafetyOpenCloseAfterOpening:
        stopMotor(true);                              // safety edge: force stop
        positionLog.write(motion.getPosition(), true);   // not certain, see above
        waitingForSafeties = false;
        break;
    default:
        break;                                        // Opening, Closing: the motor starts in run
    }
}

void GateController::runState()
{
    switch (step) {
    case MainLoopStep::Closing:                     runMoving(false); break;
    case MainLoopStep::ClosingNormalStop:           runClosingNormalStop(); break;
    case MainLoopStep::Opening:                     runMoving(true); break;
    case MainLoopStep::OpeningNormalStop:           runOpeningNormalStop(); break;
    case MainLoopStep::SafetyCloseAfterClosing:     runSafetyStop(false); break;
    case MainLoopStep::SafetyOpenCloseAfterClosing: runSafetyEdgeStop(false); break;
    case MainLoopStep::SafetyOpenAfterOpening:      runSafetyStop(true); break;
    case MainLoopStep::SafetyOpenCloseAfterOpening: runSafetyEdgeStop(true); break;
    default: break;
    }
}

void GateController::exitState(MainLoopStep state)
{
    switch (state) {
    case MainLoopStep::ClosingNormalStop:
    case MainLoopStep::OpeningNormalStop:
        untilStandstillTimer.stop();
        idleHeld = false;   // the next stop starts the lock and light timers itself
        break;
    case MainLoopStep::SafetyCloseAfterClosing:
    case MainLoopStep::SafetyOpenAfterOpening:
    case MainLoopStep::SafetyOpenCloseAfterClosing:
    case MainLoopStep::SafetyOpenCloseAfterOpening:
        waitingForSafeties = false;   // the loop handles the safety edge again
        break;
    default:
        break;
    }
}

// Which movement the current safety step interrupted (for the backtrack direction).
Interrupted GateController::interruptedMovement() const
{
    switch (step) {
    case MainLoopStep::SafetyOpenAfterOpening:
    case MainLoopStep::SafetyOpenCloseAfterOpening:
        return Interrupted::Opening;
    case MainLoopStep::SafetyCloseAfterClosing:
    case MainLoopStep::SafetyOpenCloseAfterClosing:
        return Interrupted::Closing;
    default:
        return Interrupted::Unknown;
    }
}

MainLoopStep GateController::getMoveStep(bool opening) const
{
    return opening ? MainLoopStep::Opening : MainLoopStep::Closing;
}

MainLoopStep GateController::getStopStep(bool opening) const
{
    return opening ? MainLoopStep::OpeningNormalStop : MainLoopStep::ClosingNormalStop;
}

// Opening or Closing: check safeties, stop presses and limits, then drive.
void GateController::runMoving(bool opening)
{
    // Moving: read the encoder, check the max run time, and log the progress every 2 s (debug)
    if (motion.getMoving()) {
        motion.readEncoder(true, true);
        checkMaxRunTimeExceeded();

        if (std::abs(motion.getPosition() - positionLog.getPosition()) >= kPositionSavePulses) {
            positionLog.write(motion.getPosition(), true);
        }

        const int64_t now = nowMs();
        if (now - lastProgressLogMs >= 2000) {
            ESP_LOGD(TAG, "Status: counterTotal=%lld, torque=%.2f, speed (rpm)=%.2f, POS_O=%lld",
                     static_cast<long long>(motion.getPosition()), motor.getTorque(), motion.getRpm(),
                     static_cast<long long>(teach.getPosO()));
            lastProgressLogMs = now;
        }
    }

    // Same direction again: means nothing (it would move again after the next stop)
    events.clear(opening ? Event::Open : Event::Close);

    // 1. Safety: stop and wait
    const bool directionSafetyOk = opening ? safety.openOk() : safety.closeOk();
    // 1a Safety trigger
    if (!directionSafetyOk) {
        ESP_LOGI(TAG, "Safety triggered: %s", opening ? "SF_O()" : "SF_C()");
        // Photocell in the pedestrian zone while closing from there: back to that position after the wait
        if (!opening && atPedestrianPosition && checkPedestrianZone()) {
            events.set(Event::Pedestrian);
            atPedestrianPosition = false;
        }
        goTo(opening ? MainLoopStep::SafetyOpenAfterOpening : MainLoopStep::SafetyCloseAfterClosing,
             "Safety triggered");
        return;
    }
    // 1b Safety edge trigger
    if (!safety.edgeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O_C()");
        goTo(opening ? MainLoopStep::SafetyOpenCloseAfterOpening : MainLoopStep::SafetyOpenCloseAfterClosing,
             "Safety edge triggered");
        return;
    }

    // 2. OSC, a press for the other direction, or the limit: stop.
    //    The other direction stays set: the stop state reverses after standstill.
    const Event reverse = opening ? Event::Close : Event::Open;
    const bool atLimit = opening ? lsoActivated : lscActivated;
    if (events.isSet(Event::Osc) || events.isSet(reverse) || atLimit) {
        ESP_LOGI(TAG, "Stop/limit triggered");
        events.clear(Event::Osc);
        pedestrianMode = false;
        if (!opening) {
            if (lscActivated) {
                motion.setPosition(0);
            }
            adv.increaseStopCount();   // only stops while closing are counted
            stopCountSaved = false;
        }
        goTo(getStopStep(opening), "Stop/limit triggered");
        return;
    }

    // 3. Just left the other limit: the position starts from that limit (CompleteClose is set so that points to the limit just left).
    if (opening && completeClose && !events.getLevel(Level::Lsc)) {
        completeClose = false;
        lscActivated = false;
        teach.setPosA(0);
        motion.setPosition(0);
    } else if (!opening && completeOpen && !events.getLevel(Level::Lso)) {
        completeOpen = false;
        lsoActivated = false;
        teach.setPosA(teach.getPosO());
        motion.setPosition(teach.getPosO());
    }

    // 4. Pedestrian position reached: stop there
    if (stopAtPedestrianPosition()) {
        return;
    }

    // 5. Drive (does nothing when already running; Motion keeps the speed up to date)
    startMotor(opening ? Direction::Open : Direction::Close);

    // 6. Pedestrian press while moving
    if (events.isSet(Event::Pedestrian)) {
        const int ahead = opening ? -1 : 1;   // the pedestrian position lies ahead in this direction
        const int pedDir = checkPedestrianDirection();
        if (pedDir == ahead) {
            // Keep driving, stop at the pedestrian position
            pedestrianMode = true;
            motion.setTarget(pedestrianPulses());
            events.clear(Event::Pedestrian);
        } else if (pedDir == 0) {
            events.clear(Event::Pedestrian);
            goTo(getStopStep(opening), "Pedestrian: already at the position");
        } else {
            // Pedestrian position behind: stop. Closing keeps the press (the stop state drives back to it),
            // opening drops it (the gate only stops).
            pedestrianMode = true;
            if (opening) {
                events.clear(Event::Pedestrian);
            }
            goTo(getStopStep(opening), "Pedestrian: position behind");
        }
    }

    // 7. While moving: speed zones, ramp, trace
    motion.tick();
}

// Fully open/closed: at the limit the motor goes off; short of it, push on with extra force.
// True while pushing (the state waits for the next pass).
bool GateController::pushToLimit(bool opening)
{
    const bool complete = opening ? completeOpen : completeClose;
    if (!complete) {
        return false;
    }
    const bool atLimit = opening ? lsoActivated : lscActivated;
    if (atLimit) {
        // Limit reached: stop and clear the torque alarm, then handle buttons
        motor.setRun(false);
        motor.setSpeed(0.0f);
    } else {
        // Marked complete but the limit is not reached: push with extra force
        motor.setSpeed(static_cast<float>(adv.getSpdExtForce()));
        motor.setTorque(adv.getTqOps());
        motor.setDirection(opening ? Direction::Open : Direction::Close);
        motor.setRun(true);
        ESP_LOGD(TAG, "[EXTRA FORCE] SPD_EXT_FORCE: %.2f", adv.getSpdExtForce());
    }
    safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), motion.getOpening());
    return !atLimit;
}

// True while the motor still runs out after the stop. Measured only when the 10 ms timer fired,
// not on other wakes (a shorter window can count 0 pulses while the motor still runs out).
bool GateController::untilStandstillAction()
{
    if (untilStandstillTimer.isRunning()) {
        return true;
    }
    if (untilStandstillTimer.isDue()) {
        if (motion.readEncoder(true, true) > 0) {   // the run-out counts for the position too
            untilStandstillTimer.start(kPollIntervalMs);
            return true;
        }
        untilStandstillTimer.stop();
        ESP_LOGI(TAG, "Standstill at position %lld", static_cast<long long>(motion.getPosition()));
        positionLog.write(motion.getPosition(), motion.isPositionUncertain());   // "stopped" only when it is exact
        positionLog.eraseAhead();   // after the save, so a power cut now does no harm
    }
    return false;
}

// Motor stands still: lock and light, hold their timers while SF_C blocks auto-close, save the stop counter once.
void GateController::standstillAction()
{
    updateLockAndLight();

    // While auto-close is on and SF_C is triggered, the lock and light wait; they count again from when it clears.
    const bool holdIdle = events.getLevel(Level::AutoCloseSwitch) && !safety.closeOk();
    if (holdIdle) {
        lockTimer.stop();
        lightTimer.stop();
    } else if (idleHeld) {
        startIdleTimers();
    }
    idleHeld = holdIdle;

    // Save the stop counter if it changed
    if (!stopCountSaved) {
        stopCountSaved = true;
        store.saveStopCount(adv.getStopCount());
    }
}

// Auto-close is on, its timer ran out and nothing blocks it (photocell, Open, not at a full stop position).
bool GateController::autoCloseDue() const
{
    // Auto-close is switched off
    if (!events.getLevel(Level::AutoCloseSwitch)) {
        return false;
    }
    // The gate may not close (photocell)
    if (!safety.closeOk()) {
        return false;
    }
    // The gate is not fully open (LSO) and not at the pedestrian position
    if (!lsoActivated && checkPedestrianDirection() != 0) {
        return false;
    }
    // Open is held or pressed
    if (events.getLevel(Level::OpenHeld) || events.isSet(Event::Open)) {
        return false;
    }
    // The auto-close time ran out
    return autoCloseTimer.isDue();
}

// What auto-close may do now, apart from the delay.
AutoCloseMove GateController::autoCloseMove() const
{
    // Auto-close is switched off
    if (!events.getLevel(Level::AutoCloseSwitch)) {
        return AutoCloseMove::None;
    }
    // Only after a normal stop, not while moving or in a safety state
    if (step != MainLoopStep::OpeningNormalStop && step != MainLoopStep::ClosingNormalStop) {
        return AutoCloseMove::None;
    }
    // The gate may not close (photocell)
    if (!safety.closeOk()) {
        return AutoCloseMove::None;
    }
    // Open is held or pressed
    if (events.getLevel(Level::OpenHeld) || events.isSet(Event::Open)) {
        return AutoCloseMove::None;
    }
    // Pedestrian is held: only from fully open down to the pedestrian position, else stay
    if (events.getLevel(Level::PedestrianHeld)) {
        const bool openAbovePedestrian = step == MainLoopStep::OpeningNormalStop && lsoActivated &&
                                         checkPedestrianDirection() == 1;
        return openAbovePedestrian ? AutoCloseMove::ToPedestrian : AutoCloseMove::None;
    }
    // Close fully from fully open (LSO) or from the pedestrian position, not from a stop halfway
    if (lsoActivated || checkPedestrianDirection() == 0) {
        return AutoCloseMove::Full;
    }
    return AutoCloseMove::None;
}

// Button presses while stopped (priority: Open, Close, OSC, Pedestrian). OSC goes the other way.
void GateController::handleStopPresses(bool opening)
{
    if (events.isSet(Event::Open)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Open);

        if (!lsoActivated) {   // only if the gate is not fully open
            events.clear(Event::Osc);   // new movement starts: drop pending OSC
            events.clear(Event::Close); // open wins: a kept Close would stop the opening at once
            if (checkPedestrianDirection() == -1 && events.getLevel(Level::PedestrianHeld)) {
                pedestrianMode = true;
            }
            goTo(MainLoopStep::Opening, "Open button pressed");
        }
        return;
    }

    if (events.isSet(Event::Close)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Close);

        // After closing: only if the gate is not fully closed
        if (!opening && (completeClose || lscActivated)) {
            return;
        }
        events.clear(Event::Osc);   // close wins, drop any pending OSC
        if (checkPedestrianDirection() == 1 && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;
        }
        goTo(MainLoopStep::Closing, "Close button pressed");
        return;
    }

    if (events.isSet(Event::Osc)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Osc);

        const int pedDir = checkPedestrianDirection();
        if ((pedDir == -1 || pedDir == 1) && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;
        }
        goTo(getMoveStep(!opening), "OSC button pressed");   // OSC: the other way
        return;
    }

    if (events.isSet(Event::Pedestrian)) {
        events.clear(Event::Pedestrian);
        events.clear(Event::Osc);
        moveToPedestrianPosition();
        return;
    }

    updatePedestrianMode();
}

void GateController::runClosingNormalStop()
{
    // Pedestrian held at power-up (e.g. a time switch): the gate only moves on a new press,
    // so make one press, once, after teach or power-up. Then the gate opens to the pedestrian position.
    // This must be in run, not in enter: at power-up enter runs while teach is still busy, and
    // normalOperation() clears all events after that, so the press would be lost.
    if (closeAfterTeach && events.getLevel(Level::PedestrianHeld) && !events.getLevel(Level::AutoCloseSwitch)) {
        events.set(Event::Pedestrian);
    }
    closeAfterTeach = false;

    completeClose = lscActivatedLatched && !motion.getMoving();

    if (completeClose) {
        justClosed = true;
        if (onCompleteClose) {
            onCompleteClose();   // wifi: switch off after 5 min (was in this function)
        }
    }

    if (pushToLimit(false)) {
        return;
    }

    // Wait for the motor to stop
    if (untilStandstillAction()) {
        return;
    }

    standstillAction();

    // Duration test: simulate an open command after the gate is completely closed
    if (adv.getSimOpenEnabled() && completeClose) {
        if (!simOpenTimer.isRunning() && !simOpenTimer.isDue()) {
            simOpenTimer.start(static_cast<uint32_t>(adv.getSimOpenDelayS()) * 1000);
        }
        if (simOpenTimer.isDue()) {
            simOpenTimer.stop();
            pedestrianMode = false;
            atPedestrianPosition = false;
            events.clear(Event::Open);
            events.clear(Event::Osc);   // open wins, drop any pending OSC
            goTo(MainLoopStep::Opening, "Simulated open command (duration test)");
            return;
        }
    } else {
        simOpenTimer.stop();
    }

    updateAutoCloseTimer();

    // Auto-close
    if (autoCloseDue()) {
        if (events.getLevel(Level::PedestrianHeld)) {
            return;   // no auto-close while pedestrian is held
        }
        events.clear(Event::Osc);
        pedestrianMode = false;   // may be left on from when Pedestrian was still held
        goTo(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    handleStopPresses(false);
}

void GateController::runOpeningNormalStop()
{
    completeOpen = lsoActivatedLatched && !motion.getMoving();

    if (pushToLimit(true)) {
        return;
    }

    // Wait for the motor to stop
    if (untilStandstillAction()) {
        return;
    }

    standstillAction();

    updateAutoCloseTimer();

    // Auto-close
    if (autoCloseDue()) {
        if (events.getLevel(Level::PedestrianHeld)) {
            // Pedestrian held and above the pedestrian position: auto-close only down to it
            if (checkPedestrianDirection() == 1) {
                events.clear(Event::Osc);
                atPedestrianPosition = false;
                pedestrianMode = true;
                goTo(MainLoopStep::Closing, "Auto-close to pedestrian position (pedestrian held)");
            }
            return;   // already at the pedestrian position (or below): stay there
        }
        events.clear(Event::Osc);
        pedestrianMode = false;   // may be left on from when Pedestrian was still held
        goTo(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    handleStopPresses(true);
}

// Photocell (closing) or torque limit tripped: retry a torque alarm, then reverse or wait as set.
void GateController::runSafetyStop(bool opening)
{
    // Once the wait has started, the torque alarm is handled there (as in the old wait loop)
    if (!waitingForSafeties && safety.isTorqueLimitTriggered()) {
        ++torqueRetryCounter;
        ESP_LOGI(TAG, "Safety retry count: %d/%d", torqueRetryCounter, adv.getTorqueRetryMaxCount());

        // Always perform the reset/backtrack, even on the last retry
        safetyActions.resetTorqueLimitIfTriggered(adv.getBtAftTqLmt(), interruptedMovement(), motion.getOpening());
        events.set(Event::Tick);   // run this state again, as the old loop did, even if the alarm pin does not change

        if (torqueRetryCounter > adv.getTorqueRetryMaxCount()) {
            ESP_LOGI(TAG, "Safety retry max reached. Stopping further retries.");
            goTo(getStopStep(opening), "Retry max reached");
        }
        return;
    }

    // Setting off: reverse straight away
    const bool wait = opening ? adv.getWaitSoDo() : adv.getWaitScDc();
    if (!wait) {
        // Closing from the pedestrian position with pedestrian held: keep pedestrian mode for the reopen
        if (!opening && atPedestrianPosition && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;
        }
        // Pedestrian mode only when the pedestrian position lies ahead in the reverse direction;
        // e.g. auto-close down to it from above: the reverse opens fully instead of stopping at once
        if (pedestrianMode && checkPedestrianDirection() != (opening ? 1 : -1)) {
            pedestrianMode = false;
        }
        goTo(getMoveStep(!opening), "Safety: reverse");
        return;
    }

    // Setting on: wait until all safeties are clear, then resume or stop
    if (!allSafetiesOkAgain()) {
        return;   // still waiting: a safety input or its timer wakes the gate
    }
    goTo(adv.getSafetyResume() ? getMoveStep(opening) : getStopStep(opening), "Safety clear");
}

// Safety edge pressed: wait until all safeties are clear; then a new press decides, else the settings.
void GateController::runSafetyEdgeStop(bool opening)
{
    if (!allSafetiesOkAgain()) {
        return;   // still waiting: a safety input or its timer wakes the gate
    }

    // A press during the wait decides (priority: Open, Close, OSC, Pedestrian)
    if (events.isSet(Event::Open)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Open);
        events.clear(Event::Osc);   // open wins: a kept OSC or Close would stop the opening at once
        events.clear(Event::Close);
        goTo(MainLoopStep::Opening, "Open button pressed after safety");
        return;
    }
    if (events.isSet(Event::Close)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Close);
        events.clear(Event::Osc);   // close wins: a kept OSC would stop the closing at once
        goTo(MainLoopStep::Closing, "Close button pressed after safety");
        return;
    }
    if (events.isSet(Event::Osc)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Osc);
        goTo(MainLoopStep::Opening, "OSC button pressed after safety");
        return;
    }
    if (events.isSet(Event::Pedestrian)) {
        atPedestrianPosition = false;
        events.clear(Event::Pedestrian);
        moveToPedestrianPosition();
        return;
    }

    // No press: reverse, or resume / stop as set
    const bool wait = opening ? adv.getWaitSocDo() : adv.getWaitSocDc();
    if (!wait) {
        // Pedestrian mode only when the pedestrian position lies ahead in the reverse direction (as in runSafetyStop)
        if (pedestrianMode && checkPedestrianDirection() != (opening ? 1 : -1)) {
            pedestrianMode = false;
        }
        goTo(getMoveStep(!opening), "Safety edge: reverse");
    } else {
        goTo(adv.getSafetyResume() ? getMoveStep(opening) : getStopStep(opening), "Safety edge clear");
    }
}

void GateController::startMotor(Direction direction)
{
    motor.enableForMovement();   // EnsureMotorDriverEnabledForMovement()

    lscActivatedLatched = false;
    lsoActivatedLatched = false;

    // 1. Do nothing if already moving
    if (motion.getMoving()) {
        return;
    }

    // 2. Light on, unlock if needed: a fresh unlock starts the beacon pre-warning.
    //    Does not block: a step that waits starts startTimer and returns;
    //    when it runs out the state calls startMotor() again and it goes on with the next step.
    if (lightOnAndUnlock()) {
        const bool preWarning = lockTimer.isDue() || justClosed;
        if (preWarning) {
            justClosed = false;
        }
        startStep = StartStep::PreWarning;
        const int preWarningMs = preWarning ? pub.getBeaconPreWarningTime() * 1000 : 0;
        if (preWarningMs > 0) {
            startTimer.start(static_cast<uint32_t>(preWarningMs));
            return;
        }
    }

    // 3. Pre-warning or unlock movement still busy
    if (startTimer.isRunning()) {
        return;
    }

    if (startStep == StartStep::PreWarning) {
        startStep = StartStep::UnlockMove;

        // Unlock movement: briefly drive in the close direction to free the solenoid
        if (direction == Direction::Open && adv.getSolenoidMagnet()) {
            ESP_LOGI(TAG, "[StartMotor] Performing unlock movement.");
            motor.setSpeed(static_cast<float>(adv.getSpdUnlck()));
            motor.setTorque(adv.getTqOps());
            motor.setDirection(Direction::Close);
            motor.setRun(true);
            startTimer.start(static_cast<uint32_t>(adv.getUnlckMoveTime()));
            return;
        }
    }
    startStep = StartStep::Idle;

    // 4. Start the movement with the speed profile of this state
    Motion::Profile profile = Motion::Profile::Slow;
    switch (step) {
    case MainLoopStep::Teach:   profile = Motion::Profile::Teach; break;
    case MainLoopStep::Opening: profile = Motion::Profile::Opening; break;
    case MainLoopStep::Closing: profile = Motion::Profile::Closing; break;
    default: break;
    }
    motion.setOpenPosition(teach.getPosO());
    motion.start(direction, profile, pedestrianMode ? pedestrianPulses() : Motion::kNoTarget);
    if (step != MainLoopStep::Teach) {   // during teach and homing the position is not known yet
        positionLog.write(motion.getPosition(), true);
    }
    ESP_LOGI(TAG, "Motor started.");

    // 5. Timers
    lockTimer.stop();
    lightTimer.stop();
    maxRunTimer.start(static_cast<uint32_t>(adv.getMaxRunTime()) * 1000);
}

void GateController::stopMotor(bool forceStop)
{
    // A start still busy (pre-warning or unlock movement) is cancelled; it counts as a stop.
    const bool wasStarting = startStep != StartStep::Idle;
    if (wasStarting) {
        startTimer.stop();
        startStep = StartStep::Idle;
        motor.setRun(false);   // ends the unlock movement
        outputs.engageLock();  // this start released the lock: lock again, so the next start does the unlock move again
        ESP_LOGI(TAG, "Start cancelled before the motor ran.");
    }

    // Always drops the ramp and the beat, even when not moving.
    const bool wasMoving = motion.getMoving() || wasStarting;
    motion.stop(forceStop);

    if (!wasMoving) {
        return;
    }

    maxRunTimer.stop();
    startIdleTimers();
    autoCloseTimer.start(static_cast<uint32_t>(pub.getAutoCloseDelay()) * 1000);

    if (forceStop) {
        ESP_LOGI(TAG, "Force stop executed");
    } else {
        ESP_LOGI(TAG, "Normal stop executed at position %lld", static_cast<long long>(motion.getPosition()));
    }
}

// Movement took longer than the max run time: restart the state machine (skip re-homing).
void GateController::checkMaxRunTimeExceeded()
{
    if (motion.getMoving() && maxRunTimer.isDue()) {
        ESP_LOGI(TAG, "[DEBUG] Max run time reached, requesting restart (no recursive EntryPoint call)");
        restartRequested = true;
        skipHomingOnNextEntry = true;
    }
}

int GateController::updatePositionAndRpm(bool updateRpm, bool updatePosition)
{
    const int rpm = motion.readEncoder(updateRpm, updatePosition);
    stopAtPedestrianPosition();
    checkMaxRunTimeExceeded();
    return rpm;
}

// Opening or Closing in pedestrian mode and the pedestrian position is reached: stop there.
bool GateController::stopAtPedestrianPosition()
{
    if (!pedestrianMode) {
        return false;
    }
    const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
    const bool reached = (step == MainLoopStep::Closing && distanceToPedes <= 0) ||
                         (step == MainLoopStep::Opening && distanceToPedes >= 0);
    if (!reached) {
        return false;
    }
    pedestrianMode = false;
    atPedestrianPosition = true;
    goTo(step == MainLoopStep::Opening ? MainLoopStep::OpeningNormalStop : MainLoopStep::ClosingNormalStop,
         "Pedestrian position reached");
    return true;
}

bool GateController::isLsoActivated()
{
    const bool activated = events.getLevel(Level::Lso);
    if (activated) {
        lsoActivatedLatched = true;
        if (teach.getPosO() > 0) {
            motion.setPosition(teach.getPosO());
            motion.setPositionUncertain(false);
        }
    }
    return lsoActivated = activated;
}

bool GateController::isLscActivated()
{
    const bool activated = events.getLevel(Level::Lsc);
    if (activated) {
        if (!lscActivated) {
            ESP_LOGI(TAG, "Closed limit reached at position %lld", static_cast<long long>(motion.getPosition()));
        }
        lscActivatedLatched = true;
        motion.setPosition(0);
        motion.setPositionUncertain(false);
    }
    return lscActivated = activated;
}

// _PublicSettings.PedestrianModeDistancePulse
int64_t GateController::pedestrianPulses() const
{
    return pub.getPedestrianModeDistancePulse(adv.getPulsesPerMeter());
}

// 1 = close to the pedestrian position, -1 = open to it, 0 = already there (within the margin).
int GateController::checkPedestrianDirection() const
{
    const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
    const double margin = adv.getPedesPosMarginPulses();

    if (distanceToPedes > 0 && distanceToPedes - margin > 0) {
        return 1;
    }
    if (distanceToPedes < 0 && distanceToPedes + margin < 0) {
        return -1;
    }
    return 0;
}

// Between closed and the pedestrian position (plus margin).
bool GateController::checkPedestrianZone() const
{
    const double upperBound = pedestrianPulses() + adv.getPedesPosMarginPulses();
    const int64_t position = motion.getPosition();
    return position >= 0 && position <= upperBound;
}

void GateController::updatePedestrianMode()
{
    if (checkPedestrianDirection() == 0) {   // at the pedestrian position (within the margin)
        pedestrianMode = false;
    } else if (events.getLevel(Level::PedestrianHeld)) {
        pedestrianMode = true;
    }
}

// Pedestrian press: go to the pedestrian position, or close fully when already there.
void GateController::moveToPedestrianPosition()
{
    switch (checkPedestrianDirection()) {
    case 1:  pedestrianMode = true;  goTo(MainLoopStep::Closing, "Pedestrian mode closing"); break;
    case 0:  pedestrianMode = false; goTo(MainLoopStep::Closing, "Pedestrian mode closing complete"); break;
    case -1: pedestrianMode = true;  goTo(MainLoopStep::Opening, "Pedestrian mode opening"); break;
    }
}

void GateController::pollSafetyInputs()
{
    safety.pollSafetyEdge();
    safetyActions.resetTorqueLimitIfTriggered(true, interruptedMovement(), motion.getOpening());   // no-op when not triggered
}

// False when a safety tripped and was waited out (the motor is restarted in `direction`).
bool GateController::ensureSafetyAndResume(Direction direction)
{
    // Status check only: no torque recovery while the motor may still be moving.
    safety.pollSafetyEdge();

    if (safety.allOk()) {
        return true;
    }

    stopMotor();
    while (!safety.allOk()) {
        publishStatus();   // new: keep the Modbus status current during the wait
        sleepMs(kPollIntervalMs);
        pollSafetyInputs();
    }
    ESP_LOGI(TAG, "Safety cleared, starting motor.");
    startMotor(direction);
    return false;
}

// While Open is held, a new Close, OSC or Pedestrian press does not count (Open wins).
void GateController::dropPressesWhileOpenHeld()
{
    if (events.getLevel(Level::OpenHeld)) {
        events.clear(Event::Close);
        events.clear(Event::Osc);
        events.clear(Event::Pedestrian);
    }
}

// Start the safety wait: from now on only presses made during the wait count.
void GateController::startSafetyWait()
{
    waitingForSafeties = true;
    // Pedestrian is kept: Closing sets it itself when the photocell trips in the pedestrian zone (back to that position after the wait)
    events.clearMask(kStatePresses & ~Events::bit(Event::Pedestrian));
    dropPressesWhileOpenHeld();
}

bool GateController::allSafetiesOkAgain()
{
    if (!waitingForSafeties) {
        startSafetyWait();    // first call: the wait starts here
    } else {
        // Edge read at the top of this pass, photocell and torque are live: only reset a torque alarm (with backtrack)
        safetyActions.resetTorqueLimitIfTriggered(true, interruptedMovement(), motion.getOpening());
    }
    return safety.allOk();
}

void GateController::updateAutoCloseTimer()
{
    const bool pedestrianBlocked = events.getLevel(Level::PedestrianHeld) &&
        (step == MainLoopStep::ClosingNormalStop || checkPedestrianDirection() == 0);
    const bool blocked = !safety.closeOk() || events.getLevel(Level::OpenHeld) ||
        events.isSet(Event::Open) || pedestrianBlocked;
    if (!events.getLevel(Level::AutoCloseSwitch) || blocked) {
        autoCloseTimer.stop();   // counts again from the start once it is free
    } else if (!autoCloseTimer.isRunning() && !autoCloseTimer.isDue()) {
        autoCloseTimer.start(static_cast<uint32_t>(pub.getAutoCloseDelay()) * 1000);
    }
}

void GateController::startIdleTimers()
{
    lockTimer.start(static_cast<uint32_t>(adv.getGateIdleLockTimeoutSeconds()) * 1000);
    lightTimer.start(static_cast<uint32_t>(pub.getPassageLightDelay()) * 1000);
}

// Lock after the idle timeout, or straight away when fully closed.
bool GateController::holdLockAndLight() const
{
    // Motor still running out after a stop, waiting for the safeties, or a start busy (pre-warning, unlock movement)
    // (the run-out timer is due between firing and the next check)
    return untilStandstillTimer.isRunning() || untilStandstillTimer.isDue() || waitingForSafeties ||
           startStep != StartStep::Idle;
}

// Before a start: light on, and release the lock when it is locked (the beacon goes on with it).
bool GateController::lightOnAndUnlock()
{
    if (!outputs.isPassageLightOn()) {
        outputs.passageLightOn();
    }
    if (startStep != StartStep::Idle || !outputs.isLocked()) {
        return false;
    }
    ESP_LOGI(TAG, "[StartMotor] Lock is engaged, unlocking...");
    outputs.disengageLock();
    return true;
}

// After a stop: lock once the gate stood still long enough, light off after its delay
// (both right away when fully closed).
void GateController::updateLockAndLight()
{
    if (holdLockAndLight()) {
        return;
    }
    if (!outputs.isLocked() &&
        ((lockTimer.isDue() && !motion.getMoving()) ||
         (step == MainLoopStep::ClosingNormalStop && completeClose))) {
        outputs.engageLock();
    }
    if (outputs.isPassageLightOn() && !motion.getMoving() &&
        (lightTimer.isDue() || completeClose)) {
        outputs.passageLightOff();
    }
}
