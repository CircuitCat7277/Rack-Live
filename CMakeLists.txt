cmake_minimum_required(VERSION 3.22)

project(RackLive VERSION 0.2.2 LANGUAGES C CXX OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "" FORCE)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG be29c81492b6151c8ea8d14c840e1311963b3a83
)
# Keep an explicitly supplied JUCE checkout untouched, including offline builds.
if(FETCHCONTENT_SOURCE_DIR_JUCE)
    set(juce_local_copy "${CMAKE_CURRENT_BINARY_DIR}/_deps/juce-local-src")
    file(COPY "${FETCHCONTENT_SOURCE_DIR_JUCE}/" DESTINATION "${juce_local_copy}" PATTERN ".git" EXCLUDE)
    set(FETCHCONTENT_SOURCE_DIR_JUCE "${juce_local_copy}")
endif()
FetchContent_MakeAvailable(JUCE)
include(cmake/ApplyJuceCoreAudioTaps.cmake)

juce_add_gui_app(RackLive
    PRODUCT_NAME "Rack Live"
    ICON_BIG App/Assets.xcassets/AppIcon.appiconset/RackLive.png
    BUNDLE_ID "au.racklive.console.host"
    COMPANY_NAME "Rack Live"
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Rack Live processes audio from your selected input device."
    PLIST_TO_MERGE "<plist><dict><key>NSAudioCaptureUsageDescription</key><string>Rack Live captures audio from selected apps for effects and routing.</string></dict></plist>"
)

juce_generate_juce_header(RackLive)

target_sources(RackLive PRIVATE
    Source/Main.mm
    Source/AudioEngine.cpp
    Source/AudioEngine.h
    Source/NativeAudioTap.h
    Source/NativeAudioTap.mm
)
set_source_files_properties(Source/Main.mm Source/NativeAudioTap.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

target_compile_definitions(RackLive PRIVATE
    JUCE_PLUGINHOST_AU=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:RackLive,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="${PROJECT_VERSION}"
)

target_link_libraries(RackLive PRIVATE
    "-framework WebKit"
    "-framework Accelerate"
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_dsp
    juce::juce_gui_extra
    PUBLIC juce::juce_recommended_config_flags
           juce::juce_recommended_lto_flags
           juce::juce_recommended_warning_flags
)


target_sources(RackLive PRIVATE App/Rail.html App/Controls.css docs/AGPL.txt docs/JUCE.md docs/VST3.txt docs/JUCE.spdx.json docs/THIRD-PARTY-NOTICES.txt)
set_source_files_properties(App/Rail.html App/Controls.css docs/AGPL.txt docs/JUCE.md docs/VST3.txt docs/JUCE.spdx.json docs/THIRD-PARTY-NOTICES.txt PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

