#pragma once

#include "protocol.h"

#include <compare>
#include <map>
#include <utility>
#include <vector>

namespace dps
{

// The server can reuse an entity ID for a different character during one combat.
struct CasterKey
{
	std::uint64_t entity_id = 0;
	std::uint64_t char_id = 0;
	auto operator<=>(const CasterKey &) const = default;
};

// One target, one combat. Only observed HP can fund an estimate.
class DotRecovery
{
public:
	void observe(std::uint64_t hp, std::uint64_t passed, double seconds, std::optional<std::uint64_t> rate = {});
	void effect(const EffectEvent &event, CasterKey caster, bool removed, double seconds);
	void tick(const DotEvent &event, CasterKey caster);
	void finish(double seconds);
	void resolveSource(CasterKey caster);
	void interrupt();
	void forgetSource(std::uint64_t caster);

	struct Totals
	{
		double damage = 0.0;
		double observed = 0.0;
	};

	struct SkillEstimate
	{
		double damage = 0.0;
		double tick_damage = 0.0;
		double periods = 0.0;
		std::uint64_t ticks = 0;
		double max_tick = 0.0;
	};

	std::uint64_t remainder() const;
	double pending(double seconds, double observed, std::uint64_t credited) const;
	Totals estimate(CasterKey caster, std::map<std::uint64_t, SkillEstimate> *skills = nullptr) const;

private:
	struct Estimate
	{
		double projected = 0.0;
		double tick_damage = 0.0;
		double observed = 0.0;
		double confirmed = 0.0;
		std::map<std::uint64_t, SkillEstimate> skill_weights;
		bool use_ticks = false;

		double projection() const;
		void selectProjection();
		void addWeight(std::uint64_t skill, const SkillEstimate &weight);
	};

	struct Contribution
	{
		EffectEvent owner;
		CasterKey caster;
		std::uint64_t rate = 0;
		double tick_phase = 0.0;
		SkillEstimate projected;
		double observed = 0.0;
		bool removed = false;

		double due(double elapsed) const;
		double tickDamage() const;
	};

	void confirm_removal(const EffectEvent &event, CasterKey caster, double seconds);
	void change_rate(std::uint64_t rate);
	std::optional<Contribution> take_candidate(const EffectEvent &event, CasterKey caster, std::uint64_t instance);
	double matching_tick_damage(std::uint64_t loss, double elapsed) const;
	void settle(const Contribution &part);
	void finish_change();

	std::optional<double> death_time;
	std::optional<std::uint64_t> last_hp;
	double last_time = 0.0;
	std::uint64_t excess = 0;
	std::uint64_t batch_loss = 0;
	std::uint64_t ticks = 0;
	std::uint64_t total_rate = 0;
	std::vector<Contribution> active;

	// Same-timestamp order: remove -> decrease, or decrease -> increase -> replace.
	std::optional<EffectEvent> removal;
	CasterKey removal_caster;
	double removal_time = 0.0;
	std::optional<Contribution> decrease;
	// Equal rates can only be distinguished by an instance in the same update.
	std::uint64_t ambiguous_rate = 0;
	std::uint64_t increase = 0;

	// A real tick supersedes all estimates of this caster/effect, even if it arrives late.
	using Source = std::pair<CasterKey, std::uint64_t>;
	std::map<Source, std::optional<Estimate>> estimates;
	bool disabled = false;
};

}
