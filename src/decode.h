#pragma once

#include "dot_recovery.h"
#include "npc_names.h"
#include "protocol.h"
#include "skills.h"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dps
{

// A caster that has not dealt damage for this long is greying out and its DPS
// freezes (the row stays in the list). Distinct from the combat-clear gap below.
inline constexpr double STALE_SECONDS = 5.0;

// close the combat window without splitting short boss-to-add transitions
inline constexpr double COMBAT_CLEAR_SECONDS = 60.0;

// hold briefly to absorb interleaved boss and add hits
inline constexpr double TARGET_HOLD_SECONDS = 1.0;

enum class Affiliation
{
	UNKNOWN,
	SELF,
	PARTY,
	RAID,
};

// Only snapshots include estimates. Exact counters also drive hit history and crit rates.
struct HitStats
{
	std::uint64_t hits = 0;
	std::uint64_t periodic_hits = 0;
	std::uint64_t heavy_hits = 0;
	std::uint64_t critical_hits = 0;
	std::uint64_t max_hit = 0;
	std::uint64_t estimated_hits = 0;
	std::uint64_t estimated_max_hit = 0;

	void mergeHits(const HitStats &other);
	std::uint64_t hitCount() const;
	std::uint64_t peakHit() const;
	double heavyPercent() const;
	double criticalPercent() const;
};

struct SkillUse
{
	std::uint64_t id = 0;
	std::uint64_t order = 0;
	std::uint32_t traits = 0;
};

struct SkillStat
{
	std::uint64_t id = 0; // stable group key, zero for missing metadata
	std::uint64_t direct = 0;
	std::uint64_t periodic = 0;
	std::uint64_t healing = 0;
	HitStats attacks;
	SkillUse variant;

	std::uint64_t total() const
	{
		return direct + periodic;
	}
};

struct IncomingHit
{
	std::uint64_t damage;
	bool killing_blow = false;
	bool falling = false;
	std::uint64_t order = 0; // Preserve packet order when a late profile merges two histories.
	double elapsed = 0.0;
	std::uint64_t attacker_id = 0;
	std::string attacker_name;
	NpcRank attacker_rank = NpcRank::OTHER;
	DamageType damage_type = DamageType::UNKNOWN;
};

// One player's contribution within the current combat.
struct CasterStat: HitStats
{
	std::uint64_t damage = 0;
	std::uint64_t periodic_damage = 0; // explicit ticks and recovered damage
	std::uint64_t healing = 0;		   // shared healing since the last healing/combat reset
	double last_hit = 0.0;			   // stream seconds of this caster's latest hit
	double record_seconds = -1.0;	   // The first hit sets a baseline, even between two snapshots.
	double active_seconds = 0.0;	   // own accumulated time; summaries include up to 5 s after the last hit
	double clock_last_hit = 0.0;
	bool clock_running = false;
	double dps = 0.0; // damage / active_seconds; frozen once stale
	double hps = 0.0; // shared healing / personal healing time, minimum one second
	double healing_active_seconds = 0.0;
	bool stale = false;
	// death and zone transitions stop the row before the idle timeout
	bool stopped = false;
	Charge charge = Charge::UNKNOWN; // equipment at snapshot time, independent of the target
	Affiliation affiliation = Affiliation::UNKNOWN;
	std::vector<IncomingHit> incoming_hits;

	std::vector<SkillStat> skills;
	void addSkill(const SkillStat &skill);
};

// A player death during the current combat, used for the HP-bar timeline marker.
struct DeathMark
{
	CasterKey caster;			 // preserve the row's owner when the entity ID is reused
	std::uint64_t target_hp = 0; // followed target's HP at the moment of death
	double seconds = 0.0;		 // Stream time survives reordering and late character identification.
};

// an unordered pair because swapping active weapons can switch slots
struct WeaponPair
{
	std::uint8_t first = 0;	 // field 6 / 2
	std::uint8_t second = 0; // field 7 / 2
};

inline constexpr double DEFENSE_RESULT_SECONDS = 2.0;

// Ordered by severity so another component of one Q cannot downgrade its result.
enum class DefensePhase
{
	ACTIVE,
	PERFECT,
	DEFENCE,
	BROKEN,
};

// Relative stream times; the window ages these without changing combat state.
struct DefenseIndicator
{
	DefensePhase phase = DefensePhase::ACTIVE;
	double age = 0.0;
	double remaining = 0.0;
};

struct TargetStep
{
	bool forward;
	bool ranked_only;
};

// Aggregated view of the current (or most recent retained) combat.
struct CombatSummary
{
	bool started = false; // retained combat data present
	double elapsed = 0.0; // active time on the displayed target (idle gaps out)
	// Visible only while the current connection can still extend this combat.
	int reset_countdown = 0;
	// Damage dealt to the target the meter follows: the denominator for each
	// caster's share. Scoped to the current target.
	std::uint64_t total_damage = 0;
	std::uint64_t unassigned_damage = 0; // included in total, never a caster
	// Sum of shared healing since its last reset: the denominator
	// for each caster's healing share.
	std::uint64_t total_healing = 0;
	// One-based position in the same ID order as cycle_target, or zero without a target.
	std::size_t target_position = 0;
	std::size_t target_count = 0;
	bool suspended = false; // Browsing a retained combat at the time capture stopped.
	// Attackers of this target plus current healers, keyed by identity.
	// Players who never hit this target have zero damage and DPS.
	std::map<CasterKey, CasterStat> casters;
	// Resolved names per row. Unnamed rows display their entity ID.
	std::map<CasterKey, std::string> caster_names;
	// Resolved weapon pair per row (both zero when unknown). The
	// overlay picks a role icon from the set of the two ids.
	std::map<CasterKey, WeaponPair> caster_weapons;
	std::map<CasterKey, DefenseIndicator> caster_defenses;
	// Player deaths on the followed target, with that target's HP at each death.
	std::vector<DeathMark> death_marks;
	double snapshot_seconds = 0.0; // Same stream clock as the marks, including idle time.
	// mid-session captures can miss the local player ID, so hits select the target
	std::uint64_t target_id = 0;
	std::uint64_t target_hp = 0;
	std::uint64_t target_max_hp = 0;
	bool has_target_hp = false;
	bool target_max_hp_exact = false;
	// Localized NPC template name. Empty keeps the combat ID visible.
	std::string target_name;
	NpcRank target_rank = NpcRank::OTHER;
	// Q presence is separate from its internal countdown when no duration was sent.
	bool target_q_attack = false;
	double target_cast_remaining = 0.0;
};

// combat state and name directories for one captured connection
class Decoder
{
public:
	// `seconds` is a monotonic stream clock (steady-clock elapsed for live capture).
	void onMessage(std::uint16_t opcode, std::span<const std::uint8_t> body, double seconds);

	// Manual reset: drop the current/frozen combat back to the empty state.
	void clear();
	void interruptRecovery();
	bool hasCombat() const
	{
		return started;
	}

	// A suspended capture displays the retained combat with stale rows and no countdown.
	CombatSummary summary(double seconds, bool receiving = true) const;

	// One step in entity ID order. Only the displayed target changes.
	void cycle_target(TargetStep step);

private:
	// The target the summary should display: the manual pin while its target is
	// still in the roster, otherwise the auto target (last-hit hold).
	std::uint64_t shown_target() const;
	bool is_ranked_target(std::uint64_t entity_id) const;
	void reset_combat(double seconds);
	void reset_healing(double seconds);
	CasterKey caster_key(std::uint64_t entity_id) const;
	void remember_name(std::uint64_t char_id, std::string name);
	void remember_entity(std::uint64_t entity_id, std::uint64_t char_id, double seconds);
	void resolve_healing(CasterKey current, double seconds);
	void resolve_damage(CasterKey current, double seconds);
	void remember_player(std::uint64_t entity_id);
	enum class NpcKind
	{
		CREATURE,
		MECHANISM,
	};
	struct NpcInfo
	{
		NpcKind kind;
		std::uint64_t template_id = 0;
		std::string_view mechanism_name; // Points into the embedded catalog.
	};
	void remember_npc(std::uint64_t entity_id, double seconds, NpcInfo npc);
	void discard_target(std::uint64_t entity_id);
	void refresh_combat();
	void remember_login_entity(double seconds);
	void remember_charge(std::uint64_t entity_id, Charge charge);
	void forget_player_entity(std::uint64_t entity_id);
	Charge caster_charge(const CasterKey &key) const;
	void remember_profile(std::span<const std::uint8_t> body, double seconds, std::uint16_t opcode);
	void remember_roster(std::uint16_t opcode, std::span<const std::uint8_t> body, double seconds);
	void update_party(std::uint64_t id, bool replace);
	void remember_member(std::uint64_t char_id, bool raid);
	Affiliation affiliation(const CasterKey &key) const;
	void remember_visible(std::span<const std::uint8_t> body, double seconds);
	void stop_caster(std::uint64_t entity_id, double seconds);
	void stop_all_casters(double seconds);
	void finish_target(std::uint64_t entity_id, double seconds);
	// Matches the summary's roster: this target's attackers plus current healers.
	bool is_listed_caster(const CasterKey &caster, const std::map<CasterKey, CasterStat> &damage_casters) const;
	bool is_player_victim(std::uint64_t entity_id) const;
	void record_incoming(std::uint64_t entity_id, IncomingHit hit, std::uint64_t skill_id, double seconds);
	double incoming_elapsed(double seconds) const;
	// Records a death on every target whose list includes this player.
	void record_death(std::uint64_t entity_id, double seconds);
	void record_clock_stop(std::uint64_t target_id, const CasterKey &key, double seconds);
	void rebuild_caster_clock(std::uint64_t target_id, const CasterKey &key);
	double healing_combat_seconds(double seconds) const;
	void start_healing_clock(const CasterKey &key, double seconds);
	void stop_healing_clock(const CasterKey &key, double seconds);
	void rebuild_healing_clock(const CasterKey &key);
	bool is_combat_caster(const CasterKey &caster) const;
	void observe_defense_cast(const CastEvent &cast, double seconds);
	void observe_defense_result(const DamageEvent &event, double seconds);
	// Ticks may follow removal, or precede the first direct hit on this target.
	struct RecentEffect
	{
		EffectEvent event;
		double seconds;
	};
	std::deque<RecentEffect> recent_effects;
	std::uint64_t tick_cast_skill(const DotEvent &tick, double seconds) const;

	struct HitFlags
	{
		SkillUse skill;
		bool periodic = false;
		bool heavy = false;
		bool critical = false;
	};
	// Shared accumulation for direct and periodic hits: extends the
	// combat window and adds `damage` to the (caster, target) pair.
	void apply_damage(std::uint64_t caster_id, std::uint64_t target_id, std::uint64_t damage, HitFlags flags, bool has_target_hp, std::uint64_t target_hp, double seconds);

	// Adds `amount` to the caster's shared healing total, skipping self-heals
	// (caster == target). Healing is target-independent, so it never extends the
	// combat window or the target's damage rows; the summary includes healers
	// even when they have not dealt damage to the displayed target.
	void apply_heal(const HealEvent &heal, double seconds, bool periodic);

	// In-memory directory scoped to one captured TCP connection.
	std::map<std::uint64_t, std::string> char_to_name;
	std::map<std::uint64_t, std::uint64_t> entity_to_char;
	std::map<std::uint64_t, std::uint64_t> char_to_entity;
	std::set<std::uint64_t> player_entities; // known from combat even without a name
	std::map<std::uint64_t, NpcInfo> npc_entities;
	std::uint64_t login_char_id = 0;
	std::uint64_t login_entity_id = 0;
	std::map<std::uint64_t, Charge> entity_charges;
	Charge local_charge = Charge::UNKNOWN;
	std::uint64_t local_player_entity = 0;
	std::uint64_t created_party_id = 0;
	std::uint64_t party_creator_char_id = 0;
	std::uint64_t party_id = 0;
	std::set<std::uint64_t> party_members;
	std::set<std::uint64_t> raid_members;
	std::optional<double> single_item_use;
	// Equipped weapon pair per character id, from the same profile that carries
	// the name. Keyed by character so a re-mapped entity keeps its class.
	std::map<std::uint64_t, WeaponPair> char_to_weapons;
	// Maximum HP can be announced before the first hit, so it lives with the connection.
	std::map<std::uint64_t, std::uint64_t> entity_max_hp;
	// Use the same identity as damage so a reused entity ID cannot transfer healing.
	struct HealingStat
	{
		std::uint64_t amount = 0;
		std::vector<SkillStat> skills;
		double active_seconds = 0.0;
		double clock_started = 0.0; // measured in global active combat time
		bool clock_running = false;

		double secondsAt(double combat_seconds) const;
	};
	std::map<CasterKey, HealingStat> caster_healing;
	// Value: revival/new action observed; the next direct hit can resume the row.
	// In-flight hits and lingering effects alone cannot revive a dead player.
	std::map<CasterKey, bool> dead_casters;
	// Incoming damage follows the player across targets and revivals.
	std::map<CasterKey, std::vector<IncomingHit>> incoming_history;
	std::uint64_t incoming_order = 0;
	struct DefenseState
	{
		DefensePhase phase = DefensePhase::ACTIVE;
		std::uint64_t cast_id = 0;
		std::uint64_t skill_id = 0;
		std::uint64_t attacker_id = 0;
		std::uint64_t attack_cast_id = 0;
		double started = 0.0;
		double until = 0.0;
	};
	std::map<CasterKey, DefenseState> caster_defenses;
	// The last hit on any target controls retention for the whole combat.
	bool started = false;
	double last_damage_seconds = 0.0;
	enum class TimingKind
	{
		HIT,
		INACTIVE_HIT,
		LATE_HIT, // damage arriving after the target died
		STOP,
		TARGET_STOP,
	};
	struct TimingEvent
	{
		double seconds = 0.0;
		CasterKey caster;
		TimingKind kind = TimingKind::HIT;
		std::uint32_t order = 0; // hit sequence within one capture timestamp
	};
	std::size_t timing_hits = 0;
	std::uint32_t hit_order = 0;
	std::uint64_t skill_order = 0; // common sequence for damage and healing, including equal timestamps
	std::vector<TimingEvent> healing_timing;
	std::size_t healing_clock_starts = 0;
	double healing_elapsed_seconds = 0.0;
	double healing_clock_updated_at = 0.0;
	struct TargetClock
	{
		double last_hit_seconds = 0.0;
		std::uint32_t last_hit_order = 0;
		bool running = false;
		double active_seconds = 0.0;

		void observe(const TimingEvent &event);
		double elapsed(double seconds) const;
		bool older_than(const TargetClock &other) const;
	};
	struct TargetStat
	{
		DotRecovery recovery;
		std::uint64_t damage = 0;
		std::uint64_t hp = 0;
		std::uint64_t highest_hp = 0; // fallback when the server's maximum was missed
		std::optional<std::uint64_t> max_hp_at_death;
		// Attribute updates can include a refill before the first hit of a new attempt.
		std::optional<std::uint64_t> last_hit_hp;
		bool has_hp = false;
		bool awaiting_hp = false;	  // first HP-bearing hit after this target was idle
		bool combat_was_idle = false; // retained across DoT until that first known HP
		TargetClock clock;
		std::map<CasterKey, CasterStat> casters;
		// DoT evidence stays with the original entity even when its player's row moves.
		std::map<CasterKey, CasterKey> damage_sources;
		// Keep stop boundaries when late profiles merge two identities.
		std::vector<TimingEvent> timing;
		// Deaths of this target's casters, for the HP-bar timeline markers.
		std::vector<DeathMark> deaths;
		bool q_attack = false;
		struct QCast
		{
			std::uint64_t skill_id = 0;
			double started = 0.0;
		};
		// Match actual Q results, not ordinary hits inside the visible Q window.
		std::map<std::uint64_t, QCast> q_casts;
		// End of the announced ability window; zero means no duration was sent.
		double cast_end = 0.0;
	};
	void recover_damage(CombatSummary &result, const TargetStat &target, double seconds) const;
	void update_target_hp(std::uint64_t target_id, TargetStat &target, std::uint64_t hp);
	std::map<std::uint64_t, TargetStat> targets;
	// The entity id of the most recent damage event: the mob the player is
	// hitting now. Reset with the combat so a stale target never survives.
	std::uint64_t current_target_id = 0;
	// Manual display override set by the target arrows; 0 = follow current_target_id.
	std::uint64_t pinned_target = 0;
};

}
