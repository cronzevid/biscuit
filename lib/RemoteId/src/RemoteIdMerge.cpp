// From ESP32 Marauder (MIT, see LICENSE): the record merge and observation update of
// esp32_marauder/WiFiScanRemoteId.h, as free functions for biscuit.
#include "RemoteIdMerge.h"

#include <cstring>

namespace {
void copyIfPresent(char* destination, size_t destinationSize,
                   const char* source, bool present) {
  if (!present) return;
  std::strncpy(destination, source, destinationSize - 1);
  destination[destinationSize - 1] = '\0';
}

}  // namespace

void remoteIdUpdateObservation(RemoteIdRecord& record,
                                    const uint8_t mac[6],
                                    RemoteIdTransport transport,
                                    int8_t rssi, uint32_t now) {
  memcpy(record.mac, mac, sizeof(record.mac));
  record.transportMask |= static_cast<uint8_t>(transport);
  record.rssi = rssi;
  if (record.isLost) {
    record.isLost = false;
    ++record.reacquiredCount;
    record.lastReacquiredMs = now;
  }
  record.lastSeenMs = now;
  ++record.packetCount;
  if (record.rateWindowStartedMs == 0) record.rateWindowStartedMs = now;
  ++record.rateWindowPackets;
  const uint32_t elapsed = now - record.rateWindowStartedMs;
  if (elapsed >= 1000) {
    record.packetRateHz = record.rateWindowPackets * 1000.0f /
                          static_cast<float>(elapsed);
    record.rateWindowStartedMs = now;
    record.rateWindowPackets = 0;
  }
}

void remoteIdMergeRecord(RemoteIdRecord& destination,
                                   const RemoteIdRecord& source) {
  const bool acceptUasId = source.hasUasId &&
      remoteIdShouldReplaceBasicId(destination.idType, destination.hasUasId,
                                   source.idType);
  copyIfPresent(destination.uasId, sizeof(destination.uasId), source.uasId,
                acceptUasId);
  copyIfPresent(destination.operatorId, sizeof(destination.operatorId),
                source.operatorId, source.hasOperatorId);
  copyIfPresent(destination.description, sizeof(destination.description),
                source.description, source.hasDescription);
  if (acceptUasId) {
    destination.hasUasId = true;
    destination.idType = source.idType;
    destination.uaType = source.uaType;
  }
  if (source.hasOperatorId) destination.hasOperatorId = true;
  if (source.hasDescription) destination.hasDescription = true;
  if (source.hasLocation) {
    if (!destination.hasLocation && source.historyCount != 0) {
      memcpy(destination.history, source.history, sizeof(destination.history));
      destination.historyCount = source.historyCount;
    }
    remoteIdUpdateLocation(destination, source.latitudeE7, source.longitudeE7);
    destination.altitudeGeoM = source.altitudeGeoM;
    destination.altitudePressureM = source.altitudePressureM;
    destination.heightM = source.heightM;
    destination.horizontalSpeedMps = source.horizontalSpeedMps;
    destination.verticalSpeedMps = source.verticalSpeedMps;
    destination.directionDeg = source.directionDeg;
    destination.operationalStatus = source.operationalStatus;
    destination.horizontalAccuracy = source.horizontalAccuracy;
    destination.verticalAccuracy = source.verticalAccuracy;
    destination.speedAccuracy = source.speedAccuracy;
    destination.locationTimestampDeciseconds =
        source.locationTimestampDeciseconds;
    destination.heightIsAboveGround = source.heightIsAboveGround;
    destination.directionValid = source.directionValid;
    destination.horizontalSpeedValid = source.horizontalSpeedValid;
    destination.verticalSpeedValid = source.verticalSpeedValid;
    destination.altitudePressureValid = source.altitudePressureValid;
    destination.altitudeGeoValid = source.altitudeGeoValid;
    destination.heightValid = source.heightValid;
    destination.locationTimestampValid = source.locationTimestampValid;
  }
  if (source.hasAuthentication) {
    destination.hasAuthentication = true;
    destination.authenticationType = source.authenticationType;
    destination.authenticationPage = source.authenticationPage;
    destination.authenticationLastPage = source.authenticationLastPage;
    destination.authenticationLength = source.authenticationLength;
    destination.authenticationTimestamp = source.authenticationTimestamp;
  }
  if (source.hasOperatorLocation) {
    destination.hasOperatorLocation = true;
    destination.operatorLatitudeE7 = source.operatorLatitudeE7;
    destination.operatorLongitudeE7 = source.operatorLongitudeE7;
    destination.operatorLocationType = source.operatorLocationType;
    destination.classificationType = source.classificationType;
    destination.areaCount = source.areaCount;
    destination.areaRadiusM = source.areaRadiusM;
    destination.areaCeilingM = source.areaCeilingM;
    destination.areaFloorM = source.areaFloorM;
    destination.areaCeilingValid = source.areaCeilingValid;
    destination.areaFloorValid = source.areaFloorValid;
    destination.categoryEu = source.categoryEu;
    destination.classEu = source.classEu;
    destination.operatorAltitudeGeoM = source.operatorAltitudeGeoM;
    destination.operatorAltitudeValid = source.operatorAltitudeValid;
    destination.systemTimestamp = source.systemTimestamp;
  }
}
