#ifndef APP_CONTROLLER_GATE_COMMANDS_H
#define APP_CONTROLLER_GATE_COMMANDS_H

class Events;

/**
 * @brief The levels of the wall buttons and the auto-close switch, read from the levels.
 *        A press that waits for the state machine is an event bit in Events (Event::Osc,
 *        Event::Pedestrian, Event::Open, Event::Close), set until a state clears it.
 */
class GateCommands {
public:
    /**
     * @brief events: the button and switch levels and press events (set by Io and GateController::post).
     */
    explicit GateCommands(Events& events);

    /**
     * @brief Read the levels and apply a Modbus auto-close toggle
     *        (was IsOpenPressed, IsClosePressed, IsPedestrianPressed, IsAutoClosePressed).
     *        A new OSC or Pedestrian press is dropped while Open is held (was PollOscButton / PollPedestrianButton).
     */
    void update();

    bool openPressed = false;        ///< Open held now (bOpenPressed)
    bool closePressed = false;       ///< Close held now (bClosePressed)
    bool pedestrianHold = false;     ///< Pedestrian held now (bPedestrianHold)
    bool autoClose = false;          ///< auto-close on: switch or Modbus (bAutoClose)
    bool remoteAutoClose = false;    ///< auto-close turned on through Modbus (coil 9)

private:
    Events& events;
};

#endif // APP_CONTROLLER_GATE_COMMANDS_H
