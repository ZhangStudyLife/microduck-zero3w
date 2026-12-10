set(uld_dir "${PROJECT_SOURCE_DIR}/third_party/vl53l8cx_uld")
microduck_library(microduck_tof tof src/tof.cpp src/spidev.cpp src/settings.cpp
    "${uld_dir}/vl53l8cx_api.c")
target_include_directories(microduck_tof PRIVATE src "${uld_dir}")
target_link_libraries(microduck_tof PRIVATE ZLIB::ZLIB)
set_source_files_properties("${uld_dir}/vl53l8cx_api.c" PROPERTIES COMPILE_OPTIONS -fno-strict-aliasing)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
