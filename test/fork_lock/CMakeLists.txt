# Reading Lock (fork) host tests: the release rules, record encoding, code
# generation and rate limit in src/fork/lock/LockCore.cpp.
add_executable(LockCoreTest
  LockCoreTest.cpp
  ${REPO_ROOT}/src/fork/lock/LockCore.cpp
)

target_compile_definitions(LockCoreTest PRIVATE FORK_READING_LOCK=1)

target_include_directories(LockCoreTest PRIVATE ${REPO_ROOT}/lib/Serialization)

target_link_libraries(LockCoreTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(LockCoreTest)
