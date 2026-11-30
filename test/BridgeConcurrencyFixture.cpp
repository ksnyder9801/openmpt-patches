// VST2 fixture for GUI-thread bridge loading, capture, and chunk ownership.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct Effect;
using Call = intptr_t(__cdecl *)(Effect *, int32_t, int32_t, intptr_t, void *, float);
struct Effect
{
	int32_t magic; Call dispatcher; void *process, *setParameter, *getParameter;
	int32_t programs, params, inputs, outputs, flags; void *r1, *r2;
	int32_t delay, q1, q2; float ratio; void *object, *user;
	int32_t id, version; void *replacing, *doubleReplacing; char future[56];
};
struct Payload { char magic[4] = {'S','A','V','1'}; uint32_t value = 42, instance = 0; };
struct State
{
	Effect effect{}; Call host; DWORD owner; HWND window = nullptr, captureWindow = nullptr;
	Payload payload; bool capturing = false;
};
static std::atomic<unsigned> nextInstance{0}, activeCaptures{0};
static void Log(State *s, const char *event)
{
	wchar_t path[2048];
	if(!GetEnvironmentVariableW(L"OPENMPT_SAVE_FIXTURE_LOG", path, 2048)) return;
	LARGE_INTEGER time; QueryPerformanceCounter(&time);
	char line[256];
	int size = snprintf(line, sizeof(line), "%s,%u,%lu,%lu,%lld,%lu\n", event, s->payload.instance, GetCurrentThreadId(), s->owner, time.QuadPart, GetCurrentProcessId());
	HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(file != INVALID_HANDLE_VALUE) { DWORD written; WriteFile(file, line, size, &written, nullptr); CloseHandle(file); }
}
static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w, LPARAM l)
{
	auto *s = reinterpret_cast<State *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if(message == WM_APP && s) { s->payload.value = 999; Log(s, "chunk_buffer_reused"); }
	return DefWindowProcW(window, message, w, l);
}
static void __cdecl Process(Effect *, float **, float **out, int32_t frames)
{
	for(int ch = 0; ch < 2; ch++) if(out[ch]) memset(out[ch], 0, frames * sizeof(float));
}
static float __cdecl GetParameter(Effect *, int32_t) { return 0.5f; }
static void __cdecl SetParameter(Effect *, int32_t, float) { }
static intptr_t __cdecl Dispatch(Effect *effect, int32_t op, int32_t index, intptr_t value, void *ptr, float)
{
	auto *s = static_cast<State *>(effect->object);
	switch(op)
	{
	case 0: Log(s, "open"); return 1;
	case 1:
		Log(s, "close");
		if(GetCurrentThreadId() != s->owner) Log(s, "ERROR_close_thread");
		DestroyWindow(s->window); delete s; return 1;
	case 3: return 0;
	case 5: if(ptr) strcpy(static_cast<char *>(ptr), "Fixture"); return 1;
	case 23:
		{
			wchar_t mode[32];
			if(GetEnvironmentVariableW(L"OPENMPT_SAVE_FIXTURE_REQUIRE_ASYNC", mode, 32)
				&& (InSendMessageEx(nullptr) & ISMEX_SEND)) Log(s, "ERROR_input_sync_capture");
			if(GetEnvironmentVariableW(L"OPENMPT_SAVE_FIXTURE_NO_CHUNK", mode, 32)
				&& wcstoul(mode, nullptr, 10) == s->payload.instance)
			{
				*static_cast<void **>(ptr) = nullptr;
				Log(s, "no_chunk");
				return 0;
			}
		}
		if(s->payload.instance == 1 && index == 0) { *static_cast<void **>(ptr) = nullptr; Log(s, "bank_missing"); return 0; }
		if(activeCaptures.fetch_add(1) != 0) Log(s, "overlap");
		s->capturing = true; s->payload.value = 42; Log(s, "capture_begin");
		{
			wchar_t fail[32];
			if(GetEnvironmentVariableW(L"OPENMPT_SAVE_FIXTURE_FAIL_INSTANCE", fail, 32)
				&& wcstoul(fail, nullptr, 10) == s->payload.instance) ExitProcess(123);
		}
		s->host(effect, 0, 0, 0, nullptr, 0);  // automation must not re-enter this plugin
		s->host(effect, 42, 0, 0, nullptr, 0); // deferred display update
		if(s->host(effect, 15, 100, 100, nullptr, 0) != 1) Log(s, "ERROR_size_callback");
		Sleep(60);
		*static_cast<void **>(ptr) = &s->payload;
		if(GetCurrentThreadId() != s->owner && !s->captureWindow)
		{
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&WindowProc), &module);
			s->captureWindow = CreateWindowExW(0, L"OpenMPT.SaveStateWorkerFixture", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, nullptr);
			SetWindowLongPtrW(s->captureWindow, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
		}
		PostMessageW(s->captureWindow ? s->captureWindow : s->window, WM_APP, 0, 0);
		Log(s, "capture_end"); s->capturing = false; activeCaptures--;
		return sizeof(Payload);
	case 24:
		if(value == 8 && ptr && !memcmp(ptr, "IDX1", 4))
		{
			memcpy(&s->payload.instance, static_cast<char *>(ptr) + 4, 4);
			Log(s, "restore_begin"); Sleep(60); Log(s, "restore_end");
		}
		if(value == sizeof(Payload) && ptr && !memcmp(ptr, "SAV1", 4))
		{
			if(static_cast<Payload *>(ptr)->value != 42) Log(s, "ERROR_restored_chunk");
			else Log(s, "restore_saved_chunk");
		}
		return 1;
	case 26:
		if(s->capturing) Log(s, "callback_reentry");
		Log(s, "automation_query"); return 1;
	case 35: return 2;
	case 45: case 48: if(ptr) strcpy(static_cast<char *>(ptr), "Save State Probe"); return 1;
	case 47: if(ptr) strcpy(static_cast<char *>(ptr), "OpenMPT fixture"); return 1;
	case 49: return 1;
	case 58: return 2400;
	default: return 0;
	}
}
extern "C" __declspec(dllexport) Effect *__cdecl VSTPluginMain(Call host)
{
	auto *s = new State;
	s->host = host; s->owner = GetCurrentThreadId(); s->payload.instance = nextInstance++;
	WNDCLASSW wc{}; wc.lpfnWndProc = WindowProc;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&WindowProc), &wc.hInstance);
	wc.lpszClassName = L"OpenMPT.SaveStateWorkerFixture";
	RegisterClassW(&wc);
	s->window = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
	SetWindowLongPtrW(s->window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
	auto &e = s->effect;
	e.magic = 0x56737450; e.dispatcher = Dispatch; e.programs = 1; e.params = 1; e.outputs = 2;
	e.flags = (1 << 4) | (1 << 5) | (1 << 8); e.object = s;
	e.id = 0x50495242; e.version = 1; e.replacing = reinterpret_cast<void *>(&Process);
	e.getParameter = reinterpret_cast<void *>(&GetParameter); e.setParameter = reinterpret_cast<void *>(&SetParameter);
	Log(s, "create"); return &e;
}
