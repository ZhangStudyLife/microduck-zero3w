microduck_library(microduck_s288 s288 src/s288.cpp)
target_link_libraries(microduck_s288 PRIVATE Threads::Threads)
microduck_cli(s288ctl src/s288.cpp S288_CLI Threads::Threads)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
