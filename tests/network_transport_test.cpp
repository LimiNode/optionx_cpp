#include <gtest/gtest.h>

// Exercise the opposite order from the HTTP-first platform response tests.
#include <server_ws.hpp>
#include <server_http.hpp>
#include <optionx_cpp/bridges.hpp>
#include <optionx_cpp/platforms.hpp>
#include <curl/curl.h>
#include <openssl/crypto.h>

TEST(NetworkTransportTest, BridgeFirstIncludesKeepKurlykHttpConversions) {
    EXPECT_EQ(kurlyk::to_curl_proxy_type(kurlyk::ProxyType::PROXY_HTTP), CURLPROXY_HTTP);
}

TEST(NetworkTransportTest, LinkedLibrariesMatchTheSelectedHeaders) {
    const auto* curl = curl_version_info(CURLVERSION_NOW);
    ASSERT_NE(curl, nullptr);
    EXPECT_GT(curl->version_num, 0u);
    EXPECT_GT(OpenSSL_version_num(), 0ul);
#ifdef OPTIONX_TEST_BUNDLED_CURL
    EXPECT_STREQ(LIBCURL_VERSION, "8.24.0");
    EXPECT_EQ(curl->version_num, LIBCURL_VERSION_NUM);
    EXPECT_STREQ(curl->version, LIBCURL_VERSION);
#endif
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
