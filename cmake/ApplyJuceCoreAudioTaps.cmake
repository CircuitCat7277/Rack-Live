# The insertion-only patch includes no surrounding JUCE code. Match the
# pinned file exactly before applying line-number-based edits.
set(tap_file "${juce_SOURCE_DIR}/modules/juce_audio_devices/native/juce_CoreAudio_mac.cpp")
set(tap_patch "${CMAKE_CURRENT_LIST_DIR}/JuceCoreAudioTaps.patch")
set(original "a5946c5ad2e29b31129c5dcbaf50fb466a297f2f65c94b8b6d3f1e978bf60368")
set(modified "e7ebf89e5bf9fd44e29c9cb841d2e9549a4c62ac6ccad5d482295a38a0854705")
file(SHA256 "${tap_file}" current)
if(current STREQUAL original)
    execute_process(COMMAND /usr/bin/patch -p1 -f -i "${tap_patch}"
        WORKING_DIRECTORY "${juce_SOURCE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    file(SHA256 "${tap_file}" current)
endif()
if(NOT current STREQUAL modified)
    message(FATAL_ERROR "Rack Live requires the pinned JUCE Core Audio file with original line endings.")
endif()
