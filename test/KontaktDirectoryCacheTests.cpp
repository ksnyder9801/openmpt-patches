// Build separately; no tracker/plugin state is needed for these hook tests.
#ifdef MPT_KONTAKT_CACHE_STANDALONE_TEST
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
using uint64 = std::uint64_t;
#define OPENMPT_NAMESPACE_BEGIN namespace ProbeTest {
#define OPENMPT_NAMESPACE_END }
#include "../mptrack/KontaktDirectoryCache.h"
using namespace ProbeTest;
void Require(bool ok, const char *message)
{
	if(!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
int main()
{
	HMODULE module = LoadLibraryW(L"KontaktDirectoryCacheFixture.dll");
	Require(module != nullptr, "load fixture");
	auto probe = reinterpret_cast<KontaktDirectoryCache::Access>(GetProcAddress(module, "ProbeAccess"));
	Require(probe != nullptr, "fixture export");
	auto **iat = KontaktDirectoryCache::FindImport(module);
	Require(iat != nullptr, "find _waccess import");
	void *original = *iat;
	Require(KontaktDirectoryCache::ValidateModule(module) == -1, "unknown DLL rejected");
	std::ofstream("sha-fixture.txt") << "abc";
	Require(KontaktDirectoryCache::HashMatches(L"sha-fixture.txt", "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"), "known SHA256 accepted");
	std::filesystem::remove("sha-fixture.txt");
	Require(!KontaktDirectoryCache::HashMatches(L"KontaktDirectoryCacheFixture.dll", KontaktDirectoryCache::images[0].sha256), "wrong hash rejected");
	Require(!KontaktDirectoryCache::HashMatches(L"missing.dll", KontaktDirectoryCache::images[0].sha256), "unreadable hash rejected");
	KontaktDirectoryCache::Context callerContext;
	std::array<const void *, 80> frames{};
	callerContext.caller = &module;
	callerContext.parentCaller = &original;
	for(const auto &image : KontaktDirectoryCache::images)
	{
		callerContext.stackDistance = image.stackDistance;
		frames[image.stackDistance / sizeof(void *)] = &original;
		Require(KontaktDirectoryCache::CallerMatches(callerContext, &module, frames.data()), "known parent caller accepted");
		Require(!KontaktDirectoryCache::CallerMatches(callerContext, &iat, frames.data()), "other direct caller rejected");
		frames[image.stackDistance / sizeof(void *)] = &iat;
		Require(!KontaktDirectoryCache::CallerMatches(callerContext, &module, frames.data()), "other parent caller rejected");
	}
	const auto root = std::filesystem::absolute(L"path-probe-test-directory");
	std::filesystem::create_directory(root);
	const auto file = root / L"regular-file.txt";
	std::ofstream(file) << "fixture";
	const auto missing = root / L"missing-directory";
	{
		KontaktDirectoryCache::Scope scope(module, 0, false, false);
		Require(scope.Installed(), "passthrough hook installed");
		for(int i = 0; i < 3; ++i) Require(probe(root.c_str(), 0) == 0, "passthrough return value");
		Require(scope.Stats().forwarded == 3 && scope.Stats().hits == 0, "passthrough forwards every call");
	}
	Require(*iat == original, "passthrough restores import");
	{
		KontaktDirectoryCache::Scope scope(module, 0, true, false);
		Require(scope.Installed(), "cache hook installed");
		errno = 0; _doserrno = 0; SetLastError(0);
		for(int i = 0; i < 10; ++i) Require(probe(root.c_str(), 0) == 0, "cached positive directory");
		Require(scope.Stats().forwarded == 1 && scope.Stats().hits == 9, "one forwarded directory check");
		errno = 77; _doserrno = 88; SetLastError(99);
		Require(probe(root.c_str(), 0) == 0 && errno == 77 && _doserrno == 88 && GetLastError() == 99, "cache preserves caller error state");
		const auto before = scope.Stats().forwarded;
		for(int i = 0; i < 2; ++i) Require(probe(file.c_str(), 0) == 0, "regular file exists");
		for(int i = 0; i < 2; ++i) Require(probe(missing.c_str(), 0) == -1, "missing path fails");
		for(int i = 0; i < 2; ++i) Require(probe(L"path-probe-test-directory", 0) == 0, "relative path exists");
		Require(scope.Stats().forwarded == before + 6, "files, missing and relative paths never cached");
		const auto calls = scope.Stats().calls;
		std::thread worker([&] { Require(probe(root.c_str(), 0) == 0, "worker passthrough"); });
		worker.join();
		Require(scope.Stats().calls == calls, "other threads bypass restore cache");
		{
			KontaktDirectoryCache::Scope nested(module, 0, true, false);
			Require(!nested.Installed(), "nested restore uses original import hook passthrough");
			Require(probe(root.c_str(), 0) == 0, "nested restore still succeeds");
			Require(scope.Stats().calls == calls, "nested restore cannot borrow outer cache");
		}
		const auto hits = scope.Stats().hits;
		Require(probe(root.c_str(), 0) == 0 && scope.Stats().hits == hits + 1, "outer cache resumes after nested restore");
	}
	Require(*iat == original, "cached restore restores import");
	{
		KontaktDirectoryCache::Scope scope(module, 0, true, false);
		Require(probe(root.c_str(), 0) == 0 && scope.Stats().forwarded == 1 && scope.Stats().hits == 0, "next restore starts empty");
	}
	Require(*iat == original, "second restore restores import");
	std::filesystem::remove(file);
	std::filesystem::remove(root);
	FreeLibrary(module);
	std::puts("PASS: hashes, unknown images, exact caller filtering, passthrough, directory cache, exclusions, errors, thread passthrough, restore lifetime, import restoration");
}
#endif // MPT_KONTAKT_CACHE_STANDALONE_TEST
