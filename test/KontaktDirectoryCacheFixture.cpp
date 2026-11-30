// Standalone fixture for the Kontakt directory cache tests.
#include <io.h>
extern "C" __declspec(dllexport) int ProbeAccess(const wchar_t *path, int mode)
{
	return _waccess(path, mode);
}
