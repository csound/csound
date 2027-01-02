
if(BUILD_TESTS)
cmake_minimum_required(VERSION 3.20)
include(CTest)
 if(USE_VCPKG AND NOT ANDROID AND NOT EMSCRIPTEN AND NOT IOS)
    find_package(GTest CONFIG REQUIRED)
 else()
    find_package(GTest)
 endif()
    check_deps(BUILD_TESTS BUILD_STATIC_LIBRARY)
endif()

if(BUILD_TESTS)
  add_executable(unittests
        aligned_allocation_test.cpp
        array_matrix_setters_test.cpp
        atomic_fallback_test.cpp
        fixtures/atomic_fallback.c
        array_ops_test.cpp
        slicearray_test.cpp
        sliceview_test.cpp
        array_size_conversion_test.cpp
        audio_array_io_test.cpp
        api_message_queue_test.cpp
        autocorr_test.cpp
        lpc_lifetime_test.cpp
        sfload_test.cpp
        stsend_test.cpp
        fixtures/stsend_test_opcode.c
        lpc_cepstrum_test.cpp
        memplay_test.cpp
        strecv_test.cpp
        fixtures/strecv_test_opcode.c
        bpf_array_test.cpp
        channel_tests.cpp
        channel_binding_test.cpp
        clip_test.cpp
        convolution_outputs_test.cpp
        controller_print_test.cpp
        printsk_test.cpp
        printks_format_test.cpp
        ftprint_test.cpp
        csound_data_structures_test.cpp
        csound_debug_callback_test.cpp
        csound_debugger_test.cpp
        csound_debug_fsig_globals_arrays_test.cpp
        csound_message_buffer_test.cpp
        csound_diagnostics_test.cpp
        csound_option_parser_test.cpp
        rc_files_test.cpp
        start_failure_test.cpp
        plugin_options_test.cpp
        csound_csd_compile_test.cpp
        csound_orc_compile_test.cpp
        orc_optimizer_test.cpp
        csound_orc_semantics_test.cpp
        opcode_signature_test.cpp
        opcode_refcount_test.cpp
        assertion_rate_test.cpp
        csound_type_system_test.cpp
        type_display_test.cpp
        csound_circular_buffer_test.cpp
        thread_result_test.cpp
        vibrato_test.cpp
        pitch_test.cpp
        delayk_test.cpp
        resonbnk_test.cpp
        rms_test.cpp
        diode_ladder_test.cpp
        seed_state_test.cpp
        trigseq_test.cpp
        interpolated_random_test.cpp
        jitter2_test.cpp
        score_expression_test.cpp
        schedkwhen_test.cpp
        schedule_string_test.cpp
        nxtpow2_test.cpp
        dct_test.cpp
        fft_backend_test.cpp
        pvlock_formants_test.cpp
        fixtures/pvlock_formant_test_fixture.c
        swtdat_test.cpp
        engine_test.cpp
        global_env_test.cpp
        realtime_chain_test.cpp
        realtime_readiness_test.cpp
        instance_pause_file_test.cpp
        exit_jump_test.cpp
        instance_variable_test.cpp
        doppler_test.cpp
        io_test.cpp
        readline_host_test.cpp
        keyboard_callback_test.cpp
        local_ksmps_test.cpp
        lfsr_test.cpp
        scale2_test.cpp
        fixtures/scale2_test_opcode.c
        serial_test.cpp
        fixtures/serial_test_opcode.c
        joystick_test.cpp
        fixtures/joystick_test_opcode.c
        arduino_test.cpp
        cpumeter_test.cpp
        fixtures/cpumeter_linux_test_opcode.c
        fixtures/cpumeter_mach_test_opcode.c
        osc_blob_test.cpp
        oscraw_test.cpp
        fixtures/oscraw_test_opcode.c
        socksend_test.cpp
        fixtures/socksend_test_opcode.c
        sockrecv_test.cpp
        fixtures/sockrecv_test_opcode.c
        oscsend_test.cpp
        oscbundle_test.cpp
        internal_osc_decode_test.cpp
        pvsinit_test.cpp
        pvsftr_test.cpp
        pvsftw_test.cpp
        pvsgendy_test.cpp
        pvsgain_test.cpp
        pvsmix_test.cpp
        fsig_assignment_test.cpp
        pvsfromarray_test.cpp
        pvsblur_test.cpp
        pvsanal_test.cpp
        pvstanal_test.cpp
        pvlock_test.cpp
        fixtures/pvlock_test_opcode.c
        pvscross_test.cpp
        pvsmorph_test.cpp
        pvsmaska_test.cpp
        paulstretch_test.cpp
        mixer_test.cpp
        multitap_test.cpp
        nreverb_test.cpp
        midi_file_test.cpp
        midi_realtime_input_test.cpp
        midi_output_test.cpp
        null_host_callback_test.cpp
        realtime_queue_test.cpp
        realtime_logging_test.cpp
        midiarp_test.cpp
        tableseg_test.cpp
        table_copy_test.cpp
        ftgentmp_test.cpp
        gen01_test.cpp
        opcode_deprecation_test.cpp
        server_test.cpp
        csound_plugin_opcode_test.cpp
        thread_monitor_test.cpp
        perfthread_test.cpp
        thread_id_test.cpp
        rt_audio_fade_test.cpp
        rt_audio_wait_test.cpp
        csound_test_sndfile.cpp
        analysis_file_safety_test.cpp
        test_new_type.cpp
        test_pfields.cpp
        pfield_names_test.cpp
        pfield_string_test.cpp
        fixtures/pfield_string_code.c
        userrnd_test.cpp
        ugen_test.cpp
        srconvert_linear_test.cpp
        ../../Opcodes/osc_blob.c
    )

    target_sources(unittests PRIVATE mp3_state_test.cpp)

    if(UNIX AND NOT IOS AND NOT EMSCRIPTEN AND NOT BARE_METAL AND
       NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        target_sources(unittests PRIVATE runcommand_test.cpp)
        if(NOT REQUIRE_PTHREADS)
            target_compile_definitions(unittests PRIVATE
                CSOUND_TEST_NO_PROCESS_BACKEND)
        endif()
    endif()

    if(USE_JIT)
        target_sources(unittests PRIVATE jit_test.cpp jit_calls_test.cpp)
        if(JIT_BACKEND STREQUAL "x64")
            target_sources(unittests PRIVATE jit_x64_test.cpp)
        endif()
    endif()

    if(REQUIRE_PTHREADS)
        target_compile_definitions(unittests PRIVATE CSOUND_TEST_PTHREADS)
    endif()

    set(unittests_CFLAGS ${libcsound_CFLAGS})
    list(REMOVE_ITEM unittests_CFLAGS -D__BUILDING_LIBCSOUND)
    target_compile_options(unittests PRIVATE ${unittests_CFLAGS})
    target_compile_features(unittests PUBLIC cxx_std_17)

    target_include_directories(${CSOUNDLIB} PRIVATE ${libcsound_private_include_dirs})
    target_include_directories(${CSOUNDLIB} PUBLIC ${libcsound_public_include_dirs})

    target_link_libraries(unittests
        PRIVATE
            GTest::gtest_main
            ${CSOUNDLIB_STATIC}
    )

    if(NOT EMSCRIPTEN AND NOT IOS AND NOT BARE_METAL AND
       NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        add_library(requested_opcode_test_plugin MODULE
            fixtures/requested_opcode_plugin.c)
        target_include_directories(requested_opcode_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(requested_opcode_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(requested_opcode_test_plugin PRIVATE
            BUILD_PLUGINS)
        # Its directory is scanned too, and a scan takes .dylib on macOS.
        set_target_properties(requested_opcode_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/requested-opcode-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/requested-opcode-plugin)
        add_dependencies(unittests requested_opcode_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/requested_opcode_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_REQUESTED_OPCODE_PLUGIN R\"csound($<TARGET_FILE:requested_opcode_test_plugin>)csound\"\n"
            TARGET requested_opcode_test_plugin)
        target_include_directories(unittests PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>)
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_HAS_REQUESTED_OPCODE_PLUGIN)

        add_library(failing_init_test_plugin MODULE
            fixtures/failing_init_plugin.c)
        target_include_directories(failing_init_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(failing_init_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(failing_init_test_plugin PRIVATE
            BUILD_PLUGINS)
        # Its directory is scanned too, and a scan takes .dylib on macOS.
        set_target_properties(failing_init_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/failing-init-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/failing-init-plugin)
        add_dependencies(unittests failing_init_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/failing_init_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_FAILING_INIT_PLUGIN R\"csound($<TARGET_FILE:failing_init_test_plugin>)csound\"\n"
            TARGET failing_init_test_plugin)

        add_library(jumping_init_test_plugin MODULE
            fixtures/jumping_init_plugin.c)
        target_include_directories(jumping_init_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(jumping_init_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(jumping_init_test_plugin PRIVATE
            BUILD_PLUGINS)
        set_target_properties(jumping_init_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/jumping-init-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/jumping-init-plugin)
        add_dependencies(unittests jumping_init_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/jumping_init_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_JUMPING_INIT_PLUGIN R\"csound($<TARGET_FILE:jumping_init_test_plugin>)csound\"\n"
            TARGET jumping_init_test_plugin)

        add_library(hook_test_plugin MODULE fixtures/hook_plugin.c)
        target_include_directories(hook_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(hook_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(hook_test_plugin PRIVATE BUILD_PLUGINS)
        set_target_properties(hook_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/hook-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/hook-plugin)
        add_dependencies(unittests hook_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/hook_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_HOOK_PLUGIN R\"csound($<TARGET_FILE:hook_test_plugin>)csound\"\n"
            TARGET hook_test_plugin)

        add_library(failing_create_test_plugin MODULE
            fixtures/failing_create_plugin.c)
        target_include_directories(failing_create_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(failing_create_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(failing_create_test_plugin PRIVATE
            BUILD_PLUGINS)
        set_target_properties(failing_create_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/failing-create-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/failing-create-plugin)
        add_dependencies(unittests failing_create_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/failing_create_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_FAILING_CREATE_PLUGIN R\"csound($<TARGET_FILE:failing_create_test_plugin>)csound\"\n"
            TARGET failing_create_test_plugin)

        add_library(configuration_test_plugin MODULE
            fixtures/configuration_plugin.c)
        target_include_directories(configuration_test_plugin PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_compile_definitions(configuration_test_plugin PRIVATE
            BUILD_PLUGINS)
        set_target_properties(configuration_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/configuration-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/configuration-plugin)
        add_dependencies(unittests configuration_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/configuration_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_CONFIGURATION_PLUGIN_DIR R\"csound($<TARGET_FILE_DIR:configuration_test_plugin>)csound\"\n"
            TARGET configuration_test_plugin)
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_HAS_CONFIGURATION_PLUGIN)

        add_library(create_error_test_plugin MODULE
            fixtures/create_error_plugin.c)
        target_include_directories(create_error_test_plugin PRIVATE
            ${libcsound_private_include_dirs})
        target_include_directories(create_error_test_plugin PUBLIC
            ${libcsound_public_include_dirs})
        target_compile_definitions(create_error_test_plugin PRIVATE
            BUILD_PLUGINS)
        # Its directory is scanned, and a scan takes .dylib on macOS.
        set_target_properties(create_error_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/create-error-plugin
            RUNTIME_OUTPUT_DIRECTORY
                ${CMAKE_CURRENT_BINARY_DIR}/create-error-plugin)
        add_dependencies(unittests create_error_test_plugin)
        file(GENERATE
            OUTPUT
                ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/create_error_plugin_path.hpp
            CONTENT
                "#pragma once\n#define CSOUND_TEST_CREATE_ERROR_PLUGIN R\"csound($<TARGET_FILE:create_error_test_plugin>)csound\"\n"
            TARGET create_error_test_plugin)

        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # A second copy of each plugin that shares instance variables.
            set(TEST_TWO_COPIES_DIR ${CMAKE_CURRENT_BINARY_DIR}/two-copies)
            set(TEST_TWO_COPY_PLUGINS "")
            foreach(plugin IN ITEMS rtalsa rtjack rtpulse stdutil)
                if(TARGET ${plugin})
                    set(plugin_dir ${TEST_TWO_COPIES_DIR}/${plugin})
                    add_custom_target(unittests_two_copies_${plugin}
                        COMMAND ${CMAKE_COMMAND} -E make_directory
                            ${plugin_dir}/first ${plugin_dir}/second
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            $<TARGET_FILE:${plugin}> ${plugin_dir}/first/
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            $<TARGET_FILE:${plugin}> ${plugin_dir}/second/
                        DEPENDS ${plugin})
                    add_dependencies(unittests unittests_two_copies_${plugin})
                    list(APPEND TEST_TWO_COPY_PLUGINS "\"${plugin}\"")
                endif()
            endforeach()
            if(TEST_TWO_COPY_PLUGINS)
                list(JOIN TEST_TWO_COPY_PLUGINS ", " two_copy_plugins)
                file(WRITE
                    ${CMAKE_CURRENT_BINARY_DIR}/generated/two_copies.hpp
                    "#pragma once\n#define CSOUND_TEST_TWO_COPIES_DIR \"${TEST_TWO_COPIES_DIR}\"\n#define CSOUND_TEST_TWO_COPY_PLUGINS ${two_copy_plugins}\n")
                target_include_directories(unittests PRIVATE
                    ${CMAKE_CURRENT_BINARY_DIR}/generated)
                target_compile_definitions(unittests PRIVATE
                    CSOUND_TEST_HAS_TWO_COPIES)
            endif()
        endif()
    endif()

    if(TARGET stdutil)
        add_dependencies(unittests stdutil)
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_PLUGIN_DIR="$<TARGET_FILE_DIR:stdutil>")
    endif()

    # BUILD_OSC_OPCODES stays ON in the cache when check_deps disables it
    # in Opcodes/, so require the target too.
    if(BUILD_OSC_OPCODES AND TARGET osc)
        add_dependencies(unittests osc)
        # Give sanitizer tests a directory with only the OSC plugin.
        set(TEST_OSC_PLUGIN_DIR
            ${CMAKE_CURRENT_BINARY_DIR}/osc-plugin)
        set(TEST_OSC_PLUGIN
            ${TEST_OSC_PLUGIN_DIR}/$<TARGET_FILE_NAME:osc>)
        add_custom_target(unittests_osc_plugin
            COMMAND ${CMAKE_COMMAND} -E make_directory
                ${TEST_OSC_PLUGIN_DIR}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:osc> ${TEST_OSC_PLUGIN_DIR}/
            DEPENDS osc
        )
        add_dependencies(unittests unittests_osc_plugin)
        if(USE_DOUBLE)
            set(TEST_OSC_PLUGIN_ENV OPCODE7DIR64)
        else()
            set(TEST_OSC_PLUGIN_ENV OPCODE7DIR)
        endif()
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_OSC_PLUGIN_DIR="${TEST_OSC_PLUGIN_DIR}"
            CSOUND_TEST_OSC_PLUGIN="${TEST_OSC_PLUGIN}"
            CSOUND_TEST_OSC_PLUGIN_ENV="${TEST_OSC_PLUGIN_ENV}"
        )
    endif()

    if(APPLE AND TARGET cmidi)
        add_dependencies(unittests cmidi)
        # The module on stand-in CoreMIDI functions, which can fail.
        target_sources(unittests PRIVATE cmidi_errors_test.cpp
                                         fixtures/cmidi_test_module.c)
        # Give the test a directory with only the CoreMIDI plugin.
        set(TEST_COREMIDI_PLUGIN_DIR
            ${CMAKE_CURRENT_BINARY_DIR}/coremidi-plugin)
        add_custom_target(unittests_coremidi_plugin
            COMMAND ${CMAKE_COMMAND} -E make_directory
                ${TEST_COREMIDI_PLUGIN_DIR}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:cmidi> ${TEST_COREMIDI_PLUGIN_DIR}/
            DEPENDS cmidi
        )
        # A process that keeps MIDIServer running during the tests.
        add_executable(coremidi_server_holder
            fixtures/coremidi_server_holder.c)
        target_link_libraries(coremidi_server_holder PRIVATE
            "-framework CoreMIDI" "-framework CoreFoundation")
        add_dependencies(unittests unittests_coremidi_plugin
                                   coremidi_server_holder)
        target_sources(unittests PRIVATE cmidi_output_test.cpp
                                           cmidi_input_test.cpp)
        target_link_libraries(unittests PRIVATE
            "-framework CoreMIDI" "-framework CoreFoundation")
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_COREMIDI_PLUGIN_DIR="${TEST_COREMIDI_PLUGIN_DIR}"
            CSOUND_TEST_COREMIDI_HOLDER="$<TARGET_FILE:coremidi_server_holder>"
        )
    endif()

    if(TARGET rtjack)
        add_dependencies(unittests rtjack)
        # Give the test a directory with only the JACK plugin.
        set(TEST_JACK_PLUGIN_DIR
            ${CMAKE_CURRENT_BINARY_DIR}/jack-plugin)
        add_custom_target(unittests_jack_plugin
            COMMAND ${CMAKE_COMMAND} -E make_directory
                ${TEST_JACK_PLUGIN_DIR}
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:rtjack> ${TEST_JACK_PLUGIN_DIR}/
            DEPENDS rtjack
        )
        add_dependencies(unittests unittests_jack_plugin)
        target_sources(unittests PRIVATE rtmidi_jack_module_test.cpp)
        target_compile_definitions(unittests PRIVATE
            CSOUND_TEST_JACK_PLUGIN_DIR="${TEST_JACK_PLUGIN_DIR}"
        )
    endif()

    if(TARGET rtalsa)
        find_package(ALSA MODULE REQUIRED)
        set_source_files_properties(rt_audio_wait_test.cpp PROPERTIES
            COMPILE_DEFINITIONS CSOUND_TEST_ALSA)
        target_sources(unittests PRIVATE alsaseq_devices_test.cpp
                                         fixtures/alsaseq_test_module.c)
        target_link_libraries(unittests PRIVATE ALSA::ALSA)
    endif()

    if(TARGET pmidi AND NOT WIN32)
        # The PortMIDI module on stand-in PortMidi functions: its fixture
        # takes PortMidi's headers from the plugin, and not its library.
        target_sources(unittests PRIVATE pmidi_messages_test.cpp
                                         fixtures/pmidi_test_module.c)
        set_source_files_properties(fixtures/pmidi_test_module.c PROPERTIES
            INCLUDE_DIRECTORIES $<TARGET_PROPERTY:pmidi,INCLUDE_DIRECTORIES>)
        target_compile_definitions(unittests PRIVATE CSOUND_TEST_PMIDI)
    endif()

    include(GoogleTest)
    gtest_discover_tests(unittests)
    if(NOT MSVC OR CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64")
        foreach(precision IN ITEMS FLOAT DOUBLE)
            set(conversion_test float_conversion_fallback_${precision})
            add_executable(${conversion_test} float_conversion_fallback_test.c)
            target_include_directories(${conversion_test} PRIVATE
                ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
            target_compile_definitions(${conversion_test} PRIVATE
                BUILD_PLUGINS USE_${precision})
            add_test(NAME ${conversion_test} COMMAND ${conversion_test})
            set_tests_properties(${conversion_test} PROPERTIES LABELS macos-smoke)
        endforeach()
    endif()
    if(WIN32)
        add_executable(wasapi_format_tests wasapi_format_test.c)
        target_include_directories(wasapi_format_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_compile_definitions(wasapi_format_tests PRIVATE BUILD_PLUGINS)
        target_link_libraries(wasapi_format_tests PRIVATE ole32 uuid mmdevapi)
        add_test(NAME wasapi_format_tests COMMAND wasapi_format_tests)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC AND
       NOT EMSCRIPTEN AND NOT IOS AND NOT BARE_METAL AND
       NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        add_executable(realtime_log_noatom_tests
            realtime_log_noatom_test.cpp fixtures/realtime_log_noatom.c)
        target_compile_options(realtime_log_noatom_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(realtime_log_noatom_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(realtime_log_noatom_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(realtime_log_noatom_tests PRIVATE cxx_std_17)
        gtest_discover_tests(realtime_log_noatom_tests PROPERTIES TIMEOUT 15)
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT EMSCRIPTEN AND
       USE_ATOMIC_BUILTIN AND HAVE_ATOMIC_BUILTIN AND NOT IOS AND
       NOT BARE_METAL AND NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        add_executable(atomic_spinlock_tests
            atomic_spinlock_test.cpp fixtures/atomic_spinlock.c)
        target_include_directories(atomic_spinlock_tests PRIVATE
            ${PROJECT_SOURCE_DIR}/H)
        target_link_libraries(atomic_spinlock_tests PRIVATE GTest::gtest_main)
        target_compile_features(atomic_spinlock_tests PRIVATE cxx_std_17)
        gtest_discover_tests(atomic_spinlock_tests PROPERTIES TIMEOUT 10 LABELS macos-smoke)

        add_executable(realtime_lock_tests
            realtime_lock_test.cpp fixtures/realtime_lock.c)
        target_compile_options(realtime_lock_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(realtime_lock_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(realtime_lock_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(realtime_lock_tests PRIVATE cxx_std_17)
        gtest_discover_tests(realtime_lock_tests PROPERTIES TIMEOUT 15 LABELS macos-smoke)

        add_executable(realtime_score_end_tests
            realtime_score_end_test.cpp fixtures/realtime_score_end.c)
        target_compile_options(realtime_score_end_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(realtime_score_end_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(realtime_score_end_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(realtime_score_end_tests PRIVATE cxx_std_17)
        gtest_discover_tests(realtime_score_end_tests PROPERTIES TIMEOUT 15 LABELS macos-smoke)

        add_executable(realtime_log_lock_tests
            realtime_log_lock_test.cpp fixtures/realtime_log_lock.c)
        target_compile_options(realtime_log_lock_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(realtime_log_lock_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(realtime_log_lock_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(realtime_log_lock_tests PRIVATE cxx_std_17)
        gtest_discover_tests(realtime_log_lock_tests PROPERTIES TIMEOUT 15 LABELS macos-smoke)

        add_executable(diskin2_concurrency_tests
            diskin2_concurrency_test.cpp fixtures/diskin2_concurrency.c)
        target_compile_options(diskin2_concurrency_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(diskin2_concurrency_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(diskin2_concurrency_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(diskin2_concurrency_tests PRIVATE cxx_std_17)
        gtest_discover_tests(diskin2_concurrency_tests PROPERTIES LABELS macos-smoke)

        add_executable(api_queue_capacity_tests
            api_queue_capacity_test.cpp fixtures/api_queue_capacity.c)
        target_compile_options(api_queue_capacity_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(api_queue_capacity_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(api_queue_capacity_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(api_queue_capacity_tests PRIVATE cxx_std_17)
        gtest_discover_tests(api_queue_capacity_tests PROPERTIES TIMEOUT 15)

        add_executable(score_host_error_tests score_host_error_test.cpp)
        target_compile_options(score_host_error_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(score_host_error_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(score_host_error_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(score_host_error_tests PRIVATE cxx_std_17)
        gtest_discover_tests(score_host_error_tests PROPERTIES TIMEOUT 120)
    endif()

    if(NOT EMSCRIPTEN AND NOT IOS AND NOT BARE_METAL AND
       NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        add_library(struct_test_plugin MODULE fixtures/struct_plugin.c)
        # Deliberately expose only installed SDK headers to this plugin.
        set_property(TARGET struct_test_plugin PROPERTY INCLUDE_DIRECTORIES
            "${Csound_SOURCE_DIR}/include;${PROJECT_BINARY_DIR}/include")
        if(USE_LIBSNDFILE)
            target_include_directories(struct_test_plugin PRIVATE
                $<TARGET_PROPERTY:SndFile::sndfile,INTERFACE_INCLUDE_DIRECTORIES>)
        endif()
        target_compile_definitions(struct_test_plugin PRIVATE BUILD_PLUGINS)
        set_target_properties(struct_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/struct-plugin
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/struct-plugin)
        add_executable(plugin_struct_tests plugin_struct_test.cpp)
        target_compile_options(plugin_struct_tests PRIVATE ${unittests_CFLAGS})
        target_compile_features(plugin_struct_tests PRIVATE cxx_std_17)
        target_link_libraries(plugin_struct_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        file(GENERATE
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/struct_plugin_path.hpp
            CONTENT "#pragma once\n#define CSOUND_TEST_STRUCT_PLUGIN_DIR R\"csound($<TARGET_FILE_DIR:struct_test_plugin>)csound\"\n"
            TARGET struct_test_plugin)
        target_include_directories(plugin_struct_tests PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>)
        add_dependencies(plugin_struct_tests struct_test_plugin)
        add_dependencies(unittests plugin_struct_tests)
        gtest_discover_tests(plugin_struct_tests PROPERTIES LABELS macos-smoke)

        add_library(index_test_plugin MODULE fixtures/indexed_plugin.c)
        # Deliberately expose only installed SDK headers to this plugin.
        set_property(TARGET index_test_plugin PROPERTY INCLUDE_DIRECTORIES
            "${Csound_SOURCE_DIR}/include;${PROJECT_BINARY_DIR}/include")
        if(USE_LIBSNDFILE)
            target_include_directories(index_test_plugin PRIVATE
                $<TARGET_PROPERTY:SndFile::sndfile,INTERFACE_INCLUDE_DIRECTORIES>)
        endif()
        target_compile_definitions(index_test_plugin PRIVATE BUILD_PLUGINS)
        set_target_properties(index_test_plugin PROPERTIES
            SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/index-plugin
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/index-plugin)
        add_executable(plugin_index_tests plugin_index_test.cpp)
        target_compile_options(plugin_index_tests PRIVATE ${unittests_CFLAGS})
        target_compile_features(plugin_index_tests PRIVATE cxx_std_17)
        target_link_libraries(plugin_index_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        file(GENERATE
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/index_plugin_path.hpp
            CONTENT "#pragma once\n#define CSOUND_TEST_INDEX_PLUGIN_DIR R\"csound($<TARGET_FILE_DIR:index_test_plugin>)csound\"\n"
            TARGET index_test_plugin)
        target_include_directories(plugin_index_tests PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>)
        add_dependencies(plugin_index_tests index_test_plugin)
        add_dependencies(unittests plugin_index_tests)
        gtest_discover_tests(plugin_index_tests PROPERTIES LABELS macos-smoke)
    endif()

    add_executable(json_udt_tests json_udt_test.cpp)
    target_compile_options(json_udt_tests PRIVATE ${unittests_CFLAGS})
    target_compile_features(json_udt_tests PRIVATE cxx_std_17)
    target_link_libraries(json_udt_tests PRIVATE
        GTest::gtest_main ${CSOUNDLIB_STATIC})
    add_dependencies(unittests json_udt_tests)
    gtest_discover_tests(json_udt_tests
        PROPERTIES LABELS "json-udt")

    if(NOT EMSCRIPTEN AND NOT IOS AND NOT BARE_METAL AND
       NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
        add_executable(registry_oom_tests registry_oom_test.cpp)
        target_compile_options(registry_oom_tests PRIVATE ${libcsound_CFLAGS})
        target_include_directories(registry_oom_tests PRIVATE
            ${libcsound_private_include_dirs} ${libcsound_public_include_dirs})
        target_link_libraries(registry_oom_tests PRIVATE
            GTest::gtest_main ${CSOUNDLIB_STATIC})
        target_compile_features(registry_oom_tests PRIVATE cxx_std_17)
        add_dependencies(unittests registry_oom_tests)
        gtest_discover_tests(registry_oom_tests PROPERTIES TIMEOUT 30)
    endif()

    # An Intel Mac would run the half of a universal build that has no JIT.
    if(USE_JIT AND APPLE AND TARGET csound-bin AND
            CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64")
        # The hardened runtime with the entitlements that releases are signed
        # with, and without allow-jit.
        foreach(allowed IN ITEMS ON OFF)
            add_test(NAME JitHardenedRuntime.allow_jit_${allowed}
                COMMAND ${CMAKE_COMMAND}
                    -DCSOUND=$<TARGET_FILE:csound-bin>
                    -DENTITLEMENTS=${CMAKE_BINARY_DIR}/csound.entitlements
                    -DALLOWED=${allowed}
                    -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/jit-hardened-${allowed}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/jit_hardened_test.cmake)
        endforeach()
        # An app that may only write code in a way that we don't.
        foreach(hardened IN ITEMS ON OFF)
            add_test(NAME JitHardenedRuntime.write_allowlist_${hardened}
                COMMAND ${CMAKE_COMMAND}
                    -DCSOUND=$<TARGET_FILE:csound-bin>
                    -DENTITLEMENTS=${CMAKE_BINARY_DIR}/csound.entitlements
                    -DALLOWED=ON
                    -DALLOWLIST=ON
                    -DHARDENED=${hardened}
                    -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/jit-allowlist-${hardened}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/jit_hardened_test.cmake)
        endforeach()
    endif()

    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/test_properties.cmake")
    message(STATUS "Building unit tests")
else()
    message(STATUS "Not building unit tests")
endif()
