#ifndef APP_CONTROLLER_GATE_COMMANDS_H
#define APP_CONTROLLER_GATE_COMMANDS_H

class Events;

/**
 * @brief Open wins over other presses, and the auto-close setting. A press is an event in Events
 *        (Open, Close, Osc, Pedestrian), set until a state clears it; held buttons are levels.
 */
class GateCommands {
public:
    /**
     * @brief events: the button levels and press events (set by Io and GateController::post).
     */
    explicit GateCommands(Events& events);

    /**
     * @brief Drop Close, OSC and Pedestrian presses while Open is held; update auto-close
     *        from the switch and the Modbus toggle.
     */
    void update();

    bool autoClose = false;          ///< auto-close on: switch or Modbus (bAutoClose)
    bool remoteAutoClose = false;    ///< auto-close turned on through Modbus (coil 9)

private:
    Events& events;
};

#endif // APP_CONTROLLER_GATE_COMMANDS_H
