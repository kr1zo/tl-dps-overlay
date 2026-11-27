#include "framing.h"

#include <algorithm>
#include <stdexcept>

namespace dps
{
namespace
{
constexpr std::size_t MAX_FRAME_SIZE = 4 * 1024 * 1024;
// Initial synchronization also needs the next header after a maximum-size frame.
constexpr std::size_t MAX_BUFFER = MAX_FRAME_SIZE + 8;
// A TCP gap fill can release 4 MiB of queued data plus one IPv4 packet while
// a nearly complete maximum-size frame is already buffered.
constexpr std::size_t MAX_BATCH_SIZE = 2 * MAX_FRAME_SIZE + 65536;
constexpr std::uint16_t COMPRESSED = 0x3987;

std::uint16_t word(std::span<const std::uint8_t> bytes, std::size_t offset)
{
	return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint32_t frame_size(std::span<const std::uint8_t> bytes)
{
	return (std::uint32_t(word(bytes, 2)) << 16 | word(bytes, 0)) ^ 0xb06c2a20u;
}

bool header(std::span<const std::uint8_t> bytes)
{
	return bytes.size() >= 8 && word(bytes, 6) == 0x1234 && frame_size(bytes) >= 8 && frame_size(bytes) <= MAX_FRAME_SIZE;
}

std::vector<std::uint8_t> decompress(std::span<const std::uint8_t> bytes)
{
	std::vector<std::uint8_t> result;
	std::size_t pos = 0;
	const auto length = [&](std::size_t initial) {
		std::size_t value = initial;
		if (initial == 15)
		{
			unsigned part;
			do
			{
				if (pos == bytes.size())
				{
					throw std::runtime_error("Обрезана длина блока LZ4.");
				}
				part = bytes[pos++];
				if (value > MAX_FRAME_SIZE - part)
				{
					throw std::runtime_error("Превышен размер блока LZ4.");
				}
				value += part;
			} while (part == 255);
		}
		return value;
	};

	while (pos < bytes.size())
	{
		const auto token = bytes[pos++];
		const auto literals = length(token >> 4);

		if (literals > bytes.size() - pos || literals > MAX_FRAME_SIZE - result.size())
		{
			throw std::runtime_error("Повреждены данные LZ4.");
		}

		result.insert(result.end(), bytes.begin() + pos, bytes.begin() + pos + literals);
		pos += literals;

		if (pos == bytes.size())
		{
			return result;
		}

		if (bytes.size() - pos < 2)
		{
			throw std::runtime_error("Обрезано смещение LZ4.");
		}

		const auto offset = word(bytes, pos);
		pos += 2;
		const auto count = length(token & 15) + 4;

		if (!offset || offset > result.size() || count > MAX_FRAME_SIZE - result.size())
		{
			throw std::runtime_error("Повреждена ссылка LZ4.");
		}

		// LZ4 matches may overlap their source; a bulk memcpy would corrupt them.
		for (std::size_t i = 0; i < count; ++i)
		{
			result.push_back(result[result.size() - offset]);
		}
	}

	throw std::runtime_error("Отсутствует конец блока LZ4.");
}

void emit(std::span<const std::uint8_t> bytes, std::vector<Frame> &out, std::size_t &budget, bool nested = false)
{
	const auto opcode = word(bytes, 4);

	if (opcode != COMPRESSED)
	{
		if (bytes.size() > budget || out.size() >= 65536)
		{
			throw std::runtime_error("Слишком много сообщений в одном блоке.");
		}

		budget -= bytes.size();
		out.push_back({opcode, {bytes.begin() + 8, bytes.end()}});

		return;
	}

	if (nested)
	{
		throw std::runtime_error("Вложенное сжатие не поддерживается.");
	}

	const auto expanded = decompress(bytes.subspan(8));

	if (expanded.size() > budget)
	{
		throw std::runtime_error("Превышен размер распакованного блока.");
	}

	std::size_t pos = 0;

	while (pos < expanded.size())
	{
		const auto rest = std::span(expanded).subspan(pos);

		if (!header(rest))
		{
			throw std::runtime_error("Повреждён заголовок сжатого сообщения.");
		}

		const std::size_t size = frame_size(rest);

		if (size > rest.size())
		{
			throw std::runtime_error("Обрезано сжатое сообщение.");
		}

		emit(rest.first(size), out, budget, true);
		pos += size;
	}
}
}

void FrameDecoder::feed(std::span<const std::uint8_t> bytes, std::vector<Frame> &out)
{
	std::size_t budget = MAX_BATCH_SIZE;

	do
	{
		const auto count = std::min(bytes.size(), MAX_BUFFER - buffer.size());

		if (count == 0 && !bytes.empty())
		{
			throw std::runtime_error("Переполнен буфер сообщений.");
		}

		buffer.insert(buffer.end(), bytes.begin(), bytes.begin() + count);
		bytes = bytes.subspan(count);
		drain(out, budget);
	} while (!bytes.empty());
}

void FrameDecoder::drain(std::vector<Frame> &out, std::size_t &budget)
{
	std::size_t pos = 0;

	while (buffer.size() - pos >= 8)
	{
		const auto rest = std::span(buffer).subspan(pos);

		if (!header(rest))
		{
			if (aligned)
			{
				throw std::runtime_error("Потеряно соединение.");
			}

			if (++scanned > MAX_BUFFER)
			{
				throw std::runtime_error("Неподдерживаемый формат сообщений.");
			}

			++pos;
			continue;
		}

		const std::size_t size = frame_size(rest);

		if (rest.size() < size)
		{
			break;
		}

		// Joining a live TCP stream can start inside a body. Confirm the next boundary.
		if (!aligned)
		{
			if (rest.size() < size + 8)
			{
				break;
			}

			if (!header(rest.subspan(size)))
			{
				if (++scanned > MAX_BUFFER)
				{
					throw std::runtime_error("Неподдерживаемый формат сообщений.");
				}

				++pos;
				continue;
			}

			aligned = true;
		}

		const auto confirmed = out.size();

		try
		{
			emit(rest.first(size), out, budget);
		} catch (...)
		{
			// A damaged compressed container may have emitted some of its children.
			// Only containers that validated to the end belong in the confirmed prefix.
			out.resize(confirmed);
			throw;
		}

		pos += size;
	}

	buffer.erase(buffer.begin(), buffer.begin() + pos);
}
}
