#include "decode.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dps
{
namespace
{

constexpr std::size_t MAX_ENTITY_HEALTH_ENTRIES = 4096;
constexpr std::size_t MAX_PLAYER_ENTITIES = 4096;
constexpr std::size_t MAX_NPC_ENTITIES = 4096;
constexpr std::size_t MAX_HEALING_CASTERS = 4096;
constexpr std::size_t MAX_TIMING_EVENTS = 1024 * 1024;

} // namespace

void Decoder::reset_combat(double seconds)
{
	started = true;
	last_damage_seconds = seconds;
	targets.clear(); // per-combat: a past target's damage/HP/casters are never needed again
	timing_events = 0;
	current_target_id = 0;
	caster_healing.clear();
	pinned_target = 0;
}

CasterKey Decoder::caster_key(std::uint64_t entity_id) const
{
	const auto character = entity_to_char.find(entity_id);

	return {entity_id, character == entity_to_char.end() ? 0 : character->second};
}

void Decoder::remember_name(std::uint64_t char_id, std::string name)
{
	if (char_id == 0 || name.empty())
	{
		return;
	}

	if (char_to_name.size() >= 4096 && !char_to_name.contains(char_id))
	{
		throw std::runtime_error("Превышен лимит справочника игроков.");
	}

	char_to_name[char_id] = std::move(name);
}

void Decoder::remember_entity(std::uint64_t entity_id, std::uint64_t char_id)
{
	if (entity_id == 0 || char_id == 0)
	{
		return;
	}

	// Both indexes must describe the same pairs, including reused entity IDs.
	if (const auto old = char_to_entity.find(char_id); old != char_to_entity.end())
	{
		if (old->second == entity_id)
		{
			return;
		}

		entity_to_char.erase(old->second);
	}

	if (const auto owner = entity_to_char.find(entity_id); owner != entity_to_char.end() && owner->second != char_id)
	{
		char_to_entity.erase(owner->second);
	}

	entity_to_char[entity_id] = char_id;
	char_to_entity[char_id] = entity_id;
	entity_to_name.erase(entity_id);
	npc_entities.erase(entity_id);
	discard_player_target(entity_id);

	// Resolve healing collected before the profile without touching previous owners.
	auto healing = caster_healing.extract(CasterKey{entity_id, 0});

	if (!healing.empty())
	{
		healing.key().char_id = char_id;
		auto inserted = caster_healing.insert(std::move(healing));

		if (!inserted.inserted)
		{
			auto &total = inserted.position->second;
			const auto amount = inserted.node.mapped();

			if (total > std::numeric_limits<std::uint64_t>::max() - amount)
			{
				throw std::runtime_error("Переполнен счётчик лечения игрока.");
			}

			total += amount;
		}
	}

	// A character can be identified after their first hit. Keep the first
	// binding for that row even when the world reuses its old entity ID.
	for (auto &[id, target] : targets)
	{
		for (auto &mark : target.deaths)
		{
			if (mark.caster == CasterKey{entity_id, 0})
			{
				mark.caster.char_id = char_id;
			}
		}

		// If identified and unidentified rows merge, retain their earliest death.
		std::set<CasterKey> death_casters;
		std::erase_if(target.deaths, [&](const auto &mark) {
			return !death_casters.insert(mark.caster).second;
		});

		for (auto &[key, stat] : target.casters)
		{
			if (key.entity_id == entity_id && key.char_id && key.char_id != char_id)
			{
				stat.stopped = true;
			}
		}

		auto unknown = target.casters.extract(CasterKey{entity_id, 0});

		if (!unknown.empty())
		{
			for (auto &hit : target.hit_times)
			{
				if (hit.caster == CasterKey{entity_id, 0})
				{
					hit.caster.char_id = char_id;
				}
			}

			unknown.key().char_id = char_id;
			auto inserted = target.casters.insert(std::move(unknown));

			if (!inserted.inserted)
			{
				auto &existing = inserted.position->second;
				const auto &resolved = inserted.node.mapped();
				const auto damage = existing.damage + resolved.damage;
				const auto periodic_damage = existing.periodic_damage + resolved.periodic_damage;

				if (resolved.last_hit > existing.last_hit)
				{
					existing = resolved;
				}

				existing.damage = damage;
				existing.periodic_damage = periodic_damage;
			}
		}
	}
}

void Decoder::remember_player(std::uint64_t entity_id)
{
	if (npc_entities.contains(entity_id) || entity_to_char.contains(entity_id))
	{
		return;
	}

	if (player_entities.size() < MAX_PLAYER_ENTITIES)
	{
		player_entities.insert(entity_id);
	}

	discard_player_target(entity_id);
}

void Decoder::discard_player_target(std::uint64_t entity_id)
{
	const auto target = targets.find(entity_id);

	if (target == targets.end())
	{
		return;
	}

	timing_events -= target->second.hit_times.size();
	targets.erase(target);
	refresh_combat();
}

void Decoder::refresh_combat()
{
	if (targets.empty())
	{
		clear();
		return;
	}

	// An ordinary hit can precede positive identification as a player.
	const auto latest = std::max_element(targets.begin(), targets.end(), [](const auto &a, const auto &b) {
		return a.second.last_hit_seconds < b.second.last_hit_seconds;
	});
	last_damage_seconds = latest->second.last_hit_seconds;

	if (!targets.contains(current_target_id))
	{
		current_target_id = latest->first;
	}
}

void Decoder::remember_login_entity()
{
	// An existing roster or visibility binding takes precedence over login effects.
	if (login_char_id && login_entity_id && !char_to_entity.contains(login_char_id) && !entity_to_char.contains(login_entity_id))
	{
		remember_entity(login_entity_id, login_char_id);
	}
}

void Decoder::onMessage(std::uint16_t opcode, std::span<const std::uint8_t> body, double seconds)
{
	if (opcode == LOGIN_CHARACTER_TAG)
	{
		if (auto character = decodeLoginCharacter(body))
		{
			remember_name(character->char_id, std::move(character->name));

			if (!login_char_id)
			{
				login_char_id = character->char_id;
				remember_login_entity();
			}
		}

		return;
	}

	if (opcode == LOGIN_ENTITY_TAG)
	{
		if (!login_entity_id)
		{
			if (const auto entity = decodeLoginEntity(body))
			{
				login_entity_id = *entity;
				remember_login_entity();
			}
		}

		return;
	}

	if (opcode == NAME_TAG || opcode == ROSTER_TAG || opcode == ROSTER_TAG_ALT || opcode == ROSTER_UPDATE_TAG || opcode == ENTITY_PROFILE_TAG)
	{
		std::vector<ProtoField> fields;

		if (!parseProtobuf(body, fields))
		{
			return;
		}

		if (opcode == NAME_TAG)
		{
			// 0x7870 is a generic character profile, sent for other characters
			// too, so it only feeds the name directory (no self assumption).
			remember_profile(body);
		} else
		{
			const auto block_number = opcode == ROSTER_UPDATE_TAG ? 2u : 1u;

			for (const auto &field : fields)
			{
				if (field.number != block_number || field.wire != 2)
				{
					continue;
				}

				std::vector<ProtoField> block;

				if (!parseProtobuf(field.bytes, block))
				{
					continue;
				}

				for (const auto &member : block)
				{
					if (member.number == 1 && member.wire == 2)
					{
						remember_profile(member.bytes);
					}
				}
			}
		}

		return;
	}

	// A combat-entity name (0x446f) is the only captured source of monster/NPC
	// names, so it fills the target-name directory.
	if (opcode == ENTITY_NAME_TAG)
	{
		remember_entity_name(body);
		return;
	}

	if (opcode == NPC_SPAWN_TAG)
	{
		if (const auto entity = decodeNpcSpawn(body))
		{
			remember_npc(*entity);
		}

		return;
	}

	if (opcode == VISIBLE_TAG)
	{
		remember_visible(body);
		return;
	}

	if (opcode == ENTITY_STATS_TAG)
	{
		const auto hp = decodeEntityMaxHp(body);

		if (hp && (entity_max_hp.size() < MAX_ENTITY_HEALTH_ENTRIES || entity_max_hp.contains(hp->entity_id)))
		{
			entity_max_hp[hp->entity_id] = hp->max_hp;
		}

		if (const auto current = decodeEntityHp(body); current && current->hp == 0)
		{
			finish_target(current->entity_id);
		}

		return;
	}

	// A despawn means the entity left the world for any reason — a mob resetting,
	// a player running away, or a death. It is not a reliable death signal, so it
	// stops the removed caster and Q indicator; the death marker comes from the
	// killing blow (0x4a7f field 7) or the 0x6f52 record instead.
	if (opcode == DESPAWN_TAG)
	{
		if (const auto entity = decodeDespawn(body); entity && *entity)
		{
			stop_caster(*entity);

			if (const auto target = targets.find(*entity); target != targets.end())
			{
				target->second.q_attack = false;
				target->second.cast_end = 0.0;
			}
		}

		return;
	}

	// The death record can arrive without a final direct hit for the target.
	if (opcode == DEATH_TAG)
	{
		if (const auto death = decodeDeath(body); death && death->died)
		{
			stop_caster(death->entity_id);

			if (const auto target = targets.find(death->entity_id); target != targets.end())
			{
				finish_target(death->entity_id);
			} else
			{
				record_death(death->entity_id);
			}
		}

		return;
	}

	// Leaving the zone ends every tracked attacker at once: they are no longer
	// hitting our target, so their DPS must not keep diluting over the gap.
	if (opcode == ZONE_CHANGE_TAG)
	{
		if (isZoneTransition(body))
		{
			stop_all_casters();
		}

		return;
	}

	// Q presence follows the whole announced ability window. Ordinary attacks
	// may be interleaved with charging and must not shorten a timed Q indicator.
	if (opcode == CAST_TAG)
	{
		if (const auto cast = decodeCast(body))
		{
			if (const auto target = targets.find(cast->caster_id); target != targets.end() && (!target->second.has_hp || target->second.hp > 0))
			{
				auto &stat = target->second;

				if (cast->q_attack)
				{
					double end = cast->total_ms ? seconds + static_cast<double>(cast->total_ms) / 2000.0 : 0.0;

					// Overlapping announcements cannot cut short a previously announced window.
					if (stat.q_attack && stat.cast_end > seconds && end > 0.0)
					{
						end = std::max(stat.cast_end, end);
					}

					stat.cast_end = end;
					stat.q_attack = true;
				} else if (stat.cast_end == 0.0)
				{
					// With no announced duration, the next cast is the available end signal.
					stat.q_attack = false;
				}
			}
		}

		return;
	}

	// Periodic HP damage has its own record, independent of the lifecycle
	// messages that announce or refresh effects.
	if (opcode == DOT_TAG)
	{
		const auto dot = decodeDot(body);

		if (!dot)
		{
			return;
		}

		// A self-buff (caster == target) is not damage to an enemy.
		if (dot->caster_id == dot->target_id)
		{
			return;
		}

		if (entity_to_char.contains(dot->target_id) || player_entities.contains(dot->target_id) || npc_entities.contains(dot->caster_id))
		{
			return;
		}

		if (npc_entities.contains(dot->target_id))
		{
			remember_player(dot->caster_id);
		}

		apply_damage(dot->caster_id, dot->target_id, dot->damage, true, false, 0, seconds);
		return;
	}

	// Periodic heal tick (HoT): the mirror of 0x4a62. Like the direct heal path,
	// apply_heal skips self-heals (caster == target).
	if (opcode == HOT_TAG)
	{
		const auto hot = decodeHot(body);

		if (hot)
		{
			apply_heal(hot->caster_id, hot->target_id, hot->amount, seconds);
		}

		return;
	}

	// Direct heal: the mirror of 0x4a7f. Field 5 is the heal amount. Field 12 = 1
	// marks a heavy heal, but — like damage's field 19 — field 5 already includes
	// the doubling, so it is summed as-is (halved) with no extra factor.
	if (opcode == HEAL_TAG)
	{
		const auto heal = decodeHeal(body);

		if (heal)
		{
			apply_heal(heal->caster_id, heal->target_id, heal->amount, seconds);
		}

		return;
	}

	if (opcode != DIRECT_TAG)
	{
		return;
	}

	const auto event = decodeDirect(body);

	if (!event)
	{
		return;
	}

	// A killing blow (field 7) against a tracked player marks that player's death
	// on the followed target's HP bar. Falling reports the player as both source
	// and target, so this must precede the self-damage filter.
	if (event->killed)
	{
		const auto caster = caster_key(event->target_id);
		// An NPC may have reused the entity ID of a historical player row.
		const bool listed = !npc_entities.contains(event->target_id) && std::any_of(targets.begin(), targets.end(), [&](const auto &target) {
			return is_listed_caster(caster, target.second.casters);
		});

		if (listed || entity_to_char.contains(event->target_id) || player_entities.contains(event->target_id) || event->target_id == login_entity_id)
		{
			stop_caster(event->target_id);
			record_death(event->target_id);
			return;
		}
	}

	// A destructible world object (e.g. a buff table) drains its own HP as a
	// countdown timer: source and target are the same entity. It is not combat,
	// so it must not enter the target or caster lists.
	if (event->caster_id == event->target_id)
	{
		return;
	}

	if (npc_entities.contains(event->caster_id))
	{
		remember_player(event->target_id);
		return;
	}

	if (entity_to_char.contains(event->target_id) || player_entities.contains(event->target_id))
	{
		return;
	}

	const bool dead = event->killed || (event->has_target_hp && event->target_hp <= 1);

	if (event->damage)
	{
		if (npc_entities.contains(event->target_id))
		{
			remember_player(event->caster_id);
		}

		// Account for the final hit before freezing the target and selecting its successor.
		apply_damage(event->caster_id, event->target_id, event->damage, false, event->has_target_hp && !dead, event->target_hp, seconds);
	}

	if (dead)
	{
		finish_target(event->target_id);
	}
}

void Decoder::apply_damage(std::uint64_t caster_id, std::uint64_t target_id, std::uint64_t damage, bool periodic, bool has_target_hp, std::uint64_t target_hp, double seconds)
{
	// any accepted hit extends the same combat window, including hits on adds
	const double gap = seconds - last_damage_seconds;

	if (!started || gap >= COMBAT_CLEAR_SECONDS)
	{
		reset_combat(seconds);
	}

	if (targets.size() >= 256 && !targets.contains(target_id))
	{
		throw std::runtime_error("Слишком много целей в одном бою.");
	}

	if (timing_events >= MAX_TIMING_EVENTS)
	{
		throw std::runtime_error("Превышен лимит истории попаданий.");
	}

	const auto [target_entry, first_hit] = targets.try_emplace(target_id);
	auto &target = target_entry->second;

	if (damage > std::numeric_limits<std::uint64_t>::max() - target.damage)
	{
		throw std::runtime_error("Переполнен счётчик урона по цели.");
	}

	const auto key = caster_key(caster_id);

	if (target.casters.size() >= 256 && !target.casters.contains(key))
	{
		throw std::runtime_error("Слишком много участников боя.");
	}

	auto &stat = target.casters[key];
	target.hit_times.push_back({seconds, key});
	++timing_events;

	// The first hit anchors this target's clock even if another target was active.
	if (!first_hit)
	{
		target.active_seconds += std::min(seconds - target.last_hit_seconds, STALE_SECONDS);
	}

	last_damage_seconds = seconds;
	target.last_hit_seconds = seconds;
	target.damage += damage;

	if (has_target_hp)
	{
		target.has_hp = true;
		// Captured lethal hits report 1 HP even when the death record is absent.
		target.hp = target_hp == 1 ? 0 : target_hp;

		if (target.hp > target.highest_hp)
		{
			target.highest_hp = target.hp;
		}

		// A later hit above the cached cap means that cap is out of date.
		if (const auto max = entity_max_hp.find(target_id); max != entity_max_hp.end() && target.hp > max->second)
		{
			entity_max_hp.erase(max);
		}
	}

	// a fresh hit resumes a caster stopped by death or a zone transition
	stat.damage += damage;

	if (periodic)
	{
		stat.periodic_damage += damage;
	}

	stat.last_hit = seconds;
	stat.active_seconds = target.active_seconds;
	stat.stopped = false;

	// hold the current target across interleaved hits to avoid flicker
	if (current_target_id != target_id)
	{
		const auto current = targets.find(current_target_id);
		const bool held = current != targets.end() && (!current->second.has_hp || current->second.hp > 0) && seconds - current->second.last_hit_seconds < TARGET_HOLD_SECONDS;
		const bool alive = !target.has_hp || target.hp > 0;

		if (!held && alive)
		{
			current_target_id = target_id;
		}
	}
}

void Decoder::apply_heal(std::uint64_t caster_id, std::uint64_t target_id, std::uint64_t amount, double seconds)
{
	// Self-heals (lifesteal, potions, self-cast effects) are not counted: the
	// meter tracks healing dealt to other players only. Healing also only
	// accumulates inside an active combat; a heal before the first hit is
	// irrelevant and the next combat reset clears any such noise anyway.
	if (!started || seconds - last_damage_seconds >= COMBAT_CLEAR_SECONDS || amount == 0 || caster_id == target_id)
	{
		return;
	}

	const auto key = caster_key(caster_id);

	// Healing can arrive before a caster's first hit, outside the damage-row limits.
	if (caster_healing.size() >= MAX_HEALING_CASTERS && !caster_healing.contains(key))
	{
		throw std::runtime_error("Слишком много источников лечения.");
	}

	auto [entry, inserted] = caster_healing.try_emplace(key, amount);

	if (!inserted)
	{
		if (entry->second > std::numeric_limits<std::uint64_t>::max() - amount)
		{
			throw std::runtime_error("Переполнен счётчик лечения игрока.");
		}

		entry->second += amount;
	}
}

void Decoder::remember_profile(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return;
	}

	const auto *character = findField(fields, 1);
	const auto *name = findField(fields, 2);

	if (!character || character->wire != 0 || !character->varint || !name || name->wire != 2 || !plausibleName(name->bytes))
	{
		return;
	}

	remember_name(character->varint, std::string(name->bytes.begin(), name->bytes.end()));

	// The roster carries the entity ID explicitly; never infer it from ID ranges or timing.
	const auto *entity = findField(fields, 19);

	if (entity && entity->wire == 0 && entity->varint)
	{
		remember_entity(entity->varint, character->varint);
	}

	// name-only profiles must preserve the previously resolved role
	const auto *weapon_first = findField(fields, WEAPON_FIRST_FIELD);
	const auto *weapon_second = findField(fields, WEAPON_SECOND_FIELD);
	WeaponPair weapons;

	if (weapon_first && weapon_first->wire == 0)
	{
		weapons.first = weaponIdFromField(weapon_first->varint);
	}

	if (weapon_second && weapon_second->wire == 0)
	{
		weapons.second = weaponIdFromField(weapon_second->varint);
	}

	if (weapons.first || weapons.second)
	{
		char_to_weapons[character->varint] = weapons;
	}
}

void Decoder::remember_entity_name(std::span<const std::uint8_t> body)
{
	const auto entity = decodeEntityName(body);

	if (!entity)
	{
		return;
	}

	if (entity_to_name.size() >= 4096 && !entity_to_name.contains(entity->entity_id))
	{
		throw std::runtime_error("Превышен лимит справочника имён.");
	}

	remember_npc(entity->entity_id);
	entity_to_name[entity->entity_id] = entity->name;
}

void Decoder::remember_npc(std::uint64_t entity_id)
{
	if (npc_entities.contains(entity_id))
	{
		return;
	}

	if (npc_entities.size() >= MAX_NPC_ENTITIES)
	{
		throw std::runtime_error("Превышен лимит справочника NPC.");
	}

	npc_entities.insert(entity_id);
	player_entities.erase(entity_id);

	if (const auto owner = entity_to_char.find(entity_id); owner != entity_to_char.end())
	{
		char_to_entity.erase(owner->second);
		entity_to_char.erase(owner);
	}

	// Only unresolved rows can be reclassified. A named player's old row may
	// share an ID with this newly spawned NPC and must retain its contribution.
	for (auto target = targets.begin(); target != targets.end();)
	{
		auto &value = target->second;
		std::erase_if(value.deaths, [&](const auto &mark) {
			return mark.caster == CasterKey{entity_id, 0};
		});

		for (auto &[key, stat] : value.casters)
		{
			if (key.entity_id == entity_id)
			{
				stat.stopped = true;
			}
		}

		const auto caster = value.casters.find(CasterKey{entity_id, 0});

		if (caster != value.casters.end())
		{
			value.damage -= caster->second.damage;
			value.casters.erase(caster);
			timing_events -= std::erase_if(value.hit_times, [&](const auto &hit) {
				return hit.caster == CasterKey{entity_id, 0};
			});
			// Repeated reclassification must not retain each target's peak allocation.
			std::vector<HitTime>(value.hit_times).swap(value.hit_times);

			if (!value.casters.empty())
			{
				value.active_seconds = 0.0;
				value.last_hit_seconds = value.hit_times.front().seconds;

				for (const auto &hit : value.hit_times)
				{
					value.active_seconds += std::min(hit.seconds - value.last_hit_seconds, STALE_SECONDS);
					value.last_hit_seconds = hit.seconds;
					value.casters.at(hit.caster).active_seconds = value.active_seconds;
				}
			}
		}

		if (value.casters.empty())
		{
			target = targets.erase(target);
		} else
		{
			++target;
		}
	}

	refresh_combat();
}

void Decoder::remember_visible(std::span<const std::uint8_t> body)
{
	auto visible = decodeVisible(body);

	if (!visible)
	{
		return;
	}

	remember_name(visible->char_id, std::move(visible->name));
	remember_entity(visible->entity_id, visible->char_id);
}

void Decoder::finish_target(std::uint64_t entity_id)
{
	const auto dead = targets.find(entity_id);

	if (dead == targets.end() || (dead->second.has_hp && dead->second.hp == 0))
	{
		return;
	}

	dead->second.has_hp = true;
	dead->second.hp = 0;
	dead->second.cast_end = 0.0;
	dead->second.q_attack = false;

	if (pinned_target == entity_id)
	{
		pinned_target = 0;
	}

	if (current_target_id != entity_id)
	{
		return;
	}

	// Preserve dead targets for browsing, but follow the freshest living one
	// immediately, even if its last hit fell inside the one-second hold.
	auto latest = targets.end();

	for (auto target = targets.begin(); target != targets.end(); ++target)
	{
		if ((!target->second.has_hp || target->second.hp > 0) && (latest == targets.end() || target->second.last_hit_seconds > latest->second.last_hit_seconds))
		{
			latest = target;
		}
	}

	if (latest != targets.end())
	{
		current_target_id = latest->first;
	}
}

void Decoder::stop_caster(std::uint64_t entity_id)
{
	// A caster's death is target-independent: mark them stopped in every target
	// they contributed to, so the row greys out whichever target is followed.
	for (auto &[target, stat] : targets)
	{
		for (auto &[key, caster] : stat.casters)
		{
			if (key.entity_id == entity_id)
			{
				caster.stopped = true;
			}
		}
	}
}

void Decoder::stop_all_casters()
{
	for (auto &[target, stat] : targets)
	{
		stat.q_attack = false;
		stat.cast_end = 0.0;

		for (auto &[entity, caster] : stat.casters)
		{
			caster.stopped = true;
		}
	}
}

bool Decoder::is_listed_caster(const CasterKey &caster, const std::map<CasterKey, CasterStat> &damage_casters) const
{
	return damage_casters.contains(caster) || (caster_healing.contains(caster) && (caster.char_id || !npc_entities.contains(caster.entity_id)));
}

void Decoder::record_death(std::uint64_t entity_id)
{
	// Each target whose roster includes this player stores its own HP at death time.
	// A death can be announced twice (0x6f52 plus a 0x4a7f killing blow), so keep
	// one marker per player identity per target.
	const auto caster = caster_key(entity_id);

	for (auto &[target_id, target] : targets)
	{
		if (!target.has_hp || !is_listed_caster(caster, target.casters))
		{
			continue;
		}

		const bool exists = std::any_of(target.deaths.begin(), target.deaths.end(), [&](const auto &mark) {
			return mark.caster == caster;
		});

		if (!exists)
		{
			target.deaths.push_back({caster, target.hp});
		}
	}
}

void Decoder::clear()
{
	// keep the name directory so a reset does not require a fresh roster
	started = false;
	last_damage_seconds = 0.0;
	targets.clear();
	timing_events = 0;
	current_target_id = 0;
	caster_healing.clear();
	pinned_target = 0;
}

std::uint64_t Decoder::shown_target() const
{
	// A manual pin holds until it is cleared (reset / new combat) or its target
	// leaves the roster. It never auto-releases while another target is being
	// hit, so a stale target stays browsable with a greyed row.
	if (targets.contains(pinned_target))
	{
		return pinned_target;
	}

	return current_target_id;
}

void Decoder::cycle_target()
{
	if (targets.empty())
	{
		pinned_target = 0;
		return;
	}

	// Anchor on the currently displayed target, then move to the next one in
	// ascending entity-id order (the roster's map order), wrapping at the end.
	const std::uint64_t anchor = pinned_target && targets.contains(pinned_target) ? pinned_target : current_target_id;
	auto next = targets.find(anchor);

	if (next == targets.end())
	{
		next = targets.begin();
	} else
	{
		++next;

		if (next == targets.end())
		{
			next = targets.begin();
		}
	}

	pinned_target = next->first;
}

CombatSummary CombatSummary::damageView(bool include_periodic_damage) const
{
	CombatSummary result = *this;

	if (!include_periodic_damage)
	{
		for (auto &[key, stat] : result.casters)
		{
			result.total_damage -= stat.periodic_damage;
			stat.damage -= stat.periodic_damage;
			stat.periodic_damage = 0;
			stat.dps = static_cast<double>(stat.damage) / std::max(1.0, stat.active_seconds);
		}
	}

	return result;
}

CombatSummary Decoder::summary(double seconds, bool receiving) const
{
	CombatSummary result;
	result.target_count = targets.size();

	const auto shown_id = shown_target();
	const auto current = targets.find(shown_id);

	if (current != targets.end())
	{
		const auto &stat = current->second;
		result.target_id = shown_id;
		result.target_hp = stat.hp;
		result.has_target_hp = stat.has_hp;
		result.target_max_hp = stat.highest_hp;
		result.elapsed = stat.active_seconds;

		if (!stat.has_hp || stat.hp > 0)
		{
			result.elapsed += std::min(seconds - stat.last_hit_seconds, STALE_SECONDS);
		}

		if (const auto max = entity_max_hp.find(shown_id); max != entity_max_hp.end() && stat.hp <= max->second)
		{
			result.target_max_hp = max->second;
			result.target_max_hp_exact = true;
		}

		result.target_name = entity_to_name.contains(shown_id) ? entity_to_name.at(shown_id) : std::string{};

		// Share denominator is the damage dealt to this target, not the whole
		// combat across every target.
		result.total_damage = stat.damage;
		result.death_marks = stat.deaths;

		// The remaining ability time stays internal; no impact timing is inferred.
		const bool active_cast = stat.cast_end > 0.0 ? seconds < stat.cast_end : seconds - last_damage_seconds < COMBAT_CLEAR_SECONDS;

		if (receiving && stat.q_attack && active_cast)
		{
			result.target_q_attack = true;

			if (stat.cast_end)
			{
				result.target_cast_remaining = stat.cast_end - seconds;
			}
		}
	}

	if (!started)
	{
		return result;
	}

	const double quiet = seconds - last_damage_seconds;
	result.started = true;

	if (receiving && quiet >= STALE_SECONDS && quiet < COMBAT_CLEAR_SECONDS)
	{
		result.reset_countdown = static_cast<int>(std::ceil(COMBAT_CLEAR_SECONDS - quiet));
	}

	if (current != targets.end())
	{
		result.casters = current->second.casters;

		// Healing belongs to the whole combat, including players who never hit this target.
		for (const auto &[key, healing] : caster_healing)
		{
			// Keep historical player identities even if an NPC later reuses their entity ID.
			if (!key.char_id && npc_entities.contains(key.entity_id))
			{
				continue;
			}

			result.casters[key].healing = healing;
		}

		for (auto &[key, view] : result.casters)
		{
			if (const auto name = char_to_name.find(key.char_id); name != char_to_name.end())
			{
				result.caster_names.emplace(key, name->second);
			}

			const auto weapons = char_to_weapons.find(key.char_id);
			result.caster_weapons.emplace(key, weapons == char_to_weapons.end() ? WeaponPair{} : weapons->second);

			// DPS = damage over active time on this target up to this caster's last hit
			// (idle gaps excluded), so it freezes when they stop hitting.
			// A one-second minimum gives an isolated opening hit a defined DPS
			// and avoids spikes when several hits share a capture timestamp.
			view.dps = static_cast<double>(view.damage) / std::max(1.0, view.active_seconds);

			// A death/zone-leave stop greys the row right away; the time-based
			// window remains the fallback for a caster that simply stops hitting.
			view.stale = !receiving || view.stopped || view.damage == 0 || seconds - view.last_hit >= STALE_SECONDS;

			// Healing-share denominator: the sum of every listed caster's healing.
			// Saturating guard only matters if every row somehow hit uint64 max.
			if (view.healing > std::numeric_limits<std::uint64_t>::max() - result.total_healing)
			{
				result.total_healing = std::numeric_limits<std::uint64_t>::max();
			} else
			{
				result.total_healing += view.healing;
			}
		}
	}

	return result;
}

}
