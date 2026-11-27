#include "npcap.h"

#include <winsock2.h>
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace dps
{
namespace
{

constexpr int PCAP_ERRBUF_SIZE = 256;
constexpr std::uint32_t PCAP_NETMASK_UNKNOWN = 0xffffffffu;
constexpr int DLT_EN10MB = 1;

// A boss fight floods the stream with thousands of packets per second. The
// driver's default kernel buffer overflows under that load and silently drops
// most of the traffic, so size it up front to absorb bursts between drains.
constexpr int CAPTURE_BUFFER_BYTES = 64 * 1024 * 1024;

// Minimal ABI-compatible declarations for the Npcap API, resolved at
// runtime from wpcap.dll so the build has no Npcap SDK dependency. Only the
// fields read here are declared; `pcap_t` stays opaque.
struct PcapPkthdr
{
	std::int32_t tv_sec;
	std::int32_t tv_usec;
	std::uint32_t caplen;
	std::uint32_t len;
};

struct PcapAddr
{
	PcapAddr *next;
	sockaddr *addr;
	sockaddr *netmask;
	sockaddr *broadaddr;
	sockaddr *dstaddr;
};

struct PcapIf
{
	PcapIf *next;
	char *name;
	char *description;
	PcapAddr *addresses;
	std::uint32_t flags;
};

struct pcap_t;
struct bpf_insn;

struct BpfProgram
{
	unsigned int bf_len;
	bpf_insn *bf_insns;
};

using FindAllDevsFn = int (*)(PcapIf **, char *);
using FreeAllDevsFn = void (*)(PcapIf *);
using CreateFn = pcap_t *(*)(const char *, char *);
using SetSnaplenFn = int (*)(pcap_t *, int);
using SetPromiscFn = int (*)(pcap_t *, int);
using SetTimeoutFn = int (*)(pcap_t *, int);
using SetBufferSizeFn = int (*)(pcap_t *, int);
using ActivateFn = int (*)(pcap_t *);
using CloseFn = void (*)(pcap_t *);
using DataLinkFn = int (*)(pcap_t *);
using NextExFn = int (*)(pcap_t *, PcapPkthdr **, const std::uint8_t **);
using GetErrFn = char *(*)(pcap_t *);
using CompileFn = int (*)(pcap_t *, BpfProgram *, const char *, int, std::uint32_t);
using SetFilterFn = int (*)(pcap_t *, BpfProgram *);
using FreeCodeFn = void (*)(BpfProgram *);
using CaptureHandle = std::unique_ptr<pcap_t, CloseFn>;

struct Wpcap
{
	HMODULE library = nullptr;
	FindAllDevsFn find_all_devs = nullptr;
	FreeAllDevsFn free_all_devs = nullptr;
	CreateFn create = nullptr;
	SetSnaplenFn set_snaplen = nullptr;
	SetPromiscFn set_promisc = nullptr;
	SetTimeoutFn set_timeout = nullptr;
	SetBufferSizeFn set_buffer_size = nullptr;
	ActivateFn activate = nullptr;
	CloseFn close = nullptr;
	DataLinkFn data_link = nullptr;
	NextExFn next_ex = nullptr;
	GetErrFn get_err = nullptr;
	CompileFn compile = nullptr;
	SetFilterFn set_filter = nullptr;
	FreeCodeFn free_code = nullptr;

	Wpcap()
	{
		std::wstring system_directory(MAX_PATH, L'\0');
		const UINT length = GetSystemDirectoryW(system_directory.data(), static_cast<UINT>(system_directory.size()));

		if (length && length < system_directory.size())
		{
			system_directory.resize(length);
			const auto path = system_directory + L"\\Npcap\\wpcap.dll";
			// Never load elevated code from the EXE directory, CWD or PATH.
			library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

			if (!library)
			{
				// Preserve support for the compatible installation layout.
				library = LoadLibraryExW(L"wpcap.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
			}
		}

		if (!library)
		{
			throw std::runtime_error("Npcap не установлен.\nБезопасный режим без него нельзя включить.\nУстановите Npcap с сайта https://npcap.com или смените режим кнопкой со щитом вверху.");
		}

		find_all_devs = reinterpret_cast<FindAllDevsFn>(GetProcAddress(library, "pcap_findalldevs"));
		free_all_devs = reinterpret_cast<FreeAllDevsFn>(GetProcAddress(library, "pcap_freealldevs"));
		create = reinterpret_cast<CreateFn>(GetProcAddress(library, "pcap_create"));
		set_snaplen = reinterpret_cast<SetSnaplenFn>(GetProcAddress(library, "pcap_set_snaplen"));
		set_promisc = reinterpret_cast<SetPromiscFn>(GetProcAddress(library, "pcap_set_promisc"));
		set_timeout = reinterpret_cast<SetTimeoutFn>(GetProcAddress(library, "pcap_set_timeout"));
		set_buffer_size = reinterpret_cast<SetBufferSizeFn>(GetProcAddress(library, "pcap_set_buffer_size"));
		activate = reinterpret_cast<ActivateFn>(GetProcAddress(library, "pcap_activate"));
		close = reinterpret_cast<CloseFn>(GetProcAddress(library, "pcap_close"));
		data_link = reinterpret_cast<DataLinkFn>(GetProcAddress(library, "pcap_datalink"));
		next_ex = reinterpret_cast<NextExFn>(GetProcAddress(library, "pcap_next_ex"));
		get_err = reinterpret_cast<GetErrFn>(GetProcAddress(library, "pcap_geterr"));
		compile = reinterpret_cast<CompileFn>(GetProcAddress(library, "pcap_compile"));
		set_filter = reinterpret_cast<SetFilterFn>(GetProcAddress(library, "pcap_setfilter"));
		free_code = reinterpret_cast<FreeCodeFn>(GetProcAddress(library, "pcap_freecode"));

		const bool can_capture = find_all_devs && free_all_devs && create && set_snaplen && set_promisc && set_timeout && set_buffer_size && activate && close && data_link && next_ex && get_err;
		const bool can_filter = compile && set_filter && free_code;

		if (!can_capture || !can_filter)
		{
			FreeLibrary(library);
			library = nullptr;
			throw std::runtime_error("Npcap несовместим с оверлеем.\nОбновите или переустановите Npcap.");
		}
	}

	~Wpcap()
	{
		if (library)
		{
			FreeLibrary(library);
		}
	}

	Wpcap(const Wpcap &) = delete;
	Wpcap &operator=(const Wpcap &) = delete;
};

// Keep function pointers valid for the lifetime of every open capture handle.
const Wpcap &wpcap()
{
	static const Wpcap instance;
	return instance;
}

std::string format_address(const Address &address)
{
	return std::format("{}.{}.{}.{}", address[0], address[1], address[2], address[3]);
}

std::string capture_filter(std::span<const Connection> endpoints, int data_link)
{
	// Non-initial fragments have no TCP ports. Keep the address pair so --raw
	// can still record them, while parseInbound keeps them out of TCP reassembly.
	std::string ip;

	for (const auto &endpoint : endpoints)
	{
		if (!ip.empty())
		{
			ip += " or ";
		}

		ip += std::format(
			"(ip and src host {} and dst host {} and ip proto 6 and "
			"((ip[6:2] & 0x1fff != 0) or (tcp src port {} and tcp dst port {})))",
			format_address(endpoint.remote),
			format_address(endpoint.local),
			endpoint.remote_port,
			endpoint.local_port);
	}

	ip = '(' + ip + ')';

	if (data_link == DLT_EN10MB)
	{
		// Each vlan term advances subsequent offsets by four bytes. Check the
		// untagged, single-tagged and double-tagged tuples in that order. Leave
		// deeper stacks to the application to retain support for arbitrary nesting.
		// Apply offsets to the whole endpoint union, not separately per connection.
		return std::format("{0} or (vlan and ({0} or (vlan and ({0} or vlan))))", ip);
	}

	return ip;
}

void install_capture_filter(const Wpcap &lib, pcap_t *handle, std::span<const Connection> endpoints, int data_link)
{
	const auto filter = capture_filter(endpoints, data_link);
	BpfProgram program{};

	if (lib.compile(handle, &program, filter.c_str(), 1, PCAP_NETMASK_UNKNOWN) != 0)
	{
		throw NpcapError("Не удалось подготовить фильтр Npcap.", lib.get_err(handle));
	}

	const std::unique_ptr<BpfProgram, FreeCodeFn> instructions(&program, lib.free_code);

	if (lib.set_filter(handle, instructions.get()) != 0)
	{
		throw NpcapError("Не удалось применить фильтр Npcap.", lib.get_err(handle));
	}
}

// Returns the byte offset of the IPv4 header inside a link-layer frame, or
// (size_t)-1 when the frame is too short to contain one.
std::size_t ipv4_offset(int data_link, std::span<const std::uint8_t> frame)
{
	switch (data_link)
	{
		case DLT_EN10MB:
			if (frame.size() < 14)
			{
				return static_cast<std::size_t>(-1);
			}

			{
				std::uint16_t ether_type = static_cast<std::uint16_t>((frame[12] << 8) | frame[13]);
				std::size_t offset = 14;

				while (ether_type == 0x8100 || ether_type == 0x88a8) // 802.1Q / 802.1ad tags
				{
					if (frame.size() < offset + 4)
					{
						return static_cast<std::size_t>(-1);
					}

					ether_type = static_cast<std::uint16_t>((frame[offset + 2] << 8) | frame[offset + 3]);
					offset += 4;
				}

				return offset;
			}

		case 0: // DLT_NULL loopback
			return 4;

		case 12: // DLT_RAW
		case 101:
			return 0;

		default:
			return 0; // assume the frame already begins with the IP header
	}
}

class NpcapSource final: public PacketSource
{
public:
	NpcapSource(CaptureHandle capture, int link_type)
		: handle(std::move(capture))
		, data_link(link_type)
	{
	}

	std::size_t receive(std::span<std::uint8_t> buffer) override
	{
		PcapPkthdr *header = nullptr;
		const std::uint8_t *data = nullptr;
		const int result = wpcap().next_ex(handle.get(), &header, &data);

		if (result != 1)
		{
			if (result == 0)
			{
				return 0; // read timeout, no packet available
			}

			const char *message = wpcap().get_err(handle.get());
			throw NpcapError("Ошибка захвата Npcap.", message);
		}

		const std::span<const std::uint8_t> frame(data, header->caplen);
		const std::size_t offset = ipv4_offset(data_link, frame);

		if (offset == static_cast<std::size_t>(-1) || frame.size() <= offset)
		{
			return 0; // truncated or non-IP link frame
		}

		const auto ip = frame.subspan(offset);

		if (ip.size() > buffer.size())
		{
			return 0; // larger than the receive buffer; drop
		}

		std::memcpy(buffer.data(), ip.data(), ip.size());
		capture_timestamp = std::chrono::system_clock::time_point{
			std::chrono::seconds(header->tv_sec) + std::chrono::microseconds(header->tv_usec)};

		return ip.size();
	}

	std::optional<std::chrono::system_clock::time_point> captureTimestamp() const override
	{
		return capture_timestamp;
	}

private:
	CaptureHandle handle;
	int data_link;
	std::optional<std::chrono::system_clock::time_point> capture_timestamp;
};

} // namespace

bool npcapAvailable()
{
	try
	{
		const Wpcap probe;

		return true;
	} catch (const std::runtime_error &)
	{
		return false;
	}
}

std::unique_ptr<PacketSource> openNpcap(const Connection &endpoint)
{
	return openNpcap(std::span(&endpoint, 1));
}

std::unique_ptr<PacketSource> openNpcap(std::span<const Connection> endpoints)
{
	if (endpoints.empty())
	{
		throw std::runtime_error("Нет соединений для захвата Npcap.");
	}

	const auto &endpoint = endpoints.front();

	for (const auto &candidate : endpoints)
	{
		if (candidate.local != endpoint.local)
		{
			throw std::runtime_error("Соединения захвата относятся к разным интерфейсам.");
		}
	}

	const Wpcap &lib = wpcap();

	char error[PCAP_ERRBUF_SIZE]{};
	PcapIf *devices = nullptr;

	if (lib.find_all_devs(&devices, error) != 0)
	{
		throw NpcapError("Не удалось получить список сетевых адаптеров.", error);
	}

	std::unique_ptr<PcapIf, FreeAllDevsFn> device_list(devices, lib.free_all_devs);
	std::uint32_t local = 0;
	std::memcpy(&local, endpoint.local.data(), 4);

	std::string device_name;

	for (PcapIf *device = devices; device; device = device->next)
	{
		// Npcap's loopback device has no ordinary IPv4 adapter address.
		if (endpoint.local[0] == 127 && device->name && std::strcmp(device->name, "\\Device\\NPF_Loopback") == 0)
		{
			device_name = device->name;
			break;
		}

		for (PcapAddr *address = device->addresses; address; address = address->next)
		{
			if (address->addr && address->addr->sa_family == AF_INET)
			{
				const auto *in = reinterpret_cast<const sockaddr_in *>(address->addr);

				if (in->sin_addr.S_un.S_addr == local)
				{
					device_name = device->name;
					break;
				}
			}
		}

		if (!device_name.empty())
		{
			break;
		}
	}

	device_list.reset();

	if (device_name.empty())
	{
		throw std::runtime_error("Сетевой адаптер игры не найден.");
	}

	// Build the handle by hand instead of pcap_open_live: the kernel buffer must
	// be sized before the handle activates, and pcap_open_live activates
	// immediately. See CAPTURE_BUFFER_BYTES for why the size matters.
	CaptureHandle handle(lib.create(device_name.c_str(), error), lib.close);

	if (!handle)
	{
		throw NpcapError("Не удалось открыть сетевой адаптер игры.", (device_name + ": " + error).c_str());
	}

	const auto require = [&](int result, const char *operation) {
		if (result < 0)
		{
			throw NpcapError(operation, lib.get_err(handle.get()));
		}
	};

	require(lib.set_buffer_size(handle.get(), CAPTURE_BUFFER_BYTES), "Не удалось задать буфер Npcap.");
	require(lib.set_snaplen(handle.get(), 65535), "Не удалось задать размер пакета Npcap.");
	require(lib.set_promisc(handle.get(), 0), "Не удалось настроить режим адаптера Npcap.");
	require(lib.set_timeout(handle.get(), 100), "Не удалось задать таймаут Npcap.");
	require(lib.activate(handle.get()), "Не удалось запустить захват Npcap.");

	const int data_link = lib.data_link(handle.get());
	install_capture_filter(lib, handle.get(), endpoints, data_link);
	return std::make_unique<NpcapSource>(std::move(handle), data_link);
}

} // namespace dps
