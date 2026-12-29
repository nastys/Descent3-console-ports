set(CMAKE_FOLDER "netcon")

include_directories("includes")
add_subdirectory(lanclient)
if(NOT DREAMCAST) # which only has direct connections, as the others need HTTP
  add_subdirectory(inetfile)
  add_subdirectory(mtclient)
  add_subdirectory(descent3onlineclient)
endif()
