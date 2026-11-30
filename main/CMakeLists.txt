idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES config event hal_io hal_motor hal_counter app_controller modbus wifi web
)
