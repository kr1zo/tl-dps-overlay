#include "decode.h"
#include "skills.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace dps
{
namespace
{

constexpr std::size_t MAX_ENTITY_HEALTH_ENTRIES = 4096;
constexpr std::size_t MAX_PLAYER_ENTITIES = 4096;
constexpr std::size_t MAX_INCOMING_HITS = 10;
constexpr std::size_t MAX_NPC_ENTITIES = 4096;
constexpr std::size_t MAX_HEALING_CASTERS = 4096;
constexpr std::size_t MAX_DEFENSE_CASTERS = 4096;
constexpr std::size_t MAX_Q_CASTS = 16;
constexpr std::size_t MAX_TARGETS = 99;
constexpr std::size_t MAX_TIMING_HITS = 1024 * 1024;
constexpr std::size_t MAX_HEALING_CLOCK_STARTS = 1024 * 1024;
constexpr std::size_t PARTY_SIZE = 6;
constexpr std::size_t RAID_SIZE = 2 * PARTY_SIZE;

// A known character can receive a new entity ID. Anonymous IDs remain separate.
CasterKey incoming_key(CasterKey caster)
{
	return caster.char_id ? CasterKey{0, caster.char_id} : caster;
}

double caster_seconds(const CasterStat &stat, double seconds)
{
	const double tail = stat.clock_running ? std::clamp(seconds - stat.clock_last_hit, 0.0, STALE_SECONDS) : 0.0;

	return stat.active_seconds + tail;
}

void advance_caster_clock(CasterStat &stat, double seconds)
{
	stat.active_seconds = caster_seconds(stat, seconds);
	stat.clock_last_hit = seconds;
	stat.clock_running = true;
}

void stop_caster_clock(CasterStat &stat, double seconds)
{
	stat.active_seconds = caster_seconds(stat, seconds);
	stat.clock_running = false;
}

double direct_hit_percent(const HitStats &stat, std::uint64_t count)
{
	const auto direct_hits = stat.hits - stat.periodic_hits;

	return direct_hits ? 100.0 * static_cast<double>(count) / static_cast<double>(direct_hits) : 0.0;
}

// HP loss accrues continuously, even between ticks. Keep the peak independent of tick scheduling.
std::uint64_t estimated_dot_peak(const DotRecovery::SkillEstimate &skill, std::uint64_t credited, double scale)
{
	const auto bounded = [credited](double value) {
		const double count = std::max(1.0, std::round(value));

		return count >= static_cast<double>(credited) ? credited : static_cast<std::uint64_t>(count);
	};
	const auto ticks = bounded(skill.periods);
	const auto minimum_peak = credited / ticks + (credited % ticks != 0);
	const auto maximum_peak = credited - ticks + 1;

	return std::clamp(bounded(skill.max_tick * scale), minimum_peak, maximum_peak);
}

SkillStat &skill_row(std::vector<SkillStat> &skills, std::uint64_t skill_id, SkillUse use)
{
	// Bound distinct IDs independently of the hit history. Preserve the sum
	// in the unknown row even if a future protocol changes the ID field.
	constexpr std::size_t MAX_SKILLS = 256;
	const auto find_skill = [&](std::uint64_t id) {
		return std::find_if(skills.begin(), skills.end(), [&](const auto &row) {
			return row.id == id;
		});
	};
	auto id = skillGroup(skill_id);
	auto found = find_skill(id);

	if (found == skills.end() && skills.size() >= MAX_SKILLS && id)
	{
		id = 0;
		found = find_skill(id);
	}

	auto &row = found != skills.end() ? *found : skills.emplace_back(SkillStat{id});
	auto &last = row.variant;

	// A continuation may omit the traits carried by the opening hit.
	if (use.order && !use.traits && use.id != id && !identifiesSpecialization(use.id))
	{
		use.order = 0;
	}

	// Unconfirmed stages and ticks can only fill an empty label.
	if (id && (!last.id || use.order > last.order))
	{
		last = use;
		last.id = use.id ? use.id : skill_id;
	}

	return row;
}

// The live directory can lose an old ID to another player or NPC before the
// character returns. Each combat table retains one named row per character.
auto previous_row(auto &rows, CasterKey current)
{
	return std::find_if(rows.begin(), rows.end(), [&](const auto &row) {
		return row.first.char_id == current.char_id && row.first != current;
	});
}

} // namespace

void CasterStat::addSkill(const SkillStat &skill)
{
	auto &row = skill_row(skills, skill.id, skill.variant);
	row.direct += skill.direct;
	row.periodic += skill.periodic;
	row.healing += skill.healing;
	row.attacks.mergeHits(skill.attacks);
	mergeHits(skill.attacks);
}

void HitStats::mergeHits(const HitStats &other)
{
	hits += other.hits;
	periodic_hits += other.periodic_hits;
	heavy_hits += other.heavy_hits;
	critical_hits += other.critical_hits;
	max_hit = std::max(max_hit, other.max_hit);
	estimated_hits += other.estimated_hits;
	estimated_max_hit = std::max(estimated_max_hit, other.estimated_max_hit);
}

std::uint64_t HitStats::hitCount() const
{
	return hits + estimated_hits;
}

std::uint64_t HitStats::peakHit() const
{
	return std::max(max_hit, estimated_max_hit);
}

double HitStats::heavyPercent() const
{
	return direct_hit_percent(*this, heavy_hits);
}

double HitStats::criticalPercent() const
{
	return direct_hit_percent(*this, critical_hits);
}

double Decoder::HealingStat::secondsAt(double combat_seconds) const
{
	return active_seconds + (clock_running ? std::max(0.0, combat_seconds - clock_started) : 0.0);
}

double Decoder::TargetClock::elapsed(double seconds) const
{
	const double tail = running ? std::clamp(seconds - last_hit_seconds, 0.0, STALE_SECONDS) : 0.0;

	return active_seconds + tail;
}

bool Decoder::TargetClock::older_than(const TargetClock &other) const
{
	if (last_hit_seconds == other.last_hit_seconds)
	{
		return last_hit_order < other.last_hit_order;
	}

	return last_hit_seconds < other.last_hit_seconds;
}

void Decoder::TargetClock::observe(const TimingEvent &event)
{
	if (event.kind == TimingKind::STOP)
	{
		// A single player's clock stopped, but the target is still alive.
		return;
	}

	active_seconds = elapsed(event.seconds);
	running = event.kind != TimingKind::TARGET_STOP && event.kind != TimingKind::LATE_HIT;

	if (event.kind != TimingKind::TARGET_STOP)
	{
		last_hit_seconds = event.seconds;
		last_hit_order = event.order;
	}
}

void Decoder::reset_combat(double seconds)
{
	// A first effect can arrive before combat starts. A wipe must not
	// carry an earlier attempt's cast IDs into the new one.
	if (started)
	{
		recent_effects.clear();
	}

	started = true;
	last_damage_seconds = seconds;
	targets.clear(); // per-combat: a past target's damage/HP/casters are never needed again
	timing_hits = 0;
	hit_order = 0;
	current_target_id = 0;
	reset_healing(seconds);
	dead_casters.clear();
	incoming_history.clear();
	incoming_order = 0;
	caster_defenses.clear();
	pinned_target = 0;
}

void Decoder::reset_healing(double seconds)
{
	caster_healing.clear();
	healing_timing.clear();
	healing_clock_starts = 0;
	healing_elapsed_seconds = 0.0;
	healing_clock_updated_at = seconds;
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

void Decoder::remember_entity(std::uint64_t entity_id, std::uint64_t char_id, double seconds)
{
	if (entity_id == 0 || char_id == 0)
	{
		return;
	}

	bool moving_self = false;

	// Both indexes must describe the same pairs, including reused entity IDs.
	if (const auto old = char_to_entity.find(char_id); old != char_to_entity.end())
	{
		if (old->second == entity_id)
		{
			return;
		}

		moving_self = local_player_entity == old->second;
		forget_player_entity(old->second);
		entity_to_char.erase(old->second);
	}

	if (const auto owner = entity_to_char.find(entity_id); owner != entity_to_char.end() && owner->second != char_id)
	{
		stop_caster(entity_id, seconds);
		forget_player_entity(entity_id);
		char_to_entity.erase(owner->second);
	}

	if (npc_entities.contains(entity_id))
	{
		// Effects from the former NPC must never become this player's DoT.
		forget_player_entity(entity_id);
	}

	entity_to_char[entity_id] = char_id;
	char_to_entity[char_id] = entity_id;

	if (moving_self)
	{
		local_player_entity = entity_id;
	}

	npc_entities.erase(entity_id);
	discard_target(entity_id);

	const CasterKey current{entity_id, char_id};
	const CasterKey anonymous{entity_id, 0};

	// Resolve a death together with its previously anonymous damage row.
	if (auto death = dead_casters.extract(anonymous); !death.empty())
	{
		dead_casters.try_emplace(current, death.mapped());
	}

	if (auto pending = incoming_history.extract(anonymous); !pending.empty())
	{
		auto &known = incoming_history[incoming_key(current)];
		auto &hits = pending.mapped();
		known.insert(known.end(), std::make_move_iterator(hits.begin()), std::make_move_iterator(hits.end()));
		std::ranges::sort(known, {}, &IncomingHit::order);

		if (known.size() > MAX_INCOMING_HITS)
		{
			known.erase(known.begin(), known.end() - MAX_INCOMING_HITS);
		}
	}

	if (auto defense = caster_defenses.extract(anonymous); !defense.empty())
	{
		defense.key().char_id = char_id;
		const auto existing = caster_defenses.find(defense.key());

		if (existing == caster_defenses.end() || existing->second.started <= defense.mapped().started)
		{
			caster_defenses.insert_or_assign(defense.key(), defense.mapped());
		}
	}

	resolve_healing(current, seconds);
	resolve_damage(current, seconds);
}

void Decoder::resolve_healing(CasterKey current, double seconds)
{
	const CasterKey anonymous{current.entity_id, 0};

	if (const auto previous = previous_row(caster_healing, current); previous != caster_healing.end())
	{
		stop_healing_clock(previous->first, seconds);
		auto prior = caster_healing.extract(previous);
		prior.key() = current;
		caster_healing.insert(std::move(prior));
	}

	auto healing = caster_healing.extract(anonymous);

	if (healing.empty())
	{
		return;
	}

	for (auto &event : healing_timing)
	{
		if (event.caster == anonymous)
		{
			event.caster = current;
		}
	}

	healing.key() = current;
	auto inserted = caster_healing.insert(std::move(healing));

	if (!inserted.inserted)
	{
		auto &total = inserted.position->second;
		const auto amount = inserted.node.mapped().amount;

		if (total.amount > std::numeric_limits<std::uint64_t>::max() - amount)
		{
			throw std::runtime_error("Переполнен счётчик лечения игрока.");
		}

		total.amount += amount;

		for (const auto &skill : inserted.node.mapped().skills)
		{
			skill_row(total.skills, skill.id, skill.variant).healing += skill.healing;
		}

		rebuild_healing_clock(current);
	}

	if (dead_casters.contains(current))
	{
		stop_healing_clock(current, seconds);
	}
}

void Decoder::resolve_damage(CasterKey current, double seconds)
{
	const CasterKey anonymous{current.entity_id, 0};

	for (auto &[id, target] : targets)
	{
		target.recovery.resolveSource(current);

		if (target.damage_sources.erase(anonymous))
		{
			target.damage_sources[current] = current;
		}

		for (auto &[source, row] : target.damage_sources)
		{
			if (source.char_id == current.char_id)
			{
				row = current;
			}
		}

		for (auto &mark : target.deaths)
		{
			if (mark.caster == anonymous || mark.caster.char_id == current.char_id)
			{
				mark.caster = current;
			}
		}

		auto unknown = target.casters.extract(anonymous);

		if (const auto previous = previous_row(target.casters, current); previous != target.casters.end())
		{
			// A late profile must not stop hits already observed under the new ID.
			if (unknown.empty())
			{
				record_clock_stop(id, previous->first, seconds);
				previous->second.stopped = true;
			}

			auto prior = target.casters.extract(previous);
			prior.key() = current;
			target.casters.insert(std::move(prior));
		}

		if (unknown.empty())
		{
			continue;
		}

		for (auto &hit : target.timing)
		{
			if (hit.caster == anonymous)
			{
				hit.caster = current;
			}
		}

		unknown.key() = current;
		auto inserted = target.casters.insert(std::move(unknown));

		if (!inserted.inserted)
		{
			auto &existing = inserted.position->second;
			auto &resolved = inserted.node.mapped();
			const auto damage = existing.damage + resolved.damage;
			const auto periodic_damage = existing.periodic_damage + resolved.periodic_damage;

			if (resolved.last_hit >= existing.last_hit)
			{
				std::swap(existing, resolved);
			}

			if (resolved.max_hit > existing.max_hit)
			{
				existing.record_seconds = resolved.record_seconds;
			}

			for (const auto &skill : resolved.skills)
			{
				existing.addSkill(skill);
			}

			existing.damage = damage;
			existing.periodic_damage = periodic_damage;
			rebuild_caster_clock(id, current);

			if (existing.stopped || dead_casters.contains(current))
			{
				record_clock_stop(id, current, seconds);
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

	discard_target(entity_id);
}

void Decoder::discard_target(std::uint64_t entity_id)
{
	const auto target = targets.find(entity_id);

	if (target == targets.end())
	{
		return;
	}

	for (const auto &[key, caster] : target->second.casters)
	{
		timing_hits -= caster.hits;
	}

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

	// A later encounter with the same ID must not restore a discarded manual pin.
	if (!targets.contains(pinned_target))
	{
		pinned_target = 0;
	}

	const auto latest = std::max_element(targets.begin(), targets.end(), [](const auto &a, const auto &b) {
		return a.second.clock.older_than(b.second.clock);
	});
	last_damage_seconds = latest->second.clock.last_hit_seconds;

	if (!targets.contains(current_target_id))
	{
		current_target_id = latest->first;
	}
}

void Decoder::remember_login_entity(double seconds)
{
	// An existing roster or visibility binding takes precedence over login effects.
	if (login_char_id && login_entity_id && !char_to_entity.contains(login_char_id) && !entity_to_char.contains(login_entity_id))
	{
		remember_entity(login_entity_id, login_char_id, seconds);
	}
}

void Decoder::remember_charge(std::uint64_t entity_id, Charge charge)
{
	if (charge == Charge::UNKNOWN)
	{
		entity_charges.erase(entity_id);
	} else if (entity_charges.size() < MAX_PLAYER_ENTITIES || entity_charges.contains(entity_id))
	{
		entity_charges[entity_id] = charge;
	}
}

void Decoder::forget_player_entity(std::uint64_t entity_id)
{
	entity_charges.erase(entity_id);

	if (entity_to_char.contains(entity_id))
	{
		const auto key = caster_key(entity_id);
		dead_casters.erase(key);
		caster_defenses.erase(key);

		std::erase_if(recent_effects, [&](const RecentEffect &effect) {
			return effect.event.caster_id == entity_id;
		});
	}

	for (auto &[id, target] : targets)
	{
		target.recovery.forgetSource(entity_id);
	}

	if (local_player_entity == entity_id)
	{
		local_player_entity = 0;
	}
}

Charge Decoder::caster_charge(const CasterKey &key) const
{
	if (key != caster_key(key.entity_id))
	{
		return Charge::UNKNOWN;
	}

	if (const auto charge = entity_charges.find(key.entity_id); charge != entity_charges.end())
	{
		return charge->second;
	}

	return key.entity_id == local_player_entity ? local_charge : Charge::UNKNOWN;
}

void Decoder::update_party(std::uint64_t id, bool replace)
{
	if (replace || (party_id && party_id != id))
	{
		party_members.clear();
		raid_members.clear();
	}

	party_id = id;
}

void Decoder::remember_member(std::uint64_t char_id, bool raid)
{
	auto &members = raid ? raid_members : party_members;
	const auto limit = raid ? RAID_SIZE : PARTY_SIZE;

	// A new ID beyond capacity means we missed a departure. Rebuild from evidence.
	if (members.size() == limit && !members.contains(char_id))
	{
		members.clear();
	}

	members.insert(char_id);
}

Affiliation Decoder::affiliation(const CasterKey &key) const
{
	const bool self = local_player_entity ? key.entity_id == local_player_entity : key.char_id && key.char_id == party_creator_char_id;

	if (self && key == caster_key(key.entity_id))
	{
		return Affiliation::SELF;
	}

	if (party_members.contains(key.char_id))
	{
		return Affiliation::PARTY;
	}

	// The raid stream also carries our own party, sometimes before its roster.
	if (party_members.size() == PARTY_SIZE && raid_members.contains(key.char_id))
	{
		return Affiliation::RAID;
	}

	return Affiliation::UNKNOWN;
}

std::uint64_t Decoder::tick_cast_skill(const DotEvent &tick, double seconds) const
{
	if (!tick.cast_id || !tick.effect_id)
	{
		return 0;
	}

	std::uint64_t skill = 0;

	for (auto it = recent_effects.rbegin(); it != recent_effects.rend(); ++it)
	{
		if (seconds - it->seconds >= COMBAT_CLEAR_SECONDS)
		{
			break;
		}

		const auto &event = it->event;

		if (event.target_id == tick.target_id && event.caster_id == tick.caster_id && event.cast_id == tick.cast_id && event.effect_id == tick.effect_id)
		{
			if (skill && skill != event.skill_id)
			{
				return 0;
			}

			skill = event.skill_id;
		}
	}

	return skill;
}

void Decoder::onMessage(std::uint16_t opcode, std::span<const std::uint8_t> body, double seconds)
{
	// Mid-session capture can miss login. Only pair adjacent messages in one capture timestamp.
	const bool follows_item_use = single_item_use == seconds;
	single_item_use.reset();

	if (opcode == ITEM_USE_TAG)
	{
		const auto use = decodeItemUse(body);

		if (use == ItemUse::LAST_CHARGE)
		{
			local_charge = Charge::UNEQUIPPED;
		}

		if (use != ItemUse::OTHER)
		{
			single_item_use = seconds;
		}

		return;
	}

	if (opcode == LOCAL_STATS_TAG || opcode == LOCAL_EQUIPMENT_TAG || opcode == LOCAL_UNEQUIP_TAG || opcode == LOCAL_INVENTORY_TAG)
	{
		if (const auto charge = decodeLocalCharge(opcode, body))
		{
			local_charge = *charge;
		}

		return;
	}

	if (opcode == LOGIN_CHARACTER_TAG)
	{
		if (auto character = decodeLoginCharacter(body))
		{
			remember_name(character->char_id, std::move(character->name));

			if (!login_char_id)
			{
				login_char_id = character->char_id;
				remember_login_entity(seconds);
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
				// A standalone 0x746b may describe another character mid-session.
				local_player_entity = *entity;
				remember_login_entity(seconds);
			}
		}

		return;
	}

	const bool party_status = opcode == PARTY_HP_TAG || opcode == PARTY_MP_TAG;
	const bool raid_status = opcode == RAID_HP_TAG || opcode == RAID_MP_TAG || opcode == RAID_STATUS_TAG;

	if (party_status || raid_status || opcode == PARTY_CREATED_TAG)
	{
		std::vector<ProtoField> fields;

		if (!parseProtobuf(body, fields))
		{
			return;
		}

		const auto *id = findField(fields, opcode == PARTY_CREATED_TAG ? 2 : 1);

		if (!id || id->wire != 0 || !id->varint)
		{
			return;
		}

		if (opcode == PARTY_CREATED_TAG)
		{
			created_party_id = id->varint;
		} else
		{
			remember_member(id->varint, raid_status);
		}

		return;
	}

	if (opcode == NAME_TAG)
	{
		remember_profile(body, seconds, opcode);
		return;
	}

	if (opcode == ROSTER_TAG || opcode == ROSTER_TAG_ALT || opcode == PARTY_JOIN_TAG || opcode == ROSTER_UPDATE_TAG || opcode == ENTITY_PROFILE_TAG)
	{
		remember_roster(opcode, body, seconds);
		return;
	}

	if (opcode == NPC_DIALOGUE_TAG)
	{
		if (const auto speaker = decodeNpcSpeaker(body))
		{
			remember_npc(*speaker, seconds, {NpcKind::CREATURE});
		}

		return;
	}

	if (opcode == OBJECT_STATE_TAG)
	{
		const auto mechanism = decodeMechanism(body);

		if (mechanism && !entity_to_char.contains(mechanism->entity_id) && mechanism->entity_id != login_entity_id && mechanism->entity_id != local_player_entity)
		{
			remember_npc(mechanism->entity_id, seconds, {NpcKind::MECHANISM, 0, mechanismName(mechanism->state)});
		}

		return;
	}

	if (opcode == NPC_SPAWN_TAG)
	{
		if (const auto spawn = decodeNpcSpawn(body))
		{
			remember_npc(spawn->entity_id, seconds, {NpcKind::CREATURE, spawn->template_id});
		}

		return;
	}

	if (opcode == VISIBLE_TAG)
	{
		remember_visible(body, seconds);
		return;
	}

	if (opcode == ENTITY_STATS_TAG)
	{
		const auto stats = decodeEntityStats(body);

		if (!stats)
		{
			return;
		}

		if (stats->charge)
		{
			remember_charge(stats->entity_id, *stats->charge);
		}

		if (stats->max_hp && (entity_max_hp.size() < MAX_ENTITY_HEALTH_ENTRIES || entity_max_hp.contains(stats->entity_id)))
		{
			entity_max_hp[stats->entity_id] = *stats->max_hp;
		}

		if (!stats->hp)
		{
			return;
		}

		if (*stats->hp == 0)
		{
			finish_target(stats->entity_id, seconds);
			return;
		}

		const auto target = targets.find(stats->entity_id);

		if (target == targets.end() || seconds - last_damage_seconds >= COMBAT_CLEAR_SECONDS)
		{
			return;
		}

		// An attribute refresh alone cannot reopen a dead target.
		if (!target->second.has_hp || target->second.hp > 0)
		{
			target->second.recovery.observe(*stats->hp, 0, seconds, stats->loss_rate);
			update_target_hp(stats->entity_id, target->second, *stats->hp);
		}

		return;
	}

	// A kill report can arrive without a direct hit.
	if (opcode == KILL_REPORT_TAG)
	{
		if (const auto report = decodeKillReport(body))
		{
			if (npc_entities.contains(report->victim))
			{
				finish_target(report->victim, seconds);
			} else if (report->player)
			{
				record_death(report->victim, seconds);
			}
		}

		return;
	}

	// A despawn means the entity left the world for any reason — a mob resetting,
	// a player running away, or a death. It is not a reliable death signal, so it
	// stops the removed caster and Q indicator; the death marker comes from the
	// killing blow (0x4a7f field 7) or a player kill report (0x6f55).
	if (opcode == DESPAWN_TAG)
	{
		if (const auto entity = decodeDespawn(body); entity && *entity)
		{
			stop_caster(*entity, seconds);

			if (const auto target = targets.find(*entity); target != targets.end())
			{
				target->second.recovery.interrupt();
				target->second.q_attack = false;
				target->second.cast_end = 0.0;
				target->second.q_casts.clear();
			}
		}

		return;
	}

	// In test11 a player retains full HP across an empty state. It cannot prove a kill.
	if (opcode == DEATH_TAG)
	{
		if (const auto death = decodeDeath(body); death)
		{
			if (death->respawned)
			{
				if (const auto caster = dead_casters.find(caster_key(death->entity_id)); caster != dead_casters.end())
				{
					caster->second = true;
				}

				return;
			}

			stop_caster(death->entity_id, seconds);
			finish_target(death->entity_id, seconds);
		}

		return;
	}

	// Leaving the zone ends every tracked attacker at once: they are no longer
	// hitting our target, so their DPS must not keep diluting over the gap.
	if (opcode == ZONE_CHANGE_TAG)
	{
		if (isZoneTransition(body))
		{
			local_player_entity = 0;
			created_party_id = 0;
			party_creator_char_id = 0;
			update_party(0, true);
			interruptRecovery();
			stop_all_casters(seconds);
		}

		return;
	}

	// Q presence follows the whole announced ability window. Ordinary attacks
	// may be interleaved with charging and must not shorten a timed Q indicator.
	if (opcode == CAST_TAG)
	{
		if (const auto cast = decodeCast(body))
		{
			if (cast->player_action)
			{
				if (follows_item_use && !local_player_entity)
				{
					local_player_entity = cast->caster_id;
				}

				remember_player(cast->caster_id);
			}

			observe_defense_cast(*cast, seconds);

			// A new action is evidence of revival; only a subsequent direct hit
			// can resume a stopped damage row. Old projectiles cannot do that.
			if (const auto caster = dead_casters.find(caster_key(cast->caster_id)); caster != dead_casters.end())
			{
				caster->second = true;
			}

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

					if (cast->cast_id)
					{
						// Bound visual history even if a server sends overlapping/untimed casts.
						if (stat.q_casts.size() >= MAX_Q_CASTS && !stat.q_casts.contains(cast->cast_id))
						{
							const auto oldest = std::min_element(stat.q_casts.begin(), stat.q_casts.end(), [](const auto &a, const auto &b) {
								return a.second.started < b.second.started;
							});
							stat.q_casts.erase(oldest);
						}

						stat.q_casts[cast->cast_id] = {cast->skill_id, seconds};
					}
				} else
				{
					// Reuse of a cast number by an ordinary attack cannot retain Q status.
					stat.q_casts.erase(cast->cast_id);

					if (stat.cast_end == 0.0)
					{
						// With no announced duration, the next cast is the available end signal.
						stat.q_attack = false;
					}
				}
			}
		}

		return;
	}

	if (opcode == EFFECT_ADD_TAG || opcode == EFFECT_UPDATE_TAG || opcode == EFFECT_REMOVE_TAG)
	{
		if (const auto effect = decodeEffect(opcode, body))
		{
			if (effect->cast_id && effect->skill_id && effect->caster_id != effect->target_id && !npc_entities.contains(effect->caster_id))
			{
				// Bound the lookup even during large fights with frequent refreshes.
				constexpr std::size_t MAX_RECENT_EFFECTS = 8192;

				if (recent_effects.size() >= MAX_RECENT_EFFECTS)
				{
					recent_effects.pop_front();
				}

				recent_effects.push_back({*effect, seconds});
			}

			const auto target = targets.find(effect->target_id);

			if (target != targets.end())
			{
				target->second.recovery.effect(*effect, caster_key(effect->caster_id), opcode == EFFECT_REMOVE_TAG, seconds);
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

		if (is_player_victim(dot->target_id))
		{
			record_incoming(dot->target_id, {.damage = dot->damage, .attacker_id = dot->caster_id}, dot->skill_id, seconds);
		}

		if (entity_to_char.contains(dot->target_id) || player_entities.contains(dot->target_id) || npc_entities.contains(dot->caster_id))
		{
			return;
		}

		const auto caster = caster_key(dot->caster_id);
		const auto target = targets.find(dot->target_id);
		const auto cast_skill = tick_cast_skill(*dot, seconds);
		const auto skill = dot->skill_id ? dot->skill_id : cast_skill;

		if (isNpcSkill(skill))
		{
			return;
		}

		if (target != targets.end())
		{
			// A delayed tick can outlive the entity-to-character binding.
			// After ID reuse require a matching cast seen under the current owner.
			const auto &rows = target->second.damage_sources;
			const auto first = rows.lower_bound({caster.entity_id, 0});
			const auto last = rows.upper_bound({caster.entity_id, std::numeric_limits<std::uint64_t>::max()});
			const bool reused = std::any_of(first, last, [&](const auto &row) {
				return row.first != caster;
			});

			if (reused && (!cast_skill || cast_skill != skill))
			{
				return;
			}
		}

		if (npc_entities.contains(dot->target_id))
		{
			remember_player(dot->caster_id);
		}

		const SkillUse use{skill, identifiesSpecialization(dot->skill_id) ? ++skill_order : 0};
		apply_damage(dot->caster_id, dot->target_id, dot->damage, {.skill = use, .periodic = true}, false, 0, seconds);
		targets.at(dot->target_id).recovery.tick(*dot, caster);
		return;
	}

	// Periodic heal tick (HoT): the mirror of 0x4a62. Like the direct heal path,
	// apply_heal skips self-heals (caster == target).
	if (opcode == HOT_TAG)
	{
		const auto hot = decodeHot(body);

		if (hot)
		{
			apply_heal(*hot, seconds, true);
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
			apply_heal(*heal, seconds, false);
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

	observe_defense_result(*event, seconds);
	const IncomingHit hit{.damage = event->damage, .killing_blow = event->killed, .falling = event->falling, .attacker_id = event->caster_id};
	const bool player_victim = is_player_victim(event->target_id);

	if (player_victim)
	{
		record_incoming(event->target_id, hit, event->skill_id, seconds);

		// PvP deaths still belong on the HP bar.
		if (event->killed)
		{
			record_death(event->target_id, seconds);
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

	const bool dead = event->killed || (event->has_target_hp && event->target_hp == 0);
	const auto source = npc_entities.find(event->caster_id);
	// A capture may start after the spawn. The skill identifies this hit only.
	const bool npc_source = source != npc_entities.end() || isNpcSkill(event->skill_id);

	// Mechanisms can hit unclassified monsters. Their victims are not player evidence.
	if (source != npc_entities.end() && source->second.kind == NpcKind::CREATURE && !npc_entities.contains(event->target_id))
	{
		// A hit on an unclassified entity can identify a player. Preserve
		// the existing exceptions for a tracked kill or a target left at 1 HP.
		const bool at_floor = event->has_target_hp && event->target_hp == 1;

		if (!targets.contains(event->target_id) || (!dead && !at_floor))
		{
			remember_player(event->target_id);

			if (!player_victim)
			{
				record_incoming(event->target_id, hit, event->skill_id, seconds);
			}

			return;
		}
	}

	if (entity_to_char.contains(event->target_id) || player_entities.contains(event->target_id))
	{
		return;
	}

	if (!npc_source && event->damage)
	{
		if (npc_entities.contains(event->target_id))
		{
			remember_player(event->caster_id);
		}

		// Account for the final hit before freezing the target and selecting its successor.
		const SkillUse use{event->skill_id, ++skill_order, event->skill_traits};
		const HitFlags flags{.skill = use, .heavy = event->heavy, .critical = event->isCritical()};
		apply_damage(event->caster_id, event->target_id, event->damage, flags, event->has_target_hp && !dead, event->target_hp, seconds);
	}

	if (auto target = targets.find(event->target_id); target != targets.end())
	{
		// NPC hits change HP without adding player damage or extending clocks.
		auto &stat = target->second;

		if (stat.has_hp && !stat.hp)
		{
			return;
		}

		if (npc_source && event->has_target_hp && !dead)
		{
			update_target_hp(event->target_id, stat, event->target_hp);
		}

		// HP reflects passed damage, not the full hit absorbed by a shield.
		auto &recovery = stat.recovery;

		if (event->has_target_hp && event->has_passed_damage)
		{
			recovery.observe(event->target_hp, event->passed_damage, seconds);
		} else if (!dead)
		{
			recovery.interrupt();

			if (event->has_target_hp)
			{
				recovery.observe(event->target_hp, 0, seconds);
			}
		}
	}

	if (dead)
	{
		finish_target(event->target_id, seconds);
	}
}

void Decoder::apply_damage(std::uint64_t caster_id, std::uint64_t target_id, std::uint64_t damage, HitFlags flags, bool has_target_hp, std::uint64_t target_hp, double seconds)
{
	// Compare the first known HP after a pause with the retained result.
	// DoT may arrive before that direct hit, so preserve the check across it.
	if (const auto previous = targets.find(target_id); previous != targets.end())
	{
		auto &target = previous->second;

		// A living dummy can stay at 1 HP. Late hits on a confirmed kill report 1 too.
		if (has_target_hp && target_hp == 1 && target.has_hp && target.hp == 0 && seconds - last_damage_seconds < COMBAT_CLEAR_SECONDS)
		{
			has_target_hp = false;
		}

		if (seconds - target.clock.last_hit_seconds >= STALE_SECONDS)
		{
			target.awaiting_hp = true;
			target.combat_was_idle = target.combat_was_idle || seconds - last_damage_seconds >= STALE_SECONDS;
		}

		if (target.awaiting_hp && has_target_hp)
		{
			// Healing any target cannot erase a concurrent fight elsewhere.
			if (target.combat_was_idle && target.last_hit_hp && target_hp > *target.last_hit_hp)
			{
				reset_combat(seconds);
			} else
			{
				target.awaiting_hp = false;
				target.combat_was_idle = false;
			}
		}
	}

	// any accepted hit extends the same combat window, including hits on adds
	const double gap = seconds - last_damage_seconds;
	const bool new_target_after_idle = started && gap >= STALE_SECONDS && gap < COMBAT_CLEAR_SECONDS && !targets.contains(target_id);

	if (!started || gap >= COMBAT_CLEAR_SECONDS)
	{
		reset_combat(seconds);
	}

	if (targets.size() >= MAX_TARGETS && !targets.contains(target_id))
	{
		const auto oldest = std::min_element(targets.begin(), targets.end(), [this](const auto &a, const auto &b) {
			const bool a_ranked = is_ranked_target(a.first);
			const bool b_ranked = is_ranked_target(b.first);

			if (a_ranked != b_ranked)
			{
				return !a_ranked;
			}

			// An area attack can hit many targets with exactly the same timestamp.
			return a.second.clock.older_than(b.second.clock);
		});
		discard_target(oldest->first);
	}

	if (timing_hits >= MAX_TIMING_HITS)
	{
		throw std::runtime_error("Превышен лимит истории попаданий.");
	}

	auto &target = targets[target_id];

	if (damage > std::numeric_limits<std::uint64_t>::max() - target.damage)
	{
		throw std::runtime_error("Переполнен счётчик урона по цели.");
	}

	const auto key = caster_key(caster_id);

	if (target.damage_sources.size() >= 256 && !target.damage_sources.contains(key))
	{
		throw std::runtime_error("Слишком много участников боя.");
	}

	target.damage_sources.try_emplace(key, key);
	auto &stat = target.casters[key];
	const auto death = dead_casters.find(key);
	const bool resumed = !flags.periodic && death != dead_casters.end() && death->second;
	const bool inactive = death != dead_casters.end() && !resumed;
	const bool target_alive = !target.has_hp || target.hp > 0 || has_target_hp;
	auto kind = inactive ? TimingKind::INACTIVE_HIT : TimingKind::HIT;

	if (!target_alive)
	{
		kind = TimingKind::LATE_HIT;
	}

	if (seconds != last_damage_seconds)
	{
		hit_order = 0;
	}

	target.timing.push_back({seconds, key, kind, ++hit_order});
	target.clock.observe(target.timing.back());
	++timing_hits;

	if (new_target_after_idle)
	{
		reset_healing(seconds);
	}

	// Close the previous global activity window before this hit extends it.
	healing_elapsed_seconds = healing_combat_seconds(seconds);
	healing_clock_updated_at = seconds;
	last_damage_seconds = seconds;
	target.damage += damage;

	if (has_target_hp)
	{
		target.last_hit_hp = target_hp;
		update_target_hp(target_id, target, target_hp);
	}

	// A death needs revival evidence before a direct hit can resume the row.
	stat.damage += damage;

	if (stat.max_hit > 0 && damage > stat.max_hit)
	{
		stat.record_seconds = seconds;
	}

	const HitStats hit{.hits = 1, .periodic_hits = flags.periodic, .heavy_hits = flags.heavy, .critical_hits = flags.critical, .max_hit = damage};
	stat.addSkill({.id = flags.skill.id, .direct = flags.periodic ? 0 : damage, .periodic = flags.periodic ? damage : 0, .attacks = hit, .variant = flags.skill});

	if (flags.periodic)
	{
		stat.periodic_damage += damage;
	}

	if (resumed)
	{
		dead_casters.erase(death);
	}

	if (kind == TimingKind::HIT)
	{
		advance_caster_clock(stat, seconds);
	}

	stat.last_hit = seconds;
	stat.stopped = inactive;

	// hold the current target across interleaved hits to avoid flicker
	if (current_target_id != target_id)
	{
		const auto current = targets.find(current_target_id);
		const bool held = current != targets.end() && (!current->second.has_hp || current->second.hp > 0) && seconds - current->second.clock.last_hit_seconds < TARGET_HOLD_SECONDS;
		const bool alive = !target.has_hp || target.hp > 0;

		if (!held && alive)
		{
			current_target_id = target_id;
		}
	}
}

void Decoder::apply_heal(const HealEvent &heal, double seconds, bool periodic)
{
	// Even a self-heal can refill a dummy between two damage observations.
	if (auto target = targets.find(heal.target_id); target != targets.end())
	{
		target->second.recovery.interrupt();
	}

	// Self-heals (lifesteal, potions, self-cast effects) are not counted: the
	// meter tracks healing dealt to other players only. Healing also only
	// accumulates inside an active combat; a heal before the first hit is
	// irrelevant and the next combat reset clears any such noise anyway.
	if (!started || seconds - last_damage_seconds >= COMBAT_CLEAR_SECONDS || !heal.amount || heal.caster_id == heal.target_id || npc_entities.contains(heal.caster_id))
	{
		return;
	}

	const auto key = caster_key(heal.caster_id);

	// Healing can arrive before a caster's first hit, outside the damage-row limits.
	if (caster_healing.size() >= MAX_HEALING_CASTERS && !caster_healing.contains(key))
	{
		throw std::runtime_error("Слишком много источников лечения.");
	}

	auto &stat = caster_healing[key];

	if (stat.amount > std::numeric_limits<std::uint64_t>::max() - heal.amount)
	{
		throw std::runtime_error("Переполнен счётчик лечения игрока.");
	}

	const auto death = dead_casters.find(key);
	// Healing can resume after revival evidence without changing damage-row revival rules.
	const bool revived = death != dead_casters.end() && death->second && (!periodic || stat.clock_running);
	const bool active = death == dead_casters.end() || revived;

	if (active)
	{
		start_healing_clock(key, seconds);
	}

	const auto skill = periodic && !heal.skill_id ? hotSkill(heal.effect_id) : heal.skill_id;
	const bool confirmed = !periodic || identifiesSpecialization(heal.skill_id);
	const SkillUse use{skill, confirmed ? ++skill_order : 0, heal.skill_traits};
	skill_row(stat.skills, skill, use).healing += heal.amount;
	stat.amount += heal.amount;
}

void Decoder::remember_roster(std::uint16_t opcode, std::span<const std::uint8_t> body, double seconds)
{
	const auto roster = decodeRoster(opcode, body);

	if (roster.profiles.empty())
	{
		return;
	}

	const bool full = opcode == ROSTER_TAG_ALT;
	const bool created_here = full && created_party_id && roster.party_id == created_party_id;

	if (roster.party_id)
	{
		created_party_id = 0;
		update_party(roster.party_id, full);
	}

	for (const auto profile : roster.profiles)
	{
		remember_profile(profile, seconds, opcode);
	}

	// A leader is not necessarily us. Only trust the matching single-member creation.
	if (created_here && roster.profiles.size() == 1 && party_members.contains(roster.leader_id))
	{
		party_creator_char_id = roster.leader_id;
	}
}

void Decoder::remember_profile(std::span<const std::uint8_t> body, double seconds, std::uint16_t opcode)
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

	if (opcode != NAME_TAG)
	{
		remember_member(character->varint, opcode == ENTITY_PROFILE_TAG);
	}

	// The roster carries the entity ID explicitly; never infer it from ID ranges or timing.
	const auto *entity = findField(fields, 19);

	if (entity && entity->wire == 0 && entity->varint)
	{
		remember_entity(entity->varint, character->varint, seconds);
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

void Decoder::remember_npc(std::uint64_t entity_id, double seconds, NpcInfo npc)
{
	if (const auto known = npc_entities.find(entity_id); known != npc_entities.end())
	{
		// A later spawn can resolve a speaker or reuse the ID. Dialogue must not erase the template.
		if (npc.template_id || npc.kind == NpcKind::MECHANISM)
		{
			known->second.template_id = npc.template_id;
			known->second.mechanism_name = npc.mechanism_name;
		}

		return;
	}

	if (npc_entities.size() >= MAX_NPC_ENTITIES)
	{
		throw std::runtime_error("Превышен лимит справочника NPC.");
	}

	npc_entities.emplace(entity_id, npc);
	forget_player_entity(entity_id);
	player_entities.erase(entity_id);
	const CasterKey anonymous{entity_id, 0};
	dead_casters.erase(anonymous);
	incoming_history.erase(anonymous);
	caster_defenses.erase(anonymous);

	// Hiding the row alone lets a later player profile inherit the NPC's heals and HPS clock.
	if (caster_healing.erase(anonymous))
	{
		std::erase_if(healing_timing, [&](const auto &event) {
			if (event.caster != anonymous)
			{
				return false;
			}

			if (event.kind == TimingKind::HIT)
			{
				--healing_clock_starts;
			}

			return true;
		});
	}

	if (const auto owner = entity_to_char.find(entity_id); owner != entity_to_char.end())
	{
		if (const CasterKey key{entity_id, owner->second}; caster_healing.contains(key))
		{
			stop_healing_clock(key, seconds);
		}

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
				if (key.char_id)
				{
					record_clock_stop(target->first, key, seconds);
				}

				stat.stopped = true;
			}
		}

		const auto caster = value.casters.find(CasterKey{entity_id, 0});

		if (caster != value.casters.end())
		{
			value.damage_sources.erase(anonymous);
			value.damage -= caster->second.damage;
			timing_hits -= caster->second.hits;
			value.casters.erase(caster);

			// Replay the surviving hits with their original order and target deaths.
			TargetClock clock;
			std::vector<TimingEvent> retained;

			for (const auto &event : value.timing)
			{
				if (event.caster == CasterKey{entity_id, 0} || (event.kind == TimingKind::TARGET_STOP && !clock.running))
				{
					continue;
				}

				clock.observe(event);
				retained.push_back(event);
			}

			value.clock = clock;
			value.timing.swap(retained);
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

void Decoder::remember_visible(std::span<const std::uint8_t> body, double seconds)
{
	auto visible = decodeVisible(body);

	if (!visible)
	{
		return;
	}

	remember_name(visible->char_id, std::move(visible->name));
	remember_entity(visible->entity_id, visible->char_id, seconds);
	remember_charge(visible->entity_id, visible->charge);
}

void Decoder::update_target_hp(std::uint64_t target_id, TargetStat &target, std::uint64_t hp)
{
	target.has_hp = true;
	target.hp = hp;
	target.highest_hp = std::max(target.highest_hp, hp);

	// A later observation above the cached cap means that cap is out of date.
	if (const auto max = entity_max_hp.find(target_id); max != entity_max_hp.end() && hp > max->second)
	{
		entity_max_hp.erase(max);
	}
}

void Decoder::finish_target(std::uint64_t entity_id, double seconds)
{
	const auto dead = targets.find(entity_id);

	if (dead == targets.end() || (dead->second.has_hp && dead->second.hp == 0))
	{
		return;
	}

	// A target death belongs to the target, even if the last attacker is later excluded.
	dead->second.timing.push_back({seconds, {}, TimingKind::TARGET_STOP});
	dead->second.clock.observe(dead->second.timing.back());

	for (auto &[key, caster] : dead->second.casters)
	{
		stop_caster_clock(caster, seconds);
	}

	// Post-kill stat updates can remove scaling buffs. Freeze this fight's
	// maximum while the connection cache remains available for the next life.
	const auto maximum = entity_max_hp.find(entity_id);
	dead->second.max_hp_at_death.reset();

	if (maximum != entity_max_hp.end() && maximum->second >= dead->second.hp)
	{
		dead->second.max_hp_at_death = maximum->second;
	}

	dead->second.recovery.finish(seconds);
	dead->second.has_hp = true;
	dead->second.hp = 0;
	dead->second.last_hit_hp = 0;
	dead->second.cast_end = 0.0;
	dead->second.q_attack = false;
	dead->second.q_casts.clear();

	// A previous hit cannot prove another target is still being attacked.
	// Keep this result until apply_damage observes the next live target's hit.
	if (pinned_target == entity_id)
	{
		current_target_id = entity_id;
		pinned_target = 0;
	}
}

void Decoder::stop_caster(std::uint64_t entity_id, double seconds)
{
	for (const auto &[key, stat] : caster_healing)
	{
		if (key.entity_id == entity_id)
		{
			stop_healing_clock(key, seconds);
		}
	}

	// A caster's death is target-independent: mark them stopped in every target
	// they contributed to, so the row greys out whichever target is followed.
	for (auto &[target, stat] : targets)
	{
		for (auto &[key, caster] : stat.casters)
		{
			if (key.entity_id == entity_id)
			{
				record_clock_stop(target, key, seconds);
				caster.stopped = true;
			}
		}
	}
}

void Decoder::stop_all_casters(double seconds)
{
	caster_defenses.clear();

	for (const auto &[key, stat] : caster_healing)
	{
		stop_healing_clock(key, seconds);
	}

	for (auto &[target, stat] : targets)
	{
		stat.q_attack = false;
		stat.cast_end = 0.0;
		stat.q_casts.clear();

		for (auto &[key, caster] : stat.casters)
		{
			record_clock_stop(target, key, seconds);
			caster.stopped = true;
		}
	}
}

bool Decoder::is_listed_caster(const CasterKey &caster, const std::map<CasterKey, CasterStat> &damage_casters) const
{
	return damage_casters.contains(caster) || (caster_healing.contains(caster) && (caster.char_id || !npc_entities.contains(caster.entity_id)));
}

bool Decoder::is_player_victim(std::uint64_t entity_id) const
{
	return entity_to_char.contains(entity_id) || player_entities.contains(entity_id) || entity_id == login_entity_id || is_combat_caster(caster_key(entity_id));
}

void Decoder::record_incoming(std::uint64_t entity_id, IncomingHit hit, std::uint64_t skill_id, double seconds)
{
	if (!started || seconds - last_damage_seconds >= COMBAT_CLEAR_SECONDS || !hit.damage || npc_entities.contains(entity_id))
	{
		return;
	}

	if (hit.falling)
	{
		hit.attacker_name = "Падение";
	} else if (const auto npc = npc_entities.find(hit.attacker_id); npc != npc_entities.end())
	{
		// A later spawn may reuse this attacker ID.
		hit.attacker_name = npc->second.template_id ? npcName(npc->second.template_id) : npc->second.mechanism_name;
		hit.attacker_rank = npcRank(npc->second.template_id);
	} else if (is_player_victim(hit.attacker_id) || hit.attacker_id == local_player_entity)
	{
		return;
	}

	const auto caster = caster_key(entity_id);
	const auto key = incoming_key(caster);

	// Late packets cannot displace the killing blow before revival.
	if (const auto death = dead_casters.find(caster); death != dead_casters.end() && !death->second)
	{
		return;
	}

	if (incoming_history.size() >= MAX_PLAYER_ENTITIES && !incoming_history.contains(key))
	{
		return;
	}

	hit.order = ++incoming_order;
	hit.elapsed = incoming_elapsed(seconds);
	hit.damage_type = hit.falling || !skill_id ? DamageType::UNKNOWN : skillDamageType(skill_id);
	auto &hits = incoming_history[key];

	if (hits.size() == MAX_INCOMING_HITS)
	{
		hits.erase(hits.begin());
	}

	hits.push_back(std::move(hit));
}

double Decoder::incoming_elapsed(double seconds) const
{
	// Browsing a pinned target must not change the recorded time.
	const TargetClock *boss = nullptr;
	const TargetClock *latest = nullptr;

	for (const auto &[id, target] : targets)
	{
		if (!target.clock.running || seconds - target.clock.last_hit_seconds >= STALE_SECONDS)
		{
			continue;
		}

		if (!latest || latest->older_than(target.clock))
		{
			latest = &target.clock;
		}

		const auto npc = npc_entities.find(id);

		if (npc != npc_entities.end() && npcRank(npc->second.template_id) == NpcRank::BOSS && (!boss || boss->older_than(target.clock)))
		{
			boss = &target.clock;
		}
	}

	if (boss)
	{
		return boss->elapsed(seconds);
	}

	const auto active = targets.find(current_target_id);

	// The automatic selection can still point at an add that just died.
	if (latest && (active == targets.end() || !active->second.clock.running))
	{
		return latest->elapsed(seconds);
	}

	return active != targets.end() ? active->second.clock.elapsed(seconds) : 0.0;
}

void Decoder::record_death(std::uint64_t entity_id, double seconds)
{
	if (!started || seconds - last_damage_seconds >= COMBAT_CLEAR_SECONDS)
	{
		return;
	}

	// A killing blow and its report describe one death until a respawn or new action.
	const auto caster = caster_key(entity_id);

	if (const auto death = dead_casters.find(caster); death != dead_casters.end() && !death->second)
	{
		return;
	}

	stop_caster(entity_id, seconds);

	for (auto &[target_id, target] : targets)
	{
		if (!is_listed_caster(caster, target.casters))
		{
			continue;
		}

		dead_casters[caster] = false;

		if (target.has_hp)
		{
			target.deaths.emplace_back(caster, target.hp, seconds);
		}
	}
}

void Decoder::record_clock_stop(std::uint64_t target_id, const CasterKey &key, double seconds)
{
	auto &target = targets.at(target_id);
	auto &caster = target.casters.at(key);

	if (!caster.clock_running)
	{
		return;
	}

	// Keep late-merge stop boundaries. At most one STOP follows each clock-starting hit,
	// so stops remain bounded without consuming the accepted-hit budget.
	target.timing.push_back({seconds, key, TimingKind::STOP});
	stop_caster_clock(caster, seconds);
}

double Decoder::healing_combat_seconds(double seconds) const
{
	// Follow the same global idle boundary as the 55-second reset countdown.
	const double until = std::min(seconds, last_damage_seconds + STALE_SECONDS);

	return healing_elapsed_seconds + std::max(0.0, until - healing_clock_updated_at);
}

void Decoder::start_healing_clock(const CasterKey &key, double seconds)
{
	auto &stat = caster_healing.at(key);

	if (stat.clock_running)
	{
		return;
	}

	if (healing_clock_starts >= MAX_HEALING_CLOCK_STARTS)
	{
		throw std::runtime_error("Превышен лимит истории часов лечения.");
	}

	const double combat_seconds = healing_combat_seconds(seconds);
	healing_timing.push_back({combat_seconds, key, TimingKind::HIT});
	++healing_clock_starts;
	stat.clock_started = combat_seconds;
	stat.clock_running = true;
}

void Decoder::stop_healing_clock(const CasterKey &key, double seconds)
{
	auto &stat = caster_healing.at(key);

	if (stat.clock_running)
	{
		const double combat_seconds = healing_combat_seconds(seconds);
		healing_timing.push_back({combat_seconds, key, TimingKind::STOP});
		stat.active_seconds = stat.secondsAt(combat_seconds);
		stat.clock_running = false;
	}
}

void Decoder::rebuild_healing_clock(const CasterKey &key)
{
	auto &stat = caster_healing.at(key);
	stat.active_seconds = 0.0;
	stat.clock_started = 0.0;
	stat.clock_running = false;
	int running_clocks = 0;

	for (auto &event : healing_timing)
	{
		if (event.caster.char_id != key.char_id)
		{
			continue;
		}

		if (event.kind == TimingKind::HIT)
		{
			if (running_clocks++ == 0)
			{
				stat.clock_started = event.seconds;
				stat.clock_running = true;
			} else
			{
				event.kind = TimingKind::INACTIVE_HIT;
			}
		} else if (event.kind == TimingKind::STOP)
		{
			if (--running_clocks == 0)
			{
				stat.active_seconds = stat.secondsAt(event.seconds);
				stat.clock_running = false;
			} else
			{
				event.kind = TimingKind::INACTIVE_HIT;
			}
		}
	}

	// Keep the union of aliases, including one open start if both clocks were running.
	std::erase_if(healing_timing, [](const auto &event) {
		return event.kind == TimingKind::INACTIVE_HIT;
	});
}

void Decoder::rebuild_caster_clock(std::uint64_t target_id, const CasterKey &key)
{
	auto &target = targets.at(target_id);
	auto &caster = target.casters.at(key);
	CasterStat clock;

	for (const auto &event : target.timing)
	{
		if (event.kind == TimingKind::TARGET_STOP)
		{
			stop_caster_clock(clock, event.seconds);
			continue;
		}

		if (event.caster.char_id != key.char_id)
		{
			continue;
		}

		if (event.kind == TimingKind::HIT)
		{
			advance_caster_clock(clock, event.seconds);
		} else if (event.kind == TimingKind::STOP)
		{
			stop_caster_clock(clock, event.seconds);
		}
	}

	caster.active_seconds = clock.active_seconds;
	caster.clock_last_hit = clock.clock_last_hit;
	caster.clock_running = clock.clock_running;
}

bool Decoder::is_combat_caster(const CasterKey &caster) const
{
	return !npc_entities.contains(caster.entity_id) && std::any_of(targets.begin(), targets.end(), [&](const auto &target) {
		return is_listed_caster(caster, target.second.casters);
	});
}

void Decoder::observe_defense_cast(const CastEvent &cast, double seconds)
{
	const auto key = caster_key(cast.caster_id);
	const auto previous = caster_defenses.find(key);

	if (!cast.defense || !cast.cast_id || !cast.total_ms || !is_combat_caster(key))
	{
		return;
	}

	if (previous != caster_defenses.end() && previous->second.cast_id == cast.cast_id)
	{
		return;
	}

	if (previous == caster_defenses.end() && caster_defenses.size() >= MAX_DEFENSE_CASTERS)
	{
		return;
	}

	// This is the announced ability window, not a claim about key-hold duration.
	const double duration = static_cast<double>(cast.total_ms) / 2000.0;
	caster_defenses[key] = {DefensePhase::ACTIVE, cast.cast_id, cast.skill_id, 0, 0, seconds, seconds + duration};
}

void Decoder::observe_defense_result(const DamageEvent &event, double seconds)
{
	const auto key = caster_key(event.target_id);

	if (event.caster_id == event.target_id || !is_combat_caster(key))
	{
		return;
	}

	// Resolve by the attack's identity, never by "Q is currently visible".
	const auto target = targets.find(event.caster_id);

	if (target == targets.end())
	{
		return;
	}

	const auto q_cast = target->second.q_casts.find(event.cast_id);

	if (q_cast == target->second.q_casts.end() || (event.skill_id && q_cast->second.skill_id && event.skill_id != q_cast->second.skill_id))
	{
		return;
	}

	const auto previous = caster_defenses.find(key);
	const bool linked = event.defense_cast_id && isDefenseSkill(event.defense_skill_id);

	// A delayed result from an older guard must not replace a new button press.
	if (linked && previous != caster_defenses.end() && previous->second.cast_id && previous->second.cast_id != event.defense_cast_id && seconds < previous->second.until)
	{
		return;
	}

	if (linked && previous != caster_defenses.end() && previous->second.cast_id == event.defense_cast_id && previous->second.skill_id && previous->second.skill_id != event.defense_skill_id)
	{
		return;
	}

	// A shield can absorb a landed Q completely without making it a successful defense.
	const bool damaging_hit = event.damage > 0 || (event.has_passed_damage && event.passed_damage > 0);
	const bool zero = event.has_damage && !damaging_hit;
	DefensePhase phase;

	if (zero && event.has_hit_result && (event.hit_result == 14 || event.hit_result == 13))
	{
		phase = event.hit_result == 14 ? DefensePhase::PERFECT : DefensePhase::DEFENCE;
	} else
	{
		if (!damaging_hit)
		{
			// Outcome 12 is deliberately not interpreted as success or failure.
			return;
		}

		phase = DefensePhase::BROKEN;
	}

	const std::uint64_t guard_id = linked ? event.defense_cast_id : 0;

	if (previous != caster_defenses.end())
	{
		const auto &old = previous->second;
		const bool same_hit = old.attacker_id == event.caster_id && old.attack_cast_id == event.cast_id;

		// Multiple hit components must not restart or downgrade the same flash.
		if (same_hit && old.phase != DefensePhase::ACTIVE && old.phase >= phase)
		{
			return;
		}
	} else if (caster_defenses.size() >= MAX_DEFENSE_CASTERS)
	{
		return;
	}

	caster_defenses[key] = {phase, guard_id, linked ? event.defense_skill_id : 0, event.caster_id, event.cast_id, seconds, seconds + DEFENSE_RESULT_SECONDS};
}

void Decoder::clear()
{
	recent_effects.clear();

	// keep the name directory so a reset does not require a fresh roster
	started = false;
	last_damage_seconds = 0.0;
	targets.clear();
	timing_hits = 0;
	hit_order = 0;
	current_target_id = 0;
	reset_healing(0.0);
	dead_casters.clear();
	incoming_history.clear();
	incoming_order = 0;
	caster_defenses.clear();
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

bool Decoder::is_ranked_target(std::uint64_t entity_id) const
{
	const auto npc = npc_entities.find(entity_id);

	return npc != npc_entities.end() && npcRank(npc->second.template_id) != NpcRank::OTHER;
}

void Decoder::cycle_target(TargetStep step)
{
	if (targets.size() < 2)
	{
		return;
	}

	auto target = targets.find(shown_target());

	if (target == targets.end())
	{
		return;
	}

	// A full lap without another match must not pin the automatic target.
	for (std::size_t visited = 1; visited < targets.size(); ++visited)
	{
		if (step.forward)
		{
			++target;

			if (target == targets.end())
			{
				target = targets.begin();
			}
		} else
		{
			if (target == targets.begin())
			{
				target = targets.end();
			}

			--target;
		}

		if (step.ranked_only && !is_ranked_target(target->first))
		{
			continue;
		}

		pinned_target = target->first;
		return;
	}
}

void Decoder::interruptRecovery()
{
	recent_effects.clear();

	for (auto &[id, target] : targets)
	{
		target.recovery.interrupt();
	}
}

void Decoder::recover_damage(CombatSummary &result, const TargetStat &target, double seconds) const
{
	const auto &recovery = target.recovery;
	const auto available = recovery.remainder();

	if (!available)
	{
		return;
	}

	if (available > std::numeric_limits<std::uint64_t>::max() - result.total_damage)
	{
		throw std::runtime_error("Переполнен счётчик урона по цели.");
	}

	result.total_damage += available;
	result.unassigned_damage = available;

	// Project onto the snapshot so late ticks can replace an estimate without
	// rewriting hit history, crit denominators or caster clocks.
	DotRecovery::Totals totals;

	for (const auto &[key, row] : target.damage_sources)
	{
		const auto estimate = recovery.estimate(key);
		totals.damage += estimate.damage;
		totals.observed += estimate.observed;
	}

	const double scale = totals.damage > 0.0 ? std::min(1.0, static_cast<double>(available) / totals.damage) : 0.0;

	for (const auto &[key, row] : target.damage_sources)
	{
		std::map<std::uint64_t, DotRecovery::SkillEstimate> skills;
		const double estimate = recovery.estimate(key, &skills).damage;

		if (estimate <= 0.0)
		{
			continue;
		}

		const double amount = std::round(estimate * scale);
		const auto damage = amount >= static_cast<double>(result.unassigned_damage) ? result.unassigned_damage : static_cast<std::uint64_t>(amount);
		auto &stat = result.casters.at(row);
		stat.damage += damage;
		stat.periodic_damage += damage;
		result.unassigned_damage -= damage;

		struct RecoveredSkill
		{
			std::uint64_t first_id;
			std::uint64_t damage = 0;
			std::uint64_t ticks = 0;
			std::uint64_t peak = 0;
		};
		std::map<std::uint64_t, RecoveredSkill> groups;

		// Round cumulative shares so skill rows add up to the exact player total.
		double cumulative = 0.0;
		std::uint64_t allocated = 0;

		for (const auto &[id, skill] : skills)
		{
			cumulative += skill.damage;
			const double rounded = std::round(cumulative / estimate * static_cast<double>(damage));
			const auto through = id == skills.rbegin()->first || rounded >= static_cast<double>(damage) ? damage : static_cast<std::uint64_t>(rounded);

			if (through > allocated)
			{
				const auto credited = through - allocated;
				auto &group = groups.try_emplace(skillGroup(id), RecoveredSkill{id}).first->second;
				group.damage += credited;
				group.ticks += skill.ticks;
				group.peak = std::max(group.peak, estimated_dot_peak(skill, credited, scale));
				allocated = through;
			}
		}

		// Repeated short casts can reset the clock faster than HP drains. Apply the
		// fallback once per group so an interrupted stage never adds a tick of its own.
		for (const auto &[id, group] : groups)
		{
			const auto minimum = std::max<std::uint64_t>(1, group.damage / group.peak);
			const auto ticks = std::clamp(group.ticks, minimum, group.damage);
			const HitStats hits{.estimated_hits = ticks, .estimated_max_hit = group.peak};
			stat.addSkill({.id = group.first_id, .periodic = group.damage, .attacks = hits});
		}
	}

	// Hide only the still-unresolved part. It cannot displace confirmed damage.
	const double pending = std::round(recovery.pending(seconds, totals.observed, available - result.unassigned_damage));
	const auto hidden = pending >= static_cast<double>(result.unassigned_damage) ? result.unassigned_damage : static_cast<std::uint64_t>(pending);
	result.total_damage -= hidden;
	result.unassigned_damage -= hidden;
}

CombatSummary Decoder::summary(double seconds, bool receiving) const
{
	CombatSummary result;
	result.target_count = targets.size();
	result.suspended = !receiving;
	result.snapshot_seconds = seconds;

	const auto shown_id = shown_target();
	const auto current = targets.find(shown_id);

	if (current != targets.end())
	{
		const auto &stat = current->second;
		result.target_id = shown_id;
		result.target_position = static_cast<std::size_t>(std::distance(targets.begin(), current)) + 1;
		result.target_hp = stat.hp;
		result.has_target_hp = stat.has_hp;
		result.target_max_hp = stat.highest_hp;
		result.elapsed = stat.clock.elapsed(seconds);

		if (stat.has_hp && stat.hp == 0)
		{
			result.target_max_hp = stat.max_hp_at_death.value_or(stat.highest_hp);
			result.target_max_hp_exact = stat.max_hp_at_death.has_value();
		} else if (const auto max = entity_max_hp.find(shown_id); max != entity_max_hp.end() && stat.hp <= max->second)
		{
			result.target_max_hp = max->second;
			result.target_max_hp_exact = true;
		}

		if (const auto npc = npc_entities.find(shown_id); npc != npc_entities.end() && npc->second.template_id)
		{
			result.target_name = npcName(npc->second.template_id);
			result.target_rank = npcRank(npc->second.template_id);
		}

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
		recover_damage(result, current->second, seconds);

		// Shared healing includes players who never hit this target, until its next reset.
		for (const auto &[key, healing] : caster_healing)
		{
			// Keep historical player identities even if an NPC later reuses their entity ID.
			if (!key.char_id && npc_entities.contains(key.entity_id))
			{
				continue;
			}

			auto &view = result.casters[key];
			view.healing = healing.amount;
			view.healing_active_seconds = healing.secondsAt(healing_combat_seconds(seconds));
			view.hps = static_cast<double>(healing.amount) / std::max(1.0, view.healing_active_seconds);

			// Healing is shared across targets. Merge it only into the snapshot.
			for (const auto &skill : healing.skills)
			{
				view.addSkill(skill);
			}
		}

		for (auto &[key, view] : result.casters)
		{
			std::sort(view.skills.begin(), view.skills.end(), [](const auto &a, const auto &b) {
				if (a.total() != b.total())
				{
					return a.total() > b.total();
				}

				return a.healing != b.healing ? a.healing > b.healing : a.id < b.id;
			});

			view.charge = caster_charge(key);
			view.affiliation = affiliation(key);

			if (const auto hits = incoming_history.find(incoming_key(key)); hits != incoming_history.end())
			{
				view.incoming_hits = hits->second;
			}

			if (const auto name = char_to_name.find(key.char_id); name != char_to_name.end())
			{
				result.caster_names.emplace(key, name->second);
			}

			if (const auto defense = caster_defenses.find(key); receiving && defense != caster_defenses.end() && seconds < defense->second.until)
			{
				result.caster_defenses.emplace(key, DefenseIndicator{defense->second.phase, std::max(0.0, seconds - defense->second.started), defense->second.until - seconds});
			}

			const auto weapons = char_to_weapons.find(key.char_id);
			result.caster_weapons.emplace(key, weapons == char_to_weapons.end() ? WeaponPair{} : weapons->second);

			// Each player's clock includes their own first five idle seconds, then freezes.
			// The target header/retention clocks are independent of this denominator.
			view.active_seconds = caster_seconds(view, seconds);
			view.dps = static_cast<double>(view.damage) / std::max(1.0, view.active_seconds);

			// A death/zone-leave stop greys the row right away; the time-based
			// window remains the fallback for a caster that simply stops hitting.
			view.stopped = view.stopped || dead_casters.contains(key);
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
