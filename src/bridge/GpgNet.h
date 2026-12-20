#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace native_ice::bridge
{
  using GpgArg = std::variant<std::int32_t, std::string>;

  struct GpgMessage
  {
    std::string command;
    std::vector<GpgArg> args;
  };

  // Incremental decoder for Forged Alliance's binary GPGNet TCP framing:
  //   uint32_le cmdLen + cmdBytes + uint32_le argCount + args...
  //   arg: tag 0 (int32_le) | tag 1/2 (uint32_le strLen + strBytes)
  class GpgDecoder
  {
  public:
    void Feed(const std::uint8_t* data, std::size_t size);
    bool Pop(GpgMessage& out, bool* invalid = nullptr);
    std::size_t BufferedBytes() const { return mBuf.size() - mReadPos; }

  private:
    std::vector<std::uint8_t> mBuf;
    std::size_t mReadPos = 0;
  };

  std::vector<std::uint8_t> EncodeGpgMessage(const GpgMessage& msg);
} // namespace native_ice::bridge
