add_executable(at32-imud src/at32_imud.cpp)
target_link_libraries(at32-imud PRIVATE microduck_ipc microduck_imu Threads::Threads)
install(TARGETS at32-imud DESTINATION ${daemon_dir})
