#include "app_controller/gate_controller.h"

#include <cmath>

#include "config/advanced_settings.h"
#include "config/config_storage.h"
#include "config/public_settings.h"
#include "config/teach_settings.h"
#include "esp_log.h"
#include "signals/signals.h"
#include "hal_counter/hal_counter.h"
#include "hal_io/hal_io.h"
#include "hal_motor/hal_motor.h"
#include "motor_control/time_util.h"

static const char* TAG = "gate";

// Presses that wait (set) until a state function handles and clears them.
static const uint32_t kStatePresses = Events::bit(Event::Osc) | Events::bit(Event::Pedestrian) |
                                      Events::bit(Event::Open) | Events::bit(Event::Close);
// Everything else except the two that update() and applySettingsIfAsked() clear: only wakes the gate.
static const uint32_t kWakeOnly = kAllEvents & ~kStatePresses &
                                  ~Events::bit(Event::AutoCloseToggle) & ~Events::bit(Event::ApplySettings);

GateController::GateController(Io& io, Events& events, Motor& motor, Counter& counter,
                               const PublicSettings& pub, AdvancedSettings& adv,
                               TeachSettings& teach, ConfigStorage& store)
    : io(io), events(events), motor(motor), counter(counter), pub(pub), adv(adv), teach(teach), store(store),
      safety(events, adv), safetyActions(motor, io, safety, adv), commands(events), outputs(io, adv),
      motion(motor, counter, io, adv, events), ramp(motor), teachSeq(*this), lockTimer(events), lightTimer(events), maxRunTimer(events),
      simOpenTimer(events), autoCloseTimer(events)
{
    // New: blocking waits in these parts refresh the status first, so Modbus sees the outputs change.
    outputs.setWaitHandler([this] { publishStatus(); });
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
    return trace;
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
    lastUpdateMs = nowMs();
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
    case GateCommand::Open:            events.set(Event::Open); break;
    case GateCommand::Close:           events.set(Event::Close); break;
    case GateCommand::Osc:             events.set(Event::Osc); break;
    case GateCommand::Pedestrian:      events.set(Event::Pedestrian); break;
    case GateCommand::ToggleAutoClose: events.set(Event::AutoCloseToggle); break;
    case GateCommand::ApplySettings:   events.set(Event::ApplySettings); break;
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
    s.rpm = rpm;
    s.speedDuty = motor.getSpeed();
    s.torqueDuty = motor.getTorque();
    s.moving = motion.getMoving();
    s.locked = outputs.isLocked();
    s.flash = outputs.isFlashOn();
    s.passageLight = outputs.isPassageLightOn();
    s.autoClose = commands.autoClose;
    s.pedestrianMode = pedestrianMode;
    s.completeOpen = completeOpen;
    s.completeClose = completeClose;
    s.photocellTriggered = safety.isPhotocellTriggered();
    s.safetyEdgeTriggered = safety.isSafetyEdgeTriggered();
    s.torqueLimitTriggered = safety.isTorqueLimitTriggered();
    s.actualDirectionOpening = actualDirectionOpening;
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
                setMainLoopStep(MainLoopStep::OpeningNormalStop, "Max run time restart");
            } else if (step == MainLoopStep::Closing) {
                setMainLoopStep(MainLoopStep::ClosingNormalStop, "Max run time restart");
            }
        } else {
            setMainLoopStep(MainLoopStep::Teach, "EntryPoint initialization");
            teachSeq.run();
        }

        normalOperation();   // returns only when restartRequested is set
    }
}

void GateController::normalOperation()
{
    int64_t lastPrintMs = 0;
    bool lastDirectionHigh = io.hasFeedbackDirection() ? io.isHigh(Input::FeedbackDirection) : false;

    // Presses during teach or homing are not commands (the old polling did not see them either).
    events.clearMask(kAllEvents & ~Events::bit(Event::ApplySettings));

    // Main operation loop: read inputs, update state, dispatch the state handler, sleep until an event.
    while (!restartRequested) {
        // Direction pin (only wired when the quadrature encoder is not used).
        if (io.hasFeedbackDirection()) {
            const bool directionHigh = io.isHigh(Input::FeedbackDirection);
            if (directionHigh != lastDirectionHigh) {
                actualDirectionOpening = directionHigh;   // high = opening, same as backtrack (C# read low = opening)
                lastDirectionHigh = directionHigh;
            }
        }

        if (motion.getMoving()) {
            updatePositionAndRpm();

            if (trace.due()) {
                const char traceDir = step == MainLoopStep::Closing ? 'C'
                                    : step == MainLoopStep::Opening ? 'O' : '?';
                const char traceRamp = ramp.rampingDown() ? 'D' : (ramp.rampingUp() ? 'U' : '-');
                trace.record(position, motor.getSpeed(), rpm, traceDir, traceRamp,
                              events.getLevel(Level::Lso), events.getLevel(Level::Lsc));
            }
        }

        if (nowMs() - lastPrintMs >= 2000) {
            ESP_LOGD(TAG, "Status: counterTotal=%lld, torque=%.2f, speed (rpm)=%.2f, POS_O=%lld",
                     static_cast<long long>(position), motor.getTorque(), rpm,
                     static_cast<long long>(teach.getPosO()));
            lastPrintMs = nowMs();
        }

        // Inputs: button levels; presses stay set as events until a state clears them
        commands.update();
        applySettingsIfAsked();   // was PollRemoteCommands(); ProcessModbusCli/DrainMbLog -> Modbus task
        events.clearMask(kWakeOnly);   // these only wake the gate; it reads their level

        isLsoActivated();
        isLscActivated();

        safety.pollPhotocell();
        safety.pollSafetyEdge();
        safetyActions.handleSafetyEdgeIfNeeded(adv.getBtAftSe(), interruptedMovement(), actualDirectionOpening);
        safety.pollTorqueLimit();

        engageLockAfterMotorStop();
        passageLightOffAfterMotorStop();

        // While auto-close is on and SF_C is triggered, the lock and light wait; they count again from when it clears.
        const bool holdIdle = commands.autoClose && !safety.closeOk() && !motion.getMoving();
        if (holdIdle) {
            lockTimer.stop();
            lightTimer.stop();
        } else if (idleHeld && !motion.getMoving()) {
            startIdleTimers();
        }
        idleHeld = holdIdle;

        updateAutoCloseTimer();

        switch (step) {
        case MainLoopStep::Closing:                     stateClosing(); break;
        case MainLoopStep::ClosingNormalStop:           stateClosingNormalStop(); break;
        case MainLoopStep::Opening:                     stateOpening(); break;
        case MainLoopStep::OpeningNormalStop:           stateOpeningNormalStop(); break;
        case MainLoopStep::SafetyCloseAfterClosing:     stateSafetyCloseAfterClosing(); break;
        case MainLoopStep::SafetyOpenCloseAfterClosing: stateSafetyOpenCloseAfterClosing(); break;
        case MainLoopStep::SafetyOpenAfterOpening:      stateSafetyOpenAfterOpening(); break;
        case MainLoopStep::SafetyOpenCloseAfterOpening: stateSafetyOpenCloseAfterOpening(); break;
        default: break;
        }

        ramp.tick();       // new: replaces RampUpThread / RampDownThread
        publishStatus();    // new: snapshot for Modbus / web

        // Sleep until something new happens: 10 ms while the motor runs (ramp, speed zones, position);
        // while it is still, only an event wakes it (the timers set Event::Timer).
        // Presses still waiting for a state are left out of the mask, so they do not wake it again.
        const uint32_t waiting = events.get() & kStatePresses;
        events.wait(kAllEvents & ~waiting, motion.getMoving() ? kPollIntervalMs : Events::kWaitForever);
    }
}

void GateController::setMainLoopStep(MainLoopStep newStep, const char* reason)
{
    if (step != newStep) {
        ESP_LOGI(TAG, "State: %s | Reason: %s", toString(newStep), reason);
        step = newStep;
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

void GateController::stateClosing()
{
    // 1. Safety transition: exit immediately if triggered
    if (!safety.closeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_C()");

        if (atPedestrianPosition && checkPedestrianZone()) {
            events.set(Event::Pedestrian);
            atPedestrianPosition = false;
        }
        setMainLoopStep(MainLoopStep::SafetyCloseAfterClosing, "Safety triggered during closing");
        return;
    } else if (!safety.edgeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O_C()");
        setMainLoopStep(MainLoopStep::SafetyOpenCloseAfterClosing, "Safety triggered during closing");
        return;
    }

    // 2. Stop/limit transition: exit immediately if triggered
    if (events.isSet(Event::Osc) || events.isSet(Event::Open) || lscActivated) {
        ESP_LOGI(TAG, "Stop/limit triggered");
        events.clear(Event::Open);
        events.clear(Event::Osc);
        if (lscActivated) {
            motion.setPosition(0);
        }
        setMainLoopStep(MainLoopStep::ClosingNormalStop, "Stop/limit triggered during closing");
        adv.increaseStopCount();
        stopCountSaved = false;
        return;
    }

    // 3. Normal closing operation
    if (completeOpen && !events.getLevel(Level::Lso)) {
        completeOpen = false;
        lsoActivated = false;
        teach.setPosA(teach.getPosO());
        motion.setPosition(teach.getPosO());
    }

    // Pedestrian: always stop at the pedestrian opening
    if (pedestrianMode) {
        const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
        if (distanceToPedes <= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            setMainLoopStep(MainLoopStep::ClosingNormalStop, "Pedestrian hold: reached pedestrian opening");
            return;
        }
    }

    // 4. Set motor speed and start closing
    startMotor(Direction::Close);
    setMotorSpeed();

    // 5. Pedestrian mode handling
    if (events.isSet(Event::Pedestrian)) {
        switch (checkPedestrianDirection()) {
        case 1:    // close gate to pedestrian
            pedestrianMode = true;
            motion.setTarget(pedestrianPulses());
            events.clear(Event::Pedestrian);
            setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing");
            break;
        case 0:    // close gate completely
            events.clear(Event::Pedestrian);
            setMainLoopStep(MainLoopStep::ClosingNormalStop, "Pedestrian mode closing complete");
            break;
        case -1:   // open gate to pedestrian (both flags stay set, stateClosingNormalStop() uses them)
            pedestrianMode = true;
            setMainLoopStep(MainLoopStep::ClosingNormalStop, "Pedestrian mode opening");
            break;
        }
    }
}

void GateController::stateClosingNormalStop()
{
    stopMotor();

    // Stop any ramp and reset the torque retry counter
    ramp.clear();
    torqueRetryCounter = 0;

    // Post-teach and pedestrian hold
    if (closeAfterTeach && events.getLevel(Level::PedestrianHeld) && !commands.autoClose) {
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

    if (lscActivated && completeClose) {
        // LSC reached: stop and clear the torque alarm, then handle buttons below
        motor.setRun(false);
        motor.setSpeed(0.0f);
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), actualDirectionOpening);
    } else if (!lscActivated && completeClose) {
        // Marked complete but LSC not reached: push with extra force
        motor.setSpeed(static_cast<float>(adv.getSpdExtForce()));
        motor.setTorque(adv.getTqOps());
        motor.setDirection(Direction::Close);
        motor.setRun(true);
        ESP_LOGD(TAG, "[EXTRA FORCE] SPD_EXT_FORCE: %.2f", adv.getSpdExtForce());
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), actualDirectionOpening);
        return;
    }

    // Wait for the motor to stop
    while (updatePositionAndRpm(true, false) > 0) {
        pollAndLatchInputCommands();
        sleepMs(kPollIntervalMs);
    }

    passageLightOffAfterMotorStop();

    // Save the stop counter if it changed
    if (!stopCountSaved) {
        stopCountSaved = true;
        store.saveStopCount(adv.getStopCount());
    }

    isLsoActivated();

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
            setMainLoopStep(MainLoopStep::Opening, "Simulated open command (duration test)");
            return;
        }
    } else {
        simOpenTimer.stop();
    }

    updateAutoCloseTimer();

    // Auto-close
    if (commands.autoClose && safety.closeOk() && (checkPedestrianDirection() == 0 || lsoActivated) &&
        !events.getLevel(Level::OpenHeld) && !events.isSet(Event::Open) &&
        autoCloseTimer.isDue()) {
        if (events.getLevel(Level::PedestrianHeld)) {
            return;   // no auto-close while pedestrian is held
        }
        events.clear(Event::Osc);
        setMainLoopStep(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    // Buttons (priority: Open, Close, OSC, Pedestrian)
    if (events.isSet(Event::Open)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Open);

        if (!lsoActivated) {   // only if the gate is not fully open
            events.clear(Event::Osc);   // new movement starts: drop pending OSC
            if (checkPedestrianDirection() == -1 && events.getLevel(Level::PedestrianHeld)) {
                pedestrianMode = true;
            }
            setMainLoopStep(MainLoopStep::Opening, "Open button pressed");
        }
        return;
    }

    isLscActivated();

    if (events.isSet(Event::Close)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Close);

        if (!completeClose && !lscActivated) {   // only if the gate is not fully closed
            events.clear(Event::Osc);
            if (checkPedestrianDirection() == 1 && events.getLevel(Level::PedestrianHeld)) {
                pedestrianMode = true;
            }
            setMainLoopStep(MainLoopStep::Closing, "Close button pressed");
        }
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
        setMainLoopStep(MainLoopStep::Opening, "OSC button pressed");
        return;
    }

    if (events.isSet(Event::Pedestrian)) {
        events.clear(Event::Pedestrian);
        events.clear(Event::Osc);

        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing"); break;
        case 0:  pedestrianMode = false; setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing complete"); break;
        case -1: pedestrianMode = true;  setMainLoopStep(MainLoopStep::Opening, "Pedestrian mode opening"); break;
        }
        return;
    }

    updatePedestrianMode();
}

void GateController::stateOpening()
{
    // 1. Safety transition: exit immediately if triggered
    if (!safety.openOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O()");
        setMainLoopStep(MainLoopStep::SafetyOpenAfterOpening, "Safety triggered during opening");
        return;
    } else if (!safety.edgeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O_C()");
        setMainLoopStep(MainLoopStep::SafetyOpenCloseAfterOpening, "Safety triggered during opening");
        return;
    }

    // 2. Stop/limit transition: exit immediately if triggered
    if (events.isSet(Event::Osc) || events.isSet(Event::Close) || lsoActivated) {
        ESP_LOGI(TAG, "Stop/limit triggered");
        events.clear(Event::Close);
        events.clear(Event::Osc);
        pedestrianMode = false;
        setMainLoopStep(MainLoopStep::OpeningNormalStop, "Stop/limit triggered during opening");
        return;
    }

    // 3. Normal opening operation
    if (completeClose && !events.getLevel(Level::Lsc)) {
        completeClose = false;
        lscActivated = false;
        teach.setPosA(0);
        motion.setPosition(0);
    }

    // Pedestrian: always stop at the pedestrian opening
    if (pedestrianMode) {
        const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
        if (distanceToPedes >= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            setMainLoopStep(MainLoopStep::OpeningNormalStop, "Pedestrian hold: reached pedestrian opening");
            return;
        }
    }

    // 4. Set motor speed and start opening
    startMotor(Direction::Open);
    setMotorSpeed();

    // 5. Pedestrian mode handling
    if (events.isSet(Event::Pedestrian)) {
        switch (checkPedestrianDirection()) {
        case 1:    // close gate to pedestrian
            pedestrianMode = true;
            events.clear(Event::Pedestrian);
            setMainLoopStep(MainLoopStep::OpeningNormalStop, "Pedestrian mode closing");
            break;
        case 0:    // close gate completely
            events.clear(Event::Pedestrian);
            setMainLoopStep(MainLoopStep::OpeningNormalStop, "Pedestrian mode closing complete");
            break;
        case -1:   // open gate to pedestrian
            pedestrianMode = true;
            motion.setTarget(pedestrianPulses());
            events.clear(Event::Pedestrian);
            setMainLoopStep(MainLoopStep::Opening, "Pedestrian mode opening");
            break;
        }
    }
}

void GateController::stateOpeningNormalStop()
{
    stopMotor();

    ramp.clear();
    torqueRetryCounter = 0;

    completeOpen = lsoActivatedLatched && !motion.getMoving();

    if (lsoActivated && completeOpen) {
        // LSO reached: stop and clear the torque alarm, then handle buttons below
        motor.setRun(false);
        motor.setSpeed(0.0f);
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), actualDirectionOpening);
    } else if (!lsoActivated && completeOpen) {
        // Marked complete but LSO not reached: push with extra force
        motor.setSpeed(static_cast<float>(adv.getSpdExtForce()));
        motor.setTorque(adv.getTqOps());
        motor.setDirection(Direction::Open);
        motor.setRun(true);
        ESP_LOGD(TAG, "[EXTRA FORCE] SPD_EXT_FORCE: %.2f", adv.getSpdExtForce());
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), actualDirectionOpening);
        return;
    }

    // Wait for the motor to stop
    while (updatePositionAndRpm(true, false) > 0) {
        pollAndLatchInputCommands();
        sleepMs(kPollIntervalMs);
    }

    passageLightOffAfterMotorStop();

    if (!stopCountSaved) {
        stopCountSaved = true;
        store.saveStopCount(adv.getStopCount());
    }

    isLsoActivated();

    updateAutoCloseTimer();

    // Auto-close
    if (commands.autoClose && safety.closeOk() && (checkPedestrianDirection() == 0 || lsoActivated) &&
        autoCloseTimer.isDue() &&
        !events.getLevel(Level::OpenHeld) && !events.isSet(Event::Open)) {
        if (events.getLevel(Level::PedestrianHeld)) {
            const int pedDir = checkPedestrianDirection();
            // Pedestrian held and above pedestrian position: auto-close only down to pedestrian opening
            if (pedDir == 1) {
                events.clear(Event::Osc);
                atPedestrianPosition = false;
                pedestrianMode = true;
                setMainLoopStep(MainLoopStep::Closing, "Auto-close to pedestrian position (pedestrian held)");
            }
            // Already at pedestrian position (or below): stay there
            return;
        }
        events.clear(Event::Osc);
        setMainLoopStep(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    if (events.isSet(Event::Open)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Open);

        if (!lsoActivated) {
            events.clear(Event::Osc);
            if (checkPedestrianDirection() == -1 && events.getLevel(Level::PedestrianHeld)) {
                pedestrianMode = true;
            }
            setMainLoopStep(MainLoopStep::Opening, "Open button pressed");
        }
        return;
    }

    if (events.isSet(Event::Close)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Close);
        events.clear(Event::Osc);   // close wins, drop any pending OSC

        if (checkPedestrianDirection() == 1 && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;
        }
        setMainLoopStep(MainLoopStep::Closing, "Close button pressed");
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
        setMainLoopStep(MainLoopStep::Closing, "OSC button pressed");
        return;
    }

    if (events.isSet(Event::Pedestrian)) {
        events.clear(Event::Pedestrian);
        events.clear(Event::Osc);

        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing"); break;
        case 0:  pedestrianMode = false; setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing complete"); break;
        case -1: pedestrianMode = true;  setMainLoopStep(MainLoopStep::Opening, "Pedestrian mode opening"); break;
        }
        return;
    }

    updatePedestrianMode();
}

void GateController::stateSafetyCloseAfterClosing()
{
    stopMotor();
    ramp.clear();

    if (safety.pollTorqueLimit()) {
        ++torqueRetryCounter;
        ESP_LOGI(TAG, "Safety retry count: %d/%d", torqueRetryCounter, adv.getTorqueRetryMaxCount());

        // Always perform the reset/backtrack, even on the last retry
        safetyActions.resetTorqueLimitIfTriggered(adv.getBtAftTqLmt(), interruptedMovement(), actualDirectionOpening);

        if (torqueRetryCounter > adv.getTorqueRetryMaxCount()) {
            ESP_LOGI(TAG, "Safety retry max reached. Stopping further retries.");
            setMainLoopStep(MainLoopStep::ClosingNormalStop, "Retry max reached in safety close after closing");
        }
        return;
    }

    if (!adv.getWaitScDc()) {
        if (atPedestrianPosition && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;   // keep pedestrian mode for the resumed opening
        }
        setMainLoopStep(MainLoopStep::Opening, "Safety close after closing interrupt");
    } else if (adv.getSafetyResume()) {
        waitForAllSafetiesOkAndLatchInputs();
        setMainLoopStep(MainLoopStep::Closing, "Safety close after closing resume");
    } else {
        waitForAllSafetiesOkAndLatchInputs();
        setMainLoopStep(MainLoopStep::ClosingNormalStop, "Safety close after closing normal stop");
    }
}

void GateController::stateSafetyOpenAfterOpening()
{
    stopMotor();
    ramp.clear();

    if (safety.pollTorqueLimit()) {
        ++torqueRetryCounter;
        ESP_LOGI(TAG, "Safety retry count: %d/%d", torqueRetryCounter, adv.getTorqueRetryMaxCount());

        safetyActions.resetTorqueLimitIfTriggered(adv.getBtAftTqLmt(), interruptedMovement(), actualDirectionOpening);

        if (torqueRetryCounter > adv.getTorqueRetryMaxCount()) {
            ESP_LOGI(TAG, "Safety retry max reached. Stopping further retries.");
            setMainLoopStep(MainLoopStep::OpeningNormalStop, "Retry max reached in safety open after opening");
        }
        return;
    }

    if (!adv.getWaitSoDo()) {
        setMainLoopStep(MainLoopStep::Closing, "Safety open after opening interrupt");
    } else if (adv.getSafetyResume()) {
        waitForAllSafetiesOkAndLatchInputs();
        setMainLoopStep(MainLoopStep::Opening, "Safety open after opening resume");
    } else {
        waitForAllSafetiesOkAndLatchInputs();
        setMainLoopStep(MainLoopStep::OpeningNormalStop, "Safety open after opening normal stop");
    }
}

void GateController::stateSafetyOpenCloseAfterClosing()
{
    stopMotor(true);
    ramp.clear();

    waitForAllSafetiesOkAndLatchInputs();

    // Latched commands first
    if (events.isSet(Event::Open)) {
        atPedestrianPosition = false;
        events.clear(Event::Open);
        setMainLoopStep(MainLoopStep::Opening, "Open button pressed after safety");
        return;
    }
    if (events.isSet(Event::Close)) {
        atPedestrianPosition = false;
        events.clear(Event::Close);
        setMainLoopStep(MainLoopStep::Closing, "Close button pressed after safety");
        return;
    }
    if (events.isSet(Event::Osc)) {
        atPedestrianPosition = false;
        events.clear(Event::Osc);
        setMainLoopStep(MainLoopStep::Opening, "OSC button pressed after safety");
        return;
    }
    if (events.isSet(Event::Pedestrian)) {
        atPedestrianPosition = false;
        events.clear(Event::Pedestrian);
        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing after safety"); break;
        case 0:  pedestrianMode = false; setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing complete after safety"); break;
        case -1: pedestrianMode = true;  setMainLoopStep(MainLoopStep::Opening, "Pedestrian mode opening after safety"); break;
        }
        return;
    }

    // No command latched: resume as configured
    if (!adv.getWaitSocDc()) {
        setMainLoopStep(MainLoopStep::Opening, "Safety open close after closing interrupt");
    } else if (adv.getSafetyResume()) {
        setMainLoopStep(MainLoopStep::Closing, "Safety open close after closing resume");
    } else {
        setMainLoopStep(MainLoopStep::ClosingNormalStop, "Safety open close after closing normal stop");
    }
}

void GateController::stateSafetyOpenCloseAfterOpening()
{
    stopMotor(true);
    ramp.clear();

    waitForAllSafetiesOkAndLatchInputs();

    // Latched commands first
    if (events.isSet(Event::Open)) {
        atPedestrianPosition = false;
        events.clear(Event::Open);
        setMainLoopStep(MainLoopStep::Opening, "Open button pressed after safety");
        return;
    }
    if (events.isSet(Event::Close)) {
        atPedestrianPosition = false;
        events.clear(Event::Close);
        setMainLoopStep(MainLoopStep::Closing, "Close button pressed after safety");
        return;
    }
    if (events.isSet(Event::Osc)) {
        atPedestrianPosition = false;
        events.clear(Event::Osc);
        setMainLoopStep(MainLoopStep::Opening, "OSC button pressed after safety");
        return;
    }
    if (events.isSet(Event::Pedestrian)) {
        atPedestrianPosition = false;
        events.clear(Event::Pedestrian);
        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing after safety"); break;
        case 0:  pedestrianMode = false; setMainLoopStep(MainLoopStep::Closing, "Pedestrian mode closing complete after safety"); break;
        case -1: pedestrianMode = true;  setMainLoopStep(MainLoopStep::Opening, "Pedestrian mode opening after safety"); break;
        }
        return;
    }

    // No command latched: resume as configured
    if (!adv.getWaitSocDo()) {
        setMainLoopStep(MainLoopStep::Closing, "Safety open close after opening interrupt");
    } else if (adv.getSafetyResume()) {
        setMainLoopStep(MainLoopStep::Opening, "Safety open close after opening resume");
    } else {
        setMainLoopStep(MainLoopStep::OpeningNormalStop, "Safety open close after opening normal stop");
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

    // 2. Passage light on
    if (!outputs.isPassageLightOn()) {
        outputs.passageLightOn();
    }

    // 3. Unlock if needed
    if (outputs.isLocked()) {
        ESP_LOGI(TAG, "[StartMotor] Lock is engaged, unlocking...");

        const bool preWarning = lockTimer.isDue() || justClosed;
        outputs.disengageLock(preWarning ? pub.getBeaconPreWarningTime() * 1000 : 0);
        if (preWarning) {
            justClosed = false;
        }

        // Unlock movement: briefly drive in the close direction to free the solenoid
        if (direction == Direction::Open && adv.getSolenoidMagnet()) {
            ESP_LOGI(TAG, "[StartMotor] Performing unlock movement.");
            motor.setSpeed(static_cast<float>(adv.getSpdUnlck()));
            motor.setTorque(adv.getTqOps());
            motor.setDirection(Direction::Close);
            motor.setRun(true);
            publishStatus();   // new: keep the Modbus status current during the wait
            sleepMs(adv.getUnlckMoveTime());
        }
    }

    // 4. Start the movement: speed zones only while opening or closing, else the slow teach speed
    const bool normal = step == MainLoopStep::Opening || step == MainLoopStep::Closing;
    motion.setOpenPosition(teach.getPosO());
    motion.start(direction, normal ? Motion::Profile::Normal : Motion::Profile::Teach,
                 pedestrianMode ? pedestrianPulses() : Motion::kNoTarget);
    ESP_LOGI(TAG, "Motor started.");

    // 5. Timers
    lockTimer.stop();
    lightTimer.stop();
    maxRunTimer.start(static_cast<uint32_t>(adv.getMaxRunTime()) * 1000);
}

void GateController::stopMotor(bool forceStop)
{
    // Always drops the ramp and the beat, even when not moving.
    const bool wasMoving = motion.getMoving();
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
        ESP_LOGI(TAG, "Normal stop executed");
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

void GateController::setMotorSpeed()
{
    switch (step) {
    case MainLoopStep::Teach:
        // Teach / homing: slow teach speed and the low safety torque.
        motor.setSpeed(static_cast<float>(adv.getSpdTch()));
        motor.setTorque(adv.getTqSfty());
        break;

    case MainLoopStep::Opening:
        // Near the end (APP_O pulses before fully open, or before the pedestrian position): slow down.
        // Otherwise: ramp up to the fast opening speed.
        if (position >= teach.getPosO() - adv.getAppOPulses() ||
            (pedestrianMode && position >= pedestrianPulses() - adv.getAppOPulses())) {
            if (!loggedLowSpeedOpening) {
                loggedLowSpeedOpening = true;
                ESP_LOGI(TAG, "[SPEED] Opening low speed activated: counterTotal=%lld, APP_O_Pulses=%d, POS_O=%lld",
                         static_cast<long long>(position), adv.getAppOPulses(),
                         static_cast<long long>(teach.getPosO()));
            }
            ramp.tryStartDown(adv.getSpdLoO(), adv.getDecO());
        } else {
            ramp.tryStartUp(adv.getSpdHiO(), adv.getAccO());
        }
        motor.setTorque(adv.getTqOps());   // opening always uses normal torque
        break;

    case MainLoopStep::Closing:
        // Near the end (APP_C pulses before fully closed, or before the pedestrian position): slow down.
        // Otherwise: ramp up to the fast closing speed.
        if (position <= adv.getAppCPulses() ||
            (pedestrianMode && position <= pedestrianPulses() + adv.getAppCPulses())) {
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
        if (position <= adv.getTqSftyZoneStrtPulses() && position >= adv.getTqSftyZoneStopPulses()) {
            if (lastMotorSpeedStep != MainLoopStep::Closing) {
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

    lastMotorSpeedStep = step;   // lets the next call see whether a close just started
}

int GateController::updatePositionAndRpm(bool updateRpm, bool updatePosition)
{
    // Created on first use, like the C# null check (quadrature: Hall A + B, else Hall A only).
    if (!counter.isStarted()) {
        counter.begin(adv.getUseQuadratureEncoder());
    }

    // pulseCounter.Reset(): read the count and set it back to 0.
    const int32_t actualCount = counter.takeCount();

    const int64_t now = nowMs();
    if (updateRpm) {
        const int64_t dtMs = now - lastUpdateMs;
        if (dtMs > 0) {
            const float rotationsPerMs = static_cast<float>(actualCount) / adv.getEncPpr() / static_cast<float>(dtMs);
            rpm = std::fabs(rotationsPerMs * 60.0f * 1000.0f);
        }
    }
    lastUpdateMs = now;

    if (updatePosition) {
        if (adv.getUseQuadratureEncoder()) {
            // Signed count: positive = opening, negative = closing.
            const int64_t delta = adv.getInvertEncoderCount() ? -actualCount : actualCount;
            position += delta;

            // Keep the direction in sync (no feedback pin in quadrature mode).
            if (delta > 0) {
                actualDirectionOpening = true;
            } else if (delta < 0) {
                actualDirectionOpening = false;
            }
        } else {
            // Single pulse: direction comes from the feedback pin.
            const bool effectiveDirection = actualDirectionOpening ^ adv.getInvertEncoderCount();
            if (effectiveDirection) {   // flag flipped with the pin read above, so counting is unchanged
                position += actualCount;
            } else {
                position -= actualCount;
            }
        }
    }

    if (pedestrianMode) {
        const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
        if (step == MainLoopStep::Closing && distanceToPedes <= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            setMainLoopStep(MainLoopStep::ClosingNormalStop, "Pedestrian mode closing reached");
        } else if (step == MainLoopStep::Opening && distanceToPedes >= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            setMainLoopStep(MainLoopStep::OpeningNormalStop, "Pedestrian mode opening reached");
        }
    }

    checkMaxRunTimeExceeded();
    return static_cast<int>(rpm);
}

bool GateController::isLsoActivated()
{
    const bool activated = events.getLevel(Level::Lso);
    if (activated) {
        lsoActivatedLatched = true;
        if (teach.getPosO() > 0) {
            motion.setPosition(teach.getPosO());
        }
    }
    return lsoActivated = activated;
}

bool GateController::isLscActivated()
{
    const bool activated = events.getLevel(Level::Lsc);
    if (activated) {
        lscActivatedLatched = true;
        motion.setPosition(0);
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

bool GateController::isInPedestrianArea() const
{
    const int64_t distance = motion.getPosition() - pedestrianPulses();
    const double margin = adv.getPedesPosMarginPulses();
    return distance >= -margin && distance <= margin;
}

void GateController::updatePedestrianMode()
{
    if (isInPedestrianArea()) {
        pedestrianMode = false;
    } else if (events.getLevel(Level::PedestrianHeld)) {
        pedestrianMode = true;
    }
}

void GateController::pollSafetyInputs()
{
    safety.pollPhotocell();
    safety.pollSafetyEdge();
    safetyActions.resetTorqueLimitIfTriggered(true, interruptedMovement(), actualDirectionOpening);   // no-op when not triggered
    safety.pollTorqueLimit();
}

// False when a safety tripped and was waited out (the motor is restarted in `direction`).
bool GateController::ensureSafetyAndResume(Direction direction)
{
    // Status check only: no torque recovery while the motor may still be moving.
    safety.pollPhotocell();
    safety.pollSafetyEdge();
    safety.pollTorqueLimit();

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

void GateController::waitForAllSafetiesOkAndLatchInputs()
{
    events.clearMask(kStatePresses);
    commands.update();

    while (!safety.allOk()) {
        sleepMs(kPollIntervalMs);
        pollAndLatchInputCommands();   // keep latching buttons and remote commands
        pollSafetyInputs();
    }
}

void GateController::pollAndLatchInputCommands()
{
    commands.update();

    applySettingsIfAsked();   // was PollRemoteCommands()
    updateAutoCloseTimer();
    publishStatus();
}

void GateController::updateAutoCloseTimer()
{
    const bool pedestrianBlocked = events.getLevel(Level::PedestrianHeld) &&
        (step == MainLoopStep::ClosingNormalStop || checkPedestrianDirection() == 0);
    const bool blocked = !safety.closeOk() || events.getLevel(Level::OpenHeld) ||
        events.isSet(Event::Open) || pedestrianBlocked;
    if (!commands.autoClose || blocked) {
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
void GateController::engageLockAfterMotorStop()
{
    if ((lockTimer.isDue() && !motion.getMoving()) ||
        (step == MainLoopStep::ClosingNormalStop && completeClose)) {
        outputs.engageLock();
    }
}

void GateController::passageLightOffAfterMotorStop()
{
    if (outputs.isPassageLightOn() && !motion.getMoving() &&
        (lightTimer.isDue() || completeClose)) {
        outputs.passageLightOff();
    }
}
