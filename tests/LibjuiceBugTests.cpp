#include <gtest/gtest.h>
#include "bridge/PeerSession.h"
#include "bridge/Socket.h"
#include "netlink/IceAgent.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

using namespace native_ice::bridge;
using namespace native_ice::netlink;

namespace
{
  // ---------------------------------------------------------------------------
  // Minimal MD5, SHA-1, and HMAC-SHA1 for STUN/TURN MESSAGE-INTEGRITY
  // ---------------------------------------------------------------------------
  std::uint32_t RotL(std::uint32_t v, int n)
  {
    return (v << n) | (v >> (32 - n));
  }

  std::array<std::uint8_t, 16> Md5(const std::uint8_t* data, std::size_t len)
  {
    static constexpr std::uint32_t kS[64] = {
      7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
      5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
      4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
      6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    static constexpr std::uint32_t kK[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
      0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
      0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
      0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
      0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };

    std::vector<std::uint8_t> msg(data, data + len);
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) {
      msg.push_back(0);
    }
    const std::uint64_t bitLen = static_cast<std::uint64_t>(len) * 8;
    for (int i = 0; i < 8; ++i) {
      msg.push_back(static_cast<std::uint8_t>((bitLen >> (8 * i)) & 0xff));
    }

    std::uint32_t a0 = 0x67452301;
    std::uint32_t b0 = 0xefcdab89;
    std::uint32_t c0 = 0x98badcfe;
    std::uint32_t d0 = 0x10325476;

    for (std::size_t off = 0; off < msg.size(); off += 64) {
      std::uint32_t M[16]{};
      for (int i = 0; i < 16; ++i) {
        M[i] = static_cast<std::uint32_t>(msg[off + i * 4]) |
               (static_cast<std::uint32_t>(msg[off + i * 4 + 1]) << 8) |
               (static_cast<std::uint32_t>(msg[off + i * 4 + 2]) << 16) |
               (static_cast<std::uint32_t>(msg[off + i * 4 + 3]) << 24);
      }
      std::uint32_t A = a0, B = b0, C = c0, D = d0;
      for (int i = 0; i < 64; ++i) {
        std::uint32_t F = 0;
        int g = 0;
        if (i < 16) {
          F = (B & C) | ((~B) & D);
          g = i;
        } else if (i < 32) {
          F = (D & B) | ((~D) & C);
          g = (5 * i + 1) % 16;
        } else if (i < 48) {
          F = B ^ C ^ D;
          g = (3 * i + 5) % 16;
        } else {
          F = C ^ (B | (~D));
          g = (7 * i) % 16;
        }
        F = F + A + kK[i] + M[g];
        A = D;
        D = C;
        C = B;
        B = B + RotL(F, kS[i]);
      }
      a0 += A;
      b0 += B;
      c0 += C;
      d0 += D;
    }

    std::array<std::uint8_t, 16> out{};
    const std::uint32_t words[4] = {a0, b0, c0, d0};
    for (int i = 0; i < 4; ++i) {
      out[i * 4 + 0] = static_cast<std::uint8_t>(words[i] & 0xff);
      out[i * 4 + 1] = static_cast<std::uint8_t>((words[i] >> 8) & 0xff);
      out[i * 4 + 2] = static_cast<std::uint8_t>((words[i] >> 16) & 0xff);
      out[i * 4 + 3] = static_cast<std::uint8_t>((words[i] >> 24) & 0xff);
    }
    return out;
  }

  std::array<std::uint8_t, 20> Sha1(const std::uint8_t* data, std::size_t len)
  {
    std::vector<std::uint8_t> msg(data, data + len);
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) {
      msg.push_back(0);
    }
    const std::uint64_t bitLen = static_cast<std::uint64_t>(len) * 8;
    for (int i = 7; i >= 0; --i) {
      msg.push_back(static_cast<std::uint8_t>((bitLen >> (8 * i)) & 0xff));
    }

    std::uint32_t h0 = 0x67452301;
    std::uint32_t h1 = 0xEFCDAB89;
    std::uint32_t h2 = 0x98BADCFE;
    std::uint32_t h3 = 0x10325476;
    std::uint32_t h4 = 0xC3D2E1F0;

    for (std::size_t off = 0; off < msg.size(); off += 64) {
      std::uint32_t w[80]{};
      for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(msg[off + i * 4]) << 24) |
               (static_cast<std::uint32_t>(msg[off + i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(msg[off + i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(msg[off + i * 4 + 3]);
      }
      for (int i = 16; i < 80; ++i) {
        w[i] = RotL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
      }

      std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
      for (int i = 0; i < 80; ++i) {
        std::uint32_t f = 0, k = 0;
        if (i < 20) {
          f = (b & c) | ((~b) & d);
          k = 0x5A827999;
        } else if (i < 40) {
          f = b ^ c ^ d;
          k = 0x6ED9EBA1;
        } else if (i < 60) {
          f = (b & c) | (b & d) | (c & d);
          k = 0x8F1BBCDC;
        } else {
          f = b ^ c ^ d;
          k = 0xCA62C1D6;
        }
        const std::uint32_t temp = RotL(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = RotL(b, 30);
        b = a;
        a = temp;
      }
      h0 += a;
      h1 += b;
      h2 += c;
      h3 += d;
      h4 += e;
    }

    std::array<std::uint8_t, 20> out{};
    const std::uint32_t words[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
      out[i * 4 + 0] = static_cast<std::uint8_t>((words[i] >> 24) & 0xff);
      out[i * 4 + 1] = static_cast<std::uint8_t>((words[i] >> 16) & 0xff);
      out[i * 4 + 2] = static_cast<std::uint8_t>((words[i] >> 8) & 0xff);
      out[i * 4 + 3] = static_cast<std::uint8_t>(words[i] & 0xff);
    }
    return out;
  }

  std::array<std::uint8_t, 20> HmacSha1(
    const std::uint8_t* key,
    std::size_t keyLen,
    const std::uint8_t* data,
    std::size_t dataLen
  )
  {
    std::array<std::uint8_t, 64> k{};
    if (keyLen > 64) {
      const auto h = Sha1(key, keyLen);
      std::memcpy(k.data(), h.data(), h.size());
    } else {
      std::memcpy(k.data(), key, keyLen);
    }

    std::vector<std::uint8_t> inner(64 + dataLen);
    for (int i = 0; i < 64; ++i) {
      inner[i] = static_cast<std::uint8_t>(k[i] ^ 0x36);
    }
    if (dataLen > 0) {
      std::memcpy(inner.data() + 64, data, dataLen);
    }
    const auto innerHash = Sha1(inner.data(), inner.size());

    std::array<std::uint8_t, 64 + 20> outer{};
    for (int i = 0; i < 64; ++i) {
      outer[i] = static_cast<std::uint8_t>(k[i] ^ 0x5c);
    }
    std::memcpy(outer.data() + 64, innerHash.data(), innerHash.size());
    return Sha1(outer.data(), outer.size());
  }

  std::uint16_t ReadBe16(const std::uint8_t* p)
  {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
  }

  std::uint32_t ReadBe32(const std::uint8_t* p)
  {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
  }

  void WriteBe16(std::vector<std::uint8_t>& buf, std::size_t off, std::uint16_t v)
  {
    buf[off + 0] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    buf[off + 1] = static_cast<std::uint8_t>(v & 0xff);
  }

  void AppendBe16(std::vector<std::uint8_t>& buf, std::uint16_t v)
  {
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
    buf.push_back(static_cast<std::uint8_t>(v & 0xff));
  }

  void AppendStunAttr(std::vector<std::uint8_t>& buf, std::uint16_t type, const std::uint8_t* val, std::uint16_t len)
  {
    AppendBe16(buf, type);
    AppendBe16(buf, len);
    buf.insert(buf.end(), val, val + len);
    while ((buf.size() % 4) != 0) {
      buf.push_back(0);
    }
  }

  void AppendXorAddrAttr(
    std::vector<std::uint8_t>& buf,
    std::uint16_t attrType,
    const sockaddr_in& addr
  )
  {
    std::uint8_t val[8]{};
    val[0] = 0;
    val[1] = 0x01; // IPv4
    const std::uint16_t port = ntohs(addr.sin_port);
    const std::uint16_t xport = static_cast<std::uint16_t>(port ^ 0x2112);
    val[2] = static_cast<std::uint8_t>((xport >> 8) & 0xff);
    val[3] = static_cast<std::uint8_t>(xport & 0xff);
    const std::uint32_t ip = ntohl(addr.sin_addr.s_addr);
    const std::uint32_t xip = ip ^ 0x2112A442u;
    val[4] = static_cast<std::uint8_t>((xip >> 24) & 0xff);
    val[5] = static_cast<std::uint8_t>((xip >> 16) & 0xff);
    val[6] = static_cast<std::uint8_t>((xip >> 8) & 0xff);
    val[7] = static_cast<std::uint8_t>(xip & 0xff);
    AppendStunAttr(buf, attrType, val, sizeof(val));
  }

  // ---------------------------------------------------------------------------
  // Minimal local UDP TURN server for testing TURN Allocate & Refresh(lifetime=0)
  // ---------------------------------------------------------------------------
  class MockTurnServer
  {
  public:
    MockTurnServer(std::string username, std::string password)
      : mUsername(std::move(username))
      , mPassword(std::move(password))
    {
    }

    ~MockTurnServer()
    {
      Stop();
    }

    bool Start()
    {
      mSock = BindUdpLoopback("127.0.0.1", mPort);
      if (mSock == kInvalidSocket) {
        return false;
      }
      mRunning = true;
      mThread = std::thread([this] { Run(); });
      return true;
    }

    void Stop()
    {
      mRunning = false;
      if (mThread.joinable()) {
        mThread.join();
      }
      CloseSocket(mSock);
    }

    std::uint16_t Port() const { return mPort; }
    int AllocateSuccessCount() const { return mAllocateSuccessCount.load(); }
    int RefreshZeroLifetimeCount() const { return mRefreshZeroLifetimeCount.load(); }

  private:
    void Run()
    {
      const std::string realm = "test";
      const std::string nonce = "nonce1";
      const std::string keyInput = mUsername + ":" + realm + ":" + mPassword;
      const auto key = Md5(reinterpret_cast<const std::uint8_t*>(keyInput.data()), keyInput.size());

      while (mRunning.load()) {
        std::uint8_t buf[2048]{};
        sockaddr_in from{};
        socklen_t fromLen = sizeof(from);
        const int n = recvfrom(
          mSock,
          reinterpret_cast<char*>(buf),
          static_cast<int>(sizeof(buf)),
          0,
          reinterpret_cast<sockaddr*>(&from),
          &fromLen
        );
        if (n < 20) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
          continue;
        }
        if (ReadBe32(buf + 4) != 0x2112A442u) {
          continue;
        }

        const std::uint16_t msgType = ReadBe16(buf);
        const std::uint16_t msgLen = ReadBe16(buf + 2);
        if (20u + msgLen > static_cast<std::size_t>(n)) {
          continue;
        }

        bool hasMessageIntegrity = false;
        bool hasLifetime = false;
        std::uint32_t lifetime = 0;

        std::size_t pos = 20;
        while (pos + 4 <= 20u + msgLen) {
          const std::uint16_t attrType = ReadBe16(buf + pos);
          const std::uint16_t attrLen = ReadBe16(buf + pos + 2);
          pos += 4;
          if (pos + attrLen > 20u + msgLen) {
            break;
          }
          if (attrType == 0x0008) { // MESSAGE-INTEGRITY
            hasMessageIntegrity = true;
          } else if (attrType == 0x000D && attrLen == 4) { // LIFETIME
            hasLifetime = true;
            lifetime = ReadBe32(buf + pos);
          }
          pos += attrLen;
          while ((pos % 4) != 0) {
            ++pos;
          }
        }

        if (msgType == 0x0001) { // STUN Binding Request
          std::vector<std::uint8_t> resp(20, 0);
          WriteBe16(resp, 0, 0x0101);
          std::memcpy(resp.data() + 4, buf + 4, 16);
          AppendXorAddrAttr(resp, 0x0020, from);
          WriteBe16(resp, 2, static_cast<std::uint16_t>(resp.size() - 20));
          sendto(
            mSock,
            reinterpret_cast<const char*>(resp.data()),
            static_cast<int>(resp.size()),
            0,
            reinterpret_cast<const sockaddr*>(&from),
            fromLen
          );
          continue;
        }

        if (msgType == 0x0003) { // TURN Allocate Request
          std::vector<std::uint8_t> resp(20, 0);
          std::memcpy(resp.data() + 4, buf + 4, 16);

          if (!hasMessageIntegrity) {
            WriteBe16(resp, 0, 0x0113); // Allocate Error Response
            const std::uint8_t err401[16] = {
              0, 0, 4, 1, 'U', 'n', 'a', 'u', 't', 'h', 'o', 'r', 'i', 'z', 'e', 'd'
            };
            AppendStunAttr(resp, 0x0009, err401, sizeof(err401));
            AppendStunAttr(
              resp,
              0x0014,
              reinterpret_cast<const std::uint8_t*>(realm.data()),
              static_cast<std::uint16_t>(realm.size())
            );
            AppendStunAttr(
              resp,
              0x0015,
              reinterpret_cast<const std::uint8_t*>(nonce.data()),
              static_cast<std::uint16_t>(nonce.size())
            );
            WriteBe16(resp, 2, static_cast<std::uint16_t>(resp.size() - 20));
          } else {
            WriteBe16(resp, 0, 0x0103); // Allocate Success Response
            sockaddr_in relayed = from;
            relayed.sin_port = htons(50001);
            AppendXorAddrAttr(resp, 0x0016, relayed); // XOR-RELAYED-ADDRESS
            AppendXorAddrAttr(resp, 0x0020, from);    // XOR-MAPPED-ADDRESS
            std::uint8_t lt[4] = {0, 0, 0x02, 0x58}; // 600s
            AppendStunAttr(resp, 0x000D, lt, 4);

            // MESSAGE-INTEGRITY length includes the 24-byte attribute itself.
            WriteBe16(resp, 2, static_cast<std::uint16_t>((resp.size() - 20) + 24));
            const auto hmac = HmacSha1(key.data(), key.size(), resp.data(), resp.size());
            AppendStunAttr(resp, 0x0008, hmac.data(), static_cast<std::uint16_t>(hmac.size()));
            mAllocateSuccessCount.fetch_add(1);
          }

          sendto(
            mSock,
            reinterpret_cast<const char*>(resp.data()),
            static_cast<int>(resp.size()),
            0,
            reinterpret_cast<const sockaddr*>(&from),
            fromLen
          );
          continue;
        }

        if (msgType == 0x0004) { // TURN Refresh Request
          if (hasLifetime && lifetime == 0) {
            mRefreshZeroLifetimeCount.fetch_add(1);
          }
          std::vector<std::uint8_t> resp(20, 0);
          WriteBe16(resp, 0, 0x0104); // Refresh Success Response
          std::memcpy(resp.data() + 4, buf + 4, 16);
          const std::uint32_t respLt = hasLifetime ? lifetime : 600u;
          std::uint8_t lt[4] = {
            static_cast<std::uint8_t>((respLt >> 24) & 0xff),
            static_cast<std::uint8_t>((respLt >> 16) & 0xff),
            static_cast<std::uint8_t>((respLt >> 8) & 0xff),
            static_cast<std::uint8_t>(respLt & 0xff)
          };
          AppendStunAttr(resp, 0x000D, lt, 4);
          WriteBe16(resp, 2, static_cast<std::uint16_t>((resp.size() - 20) + 24));
          const auto hmac = HmacSha1(key.data(), key.size(), resp.data(), resp.size());
          AppendStunAttr(resp, 0x0008, hmac.data(), static_cast<std::uint16_t>(hmac.size()));
          sendto(
            mSock,
            reinterpret_cast<const char*>(resp.data()),
            static_cast<int>(resp.size()),
            0,
            reinterpret_cast<const sockaddr*>(&from),
            fromLen
          );
        }
      }
    }

    std::string mUsername;
    std::string mPassword;
    SocketHandle mSock = kInvalidSocket;
    std::uint16_t mPort = 0;
    std::atomic<bool> mRunning{false};
    std::thread mThread;
    std::atomic<int> mAllocateSuccessCount{0};
    std::atomic<int> mRefreshZeroLifetimeCount{0};
  };

  // ---------------------------------------------------------------------------
  // Local UDP filter proxy between two IceAgents for consent-loss testing
  // ---------------------------------------------------------------------------
  class StunFilterProxy
  {
  public:
    ~StunFilterProxy() { Stop(); }

    bool Start()
    {
      mSockForA = BindUdpLoopback("127.0.0.1", mPortForA);
      mSockForB = BindUdpLoopback("127.0.0.1", mPortForB);
      if (mSockForA == kInvalidSocket || mSockForB == kInvalidSocket) {
        Stop();
        return false;
      }
      mRunning = true;
      mThread = std::thread([this] { Run(); });
      return true;
    }

    void Stop()
    {
      mRunning = false;
      if (mThread.joinable()) {
        mThread.join();
      }
      CloseSocket(mSockForA);
      CloseSocket(mSockForB);
    }

    std::uint16_t PortForA() const { return mPortForA; }
    std::uint16_t PortForB() const { return mPortForB; }

    void SetRealPorts(std::uint16_t realPortA, std::uint16_t realPortB)
    {
      std::lock_guard lock(mMutex);
      mAddrA.sin_family = AF_INET;
      mAddrA.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      mAddrA.sin_port = htons(realPortA);
      mAddrB.sin_family = AF_INET;
      mAddrB.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      mAddrB.sin_port = htons(realPortB);
      mHasRealPorts = true;
    }

    void SetDropBindingResponsesBtoA(bool drop) { mDropResponsesBtoA.store(drop); }
    int DroppedResponsesBtoA() const { return mDroppedResponsesBtoA.load(); }
    int ForwardedRequestsBtoA() const { return mForwardedRequestsBtoA.load(); }

  private:
    static bool IsStunMessage(const std::uint8_t* buf, int len, std::uint16_t& outType)
    {
      if (len < 20) {
        return false;
      }
      if (ReadBe32(buf + 4) != 0x2112A442u) {
        return false;
      }
      outType = ReadBe16(buf);
      return true;
    }

    void Run()
    {
      while (mRunning.load()) {
        bool didWork = false;
        std::uint8_t buf[2048]{};
        sockaddr_in from{};
        socklen_t fromLen = sizeof(from);

        // From A -> forward to B via mSockForB
        const int nA = recvfrom(
          mSockForA,
          reinterpret_cast<char*>(buf),
          static_cast<int>(sizeof(buf)),
          0,
          reinterpret_cast<sockaddr*>(&from),
          &fromLen
        );
        if (nA > 0) {
          didWork = true;
          sockaddr_in dst{};
          bool ready = false;
          {
            std::lock_guard lock(mMutex);
            if (!mHasRealPorts) {
              mAddrA = from;
            }
            dst = mAddrB;
            ready = dst.sin_port != 0;
          }
          if (ready) {
            sendto(
              mSockForB,
              reinterpret_cast<const char*>(buf),
              nA,
              0,
              reinterpret_cast<const sockaddr*>(&dst),
              sizeof(dst)
            );
          }
        }

        // From B -> forward to A via mSockForA (unless dropping STUN Binding Responses)
        fromLen = sizeof(from);
        const int nB = recvfrom(
          mSockForB,
          reinterpret_cast<char*>(buf),
          static_cast<int>(sizeof(buf)),
          0,
          reinterpret_cast<sockaddr*>(&from),
          &fromLen
        );
        if (nB > 0) {
          didWork = true;
          sockaddr_in dst{};
          bool ready = false;
          {
            std::lock_guard lock(mMutex);
            if (!mHasRealPorts) {
              mAddrB = from;
            }
            dst = mAddrA;
            ready = dst.sin_port != 0;
          }
          if (ready) {
            std::uint16_t stunType = 0;
            const bool isStun = IsStunMessage(buf, nB, stunType);
            if (isStun && stunType == 0x0101 && mDropResponsesBtoA.load()) {
              mDroppedResponsesBtoA.fetch_add(1);
            } else {
              if (isStun && stunType == 0x0001 && mDropResponsesBtoA.load()) {
                mForwardedRequestsBtoA.fetch_add(1);
              }
              sendto(
                mSockForA,
                reinterpret_cast<const char*>(buf),
                nB,
                0,
                reinterpret_cast<const sockaddr*>(&dst),
                sizeof(dst)
              );
            }
          }
        }

        if (!didWork) {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      }
    }

    SocketHandle mSockForA = kInvalidSocket;
    SocketHandle mSockForB = kInvalidSocket;
    std::uint16_t mPortForA = 0;
    std::uint16_t mPortForB = 0;

    std::mutex mMutex;
    sockaddr_in mAddrA{};
    sockaddr_in mAddrB{};
    bool mHasRealPorts = false;

    std::atomic<bool> mRunning{false};
    std::thread mThread;
    std::atomic<bool> mDropResponsesBtoA{false};
    std::atomic<int> mDroppedResponsesBtoA{0};
    std::atomic<int> mForwardedRequestsBtoA{0};
  };

  std::uint16_t ExtractFirstHostPort(const std::string& sdp)
  {
    const std::regex re(
      R"(a=candidate:[^\r\n]* 1 udp [0-9]+ 127\.0\.0\.1 ([0-9]+) typ host)",
      std::regex::icase
    );
    std::smatch m;
    if (std::regex_search(sdp, m, re) && m.size() >= 2) {
      return static_cast<std::uint16_t>(std::stoi(m[1].str()));
    }
    return 0;
  }

  std::string RewriteCandidatePort(const std::string& sdp, std::uint16_t fromPort, std::uint16_t toPort)
  {
    const std::string needle = "127.0.0.1 " + std::to_string(fromPort) + " typ host";
    const std::string repl = "127.0.0.1 " + std::to_string(toPort) + " typ host";
    std::string out = sdp;
    std::size_t pos = 0;
    while ((pos = out.find(needle, pos)) != std::string::npos) {
      out.replace(pos, needle.size(), repl);
      pos += repl.size();
    }
    return out;
  }
} // namespace

TEST(LibjuiceBugTests, TurnAllocationIsReleasedOnAgentDestroy)
{
  ASSERT_TRUE(SocketsInit());

  MockTurnServer turn("user", "pass");
  ASSERT_TRUE(turn.Start());

  std::atomic<bool> gatheringDone{false};
  IceAgentCallbacks cb;
  cb.onGatheringDone = [&] { gatheringDone.store(true); };

  auto agent = std::make_unique<IceAgent>("127.0.0.1", cb);
  IceServerConfig server;
  server.turnHost = "127.0.0.1";
  server.turnPort = turn.Port();
  server.turnUsername = "user";
  server.turnPassword = "pass";

  ASSERT_TRUE(agent->Start({server}, true));

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!gatheringDone.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(gatheringDone.load());

  const std::string sdp = agent->LocalDescription();
  ASSERT_NE(sdp.find("typ relay"), std::string::npos) << sdp;
  ASSERT_GE(turn.AllocateSuccessCount(), 1);

  agent->Close();
  agent.reset();

  const auto releaseDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (turn.RefreshZeroLifetimeCount() == 0 && std::chrono::steady_clock::now() < releaseDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_GE(turn.RefreshZeroLifetimeCount(), 1)
    << "libjuice destroyed TURN agent without sending Refresh(lifetime=0)";

  turn.Stop();
}

// Takes ~33 s because libjuice's CONSENT_TIMEOUT is 30 s; run explicitly with:
//   --gtest_also_run_disabled_tests --gtest_filter=*ConsentSurvives*
TEST(LibjuiceBugTests, DISABLED_ConsentSurvivesWhenOwnResponsesAreDroppedButPeerRequestsArrive)
{
  ASSERT_TRUE(SocketsInit());

  StunFilterProxy proxy;
  ASSERT_TRUE(proxy.Start());

  std::atomic<bool> doneA{false}, doneB{false};
  std::atomic<IceState> stateA{IceState::New}, stateB{IceState::New};
  std::atomic<bool> failedA{false};

  IceAgentCallbacks cbA;
  cbA.onGatheringDone = [&] { doneA.store(true); };
  cbA.onStateChanged = [&](IceState s) {
    stateA.store(s);
    if (s == IceState::Failed || s == IceState::Disconnected) {
      failedA.store(true);
    }
  };

  IceAgentCallbacks cbB;
  cbB.onGatheringDone = [&] { doneB.store(true); };
  cbB.onStateChanged = [&](IceState s) { stateB.store(s); };

  IceAgent agentA("127.0.0.1", cbA);
  IceAgent agentB("127.0.0.1", cbB);
  ASSERT_TRUE(agentA.Start({}, false));
  ASSERT_TRUE(agentB.Start({}, false));

  const auto gatherDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while ((!doneA.load() || !doneB.load()) && std::chrono::steady_clock::now() < gatherDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(doneA.load());
  ASSERT_TRUE(doneB.load());

  const std::string sdpA = agentA.LocalDescription();
  const std::string sdpB = agentB.LocalDescription();
  const std::uint16_t portA = ExtractFirstHostPort(sdpA);
  const std::uint16_t portB = ExtractFirstHostPort(sdpB);
  ASSERT_NE(portA, 0);
  ASSERT_NE(portB, 0);

  proxy.SetRealPorts(portA, portB);

  ASSERT_TRUE(agentA.SetRemoteDescription(RewriteCandidatePort(sdpB, portB, proxy.PortForA())));
  ASSERT_TRUE(agentB.SetRemoteDescription(RewriteCandidatePort(sdpA, portA, proxy.PortForB())));
  agentA.SetRemoteGatheringDone();
  agentB.SetRemoteGatheringDone();

  const auto connDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < connDeadline) {
    const auto a = stateA.load();
    const auto b = stateB.load();
    if ((a == IceState::Connected || a == IceState::Completed) &&
        (b == IceState::Connected || b == IceState::Completed)) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(stateA.load() == IceState::Connected || stateA.load() == IceState::Completed);
  ASSERT_TRUE(stateB.load() == IceState::Connected || stateB.load() == IceState::Completed);

  // Drop STUN Binding Responses from B -> A, while letting B's STUN Binding Requests reach A.
  proxy.SetDropBindingResponsesBtoA(true);

  const auto waitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(33);
  while (!failedA.load() && std::chrono::steady_clock::now() < waitUntil) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  EXPECT_GE(proxy.DroppedResponsesBtoA(), 3);
  EXPECT_GE(proxy.ForwardedRequestsBtoA(), 3);
  EXPECT_FALSE(failedA.load())
    << "Agent A dropped link (state=" << IceStateName(stateA.load())
    << ") despite receiving " << proxy.ForwardedRequestsBtoA() << " peer consent requests";

  agentA.Close();
  agentB.Close();
  proxy.Stop();
}

TEST(LibjuiceBugTests, DnsCacheIsNonBlockingAndSurvivesDnsOutage)
{
  ASSERT_TRUE(SocketsInit());

  MockTurnServer turn("user", "pass");
  ASSERT_TRUE(turn.Start());

  struct DnsTestGuard
  {
    ~DnsTestGuard()
    {
      SetDnsResolverForTesting(nullptr);
      ClearDnsCacheForTesting();
    }
  } guard;

  ClearDnsCacheForTesting();
  std::atomic<int> resolveCalls{0};
  std::atomic<bool> resolveFinished{false};
  std::atomic<bool> failDns{false};

  SetDnsResolverForTesting([&](const std::string& host) -> std::string {
    resolveCalls.fetch_add(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (failDns.load() || (host != "localhost" && host != "turn.prefetch.invalid")) {
      resolveFinished.store(true);
      return {};
    }
    resolveFinished.store(true);
    return "127.0.0.1";
  });

  IceServerConfig server;
  server.turnHost = "localhost";
  server.turnPort = turn.Port();
  server.turnUsername = "user";
  server.turnPassword = "pass";

  // First start must not block on the 100 ms DNS lookup; it warms the cache in the background.
  {
    std::atomic<bool> done{false};
    IceAgentCallbacks cb;
    cb.onGatheringDone = [&] { done.store(true); };
    IceAgent agent("127.0.0.1", cb);

    const auto startBegin = std::chrono::steady_clock::now();
    ASSERT_TRUE(agent.Start({server}, true));
    const auto startElapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startBegin).count();
    EXPECT_LT(startElapsedMs, 80);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while ((!done.load() || !resolveFinished.load()) && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(done.load());
    ASSERT_TRUE(resolveFinished.load());
    ASSERT_NE(agent.LocalDescription().find("typ relay"), std::string::npos);
    agent.Close();
  }
  EXPECT_EQ(resolveCalls.load(), 1);

  // Subsequent restarts hit the cache even if DNS now fails.
  failDns.store(true);
  for (int i = 0; i < 5; ++i) {
    std::atomic<bool> done{false};
    IceAgentCallbacks cb;
    cb.onGatheringDone = [&] { done.store(true); };
    IceAgent agent("127.0.0.1", cb);
    ASSERT_TRUE(agent.Start({server}, true));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(done.load());
    ASSERT_NE(agent.LocalDescription().find("typ relay"), std::string::npos);
    agent.Close();
  }
  EXPECT_EQ(resolveCalls.load(), 1);

  // IP literals bypass DNS resolution completely.
  IceServerConfig ipServer = server;
  ipServer.turnHost = "127.0.0.1";
  {
    std::atomic<bool> done{false};
    IceAgentCallbacks cb;
    cb.onGatheringDone = [&] { done.store(true); };
    IceAgent agent("127.0.0.1", cb);
    ASSERT_TRUE(agent.Start({ipServer}, true));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(done.load());
    agent.Close();
  }
  EXPECT_EQ(resolveCalls.load(), 1);

  // PrefetchIceServers warms the cache before the first IceAgent::Start() (e.g. on setIceServers).
  failDns.store(false);
  resolveFinished.store(false);
  IceServerConfig prefetched = server;
  prefetched.turnHost = "turn.prefetch.invalid";
  PrefetchIceServers({prefetched});
  const auto prefetchDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!resolveFinished.load() && std::chrono::steady_clock::now() < prefetchDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(resolveFinished.load());
  EXPECT_EQ(resolveCalls.load(), 2);

  failDns.store(true);
  {
    std::atomic<bool> done{false};
    IceAgentCallbacks cb;
    cb.onGatheringDone = [&] { done.store(true); };
    IceAgent agent("127.0.0.1", cb);
    ASSERT_TRUE(agent.Start({prefetched}, true));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(done.load());
    ASSERT_NE(agent.LocalDescription().find("typ relay"), std::string::npos);
    agent.Close();
  }
  EXPECT_EQ(resolveCalls.load(), 2);

  turn.Stop();
}

TEST(LibjuiceBugTests, UnreachableFirstTurnServerDoesNotBlockPeerSessionConnection)
{
  ASSERT_TRUE(SocketsInit());

  // Silent UDP socket that never answers (simulates a blackholed TURN server without ICMP port unreachable).
  std::uint16_t deadTurnPort = 0;
  SocketHandle blackholeSock = BindUdpLoopback("127.0.0.1", deadTurnPort);
  ASSERT_NE(blackholeSock, kInvalidSocket);

  MockTurnServer liveTurn("user", "pass");
  ASSERT_TRUE(liveTurn.Start());

  std::uint16_t gamePortA = 0;
  std::uint16_t gamePortB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", gamePortA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", gamePortB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  IceServerConfig deadServer;
  deadServer.turnHost = "127.0.0.1";
  deadServer.turnPort = deadTurnPort;
  deadServer.turnUsername = "nobody";
  deadServer.turnPassword = "nothing";

  IceServerConfig liveServer;
  liveServer.turnHost = "127.0.0.1";
  liveServer.turnPort = liveTurn.Port();
  liveServer.turnUsername = "user";
  liveServer.turnPassword = "pass";

  std::optional<CandidatesMessage> offerFromA;
  std::optional<CandidatesMessage> answerFromB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { offerFromA = msg; };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { answerFromB = msg; };

  PeerSession sessionA(1, 2, "Bob", true, false, "127.0.0.1", "127.0.0.1", gamePortA, cbA, 0);
  PeerSession sessionB(2, 1, "Alice", false, false, "127.0.0.1", "127.0.0.1", gamePortB, cbB, -1);

  ASSERT_TRUE(sessionA.Start({deadServer, liveServer}));
  ASSERT_TRUE(sessionB.Start({deadServer, liveServer}));

  bool forwardedOffer = false;
  bool forwardedAnswer = false;
  const auto start = std::chrono::steady_clock::now();
  const auto deadline = start + std::chrono::seconds(12);

  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    sessionA.Tick(now);
    sessionB.Tick(now);

    if (!forwardedOffer && offerFromA.has_value()) {
      forwardedOffer = true;
      sessionB.OnRemoteIceMsg(*offerFromA);
    }
    if (!forwardedAnswer && answerFromB.has_value()) {
      forwardedAnswer = true;
      sessionA.OnRemoteIceMsg(*answerFromB);
    }
    if (sessionA.IsConnected() && sessionB.IsConnected() && sessionA.State() == IceState::Completed) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  ASSERT_TRUE(offerFromA.has_value());
  ASSERT_TRUE(answerFromB.has_value());
  ASSERT_TRUE(sessionA.IsConnected());
  ASSERT_TRUE(sessionB.IsConnected());
  EXPECT_GE(liveTurn.AllocateSuccessCount(), 2);

  // Verify duplicateMs=0 is active on the nominated direct path (not stuck with mUsingRelay=true).
  sockaddr_in toAdapterA{};
  toAdapterA.sin_family = AF_INET;
  toAdapterA.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  toAdapterA.sin_port = htons(sessionA.LocalUdpPort());
  const char payload[] = "ping";
  ASSERT_EQ(
    sendto(gameSockA, payload, 4, 0, reinterpret_cast<const sockaddr*>(&toAdapterA), sizeof(toAdapterA)),
    4
  );

  int receivedAtB = 0;
  const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (receivedAtB < 2 && std::chrono::steady_clock::now() < recvDeadline) {
    sessionA.PollUdpToIce();
    sessionA.Tick(std::chrono::steady_clock::now());
    char buf[64]{};
    sockaddr_in from{};
    socklen_t fromLen = sizeof(from);
    if (recvfrom(gameSockB, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen) == 4) {
      ++receivedAtB;
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  EXPECT_EQ(receivedAtB, 2);

  sessionA.Close();
  sessionB.Close();
  liveTurn.Stop();
  CloseSocket(blackholeSock);
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}

TEST(LibjuiceBugTests, OffererAndAnswererHaveNoIceRoleConflict)
{
  ASSERT_TRUE(SocketsInit());

  std::atomic<int> roleConflicts{0};
  SetIceLogCallback([&](const std::string& msg) {
    if (msg.find("role conflict") != std::string::npos) {
      roleConflicts.fetch_add(1);
    }
  });

  std::uint16_t gamePortA = 0;
  std::uint16_t gamePortB = 0;
  SocketHandle gameSockA = BindUdpLoopback("127.0.0.1", gamePortA);
  SocketHandle gameSockB = BindUdpLoopback("127.0.0.1", gamePortB);
  ASSERT_NE(gameSockA, kInvalidSocket);
  ASSERT_NE(gameSockB, kInvalidSocket);

  std::optional<CandidatesMessage> offerFromA;
  std::optional<CandidatesMessage> answerFromB;

  PeerSessionCallbacks cbA;
  cbA.onLocalCandidates = [&](const CandidatesMessage& msg) { offerFromA = msg; };
  PeerSessionCallbacks cbB;
  cbB.onLocalCandidates = [&](const CandidatesMessage& msg) { answerFromB = msg; };

  PeerSession sessionA(1, 2, "Bob", true, false, "127.0.0.1", "127.0.0.1", gamePortA, cbA, -1);
  PeerSession sessionB(2, 1, "Alice", false, false, "127.0.0.1", "127.0.0.1", gamePortB, cbB, -1);

  ASSERT_TRUE(sessionA.Start({}));
  ASSERT_TRUE(sessionB.Start({}));

  bool forwardedOffer = false;
  bool forwardedAnswer = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);

  while (std::chrono::steady_clock::now() < deadline) {
    const auto now = std::chrono::steady_clock::now();
    sessionA.Tick(now);
    sessionB.Tick(now);

    if (!forwardedOffer && offerFromA.has_value()) {
      forwardedOffer = true;
      sessionB.OnRemoteIceMsg(*offerFromA);
    }
    if (!forwardedAnswer && answerFromB.has_value()) {
      forwardedAnswer = true;
      sessionA.OnRemoteIceMsg(*answerFromB);
    }
    if (sessionA.IsConnected() && sessionB.IsConnected() &&
        sessionA.State() == IceState::Completed && sessionB.State() == IceState::Completed) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_TRUE(sessionA.IsConnected());
  EXPECT_TRUE(sessionB.IsConnected());
  EXPECT_EQ(roleConflicts.load(), 0);

  sessionA.Close();
  sessionB.Close();
  SetIceLogCallback(nullptr);
  CloseSocket(gameSockA);
  CloseSocket(gameSockB);
}
