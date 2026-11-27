add_executable(CryptoUtilsTest
  TotpCoreTest.cpp
  Pkcs7Test.cpp
)

target_include_directories(CryptoUtilsTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(CryptoUtilsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(CryptoUtilsTest)
