#pragma once

#include "capture.h"
#include "packet.h"

#include <memory>
#include <stdexcept>
#include <string>

namespace dps
{
// Keep driver diagnostics in what() for logs, with a concise localized overlay message.
class NpcapError: public std::runtime_error
{
public:
	NpcapError(const std::string &message, const char *detail)
		: std::runtime_error(message + (detail && *detail ? "\n" + std::string(detail) : "")), user_message(message)
	{
	}

	const std::string &userMessage() const
	{
		return user_message;
	}

private:
	std::string user_message;
};

// Opens an Npcap capture on the interface that carries `endpoint.local`, returning
// a PacketSource that yields inbound IPv4 packets (IP header included) for that
// host. Throws std::runtime_error when Npcap is not installed or no interface
// matches the connection.
std::unique_ptr<PacketSource> openNpcap(const Connection &endpoint);

// Discovery is restricted to known connections of the game on the same interface.
std::unique_ptr<PacketSource> openNpcap(std::span<const Connection> endpoints);

// True when wpcap.dll loads and exposes every required export, without opening a
// capture. Used at startup to auto-fallback to the raw socket when Npcap is absent.
bool npcapAvailable();
}
