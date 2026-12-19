#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "bridge/GpgNet.h"
#include "netlink/IceAgent.h"

TEST(SmokeTests, GpgNetRoundTrip)
{
  using namespace native_ice::bridge;
  GpgMessage msg;
  msg.command = "CreateLobby";
  msg.args = {std::int32_t{0}, std::int32_t{20000}, std::string{"Player"}, std::int32_t{42}};

  const auto bytes = EncodeGpgMessage(msg);
  GpgDecoder decoder;
  decoder.Feed(bytes.data(), bytes.size());

  GpgMessage out;
  ASSERT_TRUE(decoder.Pop(out));
  EXPECT_EQ(out.command, "CreateLobby");
  ASSERT_EQ(out.args.size(), 4u);
  EXPECT_EQ(std::get<std::int32_t>(out.args[1]), 20000);
  EXPECT_EQ(std::get<std::string>(out.args[2]), "Player");
}

TEST(SmokeTests, GpgNetHandlesFragmentationAndInvalidFrames)
{
  using namespace native_ice::bridge;
  const auto bytes1 = EncodeGpgMessage(GpgMessage{"GameState", {std::string{"Idle"}}});
  const auto bytes2 = EncodeGpgMessage(GpgMessage{"HostGame", {std::string{"scmp_009"}}});

  std::vector<std::uint8_t> stream;
  stream.insert(stream.end(), bytes1.begin(), bytes1.end());
  stream.insert(stream.end(), bytes2.begin(), bytes2.end());

  GpgDecoder decoder;
  std::vector<GpgMessage> decoded;
  for (std::uint8_t b : stream) {
    decoder.Feed(&b, 1);
    GpgMessage msg;
    bool invalid = false;
    while (decoder.Pop(msg, &invalid)) {
      EXPECT_FALSE(invalid);
      decoded.push_back(std::move(msg));
    }
    EXPECT_FALSE(invalid);
  }
  ASSERT_EQ(decoded.size(), 2u);
  EXPECT_EQ(decoded[0].command, "GameState");
  EXPECT_EQ(decoded[1].command, "HostGame");

  // Oversized command length (0x00010000 = 65536 > 1024) must flag invalid and not wedge decoder.
  const std::uint8_t badHeader[] = {0x00, 0x00, 0x01, 0x00, 0x00};
  decoder.Feed(badHeader, sizeof(badHeader));
  GpgMessage out;
  bool invalid = false;
  EXPECT_FALSE(decoder.Pop(out, &invalid));
  EXPECT_TRUE(invalid);

  decoder.Feed(bytes1.data(), bytes1.size());
  invalid = false;
  ASSERT_TRUE(decoder.Pop(out, &invalid));
  EXPECT_FALSE(invalid);
  EXPECT_EQ(out.command, "GameState");
}

TEST(SmokeTests, IceStateNamesMatchJavaAdapter)
{
  using namespace native_ice::netlink;
  EXPECT_STREQ(IceStateName(IceState::New), "New");
  EXPECT_STREQ(IceStateName(IceState::Checking), "Checking");
  EXPECT_STREQ(IceStateName(IceState::Connected), "Connected");
  EXPECT_STREQ(IceStateName(IceState::Completed), "Completed");
  EXPECT_STREQ(IceStateName(IceState::Failed), "Failed");
  EXPECT_STREQ(IceStateName(IceState::Disconnected), "Disconnected");
}

TEST(SmokeTests, GpgNetRejectsUnknownArgumentTag)
{
  using namespace native_ice::bridge;
  // Command "Hi" (len 2), argCount = 1 (uint32_le), unknown tag = 99
  const std::uint8_t badTagFrame[] = {
    0x02, 0x00, 0x00, 0x00, 'H', 'i',
    0x01, 0x00, 0x00, 0x00, 99, 0x00, 0x00, 0x00, 0x00
  };
  GpgDecoder decoder;
  decoder.Feed(badTagFrame, sizeof(badTagFrame));
  GpgMessage out;
  bool invalid = false;
  EXPECT_FALSE(decoder.Pop(out, &invalid));
  EXPECT_TRUE(invalid);

  const auto validBytes = EncodeGpgMessage(GpgMessage{"GameState", {std::string{"Idle"}}});
  decoder.Feed(validBytes.data(), validBytes.size());
  invalid = false;
  ASSERT_TRUE(decoder.Pop(out, &invalid));
  EXPECT_FALSE(invalid);
  EXPECT_EQ(out.command, "GameState");
}

TEST(SmokeTests, GpgNetRejectsFrameExceedingTotalLimit)
{
  using namespace native_ice::bridge;
  // 5 string args of 1 MiB each would pass per-arg limit (1 MiB) and argCount (4096),
  // but must be rejected by the 4 MiB total frame budget.
  GpgMessage huge{"Huge", {}};
  const std::string oneMb(1024 * 1024, 'x');
  for (int i = 0; i < 5; ++i) {
    huge.args.emplace_back(oneMb);
  }
  const auto bytes = EncodeGpgMessage(huge);

  GpgDecoder decoder;
  decoder.Feed(bytes.data(), bytes.size());
  GpgMessage out;
  bool invalid = false;
  EXPECT_FALSE(decoder.Pop(out, &invalid));
  EXPECT_TRUE(invalid);
}
