set(BOARD_ROOT /home/ahmed/Workspace CACHE INTERNAL "")

ExternalZephyrProject_Add(
    APPLICATION flpr
    SOURCE_DIR  ${APP_DIR}/flpr
    BOARD       an54lvp15/nrf54l15/cpuflpr
)
add_dependencies(${DEFAULT_IMAGE} flpr)