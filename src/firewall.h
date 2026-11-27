#pragma once

namespace dps
{

// Ensures an enabled inbound TCP allow rule covers the current EXE on all profiles,
// removing explicit blocks for this EXE. Failure must not prevent capture: a
// third-party firewall can permit traffic independently of the Windows rules.
bool ensureFirewallRule();

}
