#include "stream.h"

#include <algorithm>
#include <stdexcept>

namespace dps
{
namespace
{
constexpr std::size_t MAX_PENDING = 4 * 1024 * 1024;
}

void TcpStream::emit(std::span<const std::uint8_t> bytes, std::vector<std::uint8_t> &out)
{
	out.insert(out.end(), bytes.begin(), bytes.end());

	for (const auto byte : bytes)
	{
		history[static_cast<std::uint64_t>(expected) % history.size()] = byte;
		++expected;
	}

	history_start = std::max(history_start, expected - static_cast<std::int64_t>(history.size()));
}

void TcpStream::tick(double seconds) const
{
	if (gap_since >= 0 && seconds - gap_since >= 3.0)
	{
		throw std::runtime_error("Пропуск данных TCP.\nЗахват неполный.");
	}
}

void TcpStream::restart()
{
	pending.clear();
	pending_bytes = 0;
	gap_since = -1.0;
	restarting = started;
}

void TcpStream::feed(std::uint32_t sequence, std::span<const std::uint8_t> payload, std::vector<std::uint8_t> &out, double seconds)
{
	tick(seconds);

	if (payload.empty())
	{
		return;
	}

	if (!started)
	{
		started = true;
		expected = sequence;
		history_start = expected;
	}

	// Lift 32-bit sequence numbers into an ordered window, including wraparound.
	const auto delta = static_cast<std::int32_t>(sequence - static_cast<std::uint32_t>(expected));
	const std::int64_t begin = expected + static_cast<std::int64_t>(delta);
	const std::int64_t end = begin + static_cast<std::int64_t>(payload.size());

	if (restarting)
	{
		if (end <= expected)
		{
			return;
		}

		// A new framing pass can jump past a gap; an overlapping retransmit
		// contributes only its suffix beyond the previous pass's output.
		expected = std::max(expected, begin);
		history_start = expected;
		restarting = false;
	} else if (delta > static_cast<std::int64_t>(MAX_PENDING))
	{
		throw std::runtime_error("Нарушен порядок пакетов TCP: превышен лимит ожидания.");
	}

	for (auto pos = std::max(begin, history_start); pos < std::min(end, expected); ++pos)
	{
		if (payload[static_cast<std::size_t>(pos - begin)] != history[static_cast<std::uint64_t>(pos) % history.size()])
		{
			throw std::runtime_error("Конфликт повторных пакетов TCP.");
		}
	}

	if (end <= expected)
	{
		return;
	}

	const auto start = std::max(begin, expected);
	payload = payload.subspan(static_cast<std::size_t>(start - begin));

	if (start == expected && pending.empty())
	{
		emit(payload, out);
		return;
	}

	for (const auto &[offset, segment] : pending)
	{
		const auto &bytes = segment.bytes;
		const auto overlap_end = std::min(end, offset + static_cast<std::int64_t>(bytes.size()));
		for (auto pos = std::max(start, offset); pos < overlap_end; ++pos)
		{
			if (payload[static_cast<std::size_t>(pos - start)] != bytes[static_cast<std::size_t>(pos - offset)])
			{
				throw std::runtime_error("Конфликт данных в очереди TCP.");
			}
		}
	}

	if (start == expected)
	{
		// This segment can close the gap even when the reorder queue is full.
		emit(payload, out);
	} else
	{
		const auto existing = pending.find(start);
		const auto old_size = existing == pending.end() ? 0 : existing->second.bytes.size();
		if (payload.size() > old_size)
		{
			if (payload.size() - old_size > MAX_PENDING - pending_bytes || (existing == pending.end() && pending.size() >= 4096))
			{
				throw std::runtime_error("Переполнена очередь пакетов TCP.");
			}
			const double received_seconds = existing == pending.end() ? seconds : existing->second.received_seconds;
			pending[start] = {{payload.begin(), payload.end()}, received_seconds};
			pending_bytes += payload.size() - old_size;
		}
	}

	while (!pending.empty() && pending.begin()->first <= expected)
	{
		const auto first = pending.begin();
		const auto skip = static_cast<std::size_t>(expected - first->first);
		if (skip < first->second.bytes.size())
		{
			emit(std::span(first->second.bytes).subspan(skip), out);
		}
		pending_bytes -= first->second.bytes.size();
		pending.erase(first);
	}

	if (pending.empty())
	{
		gap_since = -1;
	} else
	{
		// Only retained segments prove the age of the current missing bytes.
		// Duplicates and partial fills must not extend that deadline.
		const auto oldest = std::min_element(pending.begin(), pending.end(), [](const auto &a, const auto &b) {
			return a.second.received_seconds < b.second.received_seconds;
		});
		gap_since = oldest->second.received_seconds;
	}
}

}
