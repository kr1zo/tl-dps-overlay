#include "npc_names.h"

#include <algorithm>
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

#include "npc_index.inc"

} // namespace

std::string_view npcName(std::uint64_t template_id)
{
	const auto it = std::ranges::lower_bound(NPC_NAMES, template_id, {}, &NpcName::template_id);

	return it != std::end(NPC_NAMES) && it->template_id == template_id ? it->name : "";
}

}
