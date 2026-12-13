cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  if(UNIX AND NOT APPLE)
    find_package(Qt6 COMPONENTS Widgets Core Network)
  else()
    find_package(Qt6 COMPONENTS Widgets Core)
  endif()
  # This Qt asks the linker for Apple's AGL framework, which the macOS 26 SDK and later no longer have.
  # Nothing here uses it, so it is taken off the list Qt hands on.
  if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(_opengl_libraries WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if(_opengl_libraries)
      list(FILTER _opengl_libraries EXCLUDE REGEX "AGL")
      set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${_opengl_libraries}")
    endif()
  endif()
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  if(UNIX AND NOT APPLE)
    target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Network)
  endif()
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/api-model.cpp
    src/api-model.hpp
    src/clean-audio.cpp
    src/clean-audio.hpp
    src/clean-video-track.cpp
    src/clean-video-track.hpp
    src/clean-video.cpp
    src/clean-video.hpp
    src/dock.cpp
    src/dock.hpp
    src/http.hpp
    src/plugin-main.cpp
    src/preset.cpp
    src/preset.hpp
    src/reveal-box.cpp
    src/reveal-box.hpp
    src/scene-layout.cpp
    src/scene-layout.hpp
    src/secrets.hpp
    src/setup.cpp
    src/setup.hpp
    src/sign-in.cpp
    src/sign-in.hpp
    src/spring.hpp
    src/swap-label.cpp
    src/swap-label.hpp
)

if(APPLE)
  enable_language(OBJCXX)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/http-macos.mm src/secrets-macos.mm)
  set_source_files_properties(src/http-macos.mm src/secrets-macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "-framework Foundation" "-framework Security")
elseif(WIN32)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/http-win.cpp src/secrets-win.cpp)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE winhttp advapi32)
elseif(UNIX)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/http-qt.cpp src/secrets-linux.cpp)
endif()
target_compile_features(${CMAKE_PROJECT_NAME} PRIVATE cxx_std_17)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

# Ship the GPL-2.0 license with every binary package.
if(APPLE)
  target_add_resource(${CMAKE_PROJECT_NAME} "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
elseif(WIN32)
  install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" DESTINATION "${CMAKE_PROJECT_NAME}" RENAME "LICENSE.txt")
elseif(UNIX)
  install(
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/doc/${CMAKE_PROJECT_NAME}"
    RENAME "copyright"
  )
endif()
