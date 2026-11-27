#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace dps
{

struct Frame
{
	std::uint16_t opcode = 0;
	std::vector<std::uint8_t> body;
};

class FrameDecoder
{
public:
	// On error, out retains the confirmed prefix. Discard this decoder before restarting.
	void feed(std::span<const std::uint8_t> bytes, std::vector<Frame> &out);

private:
	void drain(std::vector<Frame> &out, std::size_t &budget);

	std::vector<std::uint8_t> buffer;
	bool aligned = false;
	std::size_t scanned = 0;
};

}
