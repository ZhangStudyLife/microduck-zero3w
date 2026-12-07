find_package(PkgConfig REQUIRED)
pkg_check_modules(POLICY_JSON REQUIRED IMPORTED_TARGET json-c)
find_path(ORT_INCLUDE_DIR onnxruntime_cxx_api.h HINTS "${MICRODUCK_SPEECH_RUNTIME_DIR}/include"
          PATH_SUFFIXES microduck-speech-runtime REQUIRED)
find_library(ORT_LIBRARY onnxruntime HINTS "${MICRODUCK_SPEECH_RUNTIME_DIR}/lib"
             PATH_SUFFIXES microduck REQUIRED)
add_library(robot_control STATIC controller.cpp policy.cpp)
target_include_directories(robot_control SYSTEM PUBLIC "${ORT_INCLUDE_DIR}")
target_link_libraries(robot_control PUBLIC microduck_s288 microduck_ipc Threads::Threads "${ORT_LIBRARY}" PkgConfig::POLICY_JSON)
add_executable(robotd robotd.cpp)
target_link_libraries(robotd PRIVATE robot_control)
install(TARGETS robotd DESTINATION ${daemon_dir})
install(PROGRAMS robotctl DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES "${PROJECT_SOURCE_DIR}/tools/completions/robotctl" DESTINATION "${bash_completion_dir}")
install(FILES joints.conf DESTINATION ${CMAKE_INSTALL_DATADIR}/microduck/control)
install(FILES policy/best_policy.onnx policy/policy_manifest.json
        DESTINATION ${CMAKE_INSTALL_DATADIR}/microduck/control/policy)
install(FILES 50-microduck-control.preset DESTINATION /usr/lib/systemd/system-preset)
