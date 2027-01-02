#pragma once

#include <objbase.h>

namespace dps
{

struct ComApartment
{
	HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	ComApartment() = default;
	ComApartment(const ComApartment &) = delete;
	ComApartment &operator=(const ComApartment &) = delete;

	~ComApartment()
	{
		if (SUCCEEDED(result))
		{
			CoUninitialize();
		}
	}
};

}
