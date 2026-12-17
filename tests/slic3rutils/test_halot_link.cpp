#include <catch2/catch_test_macros.hpp>

#include <string>

#include "slic3r/Utils/HalotLink.hpp"

using namespace Slic3r;

// Expected tokens: the first DES-CBC block of the password under key "a85e9d68" with a zero IV (from
// `openssl enc -des-cbc -K 6138356539643638 -iv 0000000000000000`), followed for passwords longer than 4
// characters by HalotMageProSharp's fixed LowerKey bytes AC 47 B0 02 88 15 6E 5C (not DES output), in base64.
TEST_CASE("Halot token from the HALOT BOX password", "[HalotLink]")
{
    CHECK(HalotLink::token("1234") == "lTAPwGi4umM=");
    CHECK(HalotLink::token("abcde") == "0dvqm0ZkM9ysR7ACiBVuXA==");
    CHECK(HalotLink::token("12345678") == "uUR3lPKfxcGsR7ACiBVuXA==");
    CHECK(HalotLink::token("").empty());
    CHECK(HalotLink::token("123456789").empty());
}
