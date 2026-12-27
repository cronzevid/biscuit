#include <unity.h>

#include <vector>

#include "WifiPm.h"

using namespace wifipm;

namespace {

const uint8_t AP[6] = {0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0x01};
const uint8_t STA[6] = {0x3C, 0x22, 0xFB, 0x10, 0x20, 0x30};
const uint8_t OTHER_STA[6] = {0x3C, 0x22, 0xFB, 0x10, 0x20, 0x31};
const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

std::vector<uint8_t> header(uint8_t fc0, uint8_t fc1, const uint8_t* a1, const uint8_t* a2, const uint8_t* a3) {
  std::vector<uint8_t> f(24, 0);
  f[0] = fc0;
  f[1] = fc1;
  memcpy(&f[4], a1, 6);
  memcpy(&f[10], a2, 6);
  memcpy(&f[16], a3, 6);
  return f;
}

// Beacon with a TIM: offset byte N1 and bitmap bytes.
std::vector<uint8_t> beacon(uint8_t bitmapControl, std::vector<uint8_t> bitmap, uint16_t tu = 100) {
  auto f = header(0x80, 0, BCAST, AP, AP);
  f.resize(36, 0);
  f[32] = tu & 0xFF;
  f[33] = tu >> 8;
  const uint8_t ssid[] = {0, 4, 't', 'e', 's', 't'};
  f.insert(f.end(), ssid, ssid + sizeof(ssid));
  f.push_back(5);
  f.push_back(static_cast<uint8_t>(3 + bitmap.size()));
  f.push_back(0);  // DTIM count
  f.push_back(3);  // DTIM period
  f.push_back(bitmapControl);
  f.insert(f.end(), bitmap.begin(), bitmap.end());
  return f;
}

std::vector<uint8_t> nullFrame(const uint8_t* sta, bool pm) {
  return header(0x48, static_cast<uint8_t>(0x01 | (pm ? 0x10 : 0)), AP, sta, AP);
}

std::vector<uint8_t> apData(const uint8_t* sta, bool moreData) {
  return header(0x88, static_cast<uint8_t>(0x02 | 0x40 | (moreData ? 0x20 : 0)), sta, AP, AP);
}

std::vector<uint8_t> psPoll(const uint8_t* sta, uint16_t aid) {
  std::vector<uint8_t> f(16, 0);
  f[0] = 0xA4;
  f[1] = 0x10;
  f[2] = aid & 0xFF;
  f[3] = static_cast<uint8_t>((aid >> 8) | 0xC0);
  memcpy(&f[4], AP, 6);
  memcpy(&f[10], sta, 6);
  return f;
}

std::vector<uint8_t> assocResp(const uint8_t* sta, uint16_t status, uint16_t aid) {
  auto f = header(0x10, 0, sta, AP, AP);
  f.resize(30, 0);
  f[26] = status & 0xFF;
  f[28] = aid & 0xFF;
  f[29] = static_cast<uint8_t>((aid >> 8) | 0xC0);
  return f;
}

Frame parsed(const std::vector<uint8_t>& bytes) {
  Frame f;
  TEST_ASSERT_TRUE(parse(bytes.data(), static_cast<uint16_t>(bytes.size()), f));
  return f;
}

void feed(Session& s, const std::vector<uint8_t>& bytes, uint64_t tUs) { s.onFrame(parsed(bytes), -50, tUs); }

uint64_t ms(uint64_t v) { return v * 1000; }

void test_parses_pm_and_more_data_bits() {
  Frame f = parsed(nullFrame(STA, true));
  TEST_ASSERT_EQUAL(Frame::DATA, f.kind);
  TEST_ASSERT_TRUE(f.pm);
  TEST_ASSERT_TRUE(f.nullData);
  TEST_ASSERT_TRUE(f.toDs);
  f = parsed(apData(STA, true));
  TEST_ASSERT_TRUE(f.moreData);
  TEST_ASSERT_FALSE(f.nullData);
  TEST_ASSERT_TRUE(f.fromDs);
}

void test_parses_ps_poll_aid_and_assoc_response() {
  Frame f = parsed(psPoll(STA, 5));
  TEST_ASSERT_EQUAL(Frame::PS_POLL, f.kind);
  TEST_ASSERT_EQUAL_UINT16(5, f.aid);
  TEST_ASSERT_EQUAL_MEMORY(STA, f.a2, 6);
  f = parsed(assocResp(STA, 0, 7));
  TEST_ASSERT_EQUAL(Frame::ASSOC_RESP, f.kind);
  TEST_ASSERT_EQUAL_UINT16(0, f.status);
  TEST_ASSERT_EQUAL_UINT16(7, f.aid);
}

void test_rejects_truncated_frames() {
  Frame f;
  auto ps = psPoll(STA, 1);
  TEST_ASSERT_FALSE(parse(ps.data(), 12, f));
  auto resp = assocResp(STA, 0, 1);
  TEST_ASSERT_FALSE(parse(resp.data(), 28, f));
  auto b = beacon(0, {0});
  TEST_ASSERT_FALSE(parse(b.data(), 30, f));
  TEST_ASSERT_FALSE(parse(nullptr, 40, f));
}

void test_tim_bits_follow_offset_encoding() {
  // N1 = 2 (bytes 0-1 omitted), bitmap byte 2 has bit 1 -> AID 17.
  Frame f = parsed(beacon(0x02 | 0x01, {0x02}));
  TEST_ASSERT_TRUE(f.hasTim);
  TEST_ASSERT_TRUE(f.groupBuffered);
  TEST_ASSERT_EQUAL_UINT8(3, f.dtimPeriod);
  TEST_ASSERT_EQUAL(1, timBit(f, 17));
  TEST_ASSERT_EQUAL(0, timBit(f, 16));
  TEST_ASSERT_EQUAL(0, timBit(f, 3));    // before N1: zero by definition
  TEST_ASSERT_EQUAL(0, timBit(f, 100));  // after the bitmap: zero by definition
  TEST_ASSERT_EQUAL(-1, timBit(f, 0));
}

void test_truncated_tim_reads_unknown() {
  std::vector<uint8_t> big(40, 0);
  big[39] = 0x01;
  Frame f = parsed(beacon(0, big));
  TEST_ASSERT_EQUAL_UINT8(40, f.timFullLen);
  TEST_ASSERT_EQUAL_UINT8(32, f.timLen);
  TEST_ASSERT_EQUAL(-1, timBit(f, 39 * 8));
}

void test_pm_transitions_are_recorded_with_durations() {
  Session s;
  s.reset(AP, 0);
  feed(s, nullFrame(STA, false), ms(100));
  TEST_ASSERT_EQUAL(1, s.clientCount());
  const Client& c = s.client(0);
  TEST_ASSERT_EQUAL(Link::ASSOCIATED, c.link);
  TEST_ASSERT_EQUAL(AssocEvidence::DATA, c.evidence);
  TEST_ASSERT_EQUAL(Pm::ACTIVE, c.pm);
  TEST_ASSERT_EQUAL_UINT32(0, c.toPs);  // first sighting is not a transition

  feed(s, nullFrame(STA, true), ms(400));
  feed(s, nullFrame(STA, true), ms(500));  // repeat: no new transition
  feed(s, nullFrame(STA, false), ms(2400));
  TEST_ASSERT_EQUAL_UINT32(1, c.toPs);
  TEST_ASSERT_EQUAL_UINT32(1, c.toActive);
  TEST_ASSERT_EQUAL_UINT32(4, c.nullFrames);

  Event e;
  TEST_ASSERT_TRUE(s.event(0, e));
  TEST_ASSERT_EQUAL(Event::ASSOCIATED, e.kind);
  TEST_ASSERT_TRUE(s.event(1, e));
  TEST_ASSERT_EQUAL(Event::TO_PS, e.kind);
  TEST_ASSERT_EQUAL_UINT32(400, e.tMs);
  TEST_ASSERT_EQUAL_UINT32(300, e.value);  // active from 100 to 400 ms
  TEST_ASSERT_TRUE(s.event(2, e));
  TEST_ASSERT_EQUAL(Event::TO_ACTIVE, e.kind);
  TEST_ASSERT_EQUAL_UINT32(2000, e.value);
}

void test_pm_bit_from_ap_frames_is_ignored() {
  Session s;
  s.reset(AP, 0);
  auto f = apData(STA, false);
  f[1] |= 0x10;  // PM is reserved in frames the AP sends
  feed(s, f, ms(10));
  TEST_ASSERT_EQUAL(Pm::UNKNOWN, s.client(0).pm);
  TEST_ASSERT_EQUAL(Confidence::kNone, s.confidence(s.client(0), ms(20)));
}

void test_probe_only_device_is_nearby_not_associated() {
  Session s;
  s.reset(AP, 0);
  feed(s, header(0x40, 0x10, BCAST, OTHER_STA, BCAST), ms(10));
  TEST_ASSERT_EQUAL(Link::NEARBY, s.client(0).link);
  TEST_ASSERT_EQUAL(Pm::UNKNOWN, s.client(0).pm);  // probe requests do not carry PM state for this BSS
}

void test_tim_buffering_and_delivery_attributed_by_aid() {
  Session s;
  s.reset(AP, 0);
  feed(s, assocResp(STA, 0, 9), ms(0));
  TEST_ASSERT_EQUAL_UINT16(9, s.client(0).aid);
  TEST_ASSERT_EQUAL(AidSource::ASSOC_RESP, s.client(0).aidSource);
  feed(s, nullFrame(STA, true), ms(50));
  // AID 9 = byte 1 bit 1; N1 = 0.
  feed(s, beacon(0, {0x00, 0x02}), ms(102));
  TEST_ASSERT_EQUAL_UINT8(1, s.lastTimAidCount);
  TEST_ASSERT_EQUAL_UINT16(9, s.lastTimAids[0]);
  TEST_ASSERT_EQUAL_UINT8(0, s.unattributedTimAids);
  TEST_ASSERT_EQUAL_UINT64(ms(102), s.client(0).timSetSinceUs);
  feed(s, psPoll(STA, 9), ms(110));
  feed(s, apData(STA, true), ms(112));
  feed(s, apData(STA, false), ms(113));
  const Client& c = s.client(0);
  TEST_ASSERT_EQUAL_UINT32(10, c.lastTimToDeliveryMs);
  TEST_ASSERT_EQUAL_UINT32(1, c.moreData);
  TEST_ASSERT_EQUAL_UINT32(2, c.apFramesInPs);
  TEST_ASSERT_EQUAL_UINT32(1, c.psPolls);
  feed(s, beacon(0, {0x00}), ms(204));
  TEST_ASSERT_EQUAL_UINT64(0, c.timSetSinceUs);

  int deliveries = 0, timSet = 0, timClear = 0;
  Event e;
  for (uint32_t i = 0; i < s.eventCount(); i++) {
    TEST_ASSERT_TRUE(s.event(i, e));
    deliveries += e.kind == Event::DELIVERY;
    timSet += e.kind == Event::TIM_SET;
    timClear += e.kind == Event::TIM_CLEAR;
  }
  TEST_ASSERT_EQUAL(1, deliveries);  // one per TIM announcement, not per frame
  TEST_ASSERT_EQUAL(1, timSet);
  TEST_ASSERT_EQUAL(1, timClear);
}

void test_unknown_aid_is_unattributed() {
  Session s;
  s.reset(AP, 0);
  feed(s, nullFrame(STA, true), ms(1));  // associated but AID never observed
  feed(s, beacon(0, {0x10}), ms(102));   // AID 4
  TEST_ASSERT_EQUAL_UINT8(1, s.unattributedTimAids);
  TEST_ASSERT_EQUAL_UINT64(0, s.client(0).timSetSinceUs);
}

void test_ps_poll_reveals_aid_without_assoc_response() {
  Session s;
  s.reset(AP, 0);
  feed(s, psPoll(STA, 12), ms(5));
  const Client& c = s.client(0);
  TEST_ASSERT_EQUAL(Link::ASSOCIATED, c.link);
  TEST_ASSERT_EQUAL(AssocEvidence::PS_POLL, c.evidence);
  TEST_ASSERT_EQUAL_UINT16(12, c.aid);
  TEST_ASSERT_EQUAL(AidSource::PS_POLL, c.aidSource);
  TEST_ASSERT_EQUAL(Pm::UNKNOWN, c.pm);  // PS-Poll alone does not set the observed PM mode
}

void test_deauth_resets_state() {
  Session s;
  s.reset(AP, 0);
  feed(s, assocResp(STA, 0, 3), ms(0));
  feed(s, nullFrame(STA, true), ms(10));
  feed(s, header(0xC0, 0, STA, AP, AP), ms(20));
  const Client& c = s.client(0);
  TEST_ASSERT_EQUAL(Link::BSS, c.link);
  TEST_ASSERT_EQUAL(Pm::UNKNOWN, c.pm);
  TEST_ASSERT_EQUAL_UINT16(0, c.aid);
}

void test_failed_association_is_not_associated() {
  Session s;
  s.reset(AP, 0);
  feed(s, assocResp(STA, 17, 0), ms(0));
  TEST_ASSERT_EQUAL(0, s.clientCount());
}

void test_capture_ratio_and_confidence() {
  Session s;
  s.reset(AP, 0);
  TEST_ASSERT_EQUAL_UINT16(0xFFFF, s.captureRatioPermille());
  // 100 TU = 102.4 ms; hear every beacon for 1 s.
  for (int i = 0; i < 10; i++) feed(s, beacon(0, {0}), static_cast<uint64_t>(i) * 102400);
  TEST_ASSERT_EQUAL_UINT16(1000, s.captureRatioPermille());
  feed(s, nullFrame(STA, true), ms(1000));
  const Client& c = s.client(0);
  TEST_ASSERT_EQUAL(Confidence::kHigh, s.confidence(c, ms(2000)));
  TEST_ASSERT_EQUAL(Confidence::kMedium, s.confidence(c, ms(30000)));
  TEST_ASSERT_EQUAL(Confidence::kLow, s.confidence(c, ms(120000)));

  // Now only every 4th beacon is heard: capture drops and confidence is lowered.
  for (int i = 12; i < 60; i += 4) feed(s, beacon(0, {0}), static_cast<uint64_t>(i) * 102400);
  TEST_ASSERT_TRUE(s.captureRatioPermille() < 800);
  feed(s, nullFrame(STA, false), ms(6200));
  TEST_ASSERT_EQUAL(Confidence::kMedium, s.confidence(c, ms(6300)));
}

void test_event_ring_reports_overwritten_numbers() {
  Session s;
  s.reset(AP, 0);
  for (uint32_t i = 0; i < Session::MAX_EVENTS + 5; i++) s.mark(ms(i), i);
  Event e;
  TEST_ASSERT_FALSE(s.event(0, e));
  TEST_ASSERT_TRUE(s.event(5, e));
  TEST_ASSERT_EQUAL(Event::MARKER, e.kind);
  TEST_ASSERT_EQUAL_UINT32(5, e.value);
  TEST_ASSERT_FALSE(s.event(s.eventCount(), e));
}

void test_full_table_evicts_unassociated_first() {
  Session s;
  s.reset(AP, 0);
  feed(s, nullFrame(STA, false), ms(0));  // associated, oldest
  uint8_t mac[6] = {0x3C, 0, 0, 0, 0, 0};
  for (int i = 0; i < Session::MAX_CLIENTS; i++) {
    mac[5] = static_cast<uint8_t>(i + 1);
    feed(s, header(0x40, 0, BCAST, mac, BCAST), ms(10 + i));
  }
  TEST_ASSERT_EQUAL(Session::MAX_CLIENTS, s.clientCount());
  TEST_ASSERT_TRUE(s.findClient(STA) >= 0);
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parses_pm_and_more_data_bits);
  RUN_TEST(test_parses_ps_poll_aid_and_assoc_response);
  RUN_TEST(test_rejects_truncated_frames);
  RUN_TEST(test_tim_bits_follow_offset_encoding);
  RUN_TEST(test_truncated_tim_reads_unknown);
  RUN_TEST(test_pm_transitions_are_recorded_with_durations);
  RUN_TEST(test_pm_bit_from_ap_frames_is_ignored);
  RUN_TEST(test_probe_only_device_is_nearby_not_associated);
  RUN_TEST(test_tim_buffering_and_delivery_attributed_by_aid);
  RUN_TEST(test_unknown_aid_is_unattributed);
  RUN_TEST(test_ps_poll_reveals_aid_without_assoc_response);
  RUN_TEST(test_deauth_resets_state);
  RUN_TEST(test_failed_association_is_not_associated);
  RUN_TEST(test_capture_ratio_and_confidence);
  RUN_TEST(test_event_ring_reports_overwritten_numbers);
  RUN_TEST(test_full_table_evicts_unassociated_first);
  return UNITY_END();
}
