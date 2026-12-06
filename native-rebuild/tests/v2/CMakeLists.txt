add_executable(lume-v2-tests v2_core_tests.cpp markdown_opencc_test.cpp)
target_link_libraries(lume-v2-tests PRIVATE lume-core lume-music-host-client lume-organizer-view)
