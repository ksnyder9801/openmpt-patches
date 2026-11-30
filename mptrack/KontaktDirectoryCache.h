// Opt-in, hash-pinned Kontakt workaround. Imports are restored after each restore.
#pragma once
#include <atomic>
#include <optional>
#include <string>
#include <cstddef>
#include <cstring>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <array>
#include <vector>
#include <intrin.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

OPENMPT_NAMESPACE_BEGIN
namespace KontaktDirectoryCache
{
using Access = int (__cdecl *)(const wchar_t *, int);
using ErrorPointer = int *(__cdecl *)();
using DosErrorPointer = unsigned long *(__cdecl *)();
inline std::atomic<Access> originals[2]{};
inline std::recursive_mutex installationMutex[2];

struct ImageSpec
{
	DWORD timestamp, imageSize;
	size_t importOffset, returnOffset, parentOffset, stackDistance;
	const char *sha256;
};
inline constexpr ImageSpec images[] = {
	{0x647d9567, 0x05ebb000, 0x1960c00, 0x6a2ca3, 0x68355e, 0x210, "0C594D43BED1019830944502151E147E1E6A7FD76D9A10DC07CAE0DC33A95849"},
	{0x5b17f5f5, 0x03ff2000, 0x1099858, 0x344ddb, 0x32720c, 0x190, "E8C1624D2B8D2A1E8B64E94E0D48106E601F0EFB68B263255F4AA989F76FD0F5"},
};
inline bool HashMatches(const wchar_t *path, const char *expected) noexcept
{
	HANDLE file = INVALID_HANDLE_VALUE;
	BCRYPT_ALG_HANDLE algorithm = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	bool matches = false;
	try
	{
		file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if(file != INVALID_HANDLE_VALUE && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0)
		{
			DWORD objectSize = 0, received = 0;
			if(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize), &received, 0) >= 0)
			{
				std::vector<unsigned char> object(objectSize);
				if(BCryptCreateHash(algorithm, &hash, object.data(), objectSize, nullptr, 0, 0) >= 0)
				{
					std::array<unsigned char, 65536> buffer;
					DWORD count;
					bool ok = true;
					while(ok)
					{
						if(!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) { ok = false; break; }
						if(!count) break;
						ok = BCryptHashData(hash, buffer.data(), count, 0) >= 0;
					}
					std::array<unsigned char, 32> digest{};
					if(ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0)
					{
						constexpr char hex[] = "0123456789ABCDEF";
						matches = true;
						for(size_t i = 0; i < digest.size(); ++i)
							matches = matches && expected[i * 2] == hex[digest[i] >> 4] && expected[i * 2 + 1] == hex[digest[i] & 15];
					}
				}
				// BCrypt requires its caller-owned object buffer until destruction.
				if(hash) { BCryptDestroyHash(hash); hash = nullptr; }
			}
		}
	} catch(...) { matches = false; }
	if(hash) BCryptDestroyHash(hash);
	if(algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
	if(file != INVALID_HANDLE_VALUE) CloseHandle(file);
	return matches;
}
inline int ValidateModule(HMODULE module) noexcept
{
#ifdef _WIN64
	if(!module) return -1;
	const auto *base = reinterpret_cast<const std::byte *>(module);
	const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if(dos->e_magic != IMAGE_DOS_SIGNATURE) return -1;
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	if(nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return -1;
	for(int version = 0; version < 2; ++version)
	{
		const auto &spec = images[version];
		if(nt->FileHeader.TimeDateStamp != spec.timestamp || nt->OptionalHeader.SizeOfImage != spec.imageSize) continue;
		const auto *call = reinterpret_cast<const unsigned char *>(base + spec.returnOffset - 6);
		int32_t displacement = 0;
		memcpy(&displacement, call + 2, sizeof(displacement));
		if(call[0] != 0xff || call[1] != 0x15 || static_cast<int64_t>(spec.returnOffset) + displacement != static_cast<int64_t>(spec.importOffset)) return -1;
		std::array<wchar_t, 32768> path{};
		const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
		if(!length || length >= path.size()) return -1;
		return HashMatches(path.data(), spec.sha256) ? version : -1;
	}
#else
	(void)module;
#endif
	return -1;
}

struct Entry
{
	bool cacheable = false;
};
struct Context
{
	bool cache = false;
	const void *caller = nullptr;
	const void *parentCaller = nullptr;
	size_t stackDistance = 0;
	unsigned version = 0;
	ErrorPointer error = nullptr;
	DosErrorPointer dosError = nullptr;
	uint64 calls = 0, forwarded = 0, hits = 0;
	std::unordered_map<std::wstring, Entry> paths;
};
inline thread_local Context *active = nullptr;
struct Errors
{
	DWORD win;
	int crt;
	unsigned long dos;
	explicit Errors(const Context &c) : win(GetLastError()), crt(c.error ? *c.error() : 0), dos(c.dosError ? *c.dosError() : 0) {}
	void Restore(const Context &c) const { if(c.error) *c.error() = crt; if(c.dosError) *c.dosError() = dos; SetLastError(win); }
	bool operator==(const Errors &other) const { return win == other.win && crt == other.crt && dos == other.dos; }
};
inline bool Absolute(const wchar_t *p)
{
	return p && ((p[0] && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) || (p[0] == L'\\' && p[1] == L'\\'));
}
inline bool CallerMatches(const Context &c, const void *caller, const void *returnAddressLocation)
{
	if(!c.caller) return true;  // Standalone fixture only.
	if(caller != c.caller) return false;
	// These hash-pinned wrappers have fixed x64 frames at their _waccess call.
	// K6: push rbp + sub rsp,0x200 + call; K5: three pushes + 0x170 + call.
	// Read the wrapper's return address without an expensive stack walk per hit.
	return *reinterpret_cast<const void *const *>(static_cast<const std::byte *>(returnAddressLocation) + c.stackDistance) == c.parentCaller;
}
template<unsigned Version>
__declspec(noinline) int __cdecl Intercept(const wchar_t *path, int mode) noexcept
{
	const auto original = originals[Version].load();
	auto *c = active;
	if(!c || c->version != Version) return original(path, mode);
	const Errors before(*c);
	const bool eligibleCaller = CallerMatches(*c, _ReturnAddress(), _AddressOfReturnAddress());
	++c->calls;
	Entry *entry = nullptr;
	try
	{
		if(path && mode == 0 && c->paths.size() < 4096)
		{
			entry = &c->paths.try_emplace(path).first->second;
			if(c->cache && eligibleCaller && entry->cacheable)
			{
				++c->hits;
				before.Restore(*c);
				return 0;
			}
		}
	} catch(...) { entry = nullptr; }
	before.Restore(*c);
	const int result = original(path, mode);
	const Errors after(*c);
	++c->forwarded;
	if(entry)
	{
		// Only positive, absolute directory results whose CRT/Win32 error state
		// was unchanged. Negative results and ordinary files always pass through.
		if(c->cache && eligibleCaller && result == 0 && before == after && Absolute(path))
		{
			const DWORD attributes = GetFileAttributesW(path);
			entry->cacheable = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
		}
	}
	after.Restore(*c);
	return result;
}
inline void **FindImport(HMODULE module)
{
	auto *base = reinterpret_cast<std::byte *>(module);
	if(!base) return nullptr;
	const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if(dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	if(nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
	const auto size = nt->OptionalHeader.SizeOfImage;
	const auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if(!dir.VirtualAddress || dir.VirtualAddress + dir.Size > size) return nullptr;
	const auto *imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress);
	for(size_t d = 0; d < dir.Size / sizeof(*imports) && imports[d].Name; ++d)
	{
		if(!imports[d].OriginalFirstThunk || !imports[d].FirstThunk) continue;
		for(size_t t = 0; ; ++t)
		{
			const size_t nameOffset = imports[d].OriginalFirstThunk + t * sizeof(IMAGE_THUNK_DATA);
			const size_t addressOffset = imports[d].FirstThunk + t * sizeof(IMAGE_THUNK_DATA);
			if(nameOffset + sizeof(IMAGE_THUNK_DATA) > size || addressOffset + sizeof(IMAGE_THUNK_DATA) > size) break;
			const auto name = reinterpret_cast<const IMAGE_THUNK_DATA *>(base + nameOffset)->u1.AddressOfData;
			if(!name) break;
			if(IMAGE_SNAP_BY_ORDINAL(name) || name + sizeof(IMAGE_IMPORT_BY_NAME) > size) continue;
			const auto *entry = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + name);
			if(strcmp(reinterpret_cast<const char *>(entry->Name), "_waccess") == 0)
				return reinterpret_cast<void **>(base + addressOffset);
		}
	}
	return nullptr;
}
class Scope
{
	std::unique_lock<std::recursive_mutex> lock;
	Context context;
	void **iat = nullptr;
	void *original = nullptr;
	void *hook = nullptr;
	bool installed = false;
	Context *suspended = nullptr;
public:
	Scope(HMODULE module, unsigned version, bool cache = true, bool enforceKnownImport = true)
	{
		if(!module || version > 1) return;
		if(active)
		{
			// A reentrant restore must not borrow the outer restore's cache.
			suspended = active;
			active = nullptr;
			return;
		}
		lock = std::unique_lock<std::recursive_mutex>(installationMutex[version]);
		iat = FindImport(module);
		if(!iat) return;
		// Pin this experiment to the inspected x64 images' import layouts.
		const size_t offset = reinterpret_cast<std::byte *>(iat) - reinterpret_cast<std::byte *>(module);
		if(enforceKnownImport && offset != images[version].importOffset) return;
		original = *iat;
		hook = reinterpret_cast<void *>(version == 0 ? &Intercept<0> : &Intercept<1>);
		HMODULE runtime = nullptr;
		if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(original), &runtime)) return;
		context.error = reinterpret_cast<ErrorPointer>(GetProcAddress(runtime, "_errno"));
		context.dosError = reinterpret_cast<DosErrorPointer>(GetProcAddress(runtime, "__doserrno"));
		if(!context.error || !context.dosError || original == hook) return;
		context.cache = cache; context.version = version;
		if(enforceKnownImport)
		{
			context.caller = reinterpret_cast<std::byte *>(module) + images[version].returnOffset;
			context.parentCaller = reinterpret_cast<std::byte *>(module) + images[version].parentOffset;
			context.stackDistance = images[version].stackDistance;
		}
		originals[version].store(reinterpret_cast<Access>(original));
		DWORD protection;
		if(!VirtualProtect(iat, sizeof(*iat), PAGE_READWRITE, &protection)) return;
		installed = InterlockedCompareExchangePointer(iat, hook, original) == original;
		DWORD unused;
		VirtualProtect(iat, sizeof(*iat), protection, &unused);
		if(installed) active = &context;
	}
	~Scope()
	{
		if(suspended) { active = suspended; return; }
		if(!installed) return;
		active = nullptr;
		DWORD protection, unused;
		bool restored = false;
		if(VirtualProtect(iat, sizeof(*iat), PAGE_READWRITE, &protection))
		{
			restored = InterlockedCompareExchangePointer(iat, original, hook) == hook;
			VirtualProtect(iat, sizeof(*iat), protection, &unused);
		}
		(void)restored;  // A failed restoration leaves a safe passthrough hook.
	}
	const Context &Stats() const { return context; }
	bool Installed() const { return installed; }
};
}
OPENMPT_NAMESPACE_END
