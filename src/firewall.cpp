#include <windows.h>
#include <netfw.h>
#include <wrl/client.h>

#include "firewall.h"

#include <string>
#include <string_view>
#include <vector>

namespace dps
{
namespace
{
using Microsoft::WRL::ComPtr;
constexpr long CAPTURE_PROFILES = NET_FW_PROFILE2_DOMAIN | NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_PUBLIC;

struct ComApartment
{
	HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	~ComApartment()
	{
		if (SUCCEEDED(result))
		{
			CoUninitialize();
		}
	}
};

struct Bstr
{
	BSTR value = nullptr;

	~Bstr()
	{
		SysFreeString(value);
	}

	std::wstring_view view() const
	{
		return value ? std::wstring_view(value, SysStringLen(value)) : std::wstring_view{};
	}
};

struct Variant
{
	VARIANT value{};

	~Variant()
	{
		VariantClear(&value);
	}
};

bool same_path(const std::wstring &exe, std::wstring_view rule_path)
{
	if (rule_path.empty())
	{
		return false;
	}

	const std::wstring path(rule_path);
	const DWORD size = ExpandEnvironmentStringsW(path.c_str(), nullptr, 0);

	if (!size)
	{
		return false;
	}

	std::wstring expanded(size, L'\0');

	if (ExpandEnvironmentStringsW(path.c_str(), expanded.data(), size) != size)
	{
		return false;
	}

	return CompareStringOrdinal(exe.c_str(), -1, expanded.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool any(BSTR value)
{
	return !value || !*value || std::wstring_view(value) == L"*";
}

bool covers_capture(INetFwRule &rule, long protocol)
{
	Bstr local_address, remote_address, local_port, remote_port, service, interface_types;
	Variant interfaces;

	return SUCCEEDED(rule.get_LocalAddresses(&local_address.value)) && any(local_address.value) && SUCCEEDED(rule.get_RemoteAddresses(&remote_address.value)) && any(remote_address.value) && SUCCEEDED(rule.get_ServiceName(&service.value)) && any(service.value) && SUCCEEDED(rule.get_InterfaceTypes(&interface_types.value)) && (any(interface_types.value) || interface_types.view() == L"All") && SUCCEEDED(rule.get_Interfaces(&interfaces.value)) && (interfaces.value.vt == VT_EMPTY || interfaces.value.vt == VT_NULL) && (protocol == NET_FW_IP_PROTOCOL_ANY || (SUCCEEDED(rule.get_LocalPorts(&local_port.value)) && any(local_port.value) && SUCCEEDED(rule.get_RemotePorts(&remote_port.value)) && any(remote_port.value)));
}

std::wstring current_exe()
{
	std::wstring exe(32768, L'\0');
	const DWORD size = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));

	if (!size || size == exe.size())
	{
		return {};
	}

	exe.resize(size);
	return exe;
}

// Result of classifying the current EXE's inbound firewall rules.
struct Inspection
{
	bool ok = false;
	bool allowed = false;				   // enabled inbound rules cover capture on every network profile
	std::vector<std::wstring> block_rules; // names of the block rules that target this EXE
};

Inspection inspect()
{
	Inspection result;
	const ComApartment com;

	if (FAILED(com.result))
	{
		return result;
	}

	ComPtr<INetFwPolicy2> policy;

	if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(policy.GetAddressOf()))))
	{
		return result;
	}

	NET_FW_MODIFY_STATE modify_state{};

	if (FAILED(policy->get_LocalPolicyModifyState(&modify_state)) || modify_state != NET_FW_MODIFY_STATE_OK)
	{
		return result;
	}

	const std::wstring exe = current_exe();

	if (exe.empty())
	{
		return result;
	}

	ComPtr<INetFwRules> rules;
	ComPtr<IUnknown> iterator;
	ComPtr<IEnumVARIANT> entries;

	if (FAILED(policy->get_Rules(rules.GetAddressOf())) || FAILED(rules->get__NewEnum(iterator.GetAddressOf())) || FAILED(iterator.As(&entries)))
	{
		return result;
	}

	long allowed_profiles = 0;

	while (true)
	{
		Variant entry;
		const HRESULT next = entries->Next(1, &entry.value, nullptr);

		if (next == S_FALSE)
		{
			break;
		}

		if (FAILED(next))
		{
			return result;
		}

		if (entry.value.vt != VT_DISPATCH)
		{
			continue;
		}

		ComPtr<INetFwRule> rule;

		if (FAILED(entry.value.pdispVal->QueryInterface(IID_PPV_ARGS(rule.GetAddressOf()))))
		{
			return result;
		}

		Bstr application;

		if (FAILED(rule->get_ApplicationName(&application.value)))
		{
			return result;
		}

		if (!same_path(exe, application.view()))
		{
			continue;
		}

		VARIANT_BOOL enabled = VARIANT_FALSE;
		NET_FW_RULE_DIRECTION direction{};
		NET_FW_ACTION action{};
		long profiles = 0, protocol = 0;

		if (FAILED(rule->get_Enabled(&enabled)) || FAILED(rule->get_Direction(&direction)) || FAILED(rule->get_Profiles(&profiles)) || FAILED(rule->get_Protocol(&protocol)) || FAILED(rule->get_Action(&action)))
		{
			return result;
		}

		if (enabled == VARIANT_FALSE || direction != NET_FW_RULE_DIR_IN)
		{
			continue;
		}

		if (action == NET_FW_ACTION_BLOCK)
		{
			Bstr name;

			if (SUCCEEDED(rule->get_Name(&name.value)))
			{
				result.block_rules.emplace_back(name.view());
			}
		} else if (protocol == NET_FW_IP_PROTOCOL_TCP || protocol == NET_FW_IP_PROTOCOL_ANY)
		{
			if (covers_capture(*rule.Get(), protocol))
			{
				allowed_profiles |= profiles;
			}
		}
	}

	result.ok = true;
	result.allowed = (allowed_profiles & CAPTURE_PROFILES) == CAPTURE_PROFILES;
	return result;
}

bool remove_rules(const std::vector<std::wstring> &names)
{
	const ComApartment com;

	if (FAILED(com.result))
	{
		return false;
	}

	ComPtr<INetFwPolicy2> policy;

	if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(policy.GetAddressOf()))))
	{
		return false;
	}

	ComPtr<INetFwRules> rules;

	if (FAILED(policy->get_Rules(rules.GetAddressOf())))
	{
		return false;
	}

	for (const auto &name : names)
	{
		Bstr value;
		value.value = SysAllocString(name.c_str());

		if (!value.value || FAILED(rules->Remove(value.value)))
		{
			return false;
		}
	}

	return true;
}
}

bool ensureFirewallRule()
{
	const Inspection info = inspect();

	if (!info.ok)
	{
		return false;
	}

	// Explicit blocks win over an allow rule, including blocks left by the old prompt.
	if (!info.block_rules.empty() && !remove_rules(info.block_rules))
	{
		return false;
	}

	if (info.allowed)
	{
		return true;
	}

	const ComApartment com;
	const std::wstring exe = current_exe();
	ComPtr<INetFwPolicy2> policy;
	ComPtr<INetFwRules> rules;
	ComPtr<INetFwRule> rule;

	if (FAILED(com.result) || exe.empty() || FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(policy.GetAddressOf()))) || FAILED(policy->get_Rules(rules.GetAddressOf())) || FAILED(CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(rule.GetAddressOf()))))
	{
		return false;
	}

	Bstr name, application;
	name.value = SysAllocString(L"tl-dps-overlay");
	application.value = SysAllocString(exe.c_str());

	if (!name.value || !application.value || FAILED(rule->put_Name(name.value)) || FAILED(rule->put_ApplicationName(application.value)) || FAILED(rule->put_Protocol(NET_FW_IP_PROTOCOL_TCP)) || FAILED(rule->put_Direction(NET_FW_RULE_DIR_IN)) || FAILED(rule->put_Profiles(NET_FW_PROFILE2_ALL)) || FAILED(rule->put_Action(NET_FW_ACTION_ALLOW)) || FAILED(rule->put_EdgeTraversal(VARIANT_FALSE)) || FAILED(rule->put_Enabled(VARIANT_TRUE)))
	{
		return false;
	}

	return SUCCEEDED(rules->Add(rule.Get()));
}

}
