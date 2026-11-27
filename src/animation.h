#pragma once

#include <algorithm>

namespace dps
{

// Presentation time is supplied by the window thread, never by packet timestamps.
class AnimatedValue
{
public:
	double value(double now) const
	{
		const double t = duration > 0.0 ? std::clamp((now - started) / duration, 0.0, 1.0) : 1.0;
		const double remaining = 1.0 - t;

		return to + (from - to) * remaining * remaining * remaining;
	}

	void set(double target, double now, double seconds, bool snap = false)
	{
		if (!initialized || snap)
		{
			from = to = target;
			duration = 0.0;
			initialized = true;
		} else if (target != to)
		{
			// A new snapshot continues from the visible value, including mid-flight.
			from = value(now);
			to = target;
			started = now;
			duration = seconds;
		}
	}

	bool active(double now) const
	{
		return from != to && now < started + duration;
	}

	bool rising() const
	{
		return to < from;
	}

private:
	double from = 0.0;
	double to = 0.0;
	double started = 0.0;
	double duration = 0.0;
	bool initialized = false;
};

}
