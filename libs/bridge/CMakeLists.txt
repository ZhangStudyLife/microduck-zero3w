microduck_library(microduck_bridge bridge
    src/client.cpp src/wire.cpp src/attitude.cpp src/device.cpp src/package.cpp src/ota.cpp)
target_link_libraries(microduck_bridge PUBLIC microduck_ipc PRIVATE OpenSSL::Crypto ZLIB::ZLIB minizip json-c)
microduck_cli(bridgectl src/cli.cpp MICRODUCK_BRIDGE_CLI microduck_bridge)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
