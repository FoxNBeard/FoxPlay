// FoxPlay: PS5 Remote Play client focused on minimal delay, a faithful picture and one-button connect.
#include "app.h"
#include "applog.h"

#include <windows.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	// one instance at a time (a second one would fight over the console session)
	bool test = fp::TestEnv("FOXPLAY_TEST_VIDEO") || fp::TestEnv("FOXPLAY_SCREEN");
	HANDLE mutex = CreateMutexW(nullptr, TRUE, test ? L"FoxPlay.TestInstance" : L"FoxPlay.SingleInstance");
	if(GetLastError() == ERROR_ALREADY_EXISTS && !test)
	{
		HWND w = FindWindowW(nullptr, L"FoxPlay");
		if(w)
		{
			ShowWindow(w, SW_RESTORE);
			SetForegroundWindow(w);
		}
		return 0;
	}
	fp::App &app = fp::TheApp();
	int rc = 1;
	if(app.Init())
		rc = app.Run();
	else
		MessageBoxW(nullptr, L"FoxPlay could not start. See %LOCALAPPDATA%\\FoxPlay\\foxplay.log", L"FoxPlay", MB_ICONERROR);
	app.Shutdown();
	CloseHandle(mutex);
	return rc;
}
