#include "protocol.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <vector>

namespace dps
{
namespace
{

std::uint64_t halve(std::uint64_t value)
{
	return value / 2;
}

std::uint64_t optional_varint(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	const auto *field = findField(fields, number);

	return field && field->wire == 0 ? field->varint : 0;
}

std::uint32_t skill_traits(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	// Each byte is a zero-based trait UID. Unknown metadata cannot invalidate a hit.
	std::uint32_t mask = 0;

	for (const auto &field : fields)
	{
		if (field.number != number || field.wire != 2)
		{
			continue;
		}

		for (const auto uid : field.bytes)
		{
			if (uid < std::numeric_limits<std::uint32_t>::digits)
			{
				mask |= 1u << uid;
			}
		}
	}

	return mask;
}

std::uint64_t optional_nested_id(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	const auto *field = findField(fields, number);

	return field && field->wire == 2 ? nestedFirstVarint(field->bytes).value_or(0) : 0;
}

std::vector<ProtoField> nested_fields(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	const auto *field = findField(fields, number);
	std::vector<ProtoField> result;

	if (!field || field->wire != 2 || !parseProtobuf(field->bytes, result))
	{
		return {};
	}

	return result;
}

constexpr std::uint64_t CHARGE_SLOT = 50;

Charge charge_type(std::uint64_t item)
{
	// Both templates were identified by switching the equipped stack in test3.
	switch (item)
	{
		case 24200004:
			return Charge::PLUS_10;
		case 24200006:
			return Charge::PLUS_15;
		default:
			return Charge::UNKNOWN;
	}
}

std::optional<Charge> equipped_charge(const std::vector<ProtoField> &fields, std::uint32_t number)
{
	std::vector<ProtoField> slot;

	for (const auto &field : fields)
	{
		if (field.number != number || field.wire != 2)
		{
			continue;
		}

		slot.clear();

		if (parseProtobuf(field.bytes, slot) && optional_varint(slot, 1) == CHARGE_SLOT)
		{
			return charge_type(optional_varint(slot, 2));
		}
	}

	return std::nullopt;
}

std::optional<Charge> charge_update(const std::vector<ProtoField> &equipment)
{
	// A replacement can list the slot in both the removed and equipped sets.
	if (const auto charge = equipped_charge(equipment, 1))
	{
		return charge;
	}

	const auto *removed = findField(equipment, 2);

	if (!removed || removed->wire != 2)
	{
		return std::nullopt;
	}

	std::size_t offset = 0;
	bool cleared = false;

	while (offset < removed->bytes.size())
	{
		std::uint64_t slot = 0;

		if (!readVarint(removed->bytes, offset, slot))
		{
			return std::nullopt;
		}

		cleared = cleared || slot == CHARGE_SLOT;
	}

	return cleared ? std::optional{Charge::UNEQUIPPED} : std::nullopt;
}

std::uint64_t removed_stack_id(const std::vector<ProtoField> &inventory)
{
	const auto *removed = findField(inventory, 3);

	if (!removed || removed->wire != 2)
	{
		return 0;
	}

	std::size_t offset = 0;
	std::uint64_t stack_id = 0;

	if (!readVarint(removed->bytes, offset, stack_id) || offset != removed->bytes.size())
	{
		return 0;
	}

	return stack_id;
}

std::optional<Charge> charge_from_stats(const std::vector<ProtoField> &stats, bool stack_removed = false)
{
	std::vector<ProtoField> stat;

	for (const auto &field : stats)
	{
		if (field.number != 98 || field.wire != 2)
		{
			continue;
		}

		stat.clear();

		if (!parseProtobuf(field.bytes, stat) || optional_varint(stat, 1) != 9)
		{
			continue;
		}

		// Deleting another item cannot clear charges without a matching stat reset.
		if (stack_removed && !findField(stat, 4))
		{
			return Charge::UNEQUIPPED;
		}

		// Field 6 also includes temporary bonuses. Only field 4 tracks the equipment.
		switch (optional_varint(stat, 4))
		{
			case 2000:
				return Charge::PLUS_10;
			case 3000:
				return Charge::PLUS_15;
			default:
				return Charge::UNKNOWN;
		}
	}

	return std::nullopt;
}

std::uint64_t effect_owner(const ProtoField &effect)
{
	std::vector<ProtoField> fields;

	if (effect.wire != 2 || !parseProtobuf(effect.bytes, fields))
	{
		return 0;
	}

	const auto *owner = findField(fields, EFFECT_OWNER_FIELD);

	return owner && owner->wire == 0 ? owner->varint : 0;
}

// Rejects binary garbage so a coincidental field signature never stores a bogus
// name: the bytes must be valid UTF-8, at most `max_chars` units, no control chars.
bool utf8_text(std::span<const std::uint8_t> bytes, unsigned max_chars)
{
	if (bytes.empty() || bytes.size() > 160)
	{
		return false;
	}

	std::size_t pos = 0;
	unsigned characters = 0;

	while (pos < bytes.size())
	{
		const auto first = bytes[pos++];
		std::uint32_t code = first;
		unsigned extra = 0;
		std::uint32_t minimum = 0;

		if (first >= 0xc2 && first <= 0xdf)
		{
			extra = 1;
			code &= 0x1f;
			minimum = 0x80;
		} else if (first >= 0xe0 && first <= 0xef)
		{
			extra = 2;
			code &= 0x0f;
			minimum = 0x800;
		} else if (first >= 0xf0 && first <= 0xf4)
		{
			extra = 3;
			code &= 7;
			minimum = 0x10000;
		} else if (first >= 0x80)
		{
			return false;
		}

		if (extra > bytes.size() - pos)
		{
			return false;
		}

		for (unsigned i = 0; i < extra; ++i)
		{
			const auto next = bytes[pos++];

			if ((next & 0xc0) != 0x80)
			{
				return false;
			}

			code = (code << 6) | (next & 0x3f);
		}

		if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff) || code < 0x20 || (code >= 0x7f && code <= 0x9f))
		{
			return false;
		}

		if (++characters > max_chars)
		{
			return false;
		}
	}

	return true;
}

}

bool plausibleName(std::span<const std::uint8_t> bytes)
{
	return utf8_text(bytes, 40);
}

bool plausibleEntityName(std::span<const std::uint8_t> bytes)
{
	return utf8_text(bytes, 80);
}

std::optional<DamageEvent> decodeDirect(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	// field 8 can be smaller or absent, so use field 5 for total damage
	const ProtoField *damage_field = nullptr;

	for (const auto &field : fields)
	{
		if (field.number != FIELD_DAMAGE)
		{
			continue;
		}

		if (field.wire != 2 || damage_field)
		{
			return std::nullopt;
		}

		damage_field = &field;
	}

	// A fully blocked hit carries an empty damage container, not a malformed hit.
	const auto damage = damage_field && !damage_field->bytes.empty() ? nestedFirstVarint(damage_field->bytes) : std::optional<std::uint64_t>{0};

	if (damage_field && (!damage || (*damage & 1)))
	{
		return std::nullopt;
	}

	for (const auto id : {FIELD_CASTER_ID, FIELD_TARGET_ID})
	{
		const auto *field = findField(fields, id);

		if (!field || field->wire != 0 || field->varint == 0)
		{
			return std::nullopt;
		}
	}

	DamageEvent event;
	event.damage = damage ? halve(*damage) : 0;
	event.has_damage = damage_field != nullptr;
	event.heavy = optional_varint(fields, FIELD_HEAVY) != 0;

	// These optional fields are presentation metadata, not damage validation.
	event.cast_id = optional_varint(fields, 4);
	event.skill_id = optional_varint(fields, 15);
	event.skill_traits = skill_traits(fields, 28);
	event.defense_skill_id = optional_nested_id(fields, 25);
	event.defense_cast_id = optional_nested_id(fields, 26);

	if (const auto *passed = findField(fields, 8); passed && passed->wire == 2)
	{
		const auto value = passed->bytes.empty() ? std::optional<std::uint64_t>{0} : nestedFirstVarint(passed->bytes);

		if (value && !(*value & 1))
		{
			event.has_passed_damage = true;
			event.passed_damage = halve(*value);
		}
	}

	if (const auto value = fieldScalar(findField(fields, FIELD_HEALTH)))
	{
		if (*value & 1)
		{
			return std::nullopt;
		}

		event.target_hp = halve(*value);
		event.has_target_hp = true;
	}

	if (const auto *field = findField(fields, FIELD_CASTER_ID))
	{
		event.caster_id = field->varint;
	}

	if (const auto *field = findField(fields, FIELD_TARGET_ID))
	{
		event.target_id = field->varint;
	}

	// Field 1 carries twice the TLEffectProperty UID of System_FallingDamage.
	constexpr std::uint64_t FALLING_DAMAGE = 2ULL * 947057684;
	event.falling = event.caster_id == event.target_id && optional_varint(fields, 1) == FALLING_DAMAGE;

	if (const auto *field = findField(fields, FIELD_HIT_RESULT))
	{
		if (field->wire != 0)
		{
			return std::nullopt;
		}

		event.hit_result = field->varint;
		event.has_hit_result = true;
	}

	if (const auto *field = findField(fields, FIELD_KILLED))
	{
		if (field->wire != 0)
		{
			return std::nullopt;
		}

		event.killed = field->varint != 0;
	}

	return event;
}

std::optional<DotEvent> decodeDot(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *caster = findField(fields, DOT_CASTER_FIELD);
	const auto *target = findField(fields, DOT_TARGET_FIELD);
	const auto *damage = findField(fields, DOT_DAMAGE_FIELD);

	if (!caster || caster->wire != 0 || caster->varint == 0)
	{
		return std::nullopt;
	}

	if (!target || target->wire != 0 || target->varint == 0)
	{
		return std::nullopt;
	}

	if (!damage || damage->wire != 0 || damage->varint == 0 || (damage->varint & 1))
	{
		return std::nullopt;
	}

	DotEvent event;
	event.skill_id = optional_varint(fields, 7);
	event.cast_id = optional_varint(fields, 5);
	event.effect_id = optional_varint(fields, 1);
	event.damage = halve(damage->varint);
	event.caster_id = caster->varint;
	event.target_id = target->varint;

	return event;
}

std::optional<EffectEvent> decodeEffect(std::uint16_t opcode, std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	// Duplicate ownership fields cannot safely identify a damage source.
	const auto unique_id = [&](std::uint32_t number) {
		const auto count = std::count_if(fields.begin(), fields.end(), [&](const auto &field) {
			return field.number == number;
		});

		return count == 1 ? optional_varint(fields, number) : 0;
	};

	const bool update = opcode == EFFECT_UPDATE_TAG;
	const bool remove = opcode == EFFECT_REMOVE_TAG;
	EffectEvent event;
	event.target_id = unique_id(update ? 7 : 4);
	event.caster_id = unique_id(update ? 5 : 2);
	event.effect_id = unique_id(update ? 4 : 1);
	event.instance = unique_id(update ? 14 : (remove ? 5 : 10));
	event.previous = update ? unique_id(13) : 0;
	event.cast_id = unique_id(update ? 6 : 3);
	event.skill_id = remove ? 0 : unique_id(update ? 16 : 12);

	if (!event.target_id || !event.caster_id || !event.effect_id || !event.instance || (update && !event.previous))
	{
		return std::nullopt;
	}

	return event;
}

std::optional<HealEvent> decodeHeal(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *caster = findField(fields, HEAL_CASTER_FIELD);
	const auto *target = findField(fields, HEAL_TARGET_FIELD);
	const auto *amount = findField(fields, HEAL_AMOUNT_FIELD);

	if (!caster || caster->wire != 0 || caster->varint == 0)
	{
		return std::nullopt;
	}

	if (!target || target->wire != 0 || target->varint == 0)
	{
		return std::nullopt;
	}

	if (!amount || amount->wire != 0 || amount->varint == 0 || (amount->varint & 1))
	{
		return std::nullopt;
	}

	HealEvent event;
	event.amount = halve(amount->varint);
	event.caster_id = caster->varint;
	event.target_id = target->varint;
	event.skill_id = optional_varint(fields, 10);
	event.skill_traits = skill_traits(fields, 14);
	event.effect_id = optional_varint(fields, 1);

	return event;
}

std::optional<HealEvent> decodeHot(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *caster = findField(fields, HOT_CASTER_FIELD);
	const auto *target = findField(fields, HOT_TARGET_FIELD);
	const auto *amount = findField(fields, HOT_AMOUNT_FIELD);

	if (!caster || caster->wire != 0 || caster->varint == 0)
	{
		return std::nullopt;
	}

	if (!target || target->wire != 0 || target->varint == 0)
	{
		return std::nullopt;
	}

	if (!amount || amount->wire != 0 || amount->varint == 0 || (amount->varint & 1))
	{
		return std::nullopt;
	}

	HealEvent event;
	event.amount = halve(amount->varint);
	event.caster_id = caster->varint;
	event.target_id = target->varint;
	event.skill_id = optional_varint(fields, 5);
	event.effect_id = optional_varint(fields, 1);

	return event;
}

std::optional<CastEvent> decodeCast(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *caster = findField(fields, CAST_CASTER_FIELD);
	const auto *total = findField(fields, CAST_TOTAL_FIELD);
	const auto *special = findField(fields, CAST_SPECIAL_FIELD);

	if (!caster || caster->wire != 0 || caster->varint == 0 || (total && total->wire != 0) || (special && special->wire != 0))
	{
		return std::nullopt;
	}

	CastEvent event;
	event.caster_id = caster->varint;
	event.total_ms = total ? total->varint : 0;
	event.q_attack = special && special->varint == 1;
	event.cast_id = optional_varint(fields, 2);
	event.skill_id = optional_varint(fields, 4);
	event.defense = optional_varint(fields, 20) == 1 && isDefenseSkill(event.skill_id);

	// Player announcements include their action sequence even before a roster arrives.
	// Missing field 3 does not establish an NPC; its type still needs spawn/name evidence.
	event.player_action = event.cast_id && event.skill_id && optional_varint(fields, 3);

	return event;
}

bool isDefenseSkill(std::uint64_t skill_id)
{
	// Opaque server IDs: stationary / roll pairs from block.pcap and new.pcap.
	// Field 20 alone also marks interactions and other held abilities.
	switch (skill_id)
	{
		case 1936498676:
		case 1942853158:
		case 1936926228:
		case 1935318106:
		case 1933994222:
		case 1936795212:
		case 1927877220:
		case 1928427900:
		case 1927417326:
		case 1891495878:
		case 1926018332:
		case 1937417388:
		case 1927567130:
		case 1936913740:
		case 1902858962:
		case 1902727890:
		case 1962369462:
		case 1961668046:
			return true;
		default:
			return false;
	}
}

std::optional<EntityStats> decodeEntityStats(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	EntityStats result;
	result.entity_id = optional_varint(fields, 1);
	const auto stats = nested_fields(fields, 2);

	if (!result.entity_id || stats.empty())
	{
		return std::nullopt;
	}

	const auto hp = fieldScalar(findField(stats, 4));

	if (hp && !(*hp & 1))
	{
		result.hp = halve(*hp);
	}

	if (const auto *rate = findField(stats, 5))
	{
		// Negative ZigZag values describe loss. A positive net rate cannot identify damage.
		if (rate->wire == 2 && rate->bytes.empty())
		{
			result.loss_rate = 0;
		} else if (const auto raw = fieldScalar(rate))
		{
			result.loss_rate = (*raw & 1) ? *raw / 2 + 1 : 0;
		}
	}

	const auto maximum = optional_nested_id(stats, 7);

	if (maximum && !(maximum & 1) && (!hp || *hp <= maximum))
	{
		result.max_hp = halve(maximum);
	}

	result.charge = charge_update(nested_fields(stats, 11));

	return result;
}

std::optional<Charge> decodeLocalCharge(std::uint16_t opcode, std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	if (opcode == LOCAL_STATS_TAG)
	{
		return charge_from_stats(nested_fields(fields, 1));
	}

	if (opcode == LOCAL_INVENTORY_TAG)
	{
		return charge_from_stats(nested_fields(nested_fields(fields, 4), 6));
	}

	const auto change = nested_fields(fields, 15);
	const auto equipment = nested_fields(change, 2);

	if (opcode == LOCAL_UNEQUIP_TAG)
	{
		const auto item = nested_fields(nested_fields(change, 1), 1);
		const auto removed = removed_stack_id(equipment);

		if (!removed || removed != optional_varint(item, 2) || charge_type(optional_varint(item, 1)) == Charge::UNKNOWN)
		{
			return std::nullopt;
		}

		return charge_from_stats(nested_fields(change, 6), true);
	}

	const auto item = nested_fields(equipment, 1);

	if (optional_varint(item, 3) == 2 && optional_varint(item, 4) == CHARGE_SLOT)
	{
		return charge_type(optional_varint(item, 1));
	}

	return charge_from_stats(nested_fields(change, 6));
}

ItemUse decodeItemUse(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return ItemUse::OTHER;
	}

	const auto use = nested_fields(fields, 1);
	const auto inventory = nested_fields(use, 2);

	// The last use removes the stack instead of reporting a remaining count of zero.
	if (removed_stack_id(inventory) && charge_from_stats(nested_fields(use, 6), true) == Charge::UNEQUIPPED)
	{
		return ItemUse::LAST_CHARGE;
	}

	const auto stack = nested_fields(inventory, 2);
	const auto change = nested_fields(stack, 2);

	// The signed stack delta is a plain two's-complement varint.
	return optional_varint(stack, 1) && optional_varint(change, 2) == std::numeric_limits<std::uint64_t>::max() ? ItemUse::SINGLE : ItemUse::OTHER;
}

std::optional<CharacterName> decodeLoginCharacter(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *character = findField(fields, LOGIN_CHARACTER_ID_FIELD);
	const auto *name = findField(fields, LOGIN_CHARACTER_NAME_FIELD);

	if (!character || character->wire != 0 || !character->varint || !name || name->wire != 2 || !plausibleName(name->bytes))
	{
		return std::nullopt;
	}

	return CharacterName{character->varint, {name->bytes.begin(), name->bytes.end()}};
}

std::optional<std::uint64_t> decodeLoginEntity(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	std::uint64_t entity_id = 0;
	std::size_t effect_count = 0;

	for (const auto &field : fields)
	{
		if (field.number != LOGIN_EFFECTS_FIELD)
		{
			continue;
		}

		const auto owner = effect_owner(field);

		if (!owner || (entity_id && entity_id != owner))
		{
			return std::nullopt;
		}

		entity_id = owner;
		++effect_count;
	}

	// A lone buff could have been applied by another player.
	return effect_count >= 2 ? std::optional{entity_id} : std::nullopt;
}

RosterUpdate decodeRoster(std::uint16_t opcode, std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return {};
	}

	RosterUpdate result;
	std::uint32_t block_number = 1;

	if (opcode == ROSTER_UPDATE_TAG)
	{
		result.party_id = optional_varint(fields, 1);
		block_number = 2;
	} else if (opcode == ROSTER_TAG_ALT || opcode == PARTY_JOIN_TAG)
	{
		// A party envelope adds one level above the usual member blocks.
		auto party = nested_fields(fields, 1);
		result.party_id = optional_varint(party, 1);

		if (result.party_id)
		{
			result.leader_id = optional_varint(party, 3);
			fields.swap(party);
			block_number = opcode == ROSTER_TAG_ALT ? 5 : 2;
		}
	}

	std::vector<ProtoField> block;

	for (const auto &field : fields)
	{
		if (field.number != block_number || field.wire != 2)
		{
			continue;
		}

		block.clear();

		if (!parseProtobuf(field.bytes, block))
		{
			continue;
		}

		for (const auto &member : block)
		{
			if (member.number == 1 && member.wire == 2)
			{
				result.profiles.push_back(member.bytes);
			}
		}
	}

	return result;
}

std::optional<VisibleEntity> decodeVisible(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *name = findField(fields, VISIBLE_NAME_FIELD);
	const auto *character = findField(fields, VISIBLE_CHAR_ID_FIELD);
	const auto *entity = findField(fields, VISIBLE_ENTITY_ID_FIELD);

	if (!name || name->wire != 2 || !plausibleName(name->bytes))
	{
		return std::nullopt;
	}

	if (!character || character->wire != 0 || character->varint == 0)
	{
		return std::nullopt;
	}

	if (!entity || entity->wire != 0 || !entity->varint || entity->varint > std::numeric_limits<std::uint64_t>::max() / 2)
	{
		return std::nullopt;
	}

	VisibleEntity result;
	result.name.assign(name->bytes.begin(), name->bytes.end());
	result.char_id = character->varint;
	result.entity_id = entity->varint * 2;
	result.charge = equipped_charge(fields, 21).value_or(Charge::UNKNOWN);

	return result;
}

std::optional<std::uint64_t> decodeNpcSpeaker(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *id = findField(fields, DIALOGUE_SPEAKER_FIELD);
	const auto *key = findField(fields, DIALOGUE_KEY_FIELD);

	if (!id || id->wire != 2 || !key || key->wire != 2 || !plausibleEntityName(key->bytes))
	{
		return std::nullopt;
	}

	// field 1 contains a raw varint rather than a protobuf message
	std::size_t offset = 0;
	std::uint64_t entity = 0;

	if (!readVarint(id->bytes, offset, entity) || entity == 0)
	{
		return std::nullopt;
	}

	return entity;
}

std::optional<NpcSpawn> decodeNpcSpawn(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *entity = findField(fields, 3);
	const auto *npc_template = findField(fields, 4);
	const auto *repeated_template = findField(fields, 32);

	if (!entity || entity->wire != 0 || !entity->varint || !npc_template || npc_template->wire != 0 || !npc_template->varint || !repeated_template || repeated_template->wire != 0 || repeated_template->varint != npc_template->varint)
	{
		return std::nullopt;
	}

	return NpcSpawn{entity->varint, npc_template->varint};
}

std::optional<MechanismState> decodeMechanism(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	for (const auto number : {1u, 2u, 3u})
	{
		if (std::count_if(fields.begin(), fields.end(), [&](const auto &field) {
			return field.number == number;
		}) != 1)
		{
			return std::nullopt;
		}
	}

	const auto id = optional_varint(fields, 1);
	const auto *name = findField(fields, 2);

	if (!id || !name || name->wire != 2 || !plausibleEntityName(name->bytes) || !optional_varint(fields, 3))
	{
		return std::nullopt;
	}

	// Only field-object states observed with a mechanism type and a state.
	// Field 6 can identify the player operating the object.
	const std::string_view state(reinterpret_cast<const char *>(name->bytes.data()), name->bytes.size());

	const auto separator = state.find('_', 4);

	if (!state.starts_with("FOS_") || separator == std::string_view::npos || separator == 4 || state.back() == '_')
	{
		return std::nullopt;
	}

	return MechanismState{id, state};
}

std::optional<DeathEvent> decodeDeath(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	const auto *entity = findField(fields, DEATH_ENTITY_FIELD);
	const auto *state = findField(fields, DEATH_STATE_FIELD);

	if (!entity || entity->wire != 0 || entity->varint == 0)
	{
		return std::nullopt;
	}

	if (!state || state->wire != 2)
	{
		return std::nullopt;
	}

	if (!state->bytes.empty() && !optional_nested_id(fields, DEATH_STATE_FIELD))
	{
		return std::nullopt;
	}

	return DeathEvent{entity->varint, !state->bytes.empty()};
}

std::optional<KillReport> decodeKillReport(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return std::nullopt;
	}

	// Require the victim, attacker, cast and effect. World objects also send
	// abbreviated self-removal records with no combat cast.
	const auto victim = optional_varint(fields, 1);
	const auto attacker = optional_varint(fields, 2);

	if (!victim || !attacker || victim == attacker || !optional_varint(fields, 3) || !optional_varint(fields, 4))
	{
		return std::nullopt;
	}

	// Player reports in qwe and tmp9 carry 5 = {1: empty bytes}, even without a direct hit.
	const auto details = nested_fields(fields, 5);
	const auto *state = findField(details, 1);
	const bool player = state && state->wire == 2 && state->bytes.empty();

	return KillReport{victim, player};
}

std::optional<std::uint64_t> decodeDespawn(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	// In test5 the four-field form {1: entity, 2: 1, 3: 2, 4: 1} occurs
	// between hits of the same cast when the selected target changes.
	if (!parseProtobuf(body, fields) || fields.size() != 2)
	{
		return std::nullopt;
	}

	const auto *entity = findField(fields, DESPAWN_ENTITY_FIELD);
	const auto *state = findField(fields, DESPAWN_STATE_FIELD);

	if (!entity || entity->wire != 0 || entity->varint == 0)
	{
		return std::nullopt;
	}

	if (!state || state->wire != 0 || state->varint != 1)
	{
		return std::nullopt;
	}

	return entity->varint;
}

bool isZoneTransition(std::span<const std::uint8_t> body)
{
	std::vector<ProtoField> fields;

	if (!parseProtobuf(body, fields))
	{
		return false;
	}

	const auto *old_zone = findField(fields, ZONE_OLD_FIELD);
	const auto *new_zone = findField(fields, ZONE_NEW_FIELD);

	return old_zone && old_zone->wire == 0 && old_zone->varint && new_zone && new_zone->wire == 0 && new_zone->varint && old_zone->varint != new_zone->varint;
}

}
