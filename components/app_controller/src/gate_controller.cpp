#include "app_controller/gate_controller.h"

#include "config/advanced_settings.h"
#include "config/config_storage.h"
#include "config/public_settings.h"
#include "config/teach_settings.h"
#include "esp_log.h"
#include "signals/signals.h"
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
    : io(io), events(events), motor(motor), pub(pub), adv(adv), teach(teach), store(store),
      safety(events, adv), safetyActions(motor, io, safety, adv), commands(events), outputs(io, adv),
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
    s.rpm = motion.getRpm();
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
    int64_t lastPrintMs = 0;

    // Presses during teach or homing are not commands (the old polling did not see them either).
    // Settings stay: web settings and the Modbus auto-close toggle (coil 9) are handled after teach.
    events.clearMask(kAllEvents & ~Events::bit(Event::ApplySettings) & ~Events::bit(Event::AutoCloseToggle));

    // Main operation loop: read inputs, update state, dispatch the state handler, sleep until an event.
    while (!restartRequested) {
        if (motion.getMoving()) {
            updatePositionAndRpm();
        }

        if (nowMs() - lastPrintMs >= 2000) {
            ESP_LOGD(TAG, "Status: counterTotal=%lld, torque=%.2f, speed (rpm)=%.2f, POS_O=%lld",
                     static_cast<long long>(motion.getPosition()), motor.getTorque(), motion.getRpm(),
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
        if (!waitingForSafeties) {   // not during a safety wait (the old wait loop did not do it either)
            safetyActions.handleSafetyEdgeIfNeeded(adv.getBtAftSe(), interruptedMovement(), motion.getOpening());
        }
        safety.pollTorqueLimit();

        engageLockAfterMotorStop();
        passageLightOffAfterMotorStop();

        // While auto-close is on and SF_C is triggered, the lock and light wait; they count again from when it clears.
        // Not during a safety wait: there the lock and light wait until the safeties are clear (as before).
        if (!waitingForSafeties) {
            const bool holdIdle = commands.autoClose && !safety.closeOk() && !motion.getMoving();
            if (holdIdle) {
                lockTimer.stop();
                lightTimer.stop();
            } else if (idleHeld && !motion.getMoving()) {
                startIdleTimers();
            }
            idleHeld = holdIdle;
        }

        updateAutoCloseTimer();

        const uint32_t pressesBefore = events.get() & kStatePresses;   // the presses this state run sees
        runState();         // Opening and Closing also tick Motion (speed zones, ramp, trace)

        publishStatus();    // new: snapshot for Modbus / web

        // The state changed: run the new state right away instead of waiting for an event.
        if (stepChanged) {
            stepChanged = false;
            continue;
        }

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
    case MainLoopStep::Closing:                     enterClosing(); break;
    case MainLoopStep::ClosingNormalStop:           enterClosingNormalStop(); break;
    case MainLoopStep::Opening:                     enterOpening(); break;
    case MainLoopStep::OpeningNormalStop:           enterOpeningNormalStop(); break;
    case MainLoopStep::SafetyCloseAfterClosing:     enterSafetyCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenCloseAfterClosing: enterSafetyOpenCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenAfterOpening:      enterSafetyOpenAfterOpening(); break;
    case MainLoopStep::SafetyOpenCloseAfterOpening: enterSafetyOpenCloseAfterOpening(); break;
    default: break;
    }
}

void GateController::runState()
{
    switch (step) {
    case MainLoopStep::Closing:                     runClosing(); break;
    case MainLoopStep::ClosingNormalStop:           runClosingNormalStop(); break;
    case MainLoopStep::Opening:                     runOpening(); break;
    case MainLoopStep::OpeningNormalStop:           runOpeningNormalStop(); break;
    case MainLoopStep::SafetyCloseAfterClosing:     runSafetyCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenCloseAfterClosing: runSafetyOpenCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenAfterOpening:      runSafetyOpenAfterOpening(); break;
    case MainLoopStep::SafetyOpenCloseAfterOpening: runSafetyOpenCloseAfterOpening(); break;
    default: break;
    }
}

void GateController::exitState(MainLoopStep state)
{
    switch (state) {
    case MainLoopStep::Closing:                     exitClosing(); break;
    case MainLoopStep::ClosingNormalStop:           exitClosingNormalStop(); break;
    case MainLoopStep::Opening:                     exitOpening(); break;
    case MainLoopStep::OpeningNormalStop:           exitOpeningNormalStop(); break;
    case MainLoopStep::SafetyCloseAfterClosing:     exitSafetyCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenCloseAfterClosing: exitSafetyOpenCloseAfterClosing(); break;
    case MainLoopStep::SafetyOpenAfterOpening:      exitSafetyOpenAfterOpening(); break;
    case MainLoopStep::SafetyOpenCloseAfterOpening: exitSafetyOpenCloseAfterOpening(); break;
    default: break;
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

void GateController::enterClosing()
{
}

void GateController::runClosing()
{
    // Already closing: a Close press means nothing (it would close the gate again after the next stop)
    events.clear(Event::Close);

    // 1. Safety transition: exit immediately if triggered
    if (!safety.closeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_C()");

        if (atPedestrianPosition && checkPedestrianZone()) {
            events.set(Event::Pedestrian);
            atPedestrianPosition = false;
        }
        goTo(MainLoopStep::SafetyCloseAfterClosing, "Safety triggered during closing");
        return;
    } else if (!safety.edgeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O_C()");
        goTo(MainLoopStep::SafetyOpenCloseAfterClosing, "Safety triggered during closing");
        return;
    }

    // 2. Stop/limit transition: exit immediately if triggered
    if (events.isSet(Event::Osc) || events.isSet(Event::Open) || lscActivated) {
        ESP_LOGI(TAG, "Stop/limit triggered");
        // Open is kept: ClosingNormalStop opens after the motor stands still (stop, then reverse)
        events.clear(Event::Osc);
        if (lscActivated) {
            motion.setPosition(0);
        }
        goTo(MainLoopStep::ClosingNormalStop, "Stop/limit triggered during closing");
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
            goTo(MainLoopStep::ClosingNormalStop, "Pedestrian hold: reached pedestrian opening");
            return;
        }
    }

    // 4. Start closing (Motion keeps the speed up to date)
    startMotor(Direction::Close);

    // 5. Pedestrian mode handling
    if (events.isSet(Event::Pedestrian)) {
        switch (checkPedestrianDirection()) {
        case 1:    // close gate to pedestrian
            pedestrianMode = true;
            motion.setTarget(pedestrianPulses());
            events.clear(Event::Pedestrian);
            goTo(MainLoopStep::Closing, "Pedestrian mode closing");
            break;
        case 0:    // close gate completely
            events.clear(Event::Pedestrian);
            goTo(MainLoopStep::ClosingNormalStop, "Pedestrian mode closing complete");
            break;
        case -1:   // open gate to pedestrian (both flags stay set, runClosingNormalStop() uses them)
            pedestrianMode = true;
            goTo(MainLoopStep::ClosingNormalStop, "Pedestrian mode opening");
            break;
        }
    }

    // 6. While moving: speed zones, ramp, trace (was in the main loop)
    motion.tick();
}

void GateController::exitClosing()
{
}

void GateController::enterClosingNormalStop()
{
    stopMotor();   // also clears the ramp

    // Reset the torque retry counter
    torqueRetryCounter = 0;

    untilStandstillTimer.start(kPollIntervalMs);   // first run-out check 10 ms after the stop (as before)
}

void GateController::runClosingNormalStop()
{
    // Pedestrian held at power-up (e.g. a time switch): the gate only moves on a new press,
    // so make one press, once, after teach or power-up. Then the gate opens to the pedestrian position.
    // This must be in run, not in enter: at power-up enter runs while teach is still busy, and
    // normalOperation() clears all events after that, so the press would be lost.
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
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), motion.getOpening());
    } else if (!lscActivated && completeClose) {
        // Marked complete but LSC not reached: push with extra force
        motor.setSpeed(static_cast<float>(adv.getSpdExtForce()));
        motor.setTorque(adv.getTqOps());
        motor.setDirection(Direction::Close);
        motor.setRun(true);
        ESP_LOGD(TAG, "[EXTRA FORCE] SPD_EXT_FORCE: %.2f", adv.getSpdExtForce());
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), motion.getOpening());
        return;
    }

    // Wait for the motor to stop: measure only when the 10 ms timer fired, not on other wakes
    // (a shorter window can count 0 pulses while the motor still runs out)
    if (untilStandstillTimer.isRunning()) {
        return;
    }
    if (untilStandstillTimer.isDue()) {
        if (motion.readEncoder(true, false) > 0) {
            untilStandstillTimer.start(kPollIntervalMs);
            return;
        }
        untilStandstillTimer.stop();
    }

    // Standstill: lock and light now (the call at the top of the pass came while the motor still ran out)
    engageLockAfterMotorStop();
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
            goTo(MainLoopStep::Opening, "Simulated open command (duration test)");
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
        goTo(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    // Buttons (priority: Open, Close, OSC, Pedestrian)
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
            goTo(MainLoopStep::Closing, "Close button pressed");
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
        goTo(MainLoopStep::Opening, "OSC button pressed");
        return;
    }

    if (events.isSet(Event::Pedestrian)) {
        events.clear(Event::Pedestrian);
        events.clear(Event::Osc);

        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  goTo(MainLoopStep::Closing, "Pedestrian mode closing"); break;
        case 0:  pedestrianMode = false; goTo(MainLoopStep::Closing, "Pedestrian mode closing complete"); break;
        case -1: pedestrianMode = true;  goTo(MainLoopStep::Opening, "Pedestrian mode opening"); break;
        }
        return;
    }

    updatePedestrianMode();
}

void GateController::exitClosingNormalStop()
{
    untilStandstillTimer.stop();
}

void GateController::enterOpening()
{
}

void GateController::runOpening()
{
    // Already opening: an Open press means nothing (it would reopen the gate after the next stop)
    events.clear(Event::Open);

    // 1. Safety transition: exit immediately if triggered
    if (!safety.openOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O()");
        goTo(MainLoopStep::SafetyOpenAfterOpening, "Safety triggered during opening");
        return;
    } else if (!safety.edgeOk()) {
        ESP_LOGI(TAG, "Safety triggered: SF_O_C()");
        goTo(MainLoopStep::SafetyOpenCloseAfterOpening, "Safety triggered during opening");
        return;
    }

    // 2. Stop/limit transition: exit immediately if triggered
    if (events.isSet(Event::Osc) || events.isSet(Event::Close) || lsoActivated) {
        ESP_LOGI(TAG, "Stop/limit triggered");
        // Close is kept: OpeningNormalStop closes after the motor stands still (stop, then reverse)
        events.clear(Event::Osc);
        pedestrianMode = false;
        goTo(MainLoopStep::OpeningNormalStop, "Stop/limit triggered during opening");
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
            goTo(MainLoopStep::OpeningNormalStop, "Pedestrian hold: reached pedestrian opening");
            return;
        }
    }

    // 4. Start opening (Motion keeps the speed up to date)
    startMotor(Direction::Open);

    // 5. Pedestrian mode handling
    if (events.isSet(Event::Pedestrian)) {
        switch (checkPedestrianDirection()) {
        case 1:    // close gate to pedestrian
            pedestrianMode = true;
            events.clear(Event::Pedestrian);
            goTo(MainLoopStep::OpeningNormalStop, "Pedestrian mode closing");
            break;
        case 0:    // close gate completely
            events.clear(Event::Pedestrian);
            goTo(MainLoopStep::OpeningNormalStop, "Pedestrian mode closing complete");
            break;
        case -1:   // open gate to pedestrian
            pedestrianMode = true;
            motion.setTarget(pedestrianPulses());
            events.clear(Event::Pedestrian);
            goTo(MainLoopStep::Opening, "Pedestrian mode opening");
            break;
        }
    }

    // 6. While moving: speed zones, ramp, trace (was in the main loop)
    motion.tick();
}

void GateController::exitOpening()
{
}

void GateController::enterOpeningNormalStop()
{
    stopMotor();   // also clears the ramp
    torqueRetryCounter = 0;

    untilStandstillTimer.start(kPollIntervalMs);   // first run-out check 10 ms after the stop (as before)
}

void GateController::runOpeningNormalStop()
{
    completeOpen = lsoActivatedLatched && !motion.getMoving();

    if (lsoActivated && completeOpen) {
        // LSO reached: stop and clear the torque alarm, then handle buttons below
        motor.setRun(false);
        motor.setSpeed(0.0f);
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), motion.getOpening());
    } else if (!lsoActivated && completeOpen) {
        // Marked complete but LSO not reached: push with extra force
        motor.setSpeed(static_cast<float>(adv.getSpdExtForce()));
        motor.setTorque(adv.getTqOps());
        motor.setDirection(Direction::Open);
        motor.setRun(true);
        ESP_LOGD(TAG, "[EXTRA FORCE] SPD_EXT_FORCE: %.2f", adv.getSpdExtForce());
        safetyActions.resetTorqueLimitIfTriggered(false, interruptedMovement(), motion.getOpening());
        return;
    }

    // Wait for the motor to stop: measure only when the 10 ms timer fired, not on other wakes
    // (a shorter window can count 0 pulses while the motor still runs out)
    if (untilStandstillTimer.isRunning()) {
        return;
    }
    if (untilStandstillTimer.isDue()) {
        if (motion.readEncoder(true, false) > 0) {
            untilStandstillTimer.start(kPollIntervalMs);
            return;
        }
        untilStandstillTimer.stop();
    }

    // Standstill: lock and light now (the call at the top of the pass came while the motor still ran out)
    engageLockAfterMotorStop();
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
                goTo(MainLoopStep::Closing, "Auto-close to pedestrian position (pedestrian held)");
            }
            // Already at pedestrian position (or below): stay there
            return;
        }
        events.clear(Event::Osc);
        goTo(MainLoopStep::Closing, "Auto-close triggered");
        return;
    }

    if (events.isSet(Event::Open)) {
        pedestrianMode = false;
        atPedestrianPosition = false;
        events.clear(Event::Open);

        if (!lsoActivated) {
            events.clear(Event::Osc);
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
        goTo(MainLoopStep::Closing, "OSC button pressed");
        return;
    }

    if (events.isSet(Event::Pedestrian)) {
        events.clear(Event::Pedestrian);
        events.clear(Event::Osc);

        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  goTo(MainLoopStep::Closing, "Pedestrian mode closing"); break;
        case 0:  pedestrianMode = false; goTo(MainLoopStep::Closing, "Pedestrian mode closing complete"); break;
        case -1: pedestrianMode = true;  goTo(MainLoopStep::Opening, "Pedestrian mode opening"); break;
        }
        return;
    }

    updatePedestrianMode();
}

void GateController::exitOpeningNormalStop()
{
    untilStandstillTimer.stop();
}

void GateController::enterSafetyCloseAfterClosing()
{
    stopMotor();   // also clears the ramp
    waitingForSafeties = false;
}

void GateController::runSafetyCloseAfterClosing()
{
    // Once the wait has started, the torque alarm is handled there (as in the old wait loop)
    if (!waitingForSafeties && safety.pollTorqueLimit()) {
        ++torqueRetryCounter;
        ESP_LOGI(TAG, "Safety retry count: %d/%d", torqueRetryCounter, adv.getTorqueRetryMaxCount());

        // Always perform the reset/backtrack, even on the last retry
        safetyActions.resetTorqueLimitIfTriggered(adv.getBtAftTqLmt(), interruptedMovement(), motion.getOpening());
        events.set(Event::Tick);   // run this state again, as the old loop did, even if the alarm pin does not change

        if (torqueRetryCounter > adv.getTorqueRetryMaxCount()) {
            ESP_LOGI(TAG, "Safety retry max reached. Stopping further retries.");
            goTo(MainLoopStep::ClosingNormalStop, "Retry max reached in safety close after closing");
        }
        return;
    }

    if (!adv.getWaitScDc()) {
        if (atPedestrianPosition && events.getLevel(Level::PedestrianHeld)) {
            pedestrianMode = true;   // keep pedestrian mode for the resumed opening
        }
        goTo(MainLoopStep::Opening, "Safety close after closing interrupt");
    } else if (adv.getSafetyResume()) {
        if (!allSafetiesOkAgain()) {
            return;   // still waiting: a safety input or its timer wakes the gate
        }
        goTo(MainLoopStep::Closing, "Safety close after closing resume");
    } else {
        if (!allSafetiesOkAgain()) {
            return;   // still waiting: a safety input or its timer wakes the gate
        }
        goTo(MainLoopStep::ClosingNormalStop, "Safety close after closing normal stop");
    }
}

void GateController::exitSafetyCloseAfterClosing()
{
    waitingForSafeties = false;   // the loop handles the safety edge again
}

void GateController::enterSafetyOpenAfterOpening()
{
    stopMotor();   // also clears the ramp
    waitingForSafeties = false;
}

void GateController::runSafetyOpenAfterOpening()
{
    // Once the wait has started, the torque alarm is handled there (as in the old wait loop)
    if (!waitingForSafeties && safety.pollTorqueLimit()) {
        ++torqueRetryCounter;
        ESP_LOGI(TAG, "Safety retry count: %d/%d", torqueRetryCounter, adv.getTorqueRetryMaxCount());

        safetyActions.resetTorqueLimitIfTriggered(adv.getBtAftTqLmt(), interruptedMovement(), motion.getOpening());
        events.set(Event::Tick);   // run this state again, as the old loop did, even if the alarm pin does not change

        if (torqueRetryCounter > adv.getTorqueRetryMaxCount()) {
            ESP_LOGI(TAG, "Safety retry max reached. Stopping further retries.");
            goTo(MainLoopStep::OpeningNormalStop, "Retry max reached in safety open after opening");
        }
        return;
    }

    if (!adv.getWaitSoDo()) {
        goTo(MainLoopStep::Closing, "Safety open after opening interrupt");
    } else if (adv.getSafetyResume()) {
        if (!allSafetiesOkAgain()) {
            return;   // still waiting: a safety input or its timer wakes the gate
        }
        goTo(MainLoopStep::Opening, "Safety open after opening resume");
    } else {
        if (!allSafetiesOkAgain()) {
            return;   // still waiting: a safety input or its timer wakes the gate
        }
        goTo(MainLoopStep::OpeningNormalStop, "Safety open after opening normal stop");
    }
}

void GateController::exitSafetyOpenAfterOpening()
{
    waitingForSafeties = false;   // the loop handles the safety edge again
}

void GateController::enterSafetyOpenCloseAfterClosing()
{
    stopMotor(true);   // also clears the ramp
    waitingForSafeties = false;
}

void GateController::runSafetyOpenCloseAfterClosing()
{
    if (!allSafetiesOkAgain()) {
        return;   // still waiting: a safety input or its timer wakes the gate
    }

    // Latched commands first
    if (events.isSet(Event::Open)) {
        atPedestrianPosition = false;
        events.clear(Event::Open);
        goTo(MainLoopStep::Opening, "Open button pressed after safety");
        return;
    }
    if (events.isSet(Event::Close)) {
        atPedestrianPosition = false;
        events.clear(Event::Close);
        goTo(MainLoopStep::Closing, "Close button pressed after safety");
        return;
    }
    if (events.isSet(Event::Osc)) {
        atPedestrianPosition = false;
        events.clear(Event::Osc);
        goTo(MainLoopStep::Opening, "OSC button pressed after safety");
        return;
    }
    if (events.isSet(Event::Pedestrian)) {
        atPedestrianPosition = false;
        events.clear(Event::Pedestrian);
        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  goTo(MainLoopStep::Closing, "Pedestrian mode closing after safety"); break;
        case 0:  pedestrianMode = false; goTo(MainLoopStep::Closing, "Pedestrian mode closing complete after safety"); break;
        case -1: pedestrianMode = true;  goTo(MainLoopStep::Opening, "Pedestrian mode opening after safety"); break;
        }
        return;
    }

    // No command latched: resume as configured
    if (!adv.getWaitSocDc()) {
        goTo(MainLoopStep::Opening, "Safety open close after closing interrupt");
    } else if (adv.getSafetyResume()) {
        goTo(MainLoopStep::Closing, "Safety open close after closing resume");
    } else {
        goTo(MainLoopStep::ClosingNormalStop, "Safety open close after closing normal stop");
    }
}

void GateController::exitSafetyOpenCloseAfterClosing()
{
    waitingForSafeties = false;   // the loop handles the safety edge again
}

void GateController::enterSafetyOpenCloseAfterOpening()
{
    stopMotor(true);   // also clears the ramp
    waitingForSafeties = false;
}

void GateController::runSafetyOpenCloseAfterOpening()
{
    if (!allSafetiesOkAgain()) {
        return;   // still waiting: a safety input or its timer wakes the gate
    }

    // Latched commands first
    if (events.isSet(Event::Open)) {
        atPedestrianPosition = false;
        events.clear(Event::Open);
        goTo(MainLoopStep::Opening, "Open button pressed after safety");
        return;
    }
    if (events.isSet(Event::Close)) {
        atPedestrianPosition = false;
        events.clear(Event::Close);
        goTo(MainLoopStep::Closing, "Close button pressed after safety");
        return;
    }
    if (events.isSet(Event::Osc)) {
        atPedestrianPosition = false;
        events.clear(Event::Osc);
        goTo(MainLoopStep::Opening, "OSC button pressed after safety");
        return;
    }
    if (events.isSet(Event::Pedestrian)) {
        atPedestrianPosition = false;
        events.clear(Event::Pedestrian);
        switch (checkPedestrianDirection()) {
        case 1:  pedestrianMode = true;  goTo(MainLoopStep::Closing, "Pedestrian mode closing after safety"); break;
        case 0:  pedestrianMode = false; goTo(MainLoopStep::Closing, "Pedestrian mode closing complete after safety"); break;
        case -1: pedestrianMode = true;  goTo(MainLoopStep::Opening, "Pedestrian mode opening after safety"); break;
        }
        return;
    }

    // No command latched: resume as configured
    if (!adv.getWaitSocDo()) {
        goTo(MainLoopStep::Closing, "Safety open close after opening interrupt");
    } else if (adv.getSafetyResume()) {
        goTo(MainLoopStep::Opening, "Safety open close after opening resume");
    } else {
        goTo(MainLoopStep::OpeningNormalStop, "Safety open close after opening normal stop");
    }
}

void GateController::exitSafetyOpenCloseAfterOpening()
{
    waitingForSafeties = false;   // the loop handles the safety edge again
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

    // 3. Unlock if needed. Does not block: a step that waits starts startTimer and returns;
    //    when it runs out the state calls startMotor() again and it goes on with the next step.
    if (startTimer.isRunning()) {
        return;   // pre-warning or unlock movement still busy
    }

    if (startStep == StartStep::Idle && outputs.isLocked()) {
        ESP_LOGI(TAG, "[StartMotor] Lock is engaged, unlocking...");

        const bool preWarning = lockTimer.isDue() || justClosed;
        outputs.disengageLock();
        if (preWarning) {
            justClosed = false;
        }

        // Beacon pre-warning before the gate moves
        startStep = StartStep::PreWarning;
        const int preWarningMs = preWarning ? pub.getBeaconPreWarningTime() * 1000 : 0;
        if (preWarningMs > 0) {
            startTimer.start(static_cast<uint32_t>(preWarningMs));
            return;
        }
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

int GateController::updatePositionAndRpm(bool updateRpm, bool updatePosition)
{
    const int rpm = motion.readEncoder(updateRpm, updatePosition);

    if (pedestrianMode) {
        const int64_t distanceToPedes = motion.getPosition() - pedestrianPulses();
        if (step == MainLoopStep::Closing && distanceToPedes <= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            goTo(MainLoopStep::ClosingNormalStop, "Pedestrian mode closing reached");
        } else if (step == MainLoopStep::Opening && distanceToPedes >= 0) {
            pedestrianMode = false;
            atPedestrianPosition = true;
            goTo(MainLoopStep::OpeningNormalStop, "Pedestrian mode opening reached");
        }
    }

    checkMaxRunTimeExceeded();
    return rpm;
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
    safetyActions.resetTorqueLimitIfTriggered(true, interruptedMovement(), motion.getOpening());   // no-op when not triggered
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

bool GateController::allSafetiesOkAgain()
{
    // First call starts the wait: only presses after this count.
    // Pedestrian is kept: Closing sets it itself when the photocell trips in the pedestrian zone (back to that position after the wait)
    if (!waitingForSafeties) {
        waitingForSafeties = true;
        events.clearMask(kStatePresses & ~Events::bit(Event::Pedestrian));
        commands.update();
        return safety.allOk();
    }
    pollSafetyInputs();   // as in the old wait loop (also resets a torque alarm, with backtrack)
    return safety.allOk();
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
bool GateController::holdLockAndLight() const
{
    // Motor still running out after a stop, waiting for the safeties, or a start busy (pre-warning, unlock movement)
    // (the run-out timer is due between firing and the next check)
    return untilStandstillTimer.isRunning() || untilStandstillTimer.isDue() || waitingForSafeties ||
           startStep != StartStep::Idle;
}

void GateController::engageLockAfterMotorStop()
{
    if (holdLockAndLight()) {
        return;
    }
    if ((lockTimer.isDue() && !motion.getMoving()) ||
        (step == MainLoopStep::ClosingNormalStop && completeClose)) {
        outputs.engageLock();
    }
}

void GateController::passageLightOffAfterMotorStop()
{
    if (holdLockAndLight()) {
        return;
    }
    if (outputs.isPassageLightOn() && !motion.getMoving() &&
        (lightTimer.isDue() || completeClose)) {
        outputs.passageLightOff();
    }
}
