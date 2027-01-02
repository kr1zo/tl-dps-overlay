#include "npc_names.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace dps
{
namespace
{

struct NpcName
{
	std::uint64_t template_id;
	const char *name;
};

struct MechanismName
{
	std::string_view state;
	std::string_view name;
};

#include "npc_index.inc"

} // namespace

std::string_view npcName(std::uint64_t template_id)
{
	const auto it = std::ranges::lower_bound(NPC_NAMES, template_id, {}, &NpcName::template_id);

	return it != std::end(NPC_NAMES) && it->template_id == template_id ? it->name : "";
}

std::string_view mechanismName(std::string_view state)
{
	// The same device cycles through _kOn, _kOff or _kState... suffixes.
	const auto key = state.substr(0, state.find("_k"));
	const auto it = std::ranges::find(MECHANISM_NAMES, key, &MechanismName::state);

	return it != MECHANISM_NAMES.end() ? it->name : std::string_view{};
}

NpcRank npcRank(std::uint64_t template_id)
{
	if (std::binary_search(std::begin(BOSS_IDS), std::end(BOSS_IDS), template_id))
	{
		return NpcRank::BOSS;
	}

	if (std::binary_search(std::begin(ELITE_IDS), std::end(ELITE_IDS), template_id))
	{
		return NpcRank::ELITE;
	}

	return NpcRank::OTHER;
}

}
