#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace dps
{
using Address = std::array<std::uint8_t, 4>;

struct Connection
{
	Address local;
	Address remote;
	std::uint16_t local_port;
	std::uint16_t remote_port;
};

enum class PacketStatus
{
	IGNORED,
	ACCEPTED,
	MALFORMED,
	FRAGMENTED,
	FRAGMENT_TAIL // cannot match TCP ports; retained by raw capture for this address pair
};

struct PacketResult
{
	PacketStatus status = PacketStatus::IGNORED;
	std::span<const std::uint8_t> payload;
	std::uint32_t sequence = 0;
	std::uint8_t flags = 0;
};

// Only inbound packets of the selected connection are accepted.
PacketResult parseInbound(std::span<const std::uint8_t> bytes, const Connection &connection);

}
