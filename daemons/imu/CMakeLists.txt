add_executable(at32-imud src/at32_imud.cpp)
target_link_libraries(at32-imud PRIVATE microduck_bridge Threads::Threads)
install(TARGETS at32-imud DESTINATION ${daemon_dir})
target_include_directories(at32-imud PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/bridge/src"
    "${PROJECT_SOURCE_DIR}/libs/at32_imu/include")
