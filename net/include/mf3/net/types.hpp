#pragma once

#include <cstdint>

#include "mf3/core/types.hpp"

namespace mf3::net {

using mf3::core::Bytes;
using mf3::core::ClientId;
using mf3::core::CompanyId;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::Result;
using mf3::core::Tick;
using mf3::core::WorldNonce;

// Opaque handle identifying a remote peer inside an ITransport instance.
using PeerId = std::uint32_t;
inline constexpr PeerId kInvalidPeer = 0;

// Monotonic time in milliseconds passed explicitly by the caller (no wall clock
// inside net/, keeping simulation and tests fully deterministic).
using TimeMs = std::uint64_t;

// Logical channels. Message/multistream transports (ENet, GNS, QUIC) map these
// onto independent channels/lanes/streams; stream transports (TCP) multiplex
// them with Control > Lockstep > Bulk priority to prevent bulk transfer stalls.
enum class Channel : std::uint8_t {
  Control = 0,   // handshake, heartbeat, pause/speed, peer join/leave, desync
  Lockstep = 1,  // commands, acks, tick bundles, state checksums
  Bulk = 2,      // save transfer chunks
};

// Requested delivery semantics. Lockstep traffic uses ReliableOrdered;
// Unreliable is optional for ping probes on UDP-based backends (TCP adapters
// treat it as ReliableOrdered).
enum class DeliveryMode : std::uint8_t {
  ReliableOrdered = 0,
  Unreliable = 1,
};

}  // namespace mf3::net
