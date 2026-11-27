#include "protobuf.h"

namespace dps
{
namespace
{

std::uint64_t read_le64(std::span<const std::uint8_t> data, std::size_t offset)
{
	std::uint64_t value = 0;
	for (int i = 7; i >= 0; --i)
	{
		value = (value << 8) | data[offset + static_cast<std::size_t>(i)];
	}

	return value;
}

std::uint32_t read_le32(std::span<const std::uint8_t> data, std::size_t offset)
{
	return (std::uint32_t(data[offset + 3]) << 24) | (std::uint32_t(data[offset + 2]) << 16) | (std::uint32_t(data[offset + 1]) << 8) | data[offset];
}

}

bool readVarint(std::span<const std::uint8_t> data, std::size_t &offset, std::uint64_t &value)
{
	value = 0;

	for (int i = 0; i < 10; ++i)
	{
		if (offset >= data.size())
		{
			return false;
		}

		const std::uint8_t byte = data[offset++];

		if (i == 9 && (byte & 0xfe) != 0)
		{
			return false; // would exceed 64 bits
		}

		value |= std::uint64_t(byte & 0x7f) << (7 * i);

		if ((byte & 0x80) == 0)
		{
			return true;
		}
	}

	return false; // 10 bytes, all with continuation bit
}

bool parseProtobuf(std::span<const std::uint8_t> data, std::vector<ProtoField> &fields)
{
	std::size_t offset = 0;

	while (offset < data.size())
	{
		std::uint64_t tag = 0;

		if (!readVarint(data, offset, tag))
		{
			return false; // truncated varint
		}

		ProtoField field;

		if ((tag >> 3) == 0 || (tag >> 3) > 0x1fffffff)
		{
			return false;
		}

		field.number = static_cast<std::uint32_t>(tag >> 3);
		field.wire = static_cast<std::uint8_t>(tag & 7);

		switch (field.wire)
		{
			case 0:
				if (!readVarint(data, offset, field.varint))
				{
					return false;
				}
				break;
			case 1:
				if (offset + 8 > data.size())
				{
					return false;
				}
				field.varint = read_le64(data, offset);
				offset += 8;
				break;
			case 2:
			{
				std::uint64_t length = 0;

				if (!readVarint(data, offset, length))
				{
					return false;
				}

				if (length > data.size() - offset)
				{
					return false;
				}

				field.bytes = data.subspan(offset, static_cast<std::size_t>(length));
				offset += static_cast<std::size_t>(length);
				break;
			}
			case 5:
				if (offset + 4 > data.size())
				{
					return false;
				}
				field.varint = read_le32(data, offset);
				offset += 4;
				break;
			default:
				return false;
		}

		fields.push_back(field);
	}

	return true;
}

const ProtoField *findField(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	for (const auto &field : fields)
	{
		if (field.number == number)
		{
			return &field;
		}
	}

	return nullptr;
}

std::optional<std::uint64_t> nestedFirstVarint(std::span<const std::uint8_t> data)
{
	std::size_t offset = 0;
	std::uint64_t tag = 0;

	if (!readVarint(data, offset, tag))
	{
		return std::nullopt;
	}

	if ((tag >> 3) != 1 || (tag & 7) != 0)
	{
		return std::nullopt;
	}

	std::uint64_t value = 0;

	if (!readVarint(data, offset, value))
	{
		return std::nullopt;
	}

	if (offset != data.size())
	{
		return std::nullopt;
	}

	return value;
}

std::optional<std::uint64_t> fieldScalar(const ProtoField *field)
{
	if (field == nullptr)
	{
		return std::nullopt;
	}

	if (field->wire == 0)
	{
		return field->varint;
	}

	if (field->wire == 2)
	{
		return nestedFirstVarint(field->bytes);
	}

	return std::nullopt;
}

}
