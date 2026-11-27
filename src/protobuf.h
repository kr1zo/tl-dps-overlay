#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dps
{

// One decoded protobuf field. `varint` holds wire-type 0 (and 1/5 numeric)
// values; `bytes` holds wire-type 2 payloads.
struct ProtoField
{
	std::uint32_t number = 0;
	std::uint8_t wire = 0;
	std::uint64_t varint = 0;
	std::span<const std::uint8_t> bytes;
};

// on failure the offset and output may already have changed
bool readVarint(std::span<const std::uint8_t> data, std::size_t &offset, std::uint64_t &value);

// fields preceding malformed input can still be appended
bool parseProtobuf(std::span<const std::uint8_t> data, std::vector<ProtoField> &fields);

// First field with the given number, or nullptr.
const ProtoField *findField(const std::vector<ProtoField> &fields, std::uint32_t number);

// Scalar value of a field that is either wire-type 0 (varint) or a nested
// message of the form {1: varint} (wire-type 2). Returns nullopt otherwise.
std::optional<std::uint64_t> fieldScalar(const ProtoField *field);

// If `data` is a message whose first field is field 1 varint, returns it.
std::optional<std::uint64_t> nestedFirstVarint(std::span<const std::uint8_t> data);

}
