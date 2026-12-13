add_executable(lume-v2-tests
  v2_core_tests.cpp
  markdown_opencc_test.cpp
  visualizer_engine_test.cpp
  visualizer_renderer_test.cpp
)
set_target_properties(lume-v2-tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_definitions(lume-v2-tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(lume-v2-tests PRIVATE
  lume-core
  lume-music-visualizer
  lume-music-host-client
  lume-organizer-view
  lume-music-online
  lume-page-window
  lume-platform-windows
  lume-notes-session
  lume-account-session
  lume-application-settings-session
  lume-performance-session
  lume-almanac-session
  lume-taskbar-windows
  lume-widget-material
  d3d11
  dwrite
  mfuuid
)
add_dependencies(lume-v2-tests lume-material-dll)
if(MSVC)
  # Wide Chinese literals in v2_core_tests.cpp and markdown_opencc_test.cpp are
  # UTF-8. Without this, the system code page swallows the closing quote and
  # MSVC reports C3688.
  target_compile_options(lume-v2-tests PRIVATE /utf-8)
endif()
