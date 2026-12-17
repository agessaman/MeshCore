#include <gtest/gtest.h>

#include <string.h>

#include "MeshCore.h"
#include "Packet.h"
#include "helpers/TxtDataHelpers.h"
#include "helpers/poll/PollPacketCodec.h"

static_assert(mesh_poll::kPayloadTypeResponse == PAYLOAD_TYPE_RESPONSE, "PAYLOAD_TYPE_RESPONSE");
static_assert(mesh_poll::kPayloadTypePath == PAYLOAD_TYPE_PATH, "PAYLOAD_TYPE_PATH");
static_assert(mesh_poll::kCipherMacSize == CIPHER_MAC_SIZE, "CIPHER_MAC_SIZE");
static_assert(mesh_poll::kCipherBlockSize == CIPHER_BLOCK_SIZE, "CIPHER_BLOCK_SIZE");
static_assert(mesh_poll::kMinCandidatePayload == 2u + CIPHER_MAC_SIZE + CIPHER_BLOCK_SIZE,
              "candidate minimum");
static_assert(mesh_poll::kMaxPathBytes == MAX_PATH_SIZE, "MAX_PATH_SIZE");
static_assert(mesh_poll::kSetPermFlags == (uint8_t)((0 & 3) | (TXT_TYPE_CLI_DATA << 2)),
              "CLI command flags");

namespace {

void ExpectBytes(const uint8_t* got, size_t n, const uint8_t* exp, size_t m) {
  ASSERT_EQ(m, n);
  for (size_t i = 0; i < n; i++) {
    EXPECT_EQ(exp[i], got[i]) << "byte " << i;
  }
}

mesh_poll::TargetState BlankTarget() {
  mesh_poll::TargetState t;
  memset(&t, 0, sizeof(t));
  return t;
}

}  // namespace

TEST(PollPacketCodec, LoginPlainIsTimestampThenPasswordBytes) {
  uint8_t buf[16];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(4u, mesh_poll::buildLoginPlain(buf, sizeof(buf), 0x11223344, mesh_poll::PW_BLANK));
  const uint8_t blank[] = {0x44, 0x33, 0x22, 0x11};
  ExpectBytes(buf, 4, blank, sizeof(blank));

  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(9u, mesh_poll::buildLoginPlain(buf, sizeof(buf), 0x11223344, mesh_poll::PW_HELLO));
  const uint8_t hello[] = {0x44, 0x33, 0x22, 0x11, 'h', 'e', 'l', 'l', 'o'};
  ExpectBytes(buf, 9, hello, sizeof(hello));
  EXPECT_EQ(0xEE, buf[9]);  // no trailing NUL in the plaintext length
}

TEST(PollPacketCodec, LoginPlainCustomCarriesTheOperatorPassword) {
  uint8_t buf[24];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(10u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 0x11223344, "s3cret"));
  const uint8_t want[] = {0x44, 0x33, 0x22, 0x11, 's', '3', 'c', 'r', 'e', 't'};
  ExpectBytes(buf, 10, want, sizeof(want));
  EXPECT_EQ(0xEE, buf[10]);
  EXPECT_EQ(19u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 1, "abcdefghijklmno"));   // 15 bytes
  EXPECT_EQ(0u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 1, "abcdefghijklmnop"));  // 16 bytes
  EXPECT_EQ(0u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 1, ""));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 1, "has space"));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlainCustom(buf, sizeof(buf), 1, nullptr));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlainCustom(buf, 9, 1, "s3cret"));
}

TEST(PollPacketCodec, LoginRefusesAnyOtherPassword) {
  uint8_t buf[16];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(buf, sizeof(buf), 1, 2));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(buf, sizeof(buf), 1, 255));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(buf, sizeof(buf), 1, (uint8_t)(mesh_poll::PW_HELLO + 1)));
  EXPECT_EQ(0xEE, buf[0]);
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(nullptr, 16, 1, mesh_poll::PW_BLANK));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(buf, 3, 1, mesh_poll::PW_BLANK));
  EXPECT_EQ(0u, mesh_poll::buildLoginPlain(buf, 8, 1, mesh_poll::PW_HELLO));
  EXPECT_EQ(0xEE, buf[0]);
}

TEST(PollPacketCodec, RequestPlainMatchesSendRequest) {
  const uint8_t rnd[] = {0xDE, 0xAD, 0xBE, 0xEF};
  uint8_t buf[16];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(mesh_poll::kRequestPlainLen,
            mesh_poll::buildRequestPlain(buf, sizeof(buf), 0xA1B2C3D4, mesh_poll::kReqStatus, rnd));
  const uint8_t status[] = {0xD4, 0xC3, 0xB2, 0xA1, mesh_poll::kReqStatus, 0, 0, 0, 0,
                            0xDE, 0xAD, 0xBE, 0xEF};
  ExpectBytes(buf, 13, status, sizeof(status));

  EXPECT_EQ(mesh_poll::kRequestPlainLen,
            mesh_poll::buildRequestPlain(buf, sizeof(buf), 0xA1B2C3D4, mesh_poll::kReqTelemetry, rnd));
  const uint8_t telem[] = {0xD4, 0xC3, 0xB2, 0xA1, mesh_poll::kReqTelemetry, 0, 0, 0, 0,
                           0xDE, 0xAD, 0xBE, 0xEF};
  ExpectBytes(buf, 13, telem, sizeof(telem));
}

TEST(PollPacketCodec, RequestRefusesTheReqKindEnumAndAShortBuffer) {
  const uint8_t rnd[] = {1, 2, 3, 4};
  uint8_t buf[16];
  memset(buf, 0xEE, sizeof(buf));
  // ReqKind::REQ_TELEMETRY is 0, which is not the wire type 0x03. REQ_STATUS
  // happens to equal kReqStatus (both 1), so only the telemetry enum is refused.
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, sizeof(buf), 1, mesh_poll::REQ_TELEMETRY, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, sizeof(buf), 1, 2, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, sizeof(buf), 1, 0x00, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, sizeof(buf), 1, 0x02, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, 12, 1, mesh_poll::kReqStatus, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(nullptr, 13, 1, mesh_poll::kReqStatus, rnd));
  EXPECT_EQ(0u, mesh_poll::buildRequestPlain(buf, sizeof(buf), 1, mesh_poll::kReqStatus, nullptr));
  EXPECT_EQ(0xEE, buf[0]);
}

TEST(PollPacketCodec, TeachPlainMatchesCreatePathReturnWithNoExtra) {
  const uint8_t rnd[] = {0x11, 0x22, 0x33, 0x44};
  uint8_t buf[16];

  EXPECT_EQ(6u, mesh_poll::buildTeachPlain(buf, sizeof(buf), nullptr, 0, rnd));
  const uint8_t direct[] = {0x00, 0xFF, 0x11, 0x22, 0x33, 0x44};
  ExpectBytes(buf, 6, direct, sizeof(direct));

  const uint8_t one[] = {0x41};
  EXPECT_EQ(7u, mesh_poll::buildTeachPlain(buf, sizeof(buf), one, 0x01, rnd));
  const uint8_t one_hop[] = {0x01, 0x41, 0xFF, 0x11, 0x22, 0x33, 0x44};
  ExpectBytes(buf, 7, one_hop, sizeof(one_hop));

  const uint8_t relay[] = {0x41, 0x28, 0xA6};
  EXPECT_EQ(9u, mesh_poll::buildTeachPlain(buf, sizeof(buf), relay, 0x81, rnd));
  const uint8_t three[] = {0x81, 0x41, 0x28, 0xA6, 0xFF, 0x11, 0x22, 0x33, 0x44};
  ExpectBytes(buf, 9, three, sizeof(three));
}

TEST(PollPacketCodec, TeachRefusesABadPathLen) {
  const uint8_t rnd[] = {1, 2, 3, 4};
  const uint8_t path[8] = {0};
  uint8_t buf[80];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, sizeof(buf), path, 0xC0, rnd));  // hash size 4
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, sizeof(buf), path, 0xC1, rnd));
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, sizeof(buf), path, 0x61, rnd));  // 33 * 2 > 64
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, sizeof(buf), nullptr, 0x01, rnd));
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, 5, nullptr, 0, rnd));
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(nullptr, 16, nullptr, 0, rnd));
  EXPECT_EQ(0u, mesh_poll::buildTeachPlain(buf, sizeof(buf), nullptr, 0, nullptr));
  EXPECT_EQ(0xEE, buf[0]);
  EXPECT_TRUE(mesh_poll::pathBodyLen(0, nullptr));
  uint8_t n = 99;
  EXPECT_TRUE(mesh_poll::pathBodyLen(0x81, &n));
  EXPECT_EQ(3, n);
}

TEST(PollPacketCodec, SetPermPlainIsLowercaseCliCommand) {
  uint8_t pub[32];
  for (int i = 0; i < 32; i++) pub[i] = (uint8_t)i;
  pub[0] = 0xAB;
  pub[1] = 0x0C;
  uint8_t buf[96];
  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(79u, mesh_poll::buildSetPermPlain(buf, sizeof(buf), 0x01020304, pub));
  EXPECT_EQ(0x04, buf[0]);
  EXPECT_EQ(0x03, buf[1]);
  EXPECT_EQ(0x02, buf[2]);
  EXPECT_EQ(0x01, buf[3]);
  EXPECT_EQ(mesh_poll::kSetPermFlags, buf[4]);
  EXPECT_EQ(0, memcmp(buf + 5, "setperm ab0c", 12));
  // 64 hex chars, all lowercase, then " 0", and the length does not include a NUL.
  EXPECT_EQ(' ', buf[77]);
  EXPECT_EQ('0', buf[78]);
  EXPECT_EQ(0xEE, buf[79]);
  for (int i = 0; i < 64; i++) {
    char c = (char)buf[13 + i];
    EXPECT_TRUE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) << c;
  }

  char expect[80];
  memcpy(expect, "setperm ", 8);
  static const char* kHex = "0123456789abcdef";
  for (int i = 0; i < 32; i++) {
    expect[8 + i * 2] = kHex[pub[i] >> 4];
    expect[9 + i * 2] = kHex[pub[i] & 0x0F];
  }
  expect[72] = ' ';
  expect[73] = '0';
  EXPECT_EQ(0, memcmp(buf + 5, expect, 74));

  memset(buf, 0xEE, sizeof(buf));
  EXPECT_EQ(0u, mesh_poll::buildSetPermPlain(buf, 78, 1, pub));
  EXPECT_EQ(0u, mesh_poll::buildSetPermPlain(nullptr, 79, 1, pub));
  EXPECT_EQ(0u, mesh_poll::buildSetPermPlain(buf, 79, 1, nullptr));
  EXPECT_EQ(0xEE, buf[0]);
  EXPECT_EQ(79u, mesh_poll::buildSetPermPlain(buf, 79, 1, pub));
}

TEST(PollPacketCodec, CandidateFilterIsTypeHashesAndMinimumLength) {
  uint8_t payload[20];
  memset(payload, 0, sizeof(payload));
  payload[0] = 0x11;
  payload[1] = 0x22;
  EXPECT_TRUE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, payload, 20, 0x11, 0x22));
  EXPECT_TRUE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypePath, payload, 20, 0x11, 0x22));
  EXPECT_TRUE(mesh_poll::isCandidateReply(PAYLOAD_TYPE_RESPONSE, payload, 64, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(PAYLOAD_TYPE_REQ, payload, 20, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(PAYLOAD_TYPE_TXT_MSG, payload, 20, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(PAYLOAD_TYPE_ANON_REQ, payload, 20, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, payload, 19, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, payload, 20, 0x12, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, payload, 20, 0x11, 0x23));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, payload, 20, 0x22, 0x11));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypeResponse, nullptr, 20, 0x11, 0x22));
  EXPECT_FALSE(mesh_poll::isCandidateReply(mesh_poll::kPayloadTypePath, payload, 0, 0x11, 0x22));
}

TEST(PollPacketCodec, UnwrapPathResponseFindsTheInnerReply) {
  const uint8_t direct[] = {0x00, mesh_poll::kPayloadTypeResponse, 0x78, 0x56, 0x34, 0x12, 0xAA};
  const uint8_t* inner = nullptr;
  size_t inner_len = 0;
  ASSERT_TRUE(mesh_poll::unwrapPathResponse(direct, sizeof(direct), &inner, &inner_len));
  EXPECT_EQ(5u, inner_len);
  EXPECT_EQ(0x78, inner[0]);
  EXPECT_EQ(0xAA, inner[4]);

  const uint8_t hop[] = {0x01, 0x41, 0x01, 0x10, 0x20};
  ASSERT_TRUE(mesh_poll::unwrapPathResponse(hop, sizeof(hop), &inner, &inner_len));
  EXPECT_EQ(2u, inner_len);
  EXPECT_EQ(0x10, inner[0]);

  const uint8_t relay[] = {0x81, 0x41, 0x28, 0xA6, 0x21, 0x99};
  ASSERT_TRUE(mesh_poll::unwrapPathResponse(relay, sizeof(relay), &inner, &inner_len));
  EXPECT_EQ(1u, inner_len);
  EXPECT_EQ(0x99, inner[0]);
}

TEST(PollPacketCodec, UnwrapRejectsATeachABadPathAndAMissingInner) {
  const uint8_t rnd[] = {1, 2, 3, 4};
  uint8_t teach[8];
  ASSERT_EQ(6u, mesh_poll::buildTeachPlain(teach, sizeof(teach), nullptr, 0, rnd));
  const uint8_t* inner = reinterpret_cast<const uint8_t*>(1);
  size_t inner_len = 7;
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(teach, 6, &inner, &inner_len));
  EXPECT_EQ(7u, inner_len);

  const uint8_t bad[] = {0xC1, 0x01, 0x02};
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(bad, sizeof(bad), &inner, &inner_len));
  const uint8_t only_type[] = {0x00, 0x01};
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(only_type, sizeof(only_type), &inner, &inner_len));
  const uint8_t ack[] = {0x00, PAYLOAD_TYPE_ACK, 0x01};
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(ack, sizeof(ack), &inner, &inner_len));
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(nullptr, 3, &inner, &inner_len));
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(only_type, 2, nullptr, &inner_len));
  EXPECT_FALSE(mesh_poll::unwrapPathResponse(only_type, 2, &inner, nullptr));
}

TEST(PollPacketCodec, SplitReplyIsLittleEndianTagThenData) {
  const uint8_t plain[] = {0x78, 0x56, 0x34, 0x12, 0xAA, 0xBB};
  mesh_poll::Reply r;
  ASSERT_TRUE(mesh_poll::splitReply(plain, sizeof(plain), &r));
  EXPECT_EQ(0x12345678u, r.tag);
  EXPECT_EQ(2u, r.len);
  EXPECT_EQ(0xAA, r.data[0]);
  EXPECT_EQ(0xBB, r.data[1]);

  const uint8_t tag_only[] = {1, 0, 0, 0};
  ASSERT_TRUE(mesh_poll::splitReply(tag_only, 4, &r));
  EXPECT_EQ(1u, r.tag);
  EXPECT_EQ(0u, r.len);

  EXPECT_FALSE(mesh_poll::splitReply(tag_only, 3, &r));
  EXPECT_FALSE(mesh_poll::splitReply(nullptr, 4, &r));
  EXPECT_FALSE(mesh_poll::splitReply(tag_only, 4, nullptr));
}

TEST(PollPacketCodec, TelemetryThatLooksLikeAdminIsNotALogin) {
  // Channel 1, voltage, high byte 1 (2.56-5.11 V). data[2] == 1 is the admin
  // flag, but data[0] is the channel, so the shape check must reject it.
  const uint8_t lpp[] = {1, 0x74, 0x01, 0x9A, 1, 103, 0, 50};
  mesh_poll::Reply r;
  r.tag = 1;
  r.data = lpp;
  r.len = sizeof(lpp);
  mesh_poll::TargetState t = BlankTarget();
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  uint8_t padded[12];
  memset(padded, 0, sizeof(padded));
  memcpy(padded, lpp, 4);
  r.data = padded;
  r.len = sizeof(padded);
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, true));

  uint32_t tags[] = {1};
  EXPECT_EQ(mesh_poll::REPLY_DATA, mesh_poll::classifyReply(r, t, tags, 1, true, true));
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, tags, 1, true, false));
}

TEST(PollPacketCodec, RecentTagIsNeverALoginAnswer) {
  mesh_poll::TargetState t = BlankTarget();
  mesh_poll::rememberTag(t, 0x11111111u);
  const uint8_t admin[] = {0x00, 0x00, 0x01, 0x03, 0, 0, 0, 0};
  mesh_poll::Reply r;
  r.tag = 0x11111111u;
  r.data = admin;
  r.len = sizeof(admin);
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));
  EXPECT_TRUE(mesh_poll::isRecentTag(t, r.tag));

  // Same shape, tag we did not send: admin.
  r.tag = 0x22222222u;
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_ADMIN, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  // A poll tag wins as data even when the body is an admin login.
  uint32_t tags[] = {0x22222222u};
  EXPECT_EQ(mesh_poll::REPLY_DATA, mesh_poll::classifyReply(r, t, tags, 1, true, true));
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, tags, 1, true, false));
}

TEST(PollPacketCodec, OnlyRequestTagsAreRemembered) {
  EXPECT_TRUE(mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_REQUEST));
  EXPECT_FALSE(mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_LOGIN));
  EXPECT_FALSE(mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_SETPERM));
  EXPECT_FALSE(mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_TEACH));
}

TEST(PollPacketCodec, LoginAnswerStampedLikeOurLoginIsStillALogin) {
  // Both clocks NTP-synced: the target's answer carries the same second as our login.
  const uint32_t login_ts = 1794510941u;
  const uint32_t req_tag = 1794510950u;
  mesh_poll::TargetState t = BlankTarget();
  if (mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_LOGIN)) mesh_poll::rememberTag(t, login_ts);
  if (mesh_poll::tagIsEchoed(mesh_poll::ACT_SEND_REQUEST)) mesh_poll::rememberTag(t, req_tag);

  const uint8_t guest[] = {0x00, 60, 0x00, 0x00};
  const uint8_t admin[] = {0x00, 0x00, 0x01, 0x03};
  mesh_poll::Reply r;
  r.tag = login_ts;
  r.data = guest;
  r.len = sizeof(guest);
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_GUEST, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));
  r.data = admin;
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_ADMIN, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  // A late telemetry reply to an earlier poll's request still never reads as a login.
  const uint8_t lpp[] = {0x00, 0x74, 0x01, 0x9A};
  r.tag = req_tag;
  r.data = lpp;
  r.len = sizeof(lpp);
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));
}

TEST(PollPacketCodec, LoginAnswerRepeatingTheLastIsAReplay) {
  EXPECT_FALSE(mesh_poll::loginAnswerRepeats(1000, 0, 0));
  EXPECT_TRUE(mesh_poll::loginAnswerRepeats(1000, 1000, 0));
  EXPECT_TRUE(mesh_poll::loginAnswerRepeats(1000, 0, 1000));
  EXPECT_FALSE(mesh_poll::loginAnswerRepeats(999, 1000, 2000));
  EXPECT_FALSE(mesh_poll::loginAnswerRepeats(0, 0, 0));
}

TEST(PollPacketCodec, LoginAnswerPrintTellsARebootFromACopy) {
  // As the stock repeater answers: code, legacy, admin, perms, random blob, firmware level, padding.
  const uint8_t first[] = {0x00, 0x00, 0x01, 0x03, 0x11, 0x22, 0x33, 0x44, 0x02, 0, 0, 0};
  const uint8_t copy_path[] = {0x00, 0x00, 0x01, 0x03, 0x11, 0x22, 0x33, 0x44, 0x02, 0, 0, 0, 0, 0, 0, 0};
  const uint8_t rebooted[] = {0x00, 0x00, 0x01, 0x03, 0x55, 0x22, 0x33, 0x44, 0x02, 0, 0, 0};
  mesh_poll::Reply a = {1000u, first, sizeof(first)};
  mesh_poll::Reply b = {1000u, copy_path, sizeof(copy_path)};
  mesh_poll::Reply c = {1000u, rebooted, sizeof(rebooted)};   // same first unique stamp after a reboot
  mesh_poll::Reply d = {1001u, first, sizeof(first)};
  const uint32_t pa = mesh_poll::loginAnswerPrint(a);
  EXPECT_EQ(pa, mesh_poll::loginAnswerPrint(b));
  EXPECT_NE(pa, mesh_poll::loginAnswerPrint(c));
  EXPECT_NE(pa, mesh_poll::loginAnswerPrint(d));
  EXPECT_TRUE(mesh_poll::loginAnswerRepeats(mesh_poll::loginAnswerPrint(b), 0, pa));
  EXPECT_FALSE(mesh_poll::loginAnswerRepeats(mesh_poll::loginAnswerPrint(c), 0, pa));

  mesh_poll::Reply none = {0u, nullptr, 0};
  EXPECT_NE(0u, mesh_poll::loginAnswerPrint(none));
}

TEST(PollPacketCodec, LoginShapeAdminGuestAndNeither) {
  mesh_poll::TargetState t = BlankTarget();
  mesh_poll::Reply r;
  r.tag = 50;
  const uint8_t guest[] = {0x00, 60, 0x00, 0x00};
  r.data = guest;
  r.len = sizeof(guest);
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_GUEST, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  const uint8_t room[] = {0x00, 0x00, 0x02, 0x02};  // room server guest code
  r.data = room;
  r.len = 4;
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_GUEST, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  const uint8_t code3[] = {0x00, 0x00, 0x03, 0x03};
  r.data = code3;
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_GUEST, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  const uint8_t too_big[] = {0x00, 0x00, 0x04, 0x00};
  r.data = too_big;
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  const uint8_t not_ok[] = {0x01, 0x00, 0x01, 0x00};
  r.data = not_ok;
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));

  const uint8_t admin[] = {0x00, 0x00, 0x01, 0x03};
  r.data = admin;
  r.len = 4;
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, false, false));
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_ADMIN, mesh_poll::classifyReply(r, t, nullptr, 0, true, true));

  // Truncated, and zero-filled out to a cipher block (plaintext 16, data 12).
  r.len = 3;
  EXPECT_EQ(mesh_poll::REPLY_IGNORE, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));
  uint8_t padded[12];
  memset(padded, 0, sizeof(padded));
  memcpy(padded, admin, 4);
  r.data = padded;
  r.len = sizeof(padded);
  EXPECT_EQ(mesh_poll::REPLY_LOGIN_ADMIN, mesh_poll::classifyReply(r, t, nullptr, 0, true, false));
}

TEST(PollPacketCodec, WrappedResponseSplitsToTheEchoedTag) {
  const uint8_t plain[] = {
      0x00, mesh_poll::kPayloadTypeResponse, 0x78, 0x56, 0x34, 0x12, 0x01, 0x74, 0x01, 0x9A};
  const uint8_t* inner = nullptr;
  size_t inner_len = 0;
  ASSERT_TRUE(mesh_poll::unwrapPathResponse(plain, sizeof(plain), &inner, &inner_len));
  mesh_poll::Reply r;
  ASSERT_TRUE(mesh_poll::splitReply(inner, inner_len, &r));
  EXPECT_EQ(0x12345678u, r.tag);
  EXPECT_EQ(4u, r.len);
  EXPECT_EQ(0x01, r.data[0]);
  EXPECT_EQ(0x74, r.data[1]);
  uint32_t tags[] = {0x12345678u};
  mesh_poll::TargetState t = BlankTarget();
  EXPECT_EQ(mesh_poll::REPLY_DATA, mesh_poll::classifyReply(r, t, tags, 1, true, true));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
