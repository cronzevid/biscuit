#pragma once

#include <cstdint>
#include <cstring>

// Passive analysis of OTHER stations' 802.11 power management, from frames captured on one BSS's channel.
// Only header fields are used (they are sent in the clear even on encrypted networks). Nothing here
// transmits or synthesizes frames. Pure C++ so it is unit-tested on the host.
namespace wifipm {

struct Frame {
  enum Kind : uint8_t {
    OTHER,
    BEACON,
    ASSOC_REQ,
    ASSOC_RESP,
    PROBE_REQ,
    DEAUTH_DISASSOC,
    ACTION,
    PS_POLL,
    DATA,  // includes Null and QoS Null
  };
  Kind kind = OTHER;
  bool toDs = false, fromDs = false, retry = false, pm = false, moreData = false, nullData = false;
  uint8_t a1[6] = {}, a2[6] = {}, a3[6] = {};
  uint16_t aid = 0;            // PS-Poll, (re)association response
  uint16_t status = 0xFFFF;    // (re)association response
  uint16_t listenInterval = 0; // (re)association request, in beacon intervals
  // Beacon
  uint16_t beaconTu = 0;
  bool hasTim = false;
  uint8_t dtimCount = 0, dtimPeriod = 0;
  bool groupBuffered = false;  // TIM bitmap control bit 0: broadcast/multicast frames buffered for the next DTIM
  uint8_t timOffset = 0;       // first byte of the partial virtual bitmap (N1)
  uint8_t timFullLen = 0;      // bytes the AP sent in the partial virtual bitmap
  uint8_t timLen = 0;          // bytes kept in tim[] (longer bitmaps are truncated: those AIDs read as unknown)
  uint8_t tim[32] = {};
};

// len is the MPDU length without the FCS. Returns false for frames too short for their type.
bool parse(const uint8_t* p, uint16_t len, Frame& out);

// TIM bit for one AID: 1 set, 0 clear, -1 outside the captured bitmap or no TIM.
int timBit(const Frame& f, uint16_t aid);

enum class Pm : uint8_t { UNKNOWN, ACTIVE, POWER_SAVE };
enum class Link : uint8_t { NEARBY, BSS, ASSOCIATED };  // broadcast probes only / talked to this AP / associated
enum class AssocEvidence : uint8_t { NONE, ASSOC_RESP, DATA, PS_POLL };
enum class AidSource : uint8_t { NONE, ASSOC_RESP, PS_POLL };
enum class Confidence : uint8_t { kNone, kLow, kMedium, kHigh };  // k-prefix: Arduino defines LOW and HIGH

struct Client {
  uint8_t mac[6];
  Link link;
  AssocEvidence evidence;
  Pm pm;
  uint64_t pmSinceUs;   // first frame that showed the current mode
  uint64_t lastPmUs;    // last frame that carried a meaningful PM bit
  uint64_t lastSeenUs;
  uint32_t frames;       // frames sent by the client
  uint32_t nullFrames;   // Null / QoS Null (the usual PM signalling frames)
  uint32_t toPs, toActive;
  uint32_t psPolls;
  uint32_t apFrames;     // unicast data from the AP to the client
  uint32_t apFramesInPs; // of those, sent while the client's last PM bit said power save
  uint32_t moreData;     // AP frames with More Data set (AP says it still holds frames)
  uint16_t aid;
  AidSource aidSource;
  uint16_t listenInterval;  // 0 = no association request seen
  uint64_t timSetSinceUs;   // 0 = AP's TIM does not currently announce frames for this client
  uint32_t timAnnouncements;  // beacons whose TIM had this client's bit set
  uint32_t lastTimToDeliveryMs;  // TIM first set -> first AP data frame, 0 = none yet
  bool deliveryLogged;  // a DELIVERY event was already pushed for the current TIM set / power-save period
  int8_t rssi;
};

struct Event {
  enum Kind : uint8_t { TO_PS, TO_ACTIVE, PS_POLL, TIM_SET, TIM_CLEAR, DELIVERY, AID, ASSOCIATED, LEFT, MARKER };
  uint32_t tMs;  // since session start
  uint8_t mac[6];
  Kind kind;
  uint32_t value;  // TO_*: ms the previous mode was observed; DELIVERY: ms since TIM set (0 = no TIM); AID/PS_POLL: AID
};
const char* eventName(Event::Kind k);

class Session {
 public:
  static constexpr int MAX_CLIENTS = 32;
  static constexpr int MAX_EVENTS = 96;

  void reset(const uint8_t bssid[6], uint64_t nowUs);
  void onFrame(const Frame& f, int8_t rssi, uint64_t tUs);
  void onUndecodable() { undecodable++; }
  void mark(uint64_t tUs, uint32_t number);

  // Beacons heard per 1000 the AP sent (from the advertised interval). 0xFFFF = not enough beacons yet.
  uint16_t captureRatioPermille() const;
  Confidence confidence(const Client& c, uint64_t nowUs) const;

  const uint8_t* bssid() const { return bssid_; }
  int clientCount() const { return clientCount_; }
  const Client& client(int i) const { return clients_[i]; }
  int findClient(const uint8_t mac[6]) const;

  // Events are numbered from 0; the ring keeps the last MAX_EVENTS. Returns false once a number has been overwritten.
  uint32_t eventCount() const { return eventCount_; }
  bool event(uint32_t number, Event& out) const;

  uint64_t startUs() const { return startUs_; }
  uint32_t beacons = 0, groupBufferedBeacons = 0, undecodable = 0, psPollsTotal = 0;
  uint16_t beaconTu = 0;
  uint8_t dtimPeriod = 0;
  uint16_t lastTimAids[8] = {};  // AIDs set in the last beacon's TIM (first 8)
  uint8_t lastTimAidCount = 0;   // may exceed 8
  uint8_t unattributedTimAids = 0;  // of those, AIDs no known client owns

 private:
  uint8_t bssid_[6] = {};
  uint64_t startUs_ = 0, firstBeaconUs_ = 0, lastBeaconUs_ = 0;
  Client clients_[MAX_CLIENTS] = {};
  int clientCount_ = 0;
  Event events_[MAX_EVENTS] = {};
  uint32_t eventCount_ = 0;

  Client* touch(const uint8_t mac[6], uint64_t tUs);
  void push(uint64_t tUs, const uint8_t mac[6], Event::Kind k, uint32_t value);
  void setPm(Client& c, bool pm, uint64_t tUs);
  void associate(Client& c, AssocEvidence e, uint64_t tUs);
  void disassociate(Client& c, uint64_t tUs);
  void onBeacon(const Frame& f, uint64_t tUs);
};

}  // namespace wifipm
