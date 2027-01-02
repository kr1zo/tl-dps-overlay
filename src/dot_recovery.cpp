#include "dot_recovery.h"
#include "skills.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace dps
{
namespace
{
// Keep only simultaneous contributions and a bounded set of caster/effect pairs.
constexpr std::size_t MAX_ACTIVE = 256;
constexpr std::size_t MAX_SOURCES = 4096;
constexpr double RATE_SCALE = 10000.0;
// Continuous_Damage has no client interval field. Repeated 0x4a62 ticks cluster around one second.
constexpr double TICK_SECONDS = 1.0;
// Allow a single early server update at the boundary, not one per tick.
constexpr double TICK_TOLERANCE = 0.1;
// Do not integrate a stale rate across a long visibility gap. The longest
// isolated effect in the dummy control ran for 12 seconds.
constexpr double MAX_SAMPLE_GAP = 15.0;
// A live rate drop and its replacement belong to one update. Death
// notifications can arrive in later packets, without extending damage time.
constexpr double RATE_CHANGE_WINDOW = 1.0;
constexpr double REMOVAL_WINDOW = 2.0;
}

void DotRecovery::interrupt()
{
	death_time.reset();
	last_hp.reset();
	batch_loss = 0;
	total_rate = 0;
	active.clear();
	ambiguous_rate = 0;
	increase = 0;
	decrease.reset();
	removal.reset();
}

void DotRecovery::resolveSource(CasterKey caster)
{
	// A first profile resolves the anonymous row. Never move a named
	// character's evidence when the server assigns its ID to someone else.
	const CasterKey anonymous{caster.entity_id, 0};

	for (auto &part : active)
	{
		if (part.caster == anonymous)
		{
			part.caster = caster;
		}
	}

	if (decrease && decrease->caster == anonymous)
	{
		decrease->caster = caster;
	}

	// A profile can arrive between removal and the matching rate drop in the same update.
	if (removal && removal_caster == anonymous)
	{
		removal_caster = caster;
	}

	auto it = estimates.lower_bound({anonymous, 0});

	while (it != estimates.end() && it->first.first == anonymous)
	{
		auto entry = estimates.extract(it++);
		entry.key().first = caster;
		auto inserted = estimates.insert(std::move(entry));

		if (inserted.inserted)
		{
			continue;
		}

		auto &known = inserted.position->second;
		const auto &prior = inserted.node.mapped();

		if (!known || !prior)
		{
			known.reset();
			continue;
		}

		known->projected += prior->projected;
		known->tick_damage += prior->tick_damage;
		known->observed += prior->observed;
		known->confirmed += prior->confirmed;

		for (const auto &[id, weight] : prior->skill_weights)
		{
			known->addWeight(id, weight);
		}

		known->selectProjection();
	}
}

void DotRecovery::forgetSource(std::uint64_t caster)
{
	// Retire unresolved bindings only. Completed named estimates stay
	// attached to the historical row, including its explicit-tick exclusions.
	const CasterKey anonymous{caster, 0};
	auto it = estimates.lower_bound({anonymous, 0});

	while (it != estimates.end() && it->first.first == anonymous)
	{
		it = estimates.erase(it);
	}

	const auto removed = std::erase_if(active, [&](const auto &part) {
		return part.caster.entity_id == caster;
	});

	if (removed && death_time)
	{
		interrupt();
	}

	if (decrease && decrease->caster.entity_id == caster)
	{
		decrease.reset();
	}
}

void DotRecovery::tick(const DotEvent &event, CasterKey caster)
{
	if (event.damage > std::numeric_limits<std::uint64_t>::max() - ticks)
	{
		throw std::runtime_error("Переполнен счётчик периодического урона.");
	}

	ticks += event.damage;

	// Zero effect ID means the tick cannot be narrowed down further.
	const Source key{caster, event.effect_id};

	if (!estimates.contains(key) && estimates.size() >= MAX_SOURCES)
	{
		// Once the exclusion list is incomplete, no more estimates are safe.
		estimates.clear();
		disabled = true;
		return;
	}

	estimates[key].reset();
}

std::uint64_t DotRecovery::remainder() const
{
	return excess > ticks ? excess - ticks : 0;
}

double DotRecovery::pending(double seconds, double observed, std::uint64_t credited) const
{
	if (disabled || !last_hp || (death_time ? seconds - *death_time > REMOVAL_WINDOW : seconds - last_time > MAX_SAMPLE_GAP))
	{
		return 0.0;
	}

	// The cap uses cumulative projections across refreshes. HP already
	// associated with an effect may still catch up in a later sample.
	const auto include = [&](const Contribution &part) {
		const auto it = estimates.find({part.caster, part.owner.effect_id});

		if ((it == estimates.end() || it->second) && !estimates.contains({part.caster, 0}))
		{
			observed += part.observed;
		}
	};

	if (decrease && (increase || seconds - last_time <= RATE_CHANGE_WINDOW))
	{
		include(*decrease);
	}

	for (const auto &part : active)
	{
		// Without an instance ID the loss is already unassigned, even if the stream stops here.
		if (part.rate != ambiguous_rate)
		{
			include(part);
		}
	}

	return std::max(0.0, observed - static_cast<double>(credited));
}

DotRecovery::Totals DotRecovery::estimate(CasterKey caster, std::map<std::uint64_t, SkillEstimate> *skills) const
{
	if (disabled || estimates.contains({caster, 0}))
	{
		return {};
	}

	Totals totals;

	for (auto it = estimates.lower_bound({caster, 0}); it != estimates.end() && it->first.first == caster; ++it)
	{
		if (const auto &amount = it->second)
		{
			const double projection = amount->projection();
			const double confirmed = amount->confirmed;
			totals.damage += confirmed;
			totals.observed += amount->observed;

			// Keep the HP cap and explicit-tick exclusion at the effect level.
			if (skills && confirmed > 0.0)
			{
				for (const auto &[id, weight] : amount->skill_weights)
				{
					const double contribution = amount->use_ticks ? weight.tick_damage : weight.damage;

					if (contribution <= 0.0)
					{
						continue;
					}

					auto &skill = (*skills)[id];
					const double damage = confirmed * (contribution / projection);
					skill.damage += damage;
					skill.periods += amount->use_ticks ? static_cast<double>(weight.ticks) : weight.periods;
					skill.ticks += weight.ticks;
					const double peak = weight.max_tick * std::min(1.0, confirmed / projection);
					skill.max_tick = std::max(skill.max_tick, std::min(peak, damage));
				}
			}
		}
	}

	return totals;
}

double DotRecovery::Estimate::projection() const
{
	return use_ticks ? tick_damage : projected;
}

void DotRecovery::Estimate::selectProjection()
{
	// Frequent recasts can drain HP before a full tick. Compare accumulated
	// predictions for the caster/effect to absorb delays in HP updates.
	use_ticks = tick_damage > 0.0 && std::abs(tick_damage - observed) < std::abs(projected - observed);

	// A shared effect can move between skills. A tick on one skill cannot
	// establish how much HP another one removed before the refresh.
	if (use_ticks && skill_weights.size() > 1)
	{
		const auto group = skillGroup(skill_weights.begin()->first);

		for (const auto &[id, weight] : skill_weights)
		{
			if (skillGroup(id) != group)
			{
				use_ticks = false;
				break;
			}
		}
	}

	// A model switch alone must not undo damage confirmed by earlier samples.
	confirmed = std::max(confirmed, std::min(projection(), observed));
}

void DotRecovery::Estimate::addWeight(std::uint64_t skill, const SkillEstimate &weight)
{
	constexpr std::size_t MAX_SKILLS_PER_EFFECT = 32;
	auto &total = skill_weights[skill_weights.size() < MAX_SKILLS_PER_EFFECT || skill_weights.contains(skill) ? skill : 0];
	total.damage += weight.damage;
	total.tick_damage += weight.tick_damage;
	total.periods += weight.periods;
	total.ticks += weight.ticks;
	total.max_tick = std::max(total.max_tick, weight.max_tick);
}

void DotRecovery::settle(const Contribution &part)
{
	const Source key{part.caster, part.owner.effect_id};

	if (!estimates.contains(key) && estimates.size() >= MAX_SOURCES)
	{
		return;
	}

	auto &amount = estimates.try_emplace(key, Estimate{}).first->second;

	if (amount)
	{
		// Several refreshes can share a packet timestamp. Cap the total per
		// source and effect, not each sub-frame interval independently.
		amount->projected += part.projected.damage;
		amount->tick_damage += part.projected.tick_damage;
		amount->observed += part.observed;

		// A single effect can be refreshed by a different skill.
		amount->addWeight(part.owner.skill_id, part.projected);
		amount->selectProjection();
	}
}

std::optional<DotRecovery::Contribution> DotRecovery::take_candidate(const EffectEvent &event, CasterKey caster, std::uint64_t instance)
{
	const auto found = std::find_if(active.begin(), active.end(), [&](const auto &part) {
		const auto &owner = part.owner;
		const bool same_source = part.caster == caster && owner.caster_id == event.caster_id;

		return same_source && part.rate == ambiguous_rate && owner.instance == instance && owner.target_id == event.target_id && owner.effect_id == event.effect_id;
	});

	if (found == active.end())
	{
		return {};
	}

	const auto confirmed = *found;
	active.erase(found);
	ambiguous_rate = 0;

	return confirmed;
}

void DotRecovery::finish_change()
{
	if (ambiguous_rate)
	{
		std::erase_if(active, [&](const auto &part) {
			return part.rate == ambiguous_rate;
		});
		ambiguous_rate = 0;
	}

	if (removal)
	{
		std::erase_if(active, [&](const auto &part) {
			return part.owner.instance == removal->instance;
		});
	}

	// A rate can change without replacing the instance. Its next removal
	// must still match both rate and instance before attribution.
	if (increase && decrease)
	{
		decrease->rate = increase;
		active.push_back(*decrease);
	}

	increase = 0;
	decrease.reset();
	removal.reset();
}

void DotRecovery::effect(const EffectEvent &event, CasterKey caster, bool removed, double seconds)
{
	if (death_time)
	{
		if (removed)
		{
			confirm_removal(event, caster, seconds);
		} else if (std::any_of(active.begin(), active.end(), [&](const auto &part) {
			return part.owner.instance == event.instance || part.owner.instance == event.previous;
		}))
		{
			// Unrelated statuses can refresh in the kill packet. Reusing or
			// replacing a frozen instance makes its eventual removal ambiguous.
			interrupt();
		}

		return;
	}

	if (!last_hp)
	{
		return;
	}

	const bool new_instance = !removed && event.instance != event.previous;

	if (new_instance)
	{
		// An instance number is unique within this target. A collision makes
		// both bindings unsafe, even if their rates happen to differ.
		const auto duplicate = std::erase_if(active, [&](const auto &part) {
			return part.owner.instance == event.instance;
		});

		if (duplicate)
		{
			increase = 0;
		}
	}

	if (new_instance && seconds == last_time && increase)
	{
		double phase = TICK_TOLERANCE;

		if (ambiguous_rate)
		{
			// A later removal cannot identify an earlier rate change. Only the
			// adjacent replacement names the previous instance of this update.
			decrease = take_candidate(event, caster, event.previous);
		}

		if (decrease && event.previous == decrease->owner.instance)
		{
			// A replacement from the same cast continues the clock. A recast starts a new one.
			const auto &old = decrease->owner;

			if (event.cast_id && event.cast_id == old.cast_id && event.effect_id == old.effect_id && caster == decrease->caster)
			{
				phase = decrease->tick_phase;
			}

			settle(*decrease);
			decrease.reset();
		}

		// A timed marker can coincide with a rate change without causing it.
		if (!decrease && !ambiguous_rate && active.size() < MAX_ACTIVE && event.caster_id != event.target_id && !isNonDamageEffect(event.effect_id) && !isNpcSkill(event.skill_id))
		{
			active.push_back({event, caster, increase, phase});
		}
	}

	finish_change();

	if (removed)
	{
		removal = event;
		removal_caster = caster;
		removal_time = seconds;
	} else if (event.previous && event.previous != event.instance)
	{
		// A replacement without a matching decrease invalidates the old binding.
		std::erase_if(active, [&](const auto &part) {
			return part.owner.instance == event.previous;
		});
	}
}

void DotRecovery::finish(double seconds)
{
	// A kill clears all rates at once. Only a complete, unambiguous set of
	// contributions can be confirmed by the following per-instance removals.
	if (!last_hp || seconds < last_time || seconds - last_time > MAX_SAMPLE_GAP || active.empty() || increase || decrease || ambiguous_rate || removal)
	{
		interrupt();
		return;
	}

	std::uint64_t remaining = total_rate;

	for (auto it = active.begin(); it != active.end(); ++it)
	{
		const bool duplicate = std::any_of(active.begin(), it, [&](const auto &other) {
			return other.rate == it->rate || other.owner.instance == it->owner.instance;
		});

		if (duplicate || it->rate > remaining)
		{
			interrupt();
			return;
		}

		remaining -= it->rate;
	}

	if (remaining)
	{
		interrupt();
		return;
	}

	death_time = seconds;
}

void DotRecovery::confirm_removal(const EffectEvent &event, CasterKey caster, double seconds)
{
	if (seconds < *death_time || seconds - *death_time > REMOVAL_WINDOW)
	{
		interrupt();
		return;
	}

	const auto part = std::find_if(active.begin(), active.end(), [&](const auto &candidate) {
		return candidate.owner.instance == event.instance;
	});

	if (part == active.end())
	{
		return;
	}

	// Cast IDs can change on removal. Instance, owner and effect must agree.
	if (part->caster != caster || part->owner.effect_id != event.effect_id || part->owner.target_id != event.target_id)
	{
		interrupt();
		return;
	}

	part->removed = true;

	if (std::all_of(active.begin(), active.end(), [](const auto &candidate) {
		return candidate.removed;
	}))
	{
		for (const auto &confirmed : active)
		{
			settle(confirmed);
		}

		interrupt();
	}
}

void DotRecovery::change_rate(std::uint64_t rate)
{
	if (rate > total_rate)
	{
		increase = rate - total_rate;
	} else if (rate < total_rate)
	{
		const auto delta = total_rate - rate;
		const auto matches = [&](const Contribution &part) {
			return part.rate == delta;
		};
		const auto found = std::find_if(active.begin(), active.end(), matches);

		if (found != active.end() && std::count_if(active.begin(), active.end(), matches) > 1)
		{
			ambiguous_rate = delta;

			if (removal)
			{
				if (const auto removed = take_candidate(*removal, removal_caster, removal->instance))
				{
					settle(*removed);
				}

				finish_change();
			}
		} else if (found != active.end())
		{
			const auto &owner = found->owner;

			if (removal && removal->instance == owner.instance)
			{
				if (removal->caster_id == owner.caster_id && removal->effect_id == owner.effect_id)
				{
					settle(*found);
				}
			} else
			{
				decrease = *found;
			}

			active.erase(found);
		} else
		{
			// A capture may start with unbound effects. Only keep contributions
			// which still fit the new total.
			std::uint64_t known = 0;

			for (const auto &part : active)
			{
				known += part.rate;
			}

			if (known > rate)
			{
				active.clear();
			}
		}
	}

	total_rate = rate;
	removal.reset();
}

double DotRecovery::Contribution::due(double elapsed) const
{
	return std::floor((tick_phase + elapsed) / TICK_SECONDS);
}

double DotRecovery::matching_tick_damage(std::uint64_t loss, double elapsed) const
{
	if (!loss || elapsed <= 0.0 || active.size() < 2)
	{
		return 0.0;
	}

	// Never move HP loss between players based on estimated tick timing.
	std::uint64_t known = 0;
	double scheduled = 0.0;

	for (const auto &part : active)
	{
		if (part.caster != active.front().caster)
		{
			return 0.0;
		}

		known += part.rate;
		scheduled += part.due(elapsed) * part.tickDamage();
	}

	const double rate = static_cast<double>(total_rate) / RATE_SCALE;
	const double observed = static_cast<double>(loss);
	const double error = std::abs(observed - scheduled);

	if (known != total_rate || error > rate * TICK_TOLERANCE || error >= std::abs(observed - rate * elapsed))
	{
		return 0.0;
	}

	return scheduled;
}

double DotRecovery::Contribution::tickDamage() const
{
	return static_cast<double>(rate) * TICK_SECONDS / RATE_SCALE;
}

void DotRecovery::observe(std::uint64_t hp, std::uint64_t passed, double seconds, std::optional<std::uint64_t> rate)
{
	const double elapsed = seconds - last_time;

	if (death_time || (last_hp && (elapsed < 0 || elapsed > MAX_SAMPLE_GAP || hp > *last_hp || !*last_hp)))
	{
		interrupt();
	}

	const bool follows_removal = removal && seconds == removal_time && rate && *rate < total_rate;
	const bool can_replace = decrease || (ambiguous_rate && last_hp == hp);
	const bool follows_decrease = can_replace && elapsed == 0 && rate && *rate > total_rate && !increase;

	if (!follows_removal && !follows_decrease)
	{
		finish_change();
	}

	if (elapsed != 0)
	{
		batch_loss = 0;
	}

	if (last_hp)
	{
		const auto drop = *last_hp - hp;
		const auto loss = drop > passed ? drop - passed : 0;

		// An attribute snapshot can already include the next hit in this packet.
		if (passed > drop)
		{
			const auto overlap = std::min(passed - drop, batch_loss);
			batch_loss -= overlap;
			excess -= overlap;
		}

		if (loss > std::numeric_limits<std::uint64_t>::max() - excess)
		{
			throw std::runtime_error("Переполнен счётчик потерь HP.");
		}

		excess += loss;
		batch_loss += loss;

		const double scheduled = matching_tick_damage(loss, elapsed);

		for (auto &part : active)
		{
			const double speed = static_cast<double>(part.rate);
			const double completed = part.due(elapsed);
			const double tick_damage = part.tickDamage();
			const double loss_hp = static_cast<double>(loss);
			part.observed += scheduled > 0.0 ? loss_hp * completed * tick_damage / scheduled : loss_hp * speed / static_cast<double>(total_rate);

			if (elapsed > 0.0)
			{
				part.projected.damage += speed * elapsed / RATE_SCALE;
				part.projected.periods += elapsed / TICK_SECONDS;
				part.tick_phase += elapsed;
				part.projected.ticks += static_cast<std::uint64_t>(completed);
				part.tick_phase -= completed * TICK_SECONDS;
				part.projected.tick_damage += completed * tick_damage;
				part.projected.max_tick = std::max(part.projected.max_tick, tick_damage);
			}
		}
	}

	last_hp = hp;
	last_time = seconds;

	if (rate)
	{
		change_rate(*rate);
	}
}

}
