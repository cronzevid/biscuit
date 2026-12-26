add_executable(FftQ15Test FftQ15Test.cpp)

target_include_directories(FftQ15Test PRIVATE ${REPO_ROOT}/src)

target_link_libraries(FftQ15Test PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(FftQ15Test)
