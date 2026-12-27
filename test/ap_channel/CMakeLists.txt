add_executable(ApChannelTest ApChannelTest.cpp)
target_include_directories(ApChannelTest PRIVATE ${REPO_ROOT}/src)
target_link_libraries(ApChannelTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ApChannelTest)
