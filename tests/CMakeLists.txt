add_executable(nexkey-tests
    main.cpp
    test_encoding.cpp
    test_candidates.cpp
    test_engine.cpp
    test_input_strategy.cpp
    test_settings.cpp
    test_stability.cpp
    test_status.cpp
    test_syllable.cpp
    test_telex.cpp
    test_uinput.cpp
    test_unicode.cpp
    test_vni_viqr.cpp
)

target_link_libraries(nexkey-tests PRIVATE NexKey::Core)
target_include_directories(nexkey-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/core/src
    ${CMAKE_SOURCE_DIR}/integrations/uinput
)

nexkey_configure_target(nexkey-tests)

add_test(NAME nexkey-tests COMMAND nexkey-tests)

if(NEXKEY_BUILD_BENCHMARKS)
    add_executable(nexkey-bench bench_keystroke.cpp)
    target_link_libraries(nexkey-bench PRIVATE NexKey::Core)
    nexkey_configure_target(nexkey-bench)
endif()

if(NEXKEY_BUILD_FUZZER)
    add_executable(nexkey-fuzz fuzz_engine.cpp)
    target_link_libraries(nexkey-fuzz PRIVATE NexKey::Core)
    nexkey_configure_target(nexkey-fuzz)
    add_test(NAME nexkey-fuzz-smoke COMMAND nexkey-fuzz)
endif()
