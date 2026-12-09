#include <windows.h>
#include <shellapi.h>
#include <fstream>
#include <string>

#define WM_TRAYICON (WM_USER + 1)
#define ID_TRAY_ICON 1001

// 트레이 메뉴 항목 ID
#define ID_MENU_RESET    2001
#define ID_MENU_INFO     2002
#define ID_MENU_EXEC     2003
#define ID_MENU_REG      2004
#define ID_MENU_EXIT     2005

// 단축키 ID (1~9번 사용)
#define HOTKEY_BASE_ID   3000

struct Slot {
	bool active = false;
	int x = 0;
	int y = 0;
};

// 전역 변수
Slot g_slots[10]; // 1~9번 인덱스 사용
bool g_isRegisterMode = false;
NOTIFYICONDATAW g_nid = {};
HWND g_hWnd = NULL;

// 실행 파일과 같은 폴더의 KeyClick_Pos.txt 경로 반환
std::wstring GetSaveFilePath() {
	wchar_t path[MAX_PATH];
	GetModuleFileNameW(NULL, path, MAX_PATH);
	std::wstring fullPath(path);
	size_t pos = fullPath.find_last_of(L"\\/");
	return fullPath.substr(0, pos + 1) + L"KeyClick_Pos.txt";
}

// 파일에 좌표 저장
void SavePositions() {
	std::ofstream out(GetSaveFilePath());
	if (!out.is_open()) return;
	for (int i = 1; i <= 9; ++i) {
		out << i << " " << (g_slots[i].active ? 1 : 0) << " "
			<< g_slots[i].x << " " << g_slots[i].y << "\n";
	}
	out.close();
}

// 파일에서 좌표 불러오기
void LoadPositions() {
	std::ifstream in(GetSaveFilePath());
	if (!in.is_open()) return;
	int idx, act, x, y;
	while (in >> idx >> act >> x >> y) {
		if (idx >= 1 && idx <= 9) {
			g_slots[idx].active = (act == 1);
			g_slots[idx].x = x;
			g_slots[idx].y = y;
		}
	}
	in.close();
}

// 트레이 아이콘 툴팁 업데이트
void UpdateTrayTooltip() {
	if (g_isRegisterMode) {
		wcscpy_s(g_nid.szTip, L"키클릭(KeyClick) - 클릭 위치 등록 모드");
	}
	else {
		wcscpy_s(g_nid.szTip, L"키클릭(KeyClick) - 클릭 실행 모드");
	}
	g_nid.uFlags = NIF_TIP;
	Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// 트레이 말풍선 알림 띄우기
void ShowBalloonNotification(const wchar_t* title, const wchar_t* msg) {
	g_nid.uFlags = NIF_INFO;
	wcscpy_s(g_nid.szInfoTitle, title);
	wcscpy_s(g_nid.szInfo, msg);
	g_nid.dwInfoFlags = NIIF_INFO;
	Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// 마우스 커서 시각 피드백 (등록: 오른쪽 톡 / 초기화: 좌우 흔들림)
void AnimateCursor(bool isReset) {
	POINT pt;
	GetCursorPos(&pt);
	if (!isReset) {
		SetCursorPos(pt.x + 6, pt.y);
		Sleep(60);
		SetCursorPos(pt.x, pt.y);
	}
	else {
		SetCursorPos(pt.x - 6, pt.y);
		Sleep(50);
		SetCursorPos(pt.x + 6, pt.y);
		Sleep(50);
		SetCursorPos(pt.x, pt.y);
	}
}

// 단축키 입력 시 마우스 클릭 실행 (Alt 메뉴 포커스 방지 및 연속 입력 유지)
void PerformClick(int x, int y) {
	SetCursorPos(x, y);
	Sleep(25);

	// 1. 사용자가 물리적으로 Alt 키를 누르고 있는지 확인
	bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

	// 2. Alt+클릭 부작용 방지를 위해 클릭 찰나에만 잠시 해제
	if (altHeld) {
		keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
		Sleep(15);
	}

	// 3. 순수 마우스 왼쪽 클릭 실행
	INPUT downInput = {};
	downInput.type = INPUT_MOUSE;
	downInput.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
	SendInput(1, &downInput, sizeof(INPUT));

	Sleep(20);

	INPUT upInput = {};
	upInput.type = INPUT_MOUSE;
	upInput.mi.dwFlags = MOUSEEVENTF_LEFTUP;
	SendInput(1, &upInput, sizeof(INPUT));

	// 4. 사용자가 Alt를 계속 누르고 있다면 연속 입력을 위해 복원
	if (altHeld) {
		Sleep(15);
		keybd_event(VK_MENU, 0, 0, 0);
	}
}

// 트레이 우클릭 메뉴 생성 및 표시
void ShowTrayMenu(HWND hWnd) {
	POINT pt;
	GetCursorPos(&pt);

	HMENU hMenu = CreatePopupMenu();

	// 1. 전체 위치 초기화 (맨 위 배치)
	AppendMenuW(hMenu, MF_STRING, ID_MENU_RESET, L"전체 위치 초기화");
	AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

	// 2. 등록된 키 목록 문자열 구성 (1~9번)
	std::wstring regList = L"등록된 키 [";
	bool hasAny = false;
	for (int i = 1; i <= 9; ++i) {
		if (g_slots[i].active) {
			if (hasAny) regList += L", ";
			regList += std::to_wstring(i);
			hasAny = true;
		}
	}
	if (!hasAny) regList += L"없음";
	regList += L"]";

	AppendMenuW(hMenu, MF_STRING | MF_GRAYED, ID_MENU_INFO, regList.c_str());

	// 3. 라디오 버튼 모드 선택
	AppendMenuW(hMenu, MF_STRING, ID_MENU_EXEC, L"클릭 실행 (Alt+1~9)");
	AppendMenuW(hMenu, MF_STRING, ID_MENU_REG, L"클릭 위치 등록 (누른 후 Alt+1~9)");

	CheckMenuRadioItem(hMenu, ID_MENU_EXEC, ID_MENU_REG,
		g_isRegisterMode ? ID_MENU_REG : ID_MENU_EXEC, MF_BYCOMMAND);

	AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
	AppendMenuW(hMenu, MF_STRING, ID_MENU_EXIT, L"종료");

	SetForegroundWindow(hWnd);
	TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hWnd, NULL);
	DestroyMenu(hMenu);
}

// 윈도우 메시지 처리 프로시저
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_TRAYICON:
		if (lParam == WM_RBUTTONUP) {
			ShowTrayMenu(hWnd);
		}
		break;

	case WM_COMMAND:
		switch (LOWORD(wParam)) {
		case ID_MENU_RESET:
			if (MessageBoxW(hWnd, L"등록된 모든 위치를 초기화할까요?", L"키클릭 (KeyClick)", MB_YESNO | MB_ICONQUESTION) == IDYES) {
				for (int i = 1; i <= 9; ++i) {
					g_slots[i].active = false;
					g_slots[i].x = 0;
					g_slots[i].y = 0;
				}
				SavePositions();
				AnimateCursor(true);
				ShowBalloonNotification(L"키클릭 (KeyClick)", L"모든 위치가 초기화되었습니다.");
			}
			break;

		case ID_MENU_EXEC:
			g_isRegisterMode = false;
			UpdateTrayTooltip();
			break;

		case ID_MENU_REG:
			g_isRegisterMode = true;
			UpdateTrayTooltip();
			ShowBalloonNotification(L"위치 등록 모드", L"원하는 위치에 마우스를 두고 Alt + 숫자(1~9)를 누르세요.");
			break;

		case ID_MENU_EXIT:
			DestroyWindow(hWnd);
			break;
		}
		break;

	case WM_HOTKEY: {
		int num = (int)wParam - HOTKEY_BASE_ID;
		if (num >= 1 && num <= 9) {
			if (g_isRegisterMode) {
				// 등록 모드: 알림창 없이 커서 움직임으로만 깔끔하게 피드백
				POINT pt;
				GetCursorPos(&pt);
				g_slots[num].active = true;
				g_slots[num].x = pt.x;
				g_slots[num].y = pt.y;
				SavePositions();

				AnimateCursor(false);
			}
			else {
				// 실행 모드: 등록된 번호일 때만 이동 후 클릭
				if (g_slots[num].active) {
					PerformClick(g_slots[num].x, g_slots[num].y);
				}
			}
		}
		break;
	}

	case WM_DESTROY:
		for (int i = 1; i <= 9; ++i) {
			UnregisterHotKey(hWnd, HOTKEY_BASE_ID + i);
		}
		Shell_NotifyIconW(NIM_DELETE, &g_nid);
		PostQuitMessage(0);
		break;

	default:
		return DefWindowProcW(hWnd, message, wParam, lParam);
	}
	return 0;
}

// 프로그램 진입점
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
	// 1. 중복 실행 방지
	HANDLE hMutex = CreateMutexW(NULL, TRUE, L"KeyClick_SingleInstance_Mutex");
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		MessageBoxW(NULL, L"키클릭(KeyClick)이 이미 실행 중입니다.\n우측 하단 트레이 아이콘을 확인해 주세요.", L"키클릭 (KeyClick)", MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	// 2. 숨겨진 메시지 수신용 윈도우 클래스 등록
	WNDCLASSW wc = {};
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.lpszClassName = L"KeyClickHiddenWindow";
	RegisterClassW(&wc);

	g_hWnd = CreateWindowW(wc.lpszClassName, L"KeyClick", 0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);

	// 3. 저장된 좌표 불러오기
	LoadPositions();

	// 4. 상단 숫자키 Alt + 1~9 단축키 등록 (우측 숫자패드 제외)
	for (int i = 1; i <= 9; ++i) {
		RegisterHotKey(g_hWnd, HOTKEY_BASE_ID + i, MOD_ALT | MOD_NOREPEAT, '0' + i);
	}

	// 5. 트레이 아이콘 등록
	g_nid.cbSize = sizeof(NOTIFYICONDATAW);
	g_nid.hWnd = g_hWnd;
	g_nid.uID = ID_TRAY_ICON;
	g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
	g_nid.uCallbackMessage = WM_TRAYICON;
	g_nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
	wcscpy_s(g_nid.szTip, L"키클릭(KeyClick) - 클릭 실행 모드");
	Shell_NotifyIconW(NIM_ADD, &g_nid);

	// 6. 메시지 루프
	MSG msg;
	while (GetMessageW(&msg, NULL, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	if (hMutex) CloseHandle(hMutex);
	return 0;
}