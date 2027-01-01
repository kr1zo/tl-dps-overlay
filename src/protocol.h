#pragma once

#include "protobuf.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dps
{

// Direct-damage event opcode, confirmed against reported hit values.
inline constexpr std::uint16_t DIRECT_TAG = 0x4a7f;

inline constexpr std::uint16_t EFFECT_ADD_TAG = 0x4a7b;
inline constexpr std::uint16_t EFFECT_REMOVE_TAG = 0x4a7c;
inline constexpr std::uint16_t EFFECT_UPDATE_TAG = 0x4a7d;

// Actual periodic damage, distinct from effect lifecycle messages.
inline constexpr std::uint16_t DOT_TAG = 0x4a62;

// Direct heal (mirror of 0x4a7f): field 2 target, field 3 caster, field 5 amount.
inline constexpr std::uint16_t HEAL_TAG = 0x4a70;

// Periodic heal tick (mirror of the DoT record 0x4a62).
inline constexpr std::uint16_t HOT_TAG = 0x4a63;

// Entity attributes. Field 1 is the combat ID and field 2 contains the stats.
inline constexpr std::uint16_t ENTITY_STATS_TAG = 0x6f6d;
inline constexpr std::uint16_t LOCAL_STATS_TAG = 0x6e77;
inline constexpr std::uint16_t LOCAL_EQUIPMENT_TAG = 0x7e7d;
inline constexpr std::uint16_t LOCAL_UNEQUIP_TAG = 0x7e7f;
inline constexpr std::uint16_t LOCAL_INVENTORY_TAG = 0x44fc;
inline constexpr std::uint16_t ITEM_USE_TAG = 0x7e5f;

// Login messages carry the local character's name and entity separately.
inline constexpr std::uint16_t LOGIN_CHARACTER_TAG = 0x746b;
inline constexpr std::uint16_t LOGIN_ENTITY_TAG = 0x6f78;

// generic profile can describe other players, even in a mid-session capture
inline constexpr std::uint16_t NAME_TAG = 0x7870;
inline constexpr std::uint16_t PARTY_CREATED_TAG = 0x7839;
inline constexpr std::uint16_t ROSTER_TAG = 0x787f;
inline constexpr std::uint16_t ROSTER_TAG_ALT = 0x787d;
inline constexpr std::uint16_t ROSTER_UPDATE_TAG = 0x787e;
inline constexpr std::uint16_t PARTY_JOIN_TAG = 0x787c;
inline constexpr std::uint16_t PARTY_HP_TAG = 0x7861;
inline constexpr std::uint16_t PARTY_MP_TAG = 0x7864;
inline constexpr std::uint16_t RAID_HP_TAG = 0x1f6a;
inline constexpr std::uint16_t RAID_MP_TAG = 0x1f6b;
inline constexpr std::uint16_t RAID_STATUS_TAG = 0x1f6c;

// secondary source of combat IDs from visible effects
inline constexpr std::uint16_t VISIBLE_TAG = 0x6f79;

// raid presence covers characters outside the local party roster
inline constexpr std::uint16_t ENTITY_PROFILE_TAG = 0x1f70;

// NPC dialogue identifies a speaker, but the same line can have multiple speakers.
inline constexpr std::uint16_t NPC_DIALOGUE_TAG = 0x446f;

// NPC spawn: field 3 is the combat ID; fields 4 and 32 repeat its template ID.
inline constexpr std::uint16_t NPC_SPAWN_TAG = 0x6f68;

// Field object state: the object ID is distinct from its optional operator.
inline constexpr std::uint16_t OBJECT_STATE_TAG = 0x6f7c;

// Entity death/respawn. Field 1 is the combat entity id; field 2 is empty on
// death and carries a nested {1: respawn_id} on respawn.
inline constexpr std::uint16_t DEATH_TAG = 0x6f52;
inline constexpr std::uint16_t KILL_REPORT_TAG = 0x6f55;

// Only the short form is eligible. Aggro clears can also carry field 2 == 1.
inline constexpr std::uint16_t DESPAWN_TAG = 0x6f2e;
inline constexpr std::uint32_t DESPAWN_ENTITY_FIELD = 1;
inline constexpr std::uint32_t DESPAWN_STATE_FIELD = 2;

// Local player zone transition (position plus two different zone hashes).
inline constexpr std::uint16_t ZONE_CHANGE_TAG = 0x7a6c;

// Skill-cast announcement: field 18 marks both Q types; field 5 covers the full ability.
inline constexpr std::uint16_t CAST_TAG = 0x4474;

// Field numbers of complete direct-damage records.
inline constexpr std::uint32_t FIELD_TARGET_ID = 2; // target entity id
inline constexpr std::uint32_t FIELD_CASTER_ID = 3; // attacker entity id
// field 8 can omit absorbed damage, so the meter totals field 5
inline constexpr std::uint32_t FIELD_DAMAGE = 5; // nested {1: value}, total/raw damage, x2 units
inline constexpr std::uint32_t FIELD_HEALTH = 9; // nested {1: hp}, x2 units
// Hit outcome does not identify a player: mobs can also evade (result 9).
inline constexpr std::uint32_t FIELD_HIT_RESULT = 6; // varint
// Set (1) on a killing blow. This is the only reliable death signal for the
// local player: their own death is not echoed back as a 0x6f52 record.
inline constexpr std::uint32_t FIELD_KILLED = 7; // varint
inline constexpr std::uint32_t FIELD_HEAVY = 19; // nonzero flag, not a damage multiplier

inline constexpr std::uint32_t DOT_CASTER_FIELD = 4;
inline constexpr std::uint32_t DOT_TARGET_FIELD = 2;
inline constexpr std::uint32_t DOT_DAMAGE_FIELD = 3; // varint, doubled HP

inline constexpr std::uint32_t HEAL_TARGET_FIELD = 2;
inline constexpr std::uint32_t HEAL_CASTER_FIELD = 3;
inline constexpr std::uint32_t HEAL_AMOUNT_FIELD = 5; // varint, doubled HP
inline constexpr std::uint32_t HOT_TARGET_FIELD = 2;
inline constexpr std::uint32_t HOT_AMOUNT_FIELD = 3; // varint, doubled HP
inline constexpr std::uint32_t HOT_CASTER_FIELD = 4;

// Q presence and the full ability window are carried by the announcement itself.
inline constexpr std::uint32_t CAST_CASTER_FIELD = 1;
inline constexpr std::uint32_t CAST_TOTAL_FIELD = 5;	// varint, doubled full-window milliseconds
inline constexpr std::uint32_t CAST_SPECIAL_FIELD = 18; // varint, 1 = Q ability

// fields 6 and 7 encode each equipped weapon as twice its ID
inline constexpr std::uint32_t WEAPON_FIRST_FIELD = 6;	// first weapon slot (2 * id)
inline constexpr std::uint32_t WEAPON_SECOND_FIELD = 7; // second weapon slot (2 * id)

// dagger ID inferred by elimination in the recorded profiles
enum class WeaponType : std::uint8_t
{
	DAGGERS = 1,
	SWORD_AND_SHIELD = 2,
	GREATSWORD = 3,
	STAFF = 4,
	LONGBOW = 5,
	CROSSBOW = 6,
	WAND = 7,
	SPEAR = 8,
	ORB = 9,
};

inline constexpr auto MAX_WEAPON_ID = static_cast<std::uint8_t>(WeaponType::ORB);

// A raw weapon field carries 2 * id; unsupported or odd values remain unknown.
inline std::uint8_t weaponIdFromField(std::uint64_t value)
{
	if (value < 2 || value > 2 * MAX_WEAPON_ID || (value & 1))
	{
		return 0;
	}

	return static_cast<std::uint8_t>(value / 2);
}

// The damage protocol carries the visible entity ID in doubled units.
inline constexpr std::uint32_t VISIBLE_ENTITY_ID_FIELD = 1;
inline constexpr std::uint32_t VISIBLE_NAME_FIELD = 24;	   // string
inline constexpr std::uint32_t VISIBLE_CHAR_ID_FIELD = 25; // varint
inline constexpr std::uint32_t EFFECT_OWNER_FIELD = 2;	   // varint inside an effect

inline constexpr std::uint32_t LOGIN_CHARACTER_ID_FIELD = 2;
inline constexpr std::uint32_t LOGIN_CHARACTER_NAME_FIELD = 3;
inline constexpr std::uint32_t LOGIN_EFFECTS_FIELD = 4; // repeated, nested

inline constexpr std::uint32_t DIALOGUE_SPEAKER_FIELD = 1; // bytes: raw varint entity id
inline constexpr std::uint32_t DIALOGUE_KEY_FIELD = 2;

// Field numbers of a death/respawn record (0x6f52).
inline constexpr std::uint32_t DEATH_ENTITY_FIELD = 1; // varint: combat entity id
inline constexpr std::uint32_t DEATH_STATE_FIELD = 2;  // wire 2: empty = died

// Field numbers of a zone-transition record (0x7a6c).
inline constexpr std::uint32_t ZONE_OLD_FIELD = 2; // varint: previous zone hash
inline constexpr std::uint32_t ZONE_NEW_FIELD = 3; // varint: next zone hash

struct DamageEvent
{
	std::uint32_t skill_traits = 0;
	bool has_target_hp = false;
	bool has_hit_result = false;
	bool has_damage = false;
	bool has_passed_damage = false;
	std::uint64_t passed_damage = 0;
	std::uint64_t cast_id = 0;
	std::uint64_t skill_id = 0;
	std::uint64_t defense_cast_id = 0;
	std::uint64_t defense_skill_id = 0;
	std::uint64_t damage = 0;	  // field 5 / 2 (total damage, always present on a hit)
	std::uint64_t target_hp = 0;  // field 9 / 2 (0 when absent)
	std::uint64_t caster_id = 0;  // field 3
	std::uint64_t target_id = 0;  // field 2
	std::uint64_t hit_result = 0; // field 6
	bool killed = false;		  // field 7 (1 = this hit killed the target)
	bool heavy = false;			  // field 19; damage already includes the amplification

	bool isCritical() const
	{
		// Only outcome 6 was confirmed on the dummy. A maximum roll alone is ambiguous.
		return has_hit_result && hit_result == 6;
	}
};

// A confirmed periodic damage tick (0x4a62).
struct DotEvent
{
	std::uint64_t skill_id = 0;
	std::uint64_t cast_id = 0;
	std::uint64_t effect_id = 0;
	std::uint64_t damage = 0;
	std::uint64_t caster_id = 0;
	std::uint64_t target_id = 0;
};

struct EffectEvent
{
	std::uint64_t skill_id = 0;
	std::uint64_t cast_id = 0;
	std::uint64_t target_id = 0;
	std::uint64_t caster_id = 0;
	std::uint64_t effect_id = 0;
	std::uint64_t previous = 0;
	std::uint64_t instance = 0;
};

// A heal from a direct cast (0x4a70) or a periodic tick (0x4a63). The amount is
// already halved (the wire carries doubled HP).
struct HealEvent
{
	std::uint64_t amount = 0;
	std::uint64_t caster_id = 0;
	std::uint64_t target_id = 0;
	std::uint64_t skill_id = 0;
	std::uint64_t effect_id = 0;
	std::uint32_t skill_traits = 0;
};

// The full ability window covers Q charging without guessing a skill-specific impact.
struct CastEvent
{
	std::uint64_t caster_id = 0;
	std::uint64_t cast_id = 0;
	std::uint64_t skill_id = 0;
	bool defense = false;
	bool player_action = false; // nonzero action sequence in field 3, with cast/skill IDs
	std::uint64_t total_ms = 0; // raw field 5; zero means no duration was provided
	bool q_attack = false;		// field 18 == 1, shared by both Q attack types
};

enum class Charge : std::uint8_t
{
	UNKNOWN,
	UNEQUIPPED,
	PLUS_10,
	PLUS_15,
};

enum class ItemUse
{
	OTHER,
	SINGLE,
	LAST_CHARGE,
};

struct EntityStats
{
	std::uint64_t entity_id = 0;
	std::optional<std::uint64_t> hp;
	std::optional<std::uint64_t> max_hp;
	std::optional<std::uint64_t> loss_rate; // 1/10000 HP per second; empty field clears it
	std::optional<Charge> charge;			// absent when this update does not touch the slot
};

struct CharacterName
{
	std::uint64_t char_id;
	std::string name;
};

// Profile views borrow the message body for the duration of Decoder::onMessage.
struct RosterUpdate
{
	std::uint64_t party_id = 0;
	std::uint64_t leader_id = 0;
	std::vector<std::span<const std::uint8_t>> profiles;
};

// A named visible entity: the combat entity id and character id behind a name.
struct VisibleEntity
{
	std::string name;
	std::uint64_t char_id = 0;
	std::uint64_t entity_id = 0;
	Charge charge = Charge::UNKNOWN;
};

struct NpcSpawn
{
	std::uint64_t entity_id = 0;
	std::uint64_t template_id = 0;
};

// A death/respawn event. `died` is true when field 2 is an empty string (the
// entity was removed from the world) and false when it carries the respawn id.
struct DeathEvent
{
	std::uint64_t entity_id = 0;
	bool died = false;
};

// Decodes a 0x4a7f result, including outcomes without damage (no field 5).
std::optional<DamageEvent> decodeDirect(std::span<const std::uint8_t> body);

// Rejects missing fields, zero damage and negative ZigZag damage.
std::optional<DotEvent> decodeDot(std::span<const std::uint8_t> body);

std::optional<EffectEvent> decodeEffect(std::uint16_t opcode, std::span<const std::uint8_t> body);

// Same rejection rules for healing: missing fields, zero or negative amounts.
std::optional<HealEvent> decodeHeal(std::span<const std::uint8_t> body);
std::optional<HealEvent> decodeHot(std::span<const std::uint8_t> body);

// Decodes a 0x4474 cast; requires a nonzero caster. Optional visual metadata
// never invalidates an otherwise accepted cast.
std::optional<CastEvent> decodeCast(std::span<const std::uint8_t> body);
// Both stationary and roll variants, confirmed by the annotated block capture.
bool isDefenseSkill(std::uint64_t skill_id);

std::optional<EntityStats> decodeEntityStats(std::span<const std::uint8_t> body);
std::optional<Charge> decodeLocalCharge(std::uint16_t opcode, std::span<const std::uint8_t> body);
ItemUse decodeItemUse(std::span<const std::uint8_t> body);

std::optional<CharacterName> decodeLoginCharacter(std::span<const std::uint8_t> body);
std::optional<std::uint64_t> decodeLoginEntity(std::span<const std::uint8_t> body);
RosterUpdate decodeRoster(std::uint16_t opcode, std::span<const std::uint8_t> body);

// Decodes a 0x6f79 body. Returns nullopt unless a plausible name, a character
// id and a combat entity id are all present.
std::optional<VisibleEntity> decodeVisible(std::span<const std::uint8_t> body);

std::optional<std::uint64_t> decodeNpcSpeaker(std::span<const std::uint8_t> body);

// Requires a nonzero combat ID and matching nonzero template fields.
std::optional<NpcSpawn> decodeNpcSpawn(std::span<const std::uint8_t> body);
std::optional<std::uint64_t> decodeMechanism(std::span<const std::uint8_t> body);

// Decodes a 0x6f52 body. Returns nullopt when the entity id or the state field
// is missing.
std::optional<DeathEvent> decodeDeath(std::span<const std::uint8_t> body);

// A kill report identifies the victim but contributes no additional damage.
std::optional<std::uint64_t> decodeKillReport(std::span<const std::uint8_t> body);
// Only {1: entity, 2: 1} can stop a caster without marking a death.
std::optional<std::uint64_t> decodeDespawn(std::span<const std::uint8_t> body);

// True when the 0x7a6c body carries two different zone hashes (a real zone
// transition rather than an in-zone movement).
bool isZoneTransition(std::span<const std::uint8_t> body);

// Rejects binary garbage so a coincidental field signature never stores a bogus
// name: valid UTF-8, 2-40 units, no control chars.
bool plausibleName(std::span<const std::uint8_t> bytes);

// Same sanity check but for internal entity identifiers (longer ASCII names).
bool plausibleEntityName(std::span<const std::uint8_t> bytes);

}
