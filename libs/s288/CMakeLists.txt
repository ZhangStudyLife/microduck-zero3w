microduck_library(microduck_s288 s288 src/s288.cpp)
target_link_libraries(microduck_s288 PRIVATE Threads::Threads)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
