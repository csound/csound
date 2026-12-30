# Server tests release their UDP port probes before starting listeners.
# Keep another server test from claiming a port during that gap; other
# unit tests can still run in parallel. Run this after GoogleTest discovery.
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
    if(test_name MATCHES "^ServerTests\\.")
        set_tests_properties("${test_name}" PROPERTIES
            RESOURCE_LOCK csound_udp_ports)
    endif()
    if(test_name MATCHES "^ServerTests\\.InternalOsc")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30)
    endif()
endforeach()
unset(test_name)
