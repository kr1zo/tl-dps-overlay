#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace dps
{
// Bounded TCP reassembly. Missing bytes are never silently skipped.
class TcpStream
{
public:
	void feed(std::uint32_t sequence, std::span<const std::uint8_t> payload, std::vector<std::uint8_t> &out, double seconds = 0.0);
	void tick(double seconds) const;
	// Start a fresh framing pass on this connection without replaying emitted bytes.
	void restart();

private:
	void emit(std::span<const std::uint8_t> bytes, std::vector<std::uint8_t> &out);
	bool started = false;
	bool restarting = false;
	std::int64_t expected = 0;
	std::int64_t history_start = 0;
	std::array<std::uint8_t, 65536> history{};
	struct PendingSegment
	{
		std::vector<std::uint8_t> bytes;
		double received_seconds = 0.0;
	};
	std::map<std::int64_t, PendingSegment> pending;
	std::size_t pending_bytes = 0;
	double gap_since = -1.0;
};
}
