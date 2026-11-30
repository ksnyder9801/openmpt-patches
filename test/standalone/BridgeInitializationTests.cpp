// Exercise initialization through a real bridge's IPC protocol. No tracker or
// installed settings are opened. Each case owns and closes its own bridge.
#define MPT_NO_NAMESPACE
#define OPENMPT_NAMESPACE
#define OPENMPT_NAMESPACE_BEGIN
#define OPENMPT_NAMESPACE_END
#include "../../common/stdafx.h"
#include <windows.h>
#include <tchar.h>
#undef MPT_ASSERT
#define MPT_ASSERT(x) do { if(!(x)) std::abort(); } while(false)
#include "../../pluginBridge/BridgeCommon.h"
#include <cstdio>
#include <stdexcept>

std::vector<BridgeCommon *> BridgeCommon::m_plugins;
HWND BridgeCommon::m_communicationWindow = nullptr;
int BridgeCommon::m_instanceCount = 0;
thread_local bool BridgeCommon::m_isAudioThread = false;

static void Verify(bool condition) { if(!condition) throw std::runtime_error("bridge initialization regression"); }

class Probe : private BridgeCommon
{
	static Probe *current;
	bool done = false;
	LRESULT result = 0;
	int mode;
	int callbacks = 0;
	bool dispatchedUI = false;
	static constexpr UINT PostedUI = WM_APP + 1;
	static void CALLBACK Completed(HWND, UINT, ULONG_PTR, LRESULT value)
	{
		current->result = value;
		current->done = true;
	}
	static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		if(message == PostedUI) { current->dispatchedUI = true; return 0; }
		if(message == WM_BRIDGE_MESSAGE_TO_HOST)
		{
			auto &msg = current->m_sharedMem->ipcMessages[lParam];
			if(msg.header.type != MsgHeader::dispatch) return 0;
			current->callbacks++;
			msg.dispatch.result = 0;
			if(msg.dispatch.opcode == Vst::audioMasterVersion) msg.dispatch.result = Vst::kVstVersion;
			if(msg.dispatch.opcode == Vst::audioMasterCurrentId) msg.dispatch.result = current->mode;
			if(msg.dispatch.opcode == Vst::audioMasterGetVendorVersion) msg.dispatch.result = 0x01330025;
			return WM_BRIDGE_SUCCESS;
		}
		return DefWindowProc(hwnd, message, wParam, lParam);
	}
public:
	Probe(const wchar_t *bridge, int fixtureMode) : mode(fixtureMode)
	{
		current = this;
		CreateCommunicationWindow(WindowProc);
		wchar_t name[64]; swprintf(name, std::size(name), L"Local\\bridge-init-test-%lu", GetCurrentProcessId());
		Verify(m_queueMem.Create(name, sizeof(SharedMemLayout)) && CreateSignals(name));
		m_sharedMem = m_queueMem.Data<SharedMemLayout>();
		m_sharedMem->hostCommWindow = m_communicationWindow;
		std::wstring command = std::wstring(name) + L" " + std::to_wstring(GetCurrentProcessId());
		STARTUPINFOW startup{}; startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		Verify(CreateProcessW(bridge, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE);
		CloseHandle(process.hThread);
		m_otherProcess = process.hProcess;
		Verify(WaitForSingleObject(m_sigBridgeReady, 10000) == WAIT_OBJECT_0);
	}
	~Probe()
	{
		// Only the child created by this test belongs to us.
		TerminateProcess(m_otherProcess, 0);
		WaitForSingleObject(m_otherProcess, 5000);
		DestroyWindow(m_communicationWindow);
	}
	void Run(const wchar_t *fixture, bool asynchronous)
	{
		BridgeMessage init;
		init.Init(fixture, 512, 0, false);
		const int slot = CopyToSharedMemory(init, m_sharedMem->ipcMessages);
		Verify(slot >= 0);
		PostMessage(m_communicationWindow, PostedUI, 0, 0);
		if(asynchronous)
		{
			Verify(SendMessageCallback(m_sharedMem->bridgeCommWindow, WM_BRIDGE_MESSAGE_TO_BRIDGE,
				m_sharedMem->bridgePluginID, slot, Completed, 0) != FALSE);
			const DWORD start = GetTickCount();
			while(!done && WaitForSingleObject(m_otherProcess, 0) == WAIT_TIMEOUT)
			{
				Verify(GetTickCount() - start < 10000);
				const HANDLE process = m_otherProcess;
				MsgWaitForMultipleObjects(1, &process, FALSE, 10, QS_SENDMESSAGE);
				MSG message;
				PeekMessage(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
			}
		} else
		{
			result = SendMessage(m_sharedMem->bridgeCommWindow, WM_BRIDGE_MESSAGE_TO_BRIDGE,
				m_sharedMem->bridgePluginID, slot);
		}
		Verify(!dispatchedUI);
		MSG message;
		Verify(PeekMessage(&message, m_communicationWindow, PostedUI, PostedUI, PM_REMOVE) != FALSE);
		if(mode == 2)
		{
			Verify(WaitForSingleObject(m_otherProcess, 10000) == WAIT_OBJECT_0);
			DWORD code = 0; Verify(GetExitCodeProcess(m_otherProcess, &code) && code == 123);
		} else
		{
			Verify(result == WM_BRIDGE_SUCCESS);
			auto &reply = m_sharedMem->ipcMessages[slot].init;
			Verify(reply.result == ((asynchronous && mode == 0) ? 1 : 0));
			if(!reply.result) Verify(wcscmp(reply.str, L"File is not a valid plugin") == 0);
			if(reply.result) Verify(callbacks >= 3);
		}
		// Drain callbacks before the next case reuses the probe pointer. No UI
		// messages are dispatched, and the failed process cannot access a new map.
		TerminateProcess(m_otherProcess, 0);
		WaitForSingleObject(m_otherProcess, 5000);
		PeekMessage(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
		printf("PASS async=%d mode=%d callbacks=%d\n", asynchronous, mode, callbacks);
	}
};
Probe *Probe::current = nullptr;

int wmain(int argc, wchar_t **argv)
{
	if(argc != 3) return 2;
	try
	{
		{ Probe p(argv[1], 0); p.Run(argv[2], false); }
		{ Probe p(argv[1], 0); p.Run(argv[2], true); }
		{ Probe p(argv[1], 1); p.Run(argv[2], true); }
		{ Probe p(argv[1], 2); p.Run(argv[2], true); }
		return 0;
	} catch(const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
