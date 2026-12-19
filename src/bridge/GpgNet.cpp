#include "bridge/GpgNet.h"

#include <cstring>

namespace native_ice::bridge
{
  namespace
  {
    constexpr std::size_t kMaxGpgFrameBytes = 4 * 1024 * 1024;

    std::uint32_t ReadU32(const std::uint8_t* p)
    {
      return static_cast<std::uint32_t>(p[0]) |
             (static_cast<std::uint32_t>(p[1]) << 8) |
             (static_cast<std::uint32_t>(p[2]) << 16) |
             (static_cast<std::uint32_t>(p[3]) << 24);
    }

    void AppendU32(std::vector<std::uint8_t>& out, std::uint32_t v)
    {
      out.push_back(static_cast<std::uint8_t>(v & 0xFF));
      out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
      out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
      out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    }
  } // namespace

  void GpgDecoder::Feed(const std::uint8_t* data, std::size_t size)
  {
    if (data == nullptr || size == 0) {
      return;
    }
    if (mReadPos > 0 && mReadPos == mBuf.size()) {
      mBuf.clear();
      mReadPos = 0;
    }
    mBuf.insert(mBuf.end(), data, data + size);
  }

  bool GpgDecoder::Pop(GpgMessage& out, bool* invalid)
  {
    if (invalid != nullptr) {
      *invalid = false;
    }
    std::size_t pos = mReadPos;
    const std::size_t end = mBuf.size();
    if (end - pos < 4) {
      return false;
    }
    const std::uint32_t cmdLen = ReadU32(mBuf.data() + pos);
    pos += 4;
    if (cmdLen > 1024) {
      if (invalid != nullptr) {
        *invalid = true;
      }
      mBuf.clear();
      mReadPos = 0;
      return false;
    }
    if (end - pos < cmdLen + 4) {
      return false;
    }
    std::string cmd(reinterpret_cast<const char*>(mBuf.data() + pos), cmdLen);
    pos += cmdLen;

    const std::uint32_t argCount = ReadU32(mBuf.data() + pos);
    pos += 4;
    if (argCount > 4096) {
      if (invalid != nullptr) {
        *invalid = true;
      }
      mBuf.clear();
      mReadPos = 0;
      return false;
    }
    std::vector<GpgArg> args;
    args.reserve(argCount);

    for (std::uint32_t i = 0; i < argCount; ++i) {
      if (pos - mReadPos > kMaxGpgFrameBytes) {
        if (invalid != nullptr) {
          *invalid = true;
        }
        mBuf.clear();
        mReadPos = 0;
        return false;
      }
      if (end - pos < 1) {
        return false;
      }
      const std::uint8_t tag = mBuf[pos++];
      if (tag == 0) {
        if (end - pos < 4) {
          return false;
        }
        const std::int32_t val = static_cast<std::int32_t>(ReadU32(mBuf.data() + pos));
        pos += 4;
        args.emplace_back(val);
      } else if (tag == 1 || tag == 2) {
        if (end - pos < 4) {
          return false;
        }
        const std::uint32_t strLen = ReadU32(mBuf.data() + pos);
        pos += 4;
        if (strLen > 1024 * 1024 || (pos - mReadPos) + strLen > kMaxGpgFrameBytes) {
          if (invalid != nullptr) {
            *invalid = true;
          }
          mBuf.clear();
          mReadPos = 0;
          return false;
        }
        if (end - pos < strLen) {
          return false;
        }
        std::string str(reinterpret_cast<const char*>(mBuf.data() + pos), strLen);
        pos += strLen;
        args.emplace_back(std::move(str));
      } else {
        if (invalid != nullptr) {
          *invalid = true;
        }
        mBuf.clear();
        mReadPos = 0;
        return false;
      }
    }

    out.command = std::move(cmd);
    out.args = std::move(args);
    mReadPos = pos;
    if (mReadPos > 4096) {
      mBuf.erase(mBuf.begin(), mBuf.begin() + static_cast<std::ptrdiff_t>(mReadPos));
      mReadPos = 0;
    }
    return true;
  }

  std::vector<std::uint8_t> EncodeGpgMessage(const GpgMessage& msg)
  {
    std::vector<std::uint8_t> out;
    AppendU32(out, static_cast<std::uint32_t>(msg.command.size()));
    out.insert(out.end(), msg.command.begin(), msg.command.end());
    AppendU32(out, static_cast<std::uint32_t>(msg.args.size()));

    for (const auto& arg : msg.args) {
      if (const auto* i = std::get_if<std::int32_t>(&arg)) {
        out.push_back(0);
        AppendU32(out, static_cast<std::uint32_t>(*i));
      } else if (const auto* s = std::get_if<std::string>(&arg)) {
        out.push_back(1);
        AppendU32(out, static_cast<std::uint32_t>(s->size()));
        out.insert(out.end(), s->begin(), s->end());
      }
    }
    return out;
  }
} // namespace native_ice::bridge
