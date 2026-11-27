#pragma once

#include "framing.h"
#include "packet.h"
#include "stream.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dps
{

struct BufferedPacket
{
	std::vector<std::uint8_t> bytes;
	std::chrono::system_clock::time_point timestamp;
};

struct DetectedConnection
{
	std::size_t index = 0;
	std::vector<BufferedPacket> packets;
};

// Recognizes the game protocol without assuming a server or local proxy port.
// After a match, replay its packets through the normal decoder once.
class ConnectionDiscovery
{
public:
	static constexpr std::size_t MAX_CONNECTIONS = 16;
	explicit ConnectionDiscovery(std::span<const Connection> endpoints);
	std::optional<DetectedConnection> feed(std::span<const std::uint8_t> packet, double seconds, std::chrono::system_clock::time_point timestamp);
	void clear();

private:
	struct Candidate
	{
		TcpStream stream;
		FrameDecoder frames;
		std::vector<BufferedPacket> packets;
		bool rejected = false;
	};
	std::vector<Connection> endpoints;
	std::vector<Candidate> candidates;
	std::size_t buffered_bytes = 0;
};

}
