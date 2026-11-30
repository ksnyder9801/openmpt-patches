// Standalone fixture for the Kontakt directory cache tests.
#ifdef MPT_KONTAKT_CACHE_STANDALONE_TEST
#include <io.h>
extern "C" __declspec(dllexport) int ProbeAccess(const wchar_t *path, int mode)
{
	return _waccess(path, mode);
}
#endif // MPT_KONTAKT_CACHE_STANDALONE_TEST
