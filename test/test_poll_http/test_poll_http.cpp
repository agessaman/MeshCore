#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "helpers/poll/PollHttp.h"

TEST(PollHttp, BaseUrl) {
  mesh_poll::HttpBase b;
  ASSERT_TRUE(mesh_poll::parseHttpBase("https://corescope.example.org", b));
  EXPECT_TRUE(b.tls);
  EXPECT_EQ(443, b.port);
  EXPECT_STREQ("corescope.example.org", b.host);
  EXPECT_STREQ("", b.prefix);

  ASSERT_TRUE(mesh_poll::parseHttpBase("HTTP://127.0.0.1:8188/", b));
  EXPECT_FALSE(b.tls);
  EXPECT_EQ(8188, b.port);
  EXPECT_STREQ("127.0.0.1", b.host);
  EXPECT_STREQ("", b.prefix);

  ASSERT_TRUE(mesh_poll::parseHttpBase("http://h/cs/api-root//", b));
  EXPECT_EQ(80, b.port);
  EXPECT_STREQ("/cs/api-root", b.prefix);

  const char* bad[] = {"", "ftp://h", "http://", "http://:80", "http://h:0", "http://h:65536",
                       "http://h:x", "http://u@h", "http://h/a?b", "http://[::1]/", "http://h h",
                       "https://h/p#f", nullptr};
  for (const char** p = bad; *p; p++) EXPECT_FALSE(mesh_poll::parseHttpBase(*p, b)) << *p;
  EXPECT_FALSE(mesh_poll::parseHttpBase(nullptr, b));
}

TEST(PollHttp, StatusLine) {
  bool h10 = true;
  EXPECT_EQ(200, mesh_poll::parseHttpStatusLine("HTTP/1.1 200 OK", &h10));
  EXPECT_FALSE(h10);
  EXPECT_EQ(404, mesh_poll::parseHttpStatusLine("HTTP/1.0 404", &h10));
  EXPECT_TRUE(h10);
  EXPECT_EQ(-1, mesh_poll::parseHttpStatusLine("HTTP/2 200 OK", &h10));
  EXPECT_EQ(-1, mesh_poll::parseHttpStatusLine("HTTP/1.1 20 OK", &h10));
  EXPECT_EQ(-1, mesh_poll::parseHttpStatusLine("HTTP/1.1 2000 OK", &h10));
  EXPECT_EQ(-1, mesh_poll::parseHttpStatusLine("<html>", &h10));
}

TEST(PollHttp, Framing) {
  mesh_poll::HttpFraming f;
  mesh_poll::httpFramingInit(f);
  EXPECT_TRUE(mesh_poll::applyHttpHeader("Content-Length: 512", f));
  EXPECT_EQ(512, f.content_length);
  EXPECT_TRUE(mesh_poll::applyHttpHeader("content-length:512 ", f));
  EXPECT_FALSE(mesh_poll::applyHttpHeader("Content-Length: 513", f));
  EXPECT_FALSE(mesh_poll::applyHttpHeader("Content-Length: -1", f));
  EXPECT_FALSE(mesh_poll::applyHttpHeader("Content-Length: 99999999999", f));
  EXPECT_TRUE(mesh_poll::applyHttpHeader("Transfer-Encoding: gzip, Chunked", f));
  EXPECT_TRUE(f.chunked);
  EXPECT_TRUE(mesh_poll::applyHttpHeader("Connection: Keep-Alive", f));
  EXPECT_TRUE(f.keep_alive);
  EXPECT_FALSE(f.close);
  EXPECT_TRUE(mesh_poll::applyHttpHeader("Connection: close", f));
  EXPECT_TRUE(f.close);
  EXPECT_TRUE(mesh_poll::applyHttpHeader("X-Connection: nothing", f));
  EXPECT_TRUE(mesh_poll::applyHttpHeader("Content-Lengthy: 3", f));
  EXPECT_EQ(512, f.content_length);
}

TEST(PollHttp, ChunkSize) {
  EXPECT_EQ(0x1a, mesh_poll::parseHttpChunkSize("1A"));
  EXPECT_EQ(0, mesh_poll::parseHttpChunkSize("0"));
  EXPECT_EQ(255, mesh_poll::parseHttpChunkSize("ff;name=val"));
  EXPECT_EQ(-1, mesh_poll::parseHttpChunkSize(""));
  EXPECT_EQ(-1, mesh_poll::parseHttpChunkSize("zz"));
  EXPECT_EQ(-1, mesh_poll::parseHttpChunkSize("fffffffff"));
}

TEST(PollHttp, LinesStopBeforeAnUnterminatedLineCanGrow) {
  size_t reads = 0, total = 0;
  char line[8];
  auto endless = [&](uint8_t* b) { ++reads; *b = 'x'; return 1; };
  EXPECT_EQ(-3, mesh_poll::readHttpLine(endless, line, sizeof(line), &total));
  EXPECT_EQ(sizeof(line), reads);
  EXPECT_EQ(reads, total);
}

TEST(PollHttp, TrailersShareTheFramingBudget) {
  size_t reads = 0, total = 0;
  char line[32];
  const std::string trailer = "X: y\r\n";
  auto repeated = [&](uint8_t* b) { *b = trailer[reads++ % trailer.size()]; return 1; };
  int r;
  do { r = mesh_poll::readHttpLine(repeated, line, sizeof(line), &total); } while (r == 1);
  EXPECT_EQ(-3, r);
  EXPECT_EQ(mesh_poll::kHttpFramingMax, reads);
  EXPECT_EQ(reads, total);
  EXPECT_EQ(-3, mesh_poll::readHttpLine(repeated, line, sizeof(line), &total));
  EXPECT_EQ(mesh_poll::kHttpFramingMax, reads);
}

TEST(PollHttp, LineAcceptsFinalBudgetByteAndPropagatesReadFailures) {
  char line[8];
  size_t total = mesh_poll::kHttpFramingMax - 3, reads = 0;
  auto input = [&](uint8_t* b) { *b = "x\r\n"[reads++]; return 1; };
  EXPECT_EQ(1, mesh_poll::readHttpLine(input, line, sizeof(line), &total));
  EXPECT_STREQ("x", line);
  EXPECT_EQ(mesh_poll::kHttpFramingMax, total);
  for (int failure : {0, -1, -2}) {
    total = 0;
    auto stopped = [&](uint8_t*) { return failure; };
    EXPECT_EQ(failure, mesh_poll::readHttpLine(stopped, line, sizeof(line), &total));
    EXPECT_EQ(0u, total);
  }
}

TEST(PollHttp, LateConnectOrCancellationPreventsAnyWrite) {
  const uint8_t data[] = {1, 2, 3};
  size_t writes = 0;
  auto write = [&](const uint8_t*, size_t n) { ++writes; return (int)n; };
  for (int stopped : {0, -2}) {
    EXPECT_EQ(stopped, mesh_poll::writeHttpBytes(data, sizeof(data), [&]() { return stopped; },
                                          write, []() {}));
  }
  EXPECT_EQ(0u, writes);
}

TEST(PollHttp, WritesStopOnBudgetEvenWithPartialProgress) {
  const uint8_t data[] = {1, 2, 3, 4};
  size_t sent = 0;
  auto ready = [&]() { return sent < 2 ? 1 : 0; };
  auto write = [&](const uint8_t* p, size_t) { EXPECT_EQ(data[sent], *p); ++sent; return 1; };
  EXPECT_EQ(0, mesh_poll::writeHttpBytes(data, sizeof(data), ready, write, []() {}));
  EXPECT_EQ(2u, sent);
}

TEST(PollHttp, BlockedWriteYieldsAndRegistrationBodyChecksCancellation) {
  const uint8_t data[] = {1, 2, 3};
  int state = 1;
  size_t writes = 0;
  auto ready = [&]() { return state; };
  auto blocked = [&](const uint8_t*, size_t) { ++writes; return 0; };
  EXPECT_EQ(0, mesh_poll::writeHttpBytes(data, sizeof(data), ready, blocked, [&]() { state = 0; }));
  EXPECT_EQ(1u, writes);

  state = 1;
  auto header = [&](const uint8_t*, size_t n) { state = -2; ++writes; return (int)n; };
  EXPECT_EQ(-2, mesh_poll::writeHttpBytes(data, sizeof(data), ready, header, []() {}));
  EXPECT_EQ(-2, mesh_poll::writeHttpBytes(data, sizeof(data), ready, blocked, []() {}));
  EXPECT_EQ(2u, writes);
}

TEST(PollHttp, CompleteWriteAndTransportFailure) {
  const uint8_t data[] = {1, 2};
  EXPECT_EQ(1, mesh_poll::writeHttpBytes(data, sizeof(data), []() { return 1; },
                                   [](const uint8_t*, size_t n) { return (int)n; }, []() {}));
  EXPECT_EQ(-1, mesh_poll::writeHttpBytes(data, sizeof(data), []() { return 1; },
                                    [](const uint8_t*, size_t) { return -1; }, []() {}));
}

TEST(PollHttp, ControlPathsAppendTheClientIdentity) {
  char path[256];
  mesh_poll::buildOwnersPath("abc123", "0.11.1", "", path, sizeof(path));
  EXPECT_STREQ("/api/guest-polling/owners?observer=abc123&plugin_version=0.11.1"
               "&client=meshcore.observer_fw", path);

  mesh_poll::buildPolicyPath("abc123", "0.11.1", "", path, sizeof(path));
  EXPECT_STREQ("/api/guest-polling/policy?plugin_version=0.11.1&observer=abc123"
               "&client=meshcore.observer_fw", path);

  mesh_poll::buildOwnersPath("abc123", "0.11.1", "1.2.3", path, sizeof(path));
  EXPECT_STREQ("/api/guest-polling/owners?observer=abc123&plugin_version=0.11.1"
               "&client=meshcore.observer_fw&client_version=1.2.3", path);

  mesh_poll::buildPolicyPath("abc123", "0.11.1", "1.2.3", path, sizeof(path));
  EXPECT_STREQ("/api/guest-polling/policy?plugin_version=0.11.1&observer=abc123"
               "&client=meshcore.observer_fw&client_version=1.2.3", path);
}

TEST(PollHttp, ClientVersionKeepsOnlyUrlSafeBytes) {
  char version[24];
  mesh_poll::sanitizeClientVersion("v1.2.3 beta+x/y", version, sizeof(version));
  EXPECT_STREQ("v1.2.3_beta_x_y", version);
  mesh_poll::sanitizeClientVersion("firmware_A-1.0", version, sizeof(version));
  EXPECT_STREQ("firmware_A-1.0", version);
  mesh_poll::sanitizeClientVersion(nullptr, version, sizeof(version));
  EXPECT_STREQ("", version);
  mesh_poll::sanitizeClientVersion("abcdefghijklmnopqrstuvwxyz", version, sizeof(version));
  EXPECT_EQ(mesh_poll::kClientVersionMax - 1, strlen(version));

  char path[256];
  mesh_poll::buildPolicyPath("abc", "0.11.1", "1.2 (rc 1)+x", path, sizeof(path));
  EXPECT_STREQ("/api/guest-polling/policy?plugin_version=0.11.1&observer=abc"
               "&client=meshcore.observer_fw&client_version=1.2__rc_1__x", path);
}

TEST(PollHttp, LongPrefixReleaseLabelFitsInTheRequestHeader) {
  mesh_poll::HttpBase b;
  ASSERT_TRUE(mesh_poll::parseHttpBase(
      "https://beacon.example.org/services/meshcore/guest-polling/observer-control-plane", b));
  EXPECT_TRUE(b.tls);
  EXPECT_EQ(443, b.port);
  const char* key = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  const char* release = "v1.18.0-rc.123456789012";
  ASSERT_EQ(64u, strlen(key));
  ASSERT_EQ(23u, strlen(release));

  char path[mesh_poll::kHttpPathCap];
  char head[mesh_poll::kHttpRequestHeaderMax + 1];
  for (auto build : {mesh_poll::buildOwnersPath, mesh_poll::buildPolicyPath}) {
    ASSERT_NE(0u, build(key, mesh_poll::kPluginVersion, release, path, sizeof(path)));
    const size_t n = mesh_poll::formatHttpRequestHeader(head, sizeof(head), "GET", b.prefix, path, b.host,
                                                   b.port, true, mesh_poll::kPluginVersion, nullptr, 0);
    EXPECT_GT(n, 352u);
    EXPECT_LT(n, sizeof(head));
    EXPECT_NE('\0', head[0]);
  }
}

TEST(PollHttp, MaximumBaseUrlAndPathFitInTheRequestHeader) {
  const std::string host(mesh_poll::kHttpHostTextMax, 'a');
  const std::string prefix_body(mesh_poll::kHttpPrefixTextMax - 1, 'b');
  const std::string url = "https://" + host + ":65535/" + prefix_body;
  mesh_poll::HttpBase b;
  ASSERT_TRUE(mesh_poll::parseHttpBase(url.c_str(), b));
  EXPECT_EQ(mesh_poll::kHttpHostTextMax, strlen(b.host));
  EXPECT_EQ(mesh_poll::kHttpPrefixTextMax, strlen(b.prefix));
  EXPECT_EQ(65535, b.port);
  EXPECT_FALSE((b.tls && b.port == 443) || (!b.tls && b.port == 80));

  const std::string path(mesh_poll::kHttpPathTextMax, 'c');
  ASSERT_EQ(mesh_poll::kHttpPathCap - 1, path.size());
  char head[mesh_poll::kHttpRequestHeaderMax + 1];
  const char* body = "{}";
  const size_t n = mesh_poll::formatHttpRequestHeader(head, sizeof(head), "POST", b.prefix, path.c_str(),
                                                 b.host, b.port, false, mesh_poll::kPluginVersion, body,
                                                 4294967295u);
  EXPECT_EQ(mesh_poll::kHttpRequestHeaderMax, n);
  EXPECT_EQ(n, strlen(head));
}

TEST(PollHttp, RequestHeaderRefusesAShortBuffer) {
  char tiny[8];
  memset(tiny, 'x', sizeof(tiny));
  EXPECT_EQ(0u, mesh_poll::formatHttpRequestHeader(tiny, sizeof(tiny), "GET", "/cs", "/api/guest-keys",
                                             "host.example", 443, true, mesh_poll::kPluginVersion, nullptr,
                                             0));
  EXPECT_STREQ("", tiny);
  EXPECT_EQ(0u, mesh_poll::formatHttpRequestHeader(nullptr, 0, "GET", "", "/", "h", 80, true, "0.11.1",
                                             nullptr, 0));

  char path[mesh_poll::kHttpPathCap];
  ASSERT_NE(0u, mesh_poll::buildOwnersPath("abc", mesh_poll::kPluginVersion, "1.2.3", path, sizeof(path)));
  char full[mesh_poll::kHttpRequestHeaderMax + 1];
  const size_t n = mesh_poll::formatHttpRequestHeader(full, sizeof(full), "GET", "", path, "h", 80, true,
                                                 mesh_poll::kPluginVersion, nullptr, 0);
  ASSERT_GT(n, 0u);
  std::vector<char> short_buf(n, 'x');
  EXPECT_EQ(0u, mesh_poll::formatHttpRequestHeader(short_buf.data(), short_buf.size(), "GET", "", path, "h",
                                             80, true, mesh_poll::kPluginVersion, nullptr, 0));
  EXPECT_EQ('\0', short_buf[0]);
}

TEST(PollHttp, ControlPathRefusesAShortBuffer) {
  char tiny[8];
  EXPECT_EQ(0u, mesh_poll::buildOwnersPath("abc", "0.11.1", "", tiny, sizeof(tiny)));
  EXPECT_STREQ("", tiny);
  EXPECT_EQ(0u, mesh_poll::buildPolicyPath("abc", "0.11.1", "1.2", tiny, sizeof(tiny)));
  EXPECT_STREQ("", tiny);
  EXPECT_EQ(0u, mesh_poll::buildOwnersPath("abc", "0.11.1", "", nullptr, 0));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
