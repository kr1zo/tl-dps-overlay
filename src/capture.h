#pragma once

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <optional>
#include <span>

namespace dps
{
// Yields raw inbound IPv4 packets (IP header included) for the selected
// connection. receive() returns the packet byte count, or 0 when no packet
// arrived before the capture timeout; the caller keeps polling until its own
// deadline. Fatal errors are reported by throwing std::runtime_error.
class PacketSource
{
public:
	virtual ~PacketSource() = default;

	virtual std::size_t receive(std::span<std::uint8_t> buffer) = 0;
	// Present for sources that timestamp packets before they enter a read queue.
	virtual std::optional<std::chrono::system_clock::time_point> captureTimestamp() const
	{
		return std::nullopt;
	}
};

}
