#include "app_controller/teach.h"

#include "app_controller/gate_controller.h"
#include "config/config_storage.h"
#include "config/position_log.h"
#include "config/teach_settings.h"
#include "esp_log.h"
#include "signals/signals.h"
#include "hal_io/hal_io.h"
#include "hal_motor/hal_motor.h"
#include "motor_control/time_util.h"

static const char* TAG = "teach";

TeachSequence::TeachSequence(GateController& gate) : gate(gate)
{
}

TeachPhase TeachSequence::getPhase() const
{
    return phase;
}

void TeachSequence::run()
{
    GateController& g = gate;

    phase = TeachPhase::CloseToLimit;
    g.lsoActivated = false;
    g.lscActivated = false;

    // Already taught: skip the teach steps.
    if (g.teach.getPosO() > 0) {
        phase = TeachPhase::Done;
        ESP_LOGI(TAG, "Teach already completed. Skipping teach steps.");
        reestablishGatePosition();
        return;
    }

    int64_t lastPrintCloseMs = 0;
    int64_t lastPrintOpenMs = 0;

    while (phase != TeachPhase::Done) {
        g.safety.pollSafetyEdge();

        // Any safety triggered: stop and wait until all are OK again.
        if (!g.safety.allOk()) {
            g.stopMotor();
            while (!g.safety.allOk()) {
                g.publishStatus();   // new: keep the Modbus status current
                sleepMs(kPollIntervalMs);
                g.pollSafetyInputs();
            }
            continue;
        }

        switch (phase) {
        case TeachPhase::CloseToLimit:   // close to LSC
            while (phase == TeachPhase::CloseToLimit) {
                if (!g.ensureSafetyAndResume(Direction::Close)) {
                    continue;
                }
                g.updatePositionAndRpm(false, true);
                g.isLscActivated();

                if (nowMs() - lastPrintCloseMs >= 1000) {
                    ESP_LOGD(TAG, "[TEACH] Closing: counterTotal=%lld", static_cast<long long>(g.motion.getPosition()));
                    lastPrintCloseMs = nowMs();
                }

                if (g.lscActivated) {
                    g.stopMotor();
                    phase = TeachPhase::OpenToLimit;
                    g.motion.setPosition(0);
                    g.lscActivated = false;
                    break;
                }

                if (!g.lscActivated && !g.motion.getMoving()) {
                    g.startMotor(Direction::Close);
                }
                g.publishStatus();   // new: keep the Modbus status current
                sleepMs(kPollIntervalMs);
            }
            break;

        case TeachPhase::OpenToLimit:    // open to LSO
            while (phase == TeachPhase::OpenToLimit) {
                if (!g.ensureSafetyAndResume(Direction::Open)) {
                    continue;
                }
                g.startMotor(Direction::Open);
                g.updatePositionAndRpm(false, true);
                g.isLsoActivated();

                if (nowMs() - lastPrintOpenMs >= 1000) {
                    ESP_LOGD(TAG, "[TEACH] Opening: counterTotal=%lld", static_cast<long long>(g.motion.getPosition()));
                    lastPrintOpenMs = nowMs();
                }

                if (g.lsoActivated) {
                    g.stopMotor();
                    phase = TeachPhase::SavePosition;
                    g.lsoActivated = false;
                    break;
                }
                g.publishStatus();   // new: keep the Modbus status current
                sleepMs(kPollIntervalMs);
            }
            break;

        case TeachPhase::SavePosition:   // save the open position
            g.teach.setPosO(g.motion.getPosition());
            g.teach.setPosA(g.motion.getPosition());
            g.store.saveTeach(g.teach);
            ESP_LOGI(TAG, "Teaching complete. POS_O = %lld", static_cast<long long>(g.teach.getPosO()));
            phase = TeachPhase::Done;
            break;

        case TeachPhase::Done:
            break;
        }
    }

    // After teach, close for normal operation.
    g.closeAfterTeach = true;
    g.goTo(MainLoopStep::Closing, "Teach completed");
}

void TeachSequence::reestablishGatePosition()
{
    GateController& g = gate;

    const bool atOpen = g.events.getLevel(Level::Lso);
    const bool atClose = g.events.getLevel(Level::Lsc);

    if (atOpen) {
        logSavedPosition(g.teach.getPosO());
        g.motion.setPosition(g.teach.getPosO());
        ESP_LOGI(TAG, "Gate detected at open limit. Setting counterTotal = POS_O.");
        g.goTo(MainLoopStep::Closing, "Closing after power-up");
    } else if (atClose) {
        logSavedPosition(0);
        g.motion.setPosition(0);
        ESP_LOGI(TAG, "Gate detected at close limit. Setting counterTotal = 0.");
        g.goTo(MainLoopStep::ClosingNormalStop, "Position close after power-up");
        g.closeAfterTeach = true;
    } else if (isSavedPositionUsable()) {
        g.motion.setPosition(g.positionLog.getPosition());
        g.motion.setPositionUncertain(g.positionLog.getMoving());
        ESP_LOGI(TAG, "Using the saved position %lld (%s).", static_cast<long long>(g.positionLog.getPosition()),
                 g.positionLog.getMoving() ? "moving: slow down earlier" : "stopped");
        g.closeAfterTeach = true;
        g.goTo(MainLoopStep::Closing, "Closing after power-up");
    } else {
        // Unknown position: close to LSC with all safeties active (blocks until there).
        ESP_LOGI(TAG, "Gate position unknown. Closing to LSC for safe re-homing.");
        // The pulses on the way to LSC tell where the gate really was.
        int64_t realPosition = 0;
        g.motion.setPosition(0);
        while (!g.isLscActivated()) {
            g.motion.readEncoder(false, true);
            realPosition = -g.motion.getPosition();   // closing counts down
            if (!g.ensureSafetyAndResume(Direction::Close)) {
                continue;
            }
            if (!g.isLscActivated() && !g.motion.getMoving()) {
                g.startMotor(Direction::Close);
            }
            g.publishStatus();   // new: keep the Modbus status current
            sleepMs(kPollIntervalMs);
        }
        g.stopMotor();
        g.motion.setPosition(0);
        ESP_LOGI(TAG, "Homing complete. Gate at close limit.");
        logSavedPosition(realPosition);
        g.closeAfterTeach = true;
        g.goTo(MainLoopStep::ClosingNormalStop, "Homing complete, at close limit");
    }
}

bool TeachSequence::isSavedPositionUsable() const
{
    const PositionLog& log = gate.positionLog;
    if (!log.hasRecord()) {
        return false;
    }
    const int64_t position = log.getPosition();
    const int64_t openPosition = gate.teach.getPosO();
    if (log.getMoving()) {
        return position >= 0 && position <= openPosition;
    }
    // Stopped at a limit: its switch would be active. When it is not, the gate was moved without power.
    return position > 0 && position < openPosition;
}

void TeachSequence::logSavedPosition(int64_t realPosition) const
{
    const PositionLog& log = gate.positionLog;
    if (!log.hasRecord()) {
        ESP_LOGI(TAG, "No saved position.");
        return;
    }
    ESP_LOGI(TAG, "Saved position %lld (%s), real position %lld: %lld pulses off",
             static_cast<long long>(log.getPosition()), log.getMoving() ? "moving" : "stopped",
             static_cast<long long>(realPosition), static_cast<long long>(log.getPosition() - realPosition));
}

void TeachSequence::checkResetButton()
{
    GateController& g = gate;

    if (g.events.getLevel(Level::LearnHeld)) {
        g.store.clearTeach();
        g.teach.setPosA(0);
        g.teach.setPosO(0);
    }
}
