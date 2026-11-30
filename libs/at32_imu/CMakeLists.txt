microduck_library(microduck_imu imu src/at32_imu.cpp)
target_link_libraries(microduck_imu PRIVATE Threads::Threads)
microduck_cli(at32-imuctl src/at32_imu.cpp AT32_IMU_CLI Threads::Threads)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
