# Audio: outputs, the mixer, the backends that the build enables, and their selector.
pr_library(audio INCLUDE include
    src/audio.cpp
    src/audio_mixer.cpp
)
target_link_libraries(pr_audio PUBLIC prax::clock prax::core PRIVATE prax::core_cpp)

pr_backend(audio memory INCLUDE backends/memory/include SOURCES backends/memory/src/audio_memory.cpp)
if (TARGET pr_audio_memory)
    target_link_libraries(pr_audio_memory PUBLIC prax::clock)
endif()

pr_backend(audio apple INCLUDE backends/apple/include SOURCES backends/apple/src/audio_apple.cpp
    LINK "-framework AudioToolbox" "-framework CoreAudio")
if (TARGET pr_audio_apple)
    target_link_libraries(pr_audio_apple PUBLIC prax::clock)
endif()

# What the outputs that lose their device share.
pr_backend_shared(audio silence SOURCES backends/shared/src/audio_shared_silence.cpp LINK prax::audio prax::clock)

pr_backend(audio windows SHARED silence INCLUDE backends/windows/include
           SOURCES backends/windows/src/audio_windows.cpp LINK avrt ole32)
if (TARGET pr_audio_windows)
    target_link_libraries(pr_audio_windows PUBLIC prax::clock)
endif()

pr_backend(audio android SHARED silence INCLUDE backends/android/include
           SOURCES backends/android/src/audio_android.cpp LINK aaudio)
if (TARGET pr_audio_android)
    target_link_libraries(pr_audio_android PUBLIC prax::clock)
endif()

# PulseAudio's, which PipeWire answers too. It takes the library's headers, and loads the library as the program runs.
if (PR_AUDIO_PULSE)
    pr_pkg_config(PrAudioPulse libpulse)
endif()
pr_backend(audio pulse SHARED silence INCLUDE backends/pulse/include SOURCES
    backends/pulse/src/audio_pulse.cpp
    backends/pulse/src/pulse_api.cpp
    backends/pulse/src/pulse_output.cpp
    LINK ${CMAKE_DL_LIBS})
if (TARGET pr_audio_pulse)
    target_link_libraries(pr_audio_pulse PUBLIC prax::clock)
    target_include_directories(pr_audio_pulse PRIVATE ${PrAudioPulse_INCLUDE_DIRS})
endif()

# The audio output selector, which only programs link.
pr_select(audio INCLUDE select/include SOURCES select/src/audio_select.cpp)
target_link_libraries(pr_audio_select PUBLIC prax::clock)

if (PR_DEVELOP)
    pr_module_tests(audio
        tests/test_audio.cpp
        tests/test_audio_c.c
        tests/test_audio_mixer.cpp
    )
    target_link_libraries(audio_tests PRIVATE prax::audio_memory prax::audio_select)
    if (TARGET pr_audio_pulse)
        target_sources(audio_tests PRIVATE backends/pulse/tests/test_audio_pulse.cpp)
        target_link_libraries(audio_tests PRIVATE prax::audio_pulse)
        target_include_directories(audio_tests PRIVATE ${PrAudioPulse_INCLUDE_DIRS})
    endif()
    if (TARGET pr_audio_android AND PR_APP_ANDROID)
        pr_app_tests(audio backends/android/tests/test_audio_android.cpp)
        target_link_libraries(audio_app_tests PRIVATE prax::audio_android)
    endif()
endif()
