add_executable(lume-v2-tests v2_core_tests.cpp)
target_compile_definitions(lume-v2-tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(lume-v2-tests PRIVATE lume-core lume-music-host-client lume-organizer-view lume-music-online)
