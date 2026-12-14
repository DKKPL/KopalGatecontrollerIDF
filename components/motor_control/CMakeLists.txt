# How the motor moves: position, speed zones and ramps, safety trips and backtrack, movement trace.
idf_component_register(
    SRCS "src/motion.cpp"
         "src/ramp_generator.cpp"
         "src/safety.cpp"
         "src/move_trace.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_timer signals
    PRIV_REQUIRES config hal_io hal_motor hal_counter
)
