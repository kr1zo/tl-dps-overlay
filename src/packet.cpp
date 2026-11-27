#include "packet.h"

#include <algorithm>

namespace dps
{
namespace
{

std::uint16_t read16(std::span<const std::uint8_t> bytes, std::size_t offset)
{
	return static_cast<std::uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

}

PacketResult parseInbound(std::span<const std::uint8_t> bytes, const Connection &connection)
{
	if (bytes.size() < 20 || (bytes[0] >> 4) != 4 || bytes[9] != 6)
	{
		return {};
	}

	if (!std::equal(connection.remote.begin(), connection.remote.end(), bytes.begin() + 12) || !std::equal(connection.local.begin(), connection.local.end(), bytes.begin() + 16))
	{
		return {};
	}

	const std::size_t ip_header = (bytes[0] & 0x0f) * 4u;
	const std::size_t total = read16(bytes, 2);

	if (ip_header < 20 || total < ip_header || total > bytes.size())
	{
		return {PacketStatus::MALFORMED};
	}

	const auto fragment = read16(bytes, 6);

	// Only the first fragment carries ports. If it was missed, TCP sequence
	// checking still catches any break when later payload arrives.
	if (fragment & 0x1fff)
	{
		return {PacketStatus::FRAGMENT_TAIL};
	}

	if (total - ip_header < 4)
	{
		return {PacketStatus::MALFORMED};
	}

	if (read16(bytes, ip_header) != connection.remote_port || read16(bytes, ip_header + 2) != connection.local_port)
	{
		return {};
	}

	if (fragment & 0x2000)
	{
		return {PacketStatus::FRAGMENTED};
	}

	if (total - ip_header < 20)
	{
		return {PacketStatus::MALFORMED};
	}

	const std::size_t tcp_header = (bytes[ip_header + 12] >> 4) * 4u;

	if (tcp_header < 20 || tcp_header > total - ip_header)
	{
		return {PacketStatus::MALFORMED};
	}

	const auto sequence = (std::uint32_t(read16(bytes, ip_header + 4)) << 16) | read16(bytes, ip_header + 6);

	return {PacketStatus::ACCEPTED, bytes.subspan(ip_header + tcp_header, total - ip_header - tcp_header), sequence, bytes[ip_header + 13]};
}

}
