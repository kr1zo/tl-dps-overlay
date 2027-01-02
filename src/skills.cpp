#include "skills.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <span>

namespace dps
{
namespace
{

struct Specialization
{
	std::uint32_t mask;
	SkillLabel label;
};

struct Skill
{
	std::uint64_t id;
	std::uint64_t group;
	SkillLabel label;
	std::span<const Specialization> specializations = {};
	std::uint32_t implied_traits = 0;
};

struct HotEffect
{
	std::uint64_t effect_id;
	std::uint64_t group;
};

#include "skill_index.inc"

const Skill *find_skill(std::uint64_t id)
{
	const auto it = std::ranges::lower_bound(SKILLS, id, {}, &Skill::id);

	return it != std::end(SKILLS) && it->id == id ? it : nullptr;
}

} // namespace

std::uint64_t skillGroup(std::uint64_t id)
{
	const auto *skill = find_skill(id);

	return skill ? skill->group : id;
}

DamageType skillDamageType(std::uint64_t id)
{
	if (std::ranges::binary_search(MELEE_SKILL_IDS, id))
	{
		return DamageType::MELEE;
	}

	if (std::ranges::binary_search(RANGED_SKILL_IDS, id))
	{
		return DamageType::RANGED;
	}

	if (std::ranges::binary_search(MAGIC_SKILL_IDS, id))
	{
		return DamageType::MAGIC;
	}

	return DamageType::UNKNOWN;
}

SkillLabel skillLabel(std::uint64_t id, std::uint32_t traits)
{
	const auto *skill = find_skill(id);

	if (!skill)
	{
		return {};
	}

	const auto selected = traits ? traits : skill->implied_traits;

	for (const auto &spec : skill->specializations)
	{
		if (selected & spec.mask)
		{
			return spec.label;
		}
	}

	return skill->label;
}

bool identifiesSpecialization(std::uint64_t id)
{
	const auto *skill = find_skill(id);

	return skill && skill->implied_traits != 0;
}

std::uint64_t hotSkill(std::uint64_t effect_id)
{
	const auto it = std::ranges::find(HOT_EFFECTS, effect_id, &HotEffect::effect_id);

	return it != HOT_EFFECTS.end() ? it->group : 0;
}

bool isNpcSkill(std::uint64_t skill_id)
{
	return std::binary_search(std::begin(NPC_SKILL_IDS), std::end(NPC_SKILL_IDS), skill_id);
}

bool isNonDamageEffect(std::uint64_t effect_id)
{
	return std::binary_search(std::begin(NON_DOT_EFFECT_IDS), std::end(NON_DOT_EFFECT_IDS), effect_id);
}

}
