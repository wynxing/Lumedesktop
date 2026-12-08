add_executable(lume-v2-tests v2_core_tests.cpp markdown_opencc_test.cpp)
target_compile_definitions(lume-v2-tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(lume-v2-tests PRIVATE
  lume-core
  lume-music-host-client
  lume-organizer-view
  lume-music-online
  lume-page-window
  lume-notes-session
  lume-account-session
  lume-application-settings-session
)
if(MSVC)
  # Wide Chinese literals in v2_core_tests.cpp and markdown_opencc_test.cpp are
  # UTF-8. Without this, the system code page swallows the closing quote and
  # MSVC reports C3688.
  target_compile_options(lume-v2-tests PRIVATE /utf-8)
endif()
