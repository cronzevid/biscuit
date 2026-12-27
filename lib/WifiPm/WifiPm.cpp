#include "WifiPm.h"

namespace wifipm {

namespace {

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
bool same(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }
bool group(const uint8_t* mac) { return mac[0] & 0x01; }

}  // namespace

bool parse(const uint8_t* p, const uint16_t len, Frame& f) {
  f = Frame{};
  if (!p || len < 10) return false;
  const uint8_t type = (p[0] >> 2) & 0x03;
  const uint8_t sub = (p[0] >> 4) & 0x0F;
  f.toDs = p[1] & 0x01;
  f.fromDs = p[1] & 0x02;
  f.retry = p[1] & 0x08;
  f.pm = p[1] & 0x10;
  f.moreData = p[1] & 0x20;
  memcpy(f.a1, p + 4, 6);

  if (type == 1) {  // control: only PS-Poll carries a transmitter we can attribute
    if (sub != 10) return true;
    if (len < 16) return false;
    f.kind = Frame::PS_POLL;
    f.aid = le16(p + 2) & 0x3FFF;
    memcpy(f.a2, p + 10, 6);
    return true;
  }
  if (len < 24) return false;
  memcpy(f.a2, p + 10, 6);
  memcpy(f.a3, p + 16, 6);

  if (type == 2) {
    if (f.toDs && f.fromDs) return true;  // 4-address (WDS/mesh) frames are out of scope
    f.kind = Frame::DATA;
    f.nullData = sub & 0x04;  // Null (4) and QoS Null (12): no payload, sent to signal PM changes
    return true;
  }
  if (type != 0) return true;

  switch (sub) {
    case 0:  // association request
    case 2:  // reassociation request
      if (len < 28) return false;
      f.kind = Frame::ASSOC_REQ;
      f.listenInterval = le16(p + 26);
      return true;
    case 1:
    case 3:
      if (len < 30) return false;
      f.kind = Frame::ASSOC_RESP;
      f.status = le16(p + 26);
      f.aid = le16(p + 28) & 0x3FFF;
      return true;
    case 4:
      f.kind = Frame::PROBE_REQ;
      return true;
    case 10:
    case 12:
      f.kind = Frame::DEAUTH_DISASSOC;
      return true;
    case 13:
    case 14:
      f.kind = Frame::ACTION;
      return true;
    case 8: {
      if (len < 36) return false;
      f.kind = Frame::BEACON;
      f.beaconTu = le16(p + 32);
      for (uint16_t i = 36; i + 2 <= len;) {
        const uint8_t id = p[i];
        const uint8_t l = p[i + 1];
        if (i + 2 + l > len) break;
        if (id == 5 && l >= 4) {
          const uint8_t* e = p + i + 2;
          f.hasTim = true;
          f.dtimCount = e[0];
          f.dtimPeriod = e[1];
          f.groupBuffered = e[2] & 0x01;
          f.timOffset = e[2] & 0xFE;
          f.timFullLen = l - 3;
          f.timLen = f.timFullLen > sizeof(f.tim) ? sizeof(f.tim) : f.timFullLen;
          memcpy(f.tim, e + 3, f.timLen);
          break;
        }
        i += 2 + l;
      }
      return true;
    }
    default:
      return true;
  }
}

int timBit(const Frame& f, const uint16_t aid) {
  if (!f.hasTim || aid == 0) return -1;
  const int byte = aid / 8;
  // Bytes before N1 and after the transmitted bitmap are zero by definition (802.11 TIM encoding).
  if (byte < f.timOffset || byte >= f.timOffset + f.timFullLen) return 0;
  const int index = byte - f.timOffset;
  if (index >= f.timLen) return -1;
  return (f.tim[index] >> (aid % 8)) & 0x01;
}

const char* eventName(const Event::Kind k) {
  switch (k) {
    case Event::TO_PS: return "to_power_save";
    case Event::TO_ACTIVE: return "to_active";
    case Event::PS_POLL: return "ps_poll";
    case Event::TIM_SET: return "tim_set";
    case Event::TIM_CLEAR: return "tim_clear";
    case Event::DELIVERY: return "ap_delivery";
    case Event::AID: return "aid";
    case Event::ASSOCIATED: return "associated";
    case Event::LEFT: return "deauth_disassoc";
    case Event::MARKER: return "marker";
  }
  return "?";
}

void Session::reset(const uint8_t bssid[6], const uint64_t nowUs) {
  memset(static_cast<void*>(this), 0, sizeof(*this));  // ~5 KB: no temporary on the caller's stack
  memcpy(bssid_, bssid, 6);
  startUs_ = nowUs;
}

int Session::findClient(const uint8_t mac[6]) const {
  for (int i = 0; i < clientCount_; i++) {
    if (same(clients_[i].mac, mac)) return i;
  }
  return -1;
}

Client* Session::touch(const uint8_t mac[6], const uint64_t tUs) {
  int i = findClient(mac);
  if (i < 0) {
    if (clientCount_ < MAX_CLIENTS) {
      i = clientCount_++;
    } else {  // full: drop the longest-silent device, unassociated ones first
      i = 0;
      for (int j = 1; j < clientCount_; j++) {
        const Client& a = clients_[j];
        const Client& b = clients_[i];
        const bool aAssoc = a.link == Link::ASSOCIATED;
        const bool bAssoc = b.link == Link::ASSOCIATED;
        if (aAssoc != bAssoc ? !aAssoc : a.lastSeenUs < b.lastSeenUs) i = j;
      }
    }
    clients_[i] = Client{};
    memcpy(clients_[i].mac, mac, 6);
  }
  clients_[i].lastSeenUs = tUs;
  return &clients_[i];
}

void Session::push(const uint64_t tUs, const uint8_t mac[6], const Event::Kind k, const uint32_t value) {
  Event& e = events_[eventCount_ % MAX_EVENTS];
  e.tMs = static_cast<uint32_t>((tUs - startUs_) / 1000);
  if (mac) {
    memcpy(e.mac, mac, 6);
  } else {
    memset(e.mac, 0, 6);
  }
  e.kind = k;
  e.value = value;
  eventCount_++;
}

bool Session::event(const uint32_t number, Event& out) const {
  if (number >= eventCount_ || eventCount_ - number > MAX_EVENTS) return false;
  out = events_[number % MAX_EVENTS];
  return true;
}

void Session::mark(const uint64_t tUs, const uint32_t number) { push(tUs, nullptr, Event::MARKER, number); }

void Session::setPm(Client& c, const bool pm, const uint64_t tUs) {
  const Pm next = pm ? Pm::POWER_SAVE : Pm::ACTIVE;
  if (c.pm != next) {
    if (c.pm != Pm::UNKNOWN) {
      (next == Pm::POWER_SAVE ? c.toPs : c.toActive)++;
      push(tUs, c.mac, next == Pm::POWER_SAVE ? Event::TO_PS : Event::TO_ACTIVE,
           static_cast<uint32_t>((tUs - c.pmSinceUs) / 1000));
    }
    c.pm = next;
    c.pmSinceUs = tUs;
    c.deliveryLogged = false;
  }
  c.lastPmUs = tUs;
}

void Session::associate(Client& c, const AssocEvidence e, const uint64_t tUs) {
  if (c.link == Link::ASSOCIATED) return;
  c.link = Link::ASSOCIATED;
  c.evidence = e;
  push(tUs, c.mac, Event::ASSOCIATED, static_cast<uint32_t>(e));
}

void Session::disassociate(Client& c, const uint64_t tUs) {
  c.link = Link::BSS;
  c.evidence = AssocEvidence::NONE;
  c.pm = Pm::UNKNOWN;  // PM state starts over with the next association
  c.aid = 0;
  c.aidSource = AidSource::NONE;
  c.timSetSinceUs = 0;
  push(tUs, c.mac, Event::LEFT, 0);
}

void Session::onBeacon(const Frame& f, const uint64_t tUs) {
  beacons++;
  if (!firstBeaconUs_) firstBeaconUs_ = tUs;
  lastBeaconUs_ = tUs;
  beaconTu = f.beaconTu;
  if (!f.hasTim) return;
  dtimPeriod = f.dtimPeriod;
  if (f.groupBuffered) groupBufferedBeacons++;

  lastTimAidCount = 0;
  unattributedTimAids = 0;
  for (int j = 0; j < f.timLen; j++) {
    for (int b = 0; b < 8; b++) {
      const int aid = (f.timOffset + j) * 8 + b;
      if (aid == 0 || !((f.tim[j] >> b) & 0x01)) continue;
      if (lastTimAidCount < 8) lastTimAids[lastTimAidCount] = static_cast<uint16_t>(aid);
      if (lastTimAidCount < 255) lastTimAidCount++;
      bool owned = false;
      for (int i = 0; i < clientCount_ && !owned; i++) owned = clients_[i].aid == aid;
      if (!owned && unattributedTimAids < 255) unattributedTimAids++;
    }
  }

  for (int i = 0; i < clientCount_; i++) {
    Client& c = clients_[i];
    if (!c.aid) continue;
    const int bit = timBit(f, c.aid);
    if (bit == 1) {
      c.timAnnouncements++;
      if (!c.timSetSinceUs) {
        c.timSetSinceUs = tUs;
        c.deliveryLogged = false;
        push(tUs, c.mac, Event::TIM_SET, c.aid);
      }
    } else if (bit == 0 && c.timSetSinceUs) {
      c.timSetSinceUs = 0;
      push(tUs, c.mac, Event::TIM_CLEAR, c.aid);
    }
  }
}

void Session::onFrame(const Frame& f, const int8_t rssi, const uint64_t tUs) {
  const bool fromAp = same(f.a2, bssid_);
  const bool toAp = same(f.a1, bssid_);
  switch (f.kind) {
    case Frame::BEACON:
      if (fromAp) onBeacon(f, tUs);
      return;

    case Frame::PROBE_REQ: {
      if (group(f.a2) || fromAp) return;
      Client* c = touch(f.a2, tUs);
      c->frames++;
      c->rssi = rssi;
      if (c->link == Link::NEARBY && (toAp || same(f.a3, bssid_))) c->link = Link::BSS;
      return;
    }

    case Frame::ASSOC_REQ: {
      if (!toAp || group(f.a2)) return;
      Client* c = touch(f.a2, tUs);
      c->frames++;
      c->rssi = rssi;
      if (c->link == Link::NEARBY) c->link = Link::BSS;
      c->listenInterval = f.listenInterval;
      return;
    }

    case Frame::ASSOC_RESP: {
      if (!fromAp || group(f.a1) || f.status != 0) return;
      Client* c = touch(f.a1, tUs);
      associate(*c, AssocEvidence::ASSOC_RESP, tUs);
      if (f.aid && (c->aid != f.aid || c->aidSource != AidSource::ASSOC_RESP)) {
        c->aid = f.aid;
        c->aidSource = AidSource::ASSOC_RESP;
        push(tUs, c->mac, Event::AID, f.aid);
      }
      return;
    }

    case Frame::DEAUTH_DISASSOC: {
      // What the frame claims; spoofed deauths are indistinguishable from real ones at this level.
      if (fromAp && group(f.a1)) {
        for (int i = 0; i < clientCount_; i++) {
          if (clients_[i].link == Link::ASSOCIATED) disassociate(clients_[i], tUs);
        }
        return;
      }
      const uint8_t* other = fromAp ? f.a1 : (toAp ? f.a2 : nullptr);
      if (!other || group(other)) return;
      const int i = findClient(other);
      if (i < 0) return;
      disassociate(clients_[i], tUs);
      return;
    }

    case Frame::ACTION: {
      if (!toAp || fromAp || group(f.a2)) return;
      Client* c = touch(f.a2, tUs);
      c->frames++;
      c->rssi = rssi;
      if (c->link == Link::NEARBY) c->link = Link::BSS;
      if (c->link == Link::ASSOCIATED) setPm(*c, f.pm, tUs);  // PM is only defined toward the AP we are associated with
      return;
    }

    case Frame::PS_POLL: {
      if (!toAp || group(f.a2)) return;
      Client* c = touch(f.a2, tUs);
      c->frames++;
      c->psPolls++;
      psPollsTotal++;
      c->rssi = rssi;
      associate(*c, AssocEvidence::PS_POLL, tUs);
      if (f.aid && c->aidSource != AidSource::ASSOC_RESP && c->aid != f.aid) {
        c->aid = f.aid;
        c->aidSource = AidSource::PS_POLL;
        push(tUs, c->mac, Event::AID, f.aid);
      }
      push(tUs, c->mac, Event::PS_POLL, f.aid);
      return;
    }

    case Frame::DATA:
      if (f.toDs && !f.fromDs && toAp && !group(f.a2)) {
        Client* c = touch(f.a2, tUs);
        c->frames++;
        if (f.nullData) c->nullFrames++;
        c->rssi = rssi;
        associate(*c, AssocEvidence::DATA, tUs);
        setPm(*c, f.pm, tUs);
      } else if (f.fromDs && !f.toDs && fromAp && !group(f.a1)) {
        Client* c = touch(f.a1, tUs);
        associate(*c, AssocEvidence::DATA, tUs);
        c->apFrames++;
        if (f.moreData) c->moreData++;
        const bool inPs = c->pm == Pm::POWER_SAVE;
        if (inPs) c->apFramesInPs++;
        if ((c->timSetSinceUs || inPs) && !c->deliveryLogged) {
          uint32_t afterTim = 0;
          if (c->timSetSinceUs) {
            afterTim = static_cast<uint32_t>((tUs - c->timSetSinceUs) / 1000);
            if (!afterTim) afterTim = 1;  // 0 means "no TIM"
            c->lastTimToDeliveryMs = afterTim;
          }
          c->deliveryLogged = true;
          push(tUs, c->mac, Event::DELIVERY, afterTim);
        }
      }
      return;

    default:
      return;
  }
}

uint16_t Session::captureRatioPermille() const {
  if (beacons < 3 || !beaconTu || lastBeaconUs_ <= firstBeaconUs_) return 0xFFFF;
  const uint64_t expected = (lastBeaconUs_ - firstBeaconUs_) / (static_cast<uint64_t>(beaconTu) * 1024) + 1;
  const uint64_t r = static_cast<uint64_t>(beacons) * 1000 / expected;
  return static_cast<uint16_t>(r > 1000 ? 1000 : r);
}

Confidence Session::confidence(const Client& c, const uint64_t nowUs) const {
  if (c.pm == Pm::UNKNOWN) return Confidence::kNone;
  const uint64_t age = nowUs - c.lastPmUs;
  int level = age < 5000000ULL ? 3 : age < 60000000ULL ? 2 : 1;
  // Missing many beacons means we are missing the client's frames too.
  const uint16_t capture = captureRatioPermille();
  if (capture != 0xFFFF && capture < 800 && level > 1) level--;
  return static_cast<Confidence>(level);
}

}  // namespace wifipm
