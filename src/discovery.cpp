#include "discovery.h"

#include <stdexcept>
#include <utility>

namespace dps
{

ConnectionDiscovery::ConnectionDiscovery(std::span<const Connection> connections)
{
	if (connections.empty() || connections.size() > MAX_CONNECTIONS)
	{
		throw std::runtime_error("Не удалось выбрать игровой поток: превышен лимит соединений или нет кандидатов.");
	}

	endpoints.assign(connections.begin(), connections.end());
	clear();
}

void ConnectionDiscovery::clear()
{
	candidates = std::vector<Candidate>(endpoints.size());
	buffered_bytes = 0;
}

std::optional<DetectedConnection> ConnectionDiscovery::feed(std::span<const std::uint8_t> bytes, double seconds, std::chrono::system_clock::time_point timestamp)
{
	constexpr std::size_t MAX_PROBE_BYTES = 16 * 1024 * 1024;

	for (std::size_t i = 0; i < candidates.size(); ++i)
	{
		auto &candidate = candidates[i];
		const auto packet = parseInbound(bytes, endpoints[i]);

		if (candidate.rejected || packet.status != PacketStatus::ACCEPTED || packet.payload.empty())
		{
			continue;
		}

		if (bytes.size() > MAX_PROBE_BYTES - buffered_bytes)
		{
			throw std::runtime_error("Превышен буфер поиска игрового соединения.");
		}

		candidate.packets.push_back({std::vector<std::uint8_t>(bytes.begin(), bytes.end()), timestamp});
		buffered_bytes += bytes.size();
		std::vector<std::uint8_t> chunk;
		std::vector<Frame> frames;

		try
		{
			candidate.stream.feed(packet.sequence, packet.payload, chunk, seconds);
			candidate.frames.feed(chunk, frames);
		} catch (const std::runtime_error &)
		{
			if (frames.empty())
			{
				candidate.rejected = true;

				for (const auto &saved : candidate.packets)
				{
					buffered_bytes -= saved.bytes.size();
				}

				candidate.packets.clear();
			}
		}

		// FrameDecoder confirms two consecutive boundaries before emitting anything.
		if (!frames.empty())
		{
			return DetectedConnection{i, std::move(candidate.packets)};
		}
	}

	return std::nullopt;
}

}
