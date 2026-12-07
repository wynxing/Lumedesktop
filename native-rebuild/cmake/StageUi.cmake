cmake_policy(SET CMP0057 NEW)
cmake_path(ABSOLUTE_PATH UI_SOURCE NORMALIZE OUTPUT_VARIABLE ui_source_path)
cmake_path(ABSOLUTE_PATH UI_DESTINATION NORMALIZE OUTPUT_VARIABLE ui_destination_path)
cmake_path(IS_PREFIX ui_source_path "${ui_destination_path}" NORMALIZE destination_inside_source)
if(destination_inside_source)
  message(FATAL_ERROR "Asset staging destination must be outside the source tree")
endif()

file(GLOB_RECURSE ui_files RELATIVE "${UI_SOURCE}" "${UI_SOURCE}/*")
set(staged_ui_files)
set(ui_development_directories "(^|/)(build-artifacts|test-results|playwright-report|coverage|\\.cache|verification|evidence|tests|tools|node_modules)(/|$)")

# Remove obsolete staged files that no longer exist in source.
file(GLOB_RECURSE previous_ui_files RELATIVE "${UI_DESTINATION}" "${UI_DESTINATION}/*")
foreach(relative IN LISTS previous_ui_files)
  if(relative STREQUAL "payload-manifest.txt")
    continue()
  endif()
  if(NOT EXISTS "${UI_SOURCE}/${relative}" OR relative MATCHES "${ui_development_directories}")
    file(REMOVE "${UI_DESTINATION}/${relative}")
  endif()
endforeach()

foreach(relative IN LISTS ui_files)
  if(relative MATCHES "${ui_development_directories}" OR relative MATCHES "\\.test\\.|^music-visualizers/(.*/)?(source|src)/|^music-visualizers/reference/contracts\\.js$")
    continue()
  endif()
  if(NOT relative STREQUAL "assets/notifications/off-work-squidward.wav" AND
     NOT relative MATCHES "\\.(png|jpg|jpeg|svg|webp|ttf|otf|woff|woff2|js|mjs|css|html)$" AND
     NOT relative MATCHES "^assets/sources/.*\\.md$" AND
     NOT relative MATCHES "^assets/music/(SOURCES\\.md|lucide-LICENSE\\.txt)$" AND
     NOT relative MATCHES "^music-visualizers/.*\\.(txt|md|json)$" AND
     NOT relative MATCHES "^music-visualizers/.*/licenses/.*(LICENSE|LICENCE|COPYING|NOTICE)$")
    continue()
  endif()
  get_filename_component(parent "${relative}" DIRECTORY)
  file(MAKE_DIRECTORY "${UI_DESTINATION}/${parent}")
  file(COPY_FILE "${UI_SOURCE}/${relative}" "${UI_DESTINATION}/${relative}" ONLY_IF_DIFFERENT)
  list(APPEND staged_ui_files "${relative}")
endforeach()

string(JOIN "\n" ui_payload ${staged_ui_files})
file(WRITE "${UI_DESTINATION}/payload-manifest.txt" "${ui_payload}\n")
