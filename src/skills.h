#pragma once

#include <cstdint>

namespace dps
{

enum class DamageType
{
	UNKNOWN,
	MELEE,
	RANGED,
	MAGIC,
};

// Only for the skill breakdown. Cast and effect matching need the original ID.
struct SkillLabel
{
	const wchar_t *name;
	std::uint16_t icon;
};

std::uint64_t skillGroup(std::uint64_t id);
DamageType skillDamageType(std::uint64_t id);
SkillLabel skillLabel(std::uint64_t id, std::uint32_t traits = 0);
bool identifiesSpecialization(std::uint64_t id);
std::uint64_t hotSkill(std::uint64_t effect_id);
bool isNpcSkill(std::uint64_t skill_id);
bool isNonDamageEffect(std::uint64_t effect_id);

}
