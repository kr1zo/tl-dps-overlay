#pragma once

#include <cstdint>
#include <string_view>

namespace dps
{

enum class NpcRank
{
	OTHER,
	ELITE,
	BOSS,
};

std::string_view npcName(std::uint64_t template_id);
std::string_view mechanismName(std::string_view state);
NpcRank npcRank(std::uint64_t template_id);

}
