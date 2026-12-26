#pragma once
#include <stdint.h>

#include "RemoteIdModel.h"

// Fold a freshly decoded message into the stored record for that aircraft.
void remoteIdMergeRecord(RemoteIdRecord& destination, const RemoteIdRecord& source);
// Note a new packet from a known aircraft: transport, RSSI, rate, lost/reacquired.
void remoteIdUpdateObservation(RemoteIdRecord& record, const uint8_t mac[6], RemoteIdTransport transport,
                               int8_t rssi, uint32_t now);
