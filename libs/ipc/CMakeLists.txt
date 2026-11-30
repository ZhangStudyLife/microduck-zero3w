add_library(microduck_ipc INTERFACE)
add_library(microduck::ipc ALIAS microduck_ipc)
set_target_properties(microduck_ipc PROPERTIES EXPORT_NAME ipc)
target_compile_features(microduck_ipc INTERFACE cxx_std_17)
target_include_directories(microduck_ipc INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS microduck_ipc EXPORT MicroDuckTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
