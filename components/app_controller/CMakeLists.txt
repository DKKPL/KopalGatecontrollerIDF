# The gate application: state machine, lock/beacon/light outputs, teach.
idf_component_register(
    SRCS "src/gate_controller.cpp"
         "src/gate_outputs.cpp"
         "src/teach.cpp"
    INCLUDE_DIRS "include"
    REQUIRES motor_control signals
    PRIV_REQUIRES config hal_io hal_motor hal_counter
)
