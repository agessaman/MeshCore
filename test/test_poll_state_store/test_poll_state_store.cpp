#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include "helpers/poll/PollStateStore.h"

namespace {

mesh_poll::StateRecord sample() {
  mesh_poll::StateRecord r;
  mesh_poll::stateClear(r);
  r.seq = 7;
  r.has_key = true;
  for (uint8_t i = 0; i < mesh_poll::kPubKeySize; i++) r.pub[i] = (uint8_t)(0x40 + i);
  for (uint8_t i = 0; i < mesh_poll::kPrvKeySize; i++) r.prv[i] = (uint8_t)(0x90 + i);
  r.key_created_at = 1762900000UL;
  r.tag_high_water = 1762986400UL;
  r.gate.blocked = false;
  r.gate.version_disabled = true;
  r.gate.paused = true;
  r.gate.paused_until = 1763000000UL;
  for (uint8_t i = 0; i < 3; i++) {
    memset(r.targets[i].pub, 0xA0 + i, mesh_poll::kPubKeySize);
  }
  r.targets[0].admin_seen = true;
  r.targets[0].admin_removed = true;
  r.targets[1].learned_pw = mesh_poll::LEARNED_HELLO;
  r.targets[2].learned_pw = mesh_poll::LEARNED_BLANK;
  return r;
}

size_t encode(const mesh_poll::StateRecord& r, uint8_t* buf) {
  return mesh_poll::encodeState(r, buf, mesh_poll::kStateRecordSize);
}

// Re-seal a hand-edited image so only the edited field is wrong.
void reseal(uint8_t* buf, size_t len) {
  mesh_poll::statePut32(buf + len - 4, mesh_poll::stateCrc32(buf, len - 4));
}

}  // namespace

TEST(PollStateStore, Crc32MatchesZlib) {
  const uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  EXPECT_EQ(0xCBF43926UL, mesh_poll::stateCrc32(text, sizeof(text)));
  EXPECT_EQ(0UL, mesh_poll::stateCrc32(text, 0));
}

TEST(PollStateStore, RoundTripKeepsEveryField) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  const mesh_poll::StateRecord in = sample();
  ASSERT_EQ(mesh_poll::kStateRecordSize, encode(in, buf));

  mesh_poll::StateRecord out;
  ASSERT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeState(buf, sizeof(buf), &out));
  EXPECT_EQ(in.seq, out.seq);
  EXPECT_TRUE(out.has_key);
  EXPECT_EQ(0, memcmp(in.pub, out.pub, sizeof(in.pub)));
  EXPECT_EQ(0, memcmp(in.prv, out.prv, sizeof(in.prv)));
  EXPECT_EQ(in.key_created_at, out.key_created_at);
  EXPECT_EQ(in.tag_high_water, out.tag_high_water);
  EXPECT_FALSE(out.gate.blocked);
  EXPECT_TRUE(out.gate.version_disabled);
  EXPECT_TRUE(out.gate.paused);
  EXPECT_EQ(in.gate.paused_until, out.gate.paused_until);
  for (uint8_t i = 0; i < mesh_poll::kStoredTargets; i++) {
    EXPECT_EQ(0, memcmp(in.targets[i].pub, out.targets[i].pub, mesh_poll::kPubKeySize)) << (int)i;
    EXPECT_EQ(in.targets[i].admin_seen, out.targets[i].admin_seen) << (int)i;
    EXPECT_EQ(in.targets[i].admin_removed, out.targets[i].admin_removed) << (int)i;
    EXPECT_EQ(in.targets[i].learned_pw, out.targets[i].learned_pw) << (int)i;
  }
}

TEST(PollStateStore, EmptyRecordRoundTrips) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  mesh_poll::StateRecord in;
  mesh_poll::stateClear(in);
  ASSERT_EQ(mesh_poll::kStateRecordSize, encode(in, buf));
  mesh_poll::StateRecord out;
  ASSERT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeState(buf, sizeof(buf), &out));
  EXPECT_FALSE(out.has_key);
  EXPECT_EQ(0U, out.tag_high_water);
}

TEST(PollStateStore, LayoutIsFixed) {
  // A size change needs a version bump; this catches one made by accident.
  EXPECT_EQ(670U, mesh_poll::kStateRecordSize);
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  EXPECT_EQ(0x52, buf[0]);   // "RPST", little-endian magic
  EXPECT_EQ(0x50, buf[1]);
  EXPECT_EQ(0x53, buf[2]);
  EXPECT_EQ(0x54, buf[3]);
  EXPECT_EQ(2, buf[4]);
  EXPECT_EQ(0, buf[5]);
  EXPECT_EQ(mesh_poll::kStateBodySizeV2, (size_t)mesh_poll::stateGet16(buf + 6));
}

TEST(PollStateStore, EncodeRefusesASmallBuffer) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  EXPECT_EQ(0U, mesh_poll::encodeState(sample(), buf, sizeof(buf) - 1));
  EXPECT_EQ(0U, mesh_poll::encodeState(sample(), nullptr, sizeof(buf)));
}

TEST(PollStateStore, NoBytesIsEmpty) {
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_EMPTY, mesh_poll::decodeState(nullptr, 0, &out));
  uint8_t one = 0;
  EXPECT_EQ(mesh_poll::STATE_EMPTY, mesh_poll::decodeState(&one, 0, &out));
}

TEST(PollStateStore, EveryTruncationIsCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  mesh_poll::StateRecord out;
  for (size_t n = 1; n < sizeof(buf); n++) {
    EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, n, &out)) << n;
  }
}

TEST(PollStateStore, TrailingBytesAreCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize + 1];
  encode(sample(), buf);
  buf[mesh_poll::kStateRecordSize] = 0;
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, EverySingleBitFlipIsCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  mesh_poll::StateRecord out;
  for (size_t i = 0; i < sizeof(buf); i++) {
    for (uint8_t b = 0; b < 8; b++) {
      buf[i] ^= (uint8_t)(1u << b);
      uint8_t r = mesh_poll::decodeState(buf, sizeof(buf), &out);
      // A flip in the version field can still be a valid-looking newer version
      // only if the CRC also matches, which a single flip cannot achieve.
      EXPECT_EQ(mesh_poll::STATE_CORRUPT, r) << "byte " << i << " bit " << (int)b;
      buf[i] ^= (uint8_t)(1u << b);
    }
  }
  EXPECT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, BadMagicIsCorruptEvenWithAGoodCrc) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  buf[0] = 'X';
  reseal(buf, sizeof(buf));
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, NewerVersionIsReportedNotParsed) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  mesh_poll::statePut16(buf + 4, mesh_poll::kStateVersion + 1);
  reseal(buf, sizeof(buf));
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_NEWER, mesh_poll::decodeState(buf, sizeof(buf), &out));
  EXPECT_FALSE(out.has_key);
}

TEST(PollStateStore, NewerVersionWithADifferentBodySizeIsStillNewer) {
  // A later layout may grow; the CRC still covers header + body.
  uint8_t buf[mesh_poll::kStateRecordSize + 10];
  size_t n = encode(sample(), buf);
  ASSERT_EQ(mesh_poll::kStateRecordSize, n);
  memset(buf + n - 4, 0x5A, 10);
  const size_t body = mesh_poll::kStateBodySizeV2 + 10;
  mesh_poll::statePut16(buf + 4, mesh_poll::kStateVersion + 1);
  mesh_poll::statePut16(buf + 6, (uint16_t)body);
  reseal(buf, sizeof(buf));
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_NEWER, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, NewerVersionWithABadCrcIsCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  mesh_poll::statePut16(buf + 4, mesh_poll::kStateVersion + 1);
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, VersionZeroOrWrongBodySizeIsCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  mesh_poll::StateRecord out;

  encode(sample(), buf);
  mesh_poll::statePut16(buf + 4, 0);
  reseal(buf, sizeof(buf));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));

  // Same version, shorter body that still seals: not a layout this firmware wrote.
  uint8_t small[mesh_poll::kStateRecordSize];
  encode(sample(), small);
  const size_t body = mesh_poll::kStateBodySizeV2 - 34;
  mesh_poll::statePut16(small + 6, (uint16_t)body);
  const size_t len = mesh_poll::kStateHeaderSize + body + 4;
  reseal(small, len);
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(small, len, &out));
}

TEST(PollStateStore, ImpossibleFieldValuesAreCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  mesh_poll::StateRecord out;
  const size_t key_flag_at = mesh_poll::kStateHeaderSize + 4;
  const size_t gate_at = key_flag_at + 1 + mesh_poll::kPubKeySize + mesh_poll::kPrvKeySize + 8;
  const size_t first_target_flags = gate_at + 5 + mesh_poll::kPubKeySize;

  encode(sample(), buf);
  buf[key_flag_at] = 2;
  reseal(buf, sizeof(buf));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));

  encode(sample(), buf);
  buf[gate_at] = 8;
  reseal(buf, sizeof(buf));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));

  encode(sample(), buf);
  buf[first_target_flags] = 4;
  reseal(buf, sizeof(buf));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));

  encode(sample(), buf);
  buf[first_target_flags + 1] = mesh_poll::LEARNED_HELLO + 1;
  reseal(buf, sizeof(buf));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

TEST(PollStateStore, EncodeNeverWritesAnOutOfRangeLearnedPassword) {
  mesh_poll::StateRecord in = sample();
  in.targets[3].learned_pw = 9;
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(in, buf);
  mesh_poll::StateRecord out;
  ASSERT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeState(buf, sizeof(buf), &out));
  EXPECT_EQ(mesh_poll::LEARNED_NONE, out.targets[3].learned_pw);
}

TEST(PollStateStore, PickPrefersTheHighestValidSeq) {
  uint32_t seqs[3] = {4, 5, 3};
  uint8_t results[3] = {mesh_poll::STATE_OK, mesh_poll::STATE_OK, mesh_poll::STATE_OK};
  uint8_t why = 0xFF;
  EXPECT_EQ(1, mesh_poll::pickState(results, seqs, 3, &why));
  EXPECT_EQ(mesh_poll::STATE_OK, why);

  results[1] = mesh_poll::STATE_CORRUPT;   // an interrupted temp write
  EXPECT_EQ(0, mesh_poll::pickState(results, seqs, 3, &why));
  EXPECT_EQ(mesh_poll::STATE_OK, why);
}

TEST(PollStateStore, PickReportsNewerAnywhere) {
  uint32_t seqs[2] = {9, 0};
  uint8_t results[2] = {mesh_poll::STATE_OK, mesh_poll::STATE_NEWER};
  uint8_t why = 0xFF;
  EXPECT_EQ(-1, mesh_poll::pickState(results, seqs, 2, &why));
  EXPECT_EQ(mesh_poll::STATE_NEWER, why);
}

TEST(PollStateStore, PickWithNothingUsable) {
  uint32_t seqs[3] = {0, 0, 0};
  uint8_t empty[3] = {mesh_poll::STATE_EMPTY, mesh_poll::STATE_EMPTY, mesh_poll::STATE_EMPTY};
  uint8_t why = 0xFF;
  EXPECT_EQ(-1, mesh_poll::pickState(empty, seqs, 3, &why));
  EXPECT_EQ(mesh_poll::STATE_EMPTY, why);

  uint8_t bad[3] = {mesh_poll::STATE_EMPTY, mesh_poll::STATE_CORRUPT, mesh_poll::STATE_EMPTY};
  EXPECT_EQ(-1, mesh_poll::pickState(bad, seqs, 3, &why));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, why);
}

// ---- version 1 (8 targets) ----------------------------------------------------

namespace {

// The version-1 image of r's first 8 targets, as the earlier firmware wrote it.
size_t encodeV1(const mesh_poll::StateRecord& r, uint8_t* out) {
  uint8_t full[mesh_poll::kStateRecordSize];
  mesh_poll::encodeState(r, full, sizeof(full));
  const size_t body = mesh_poll::kStateBodySizeV1;
  memcpy(out, full, mesh_poll::kStateHeaderSize + body);
  mesh_poll::statePut16(out + 4, 1);
  mesh_poll::statePut16(out + 6, (uint16_t)body);
  const size_t len = mesh_poll::kStateHeaderSize + body + 4;
  reseal(out, len);
  return len;
}

mesh_poll::StoredTarget entry(uint8_t fill, bool seen, bool removed, uint8_t learned) {
  mesh_poll::StoredTarget t;
  memset(t.pub, fill, mesh_poll::kPubKeySize);
  t.admin_seen = seen;
  t.admin_removed = removed;
  t.learned_pw = learned;
  return t;
}

}  // namespace

TEST(PollStateStore, VersionOneRecordStillLoads) {
  mesh_poll::StateRecord in = sample();
  uint8_t buf[mesh_poll::kStateRecordSize];
  const size_t len = encodeV1(in, buf);
  EXPECT_EQ(398U, len);
  mesh_poll::StateRecord out;
  ASSERT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeState(buf, len, &out));
  EXPECT_EQ(in.seq, out.seq);
  EXPECT_EQ(0, memcmp(in.prv, out.prv, sizeof(in.prv)));
  EXPECT_EQ(in.tag_high_water, out.tag_high_water);
  for (uint8_t i = 0; i < mesh_poll::kStoredTargetsV1; i++) {
    EXPECT_EQ(0, memcmp(in.targets[i].pub, out.targets[i].pub, mesh_poll::kPubKeySize)) << (int)i;
    EXPECT_EQ(in.targets[i].admin_seen, out.targets[i].admin_seen) << (int)i;
    EXPECT_EQ(in.targets[i].learned_pw, out.targets[i].learned_pw) << (int)i;
  }
  for (uint8_t i = mesh_poll::kStoredTargetsV1; i < mesh_poll::kStoredTargets; i++) {
    EXPECT_TRUE(mesh_poll::storedIsEmpty(out.targets[i])) << (int)i;
  }
}

TEST(PollStateStore, VersionOneWithTheNewBodyIsCorrupt) {
  uint8_t buf[mesh_poll::kStateRecordSize];
  encode(sample(), buf);
  mesh_poll::statePut16(buf + 4, 1);
  reseal(buf, sizeof(buf));
  mesh_poll::StateRecord out;
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeState(buf, sizeof(buf), &out));
}

// ---- which entries are kept ---------------------------------------------------

TEST(PollStateStore, RankOrdersStopsAboveLearnedPasswords) {
  EXPECT_EQ(mesh_poll::RANK_STOP, mesh_poll::storedRank(entry(1, true, false, 0)));
  EXPECT_EQ(mesh_poll::RANK_STOP_VERIFIED, mesh_poll::storedRank(entry(1, true, true, 0)));
  EXPECT_EQ(mesh_poll::RANK_LEARNED, mesh_poll::storedRank(entry(1, false, false, mesh_poll::LEARNED_BLANK)));
  EXPECT_EQ(mesh_poll::RANK_NONE, mesh_poll::storedRank(entry(1, false, false, 0)));
  EXPECT_LT(mesh_poll::RANK_LEARNED, mesh_poll::RANK_STOP_VERIFIED);
  EXPECT_LT(mesh_poll::RANK_STOP_VERIFIED, mesh_poll::RANK_STOP);
}

TEST(PollStateStore, SlotForPrefersOwnThenEmpty) {
  mesh_poll::StoredTarget st[4];
  memset(st, 0, sizeof(st));
  st[0] = entry(0x11, true, false, 0);
  st[2] = entry(0x22, false, false, mesh_poll::LEARNED_HELLO);
  uint8_t pub[32];
  memset(pub, 0x22, 32);
  EXPECT_EQ(2, mesh_poll::storedSlotFor(st, 4, pub, mesh_poll::RANK_NONE, false, nullptr, 0));
  memset(pub, 0x33, 32);
  EXPECT_EQ(1, mesh_poll::storedSlotFor(st, 4, pub, mesh_poll::RANK_STOP, false, nullptr, 0));
}

TEST(PollStateStore, EvictionTakesNoStopThenVerifiedThenRefuses) {
  mesh_poll::StoredTarget st[3];
  st[0] = entry(0x10, true, false, 0);                    // unverified stop
  st[1] = entry(0x20, true, true, 0);                     // verified stop
  st[2] = entry(0x30, false, false, mesh_poll::LEARNED_BLANK); // no stop
  uint8_t pub[32];
  memset(pub, 0x40, 32);
  EXPECT_EQ(2, mesh_poll::storedSlotFor(st, 3, pub, mesh_poll::RANK_STOP, false, nullptr, 0));
  st[2] = entry(0x30, true, false, 0);
  EXPECT_EQ(1, mesh_poll::storedSlotFor(st, 3, pub, mesh_poll::RANK_STOP, false, nullptr, 0));
  st[1] = entry(0x20, true, false, 0);
  // Every entry is an unverified stop: a removed target's stop does not displace another.
  EXPECT_EQ(-1, mesh_poll::storedSlotFor(st, 3, pub, mesh_poll::RANK_STOP, false, nullptr, 0));
  // A lower-ranked entry never displaces a verified stop either.
  st[1] = entry(0x20, true, true, 0);
  EXPECT_EQ(-1, mesh_poll::storedSlotFor(st, 3, pub, mesh_poll::RANK_LEARNED, false, nullptr, 0));
  // A listed target always gets an entry.
  EXPECT_EQ(1, mesh_poll::storedSlotFor(st, 3, pub, mesh_poll::RANK_NONE, true, nullptr, 0));
}

TEST(PollStateStore, ListedTargetNeverDisplacesAnUnverifiedStop) {
  // Flash after a failed save: B's stop was cleared only in RAM, then C was listed in the room it freed.
  mesh_poll::StoredTarget st[mesh_poll::kStoredTargets];
  uint8_t keep[mesh_poll::kMaxTargets][32];
  for (uint8_t i = 0; i < 7; i++) {
    st[i] = entry((uint8_t)(0xA0 + i), false, false, 0);   // listed
    memset(keep[i], 0xA0 + i, 32);
  }
  for (uint8_t i = 7; i < mesh_poll::kStoredTargets; i++) st[i] = entry((uint8_t)(0x10 + i), true, false, 0);
  uint8_t c[32];
  memset(c, 0xC0, 32);
  memcpy(keep[7], c, 32);
  EXPECT_EQ(-1, mesh_poll::storedSlotFor(st, mesh_poll::kStoredTargets, c, mesh_poll::RANK_LEARNED, true, keep, 8));
  EXPECT_EQ(-1, mesh_poll::storedSlotFor(st, mesh_poll::kStoredTargets, c, mesh_poll::RANK_STOP, true, keep, 8));
  // Once one of them is verified, it is the one that goes.
  st[9] = entry(0x19, true, true, 0);
  EXPECT_EQ(9, mesh_poll::storedSlotFor(st, mesh_poll::kStoredTargets, c, mesh_poll::RANK_LEARNED, true, keep, 8));
}

TEST(PollStateStore, EvictionSkipsKeptKeys) {
  mesh_poll::StoredTarget st[2];
  st[0] = entry(0x10, false, false, mesh_poll::LEARNED_BLANK);
  st[1] = entry(0x20, true, true, 0);
  uint8_t keep[1][32];
  memset(keep[0], 0x10, 32);
  uint8_t pub[32];
  memset(pub, 0x40, 32);
  EXPECT_EQ(1, mesh_poll::storedSlotFor(st, 2, pub, mesh_poll::RANK_STOP, false, keep, 1));
  memset(keep[0], 0x20, 32);
  EXPECT_EQ(0, mesh_poll::storedSlotFor(st, 2, pub, mesh_poll::RANK_STOP, false, keep, 1));
}

TEST(PollStateStore, RoomForListCountsOnlyUnverifiedStopsOffTheList) {
  mesh_poll::StoredTarget st[mesh_poll::kStoredTargets];
  memset(st, 0, sizeof(st));
  uint8_t listed[mesh_poll::kMaxTargets][32];
  for (uint8_t i = 0; i < mesh_poll::kMaxTargets; i++) memset(listed[i], 0xA0 + i, 32);
  // Eight unverified stops of removed targets fit beside a full list.
  for (uint8_t i = 0; i < 8; i++) st[i] = entry((uint8_t)(0x10 + i), true, false, 0);
  EXPECT_TRUE(mesh_poll::storedRoomForList(st, mesh_poll::kStoredTargets, listed, mesh_poll::kMaxTargets));
  // A ninth does not.
  st[8] = entry(0x18, true, false, 0);
  EXPECT_FALSE(mesh_poll::storedRoomForList(st, mesh_poll::kStoredTargets, listed, mesh_poll::kMaxTargets));
  EXPECT_TRUE(mesh_poll::storedRoomForList(st, mesh_poll::kStoredTargets, listed, 7));
  // Verified stops and learned passwords can always be dropped.
  st[8] = entry(0x18, true, true, mesh_poll::LEARNED_HELLO);
  EXPECT_TRUE(mesh_poll::storedRoomForList(st, mesh_poll::kStoredTargets, listed, mesh_poll::kMaxTargets));
  // Re-adding a stopped target takes no extra room.
  st[8] = entry(0x18, true, false, 0);
  memset(listed[7], 0x18, 32);
  EXPECT_TRUE(mesh_poll::storedRoomForList(st, mesh_poll::kStoredTargets, listed, mesh_poll::kMaxTargets));
}

TEST(PollStateStore, DeviceKeyRoundTripsAndRejectsDamage) {
  uint8_t pub[32], prv[64], buf[mesh_poll::kDeviceKeyRecordSize + 4];
  memset(pub, 0x5A, sizeof(pub));
  for (int i = 0; i < 64; i++) prv[i] = (uint8_t)i;
  ASSERT_EQ(mesh_poll::kDeviceKeyRecordSize, mesh_poll::encodeDeviceKey(pub, prv, 1764340000, buf, sizeof(buf)));
  EXPECT_EQ(0u, mesh_poll::encodeDeviceKey(pub, prv, 1, buf, mesh_poll::kDeviceKeyRecordSize - 1));
  uint8_t p2[32], k2[64];
  uint32_t at = 0;
  EXPECT_EQ(mesh_poll::STATE_OK, mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize, p2, k2, &at));
  EXPECT_EQ(0, memcmp(pub, p2, 32));
  EXPECT_EQ(0, memcmp(prv, k2, 64));
  EXPECT_EQ(1764340000u, at);
  EXPECT_EQ(mesh_poll::STATE_EMPTY, mesh_poll::decodeDeviceKey(buf, 0, p2, k2, &at));
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize - 1, p2, k2, &at));
  for (size_t i = 8; i < mesh_poll::kDeviceKeyRecordSize; i += 13) {
    buf[i] ^= 0x01;
    EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize, p2, k2, &at)) << i;
    buf[i] ^= 0x01;
  }
  // A damaged record leaves no key behind.
  buf[50] ^= 0x80;
  mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize, p2, k2, &at);
  for (int i = 0; i < 64; i++) EXPECT_EQ(0, k2[i]);
  buf[50] ^= 0x80;
  // A newer layout is reported as such, whatever its length.
  mesh_poll::statePut16(buf + 4, mesh_poll::kDeviceKeyVersion + 1);
  EXPECT_EQ(mesh_poll::STATE_NEWER, mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize + 4, p2, k2, &at));
  // The state record's magic is not a device key.
  mesh_poll::statePut32(buf, mesh_poll::kStateMagic);
  EXPECT_EQ(mesh_poll::STATE_CORRUPT, mesh_poll::decodeDeviceKey(buf, mesh_poll::kDeviceKeyRecordSize, p2, k2, &at));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
