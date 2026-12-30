# GoogleTest discovers many suites in one executable. Label whole suites
# so new cases inherit the same coverage without splitting the binary.
foreach(family IN ITEMS
        CoreMidi PortMidi RtAudio CpuMeter Backends/Dct Backends/FftBackend
        Thread PerfThreads ParallelEvent Realtime Atomic ApiMessageQueue
        EngineTests StartFailure GlobalEnv AlignedAllocation CsdCompile OrcCompile
        Plugin LongPluginSearchPath IOTests Soundin Sndfile RmsTests)
    set(cases "${unittests_TESTS}")
    list(FILTER cases INCLUDE REGEX "^${family}")
    if(cases)
        set_tests_properties(${cases} PROPERTIES LABELS macos-smoke)
    elseif("$ENV{CSOUND_VERIFY_MACOS_SMOKE}" STREQUAL "1")
        message(FATAL_ERROR "No tests match the macOS smoke suite '${family}'")
    endif()
endforeach()
unset(cases)
unset(family)

foreach(test_name IN LISTS unittests_TESTS)
    # Start a fresh process before loading plugins in these EXPECT_EXIT
    # checks. A stuck child should fail the test and let the Mac job finish.
    if(CMAKE_HOST_APPLE AND test_name MATCHES "^PluginThatEvaluatesAJump\\.")
        set_tests_properties("${test_name}" PROPERTIES
            ENVIRONMENT "GTEST_DEATH_TEST_STYLE=threadsafe" TIMEOUT 30)
    endif()
    # Creating a virtual MIDI device can change another test's device index.
    if(test_name MATCHES "^CoreMidi(Input|Output)Tests\\.")
        set_tests_properties("${test_name}" PROPERTIES
            RESOURCE_LOCK csound_coremidi_devices)
    endif()
    # Server tests release their UDP port probes before starting listeners.
    # Keep another test from claiming a port during that gap.
    if(test_name MATCHES "^ServerTests\\.")
        set_tests_properties("${test_name}" PROPERTIES
            RESOURCE_LOCK csound_udp_ports)
    endif()
    if(test_name MATCHES "^ServerTests\\.InternalOsc")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30)
    endif()
endforeach()
unset(test_name)
