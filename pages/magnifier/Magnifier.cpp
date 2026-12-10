// ============================================================================
// 트레이 기반 실시간 대화형 화면 돋보기 프로그램 (Windows Win32 API)
// - 확대 범위: 1.0배 ~ 8.0배 (1.0 -> 2.0 -> 3.0 -> 4.0 -> 6.0 -> 8.0배로 단계별 증가)
// - 전역 단축키 (키보드 윗줄의 숫자 키, 오른쪽 숫자 키패드는 동작하지 않음):
//   * Ctrl + Alt + 1 : 화면 확대 (한 번 누르면 한 단계, 꾹 눌러도 연속 반복되지 않음)
//   * Ctrl + Alt + 2 : 원래 배율(1.0배)로 즉시 복귀
// - 실행 옵션: 파일 이름 뒤에 /silent 를 붙여 실행하면 시작 알림(확대 효과, 말풍선)을 생략함
//   (자동 실행용 바로가기에 사용)
// - 이동 방식: 화면 중앙에서는 고정(드래그 가능), 가장자리 도달 시 부드럽게 스크롤
// ============================================================================

#include <windows.h>       // 윈도우 창, 메시지, 단축키 등 기본 Win32 API 헤더
#include <shellapi.h>      // 작업 표시줄 우측 하단 '시스템 트레이 아이콘' 제어용 헤더
#include <magnification.h> // 윈도우 기본 화면 확대 기능(Magnification API) 헤더
#include <cmath>           // 반올림(roundf) 등 수학 함수 사용
#include <cstdio>          // 문자열 포맷팅(swprintf_s) 사용

// 링커(Linker)에게 필요한 윈도우 시스템 라이브러리(.lib)를 자동으로 연결하도록 지시
#pragma comment(lib, "magnification.lib")
#pragma comment(lib, "shell32.lib")

// 트레이 아이콘을 클릭하거나 마우스를 올렸을 때 윈도우가 보내줄 사용자 정의 메시지 번호
#define WM_TRAYICON (WM_APP + 1)

// ============================================================================
// [사용자 튜닝 상수 - 소수점 단위로 감도를 직접 조절하는 영역]
// ============================================================================
// 1. EDGE_MARGIN_RATIO (가장자리 감지 여백 비율)
//    - 0.08f = 현재 확대된 화면의 상·하·좌·우 끝에서 8% 안쪽 영역에 커서가 들어오면 화면이 이동함
//    - 값을 키우면(예: 0.15f) 화면 안쪽에서부터 일찍 움직이고,
//    - 값을 줄이면(예: 0.03f) 마우스가 화면 아주 끝에 닿아야 움직임
const float EDGE_MARGIN_RATIO = 0.08f;

// 2. PAN_SPEED (가장자리 이동 속도)
//    - 커서가 가장자리 영역에 닿았을 때 화면이 밀려가는 기본 속도 (추천 범위: 12.0 ~ 25.0)
const float PAN_SPEED = 15.0f;
// ============================================================================

// 전역 단축키 구분용 고유 ID
enum HotkeyID {
	HK_ZOOM_IN = 1,    // 확대 단축키 ID
	HK_ZOOM_RESET = 2  // 초기화 단축키 ID
};

// 트레이 메뉴와 시작 말풍선에 보여줄 단축키 글자 (실제 등록하는 키 조합과 맞춰서 바꿔야 함)
const wchar_t HOTKEY_ZOOM_TEXT[] = L"Ctrl+Alt+1";
const wchar_t HOTKEY_RESET_TEXT[] = L"Ctrl+Alt+2";

// 프로그램을 켰을 때 '실행됐다'는 것을 보여주는 확대 효과 (2배로 확대했다가 이 시간 후 1배로 복귀)
const UINT STARTUP_FLASH_MS = 500;                // 확대 상태를 유지하는 시간(밀리초)
const UINT_PTR TIMER_STARTUP_FLASH = 2;           // 위 효과용 타이머 번호 (1번은 화면 이동용으로 사용 중)

// 트레이 아이콘 우클릭 팝업 메뉴 항목 ID
enum TrayMenuID {
	ID_TRAY_INFO = 1001,   // 현재 배율 표시 (클릭 불가 안내용)
	ID_TRAY_RESET = 1002,  // 1.0배로 초기화 메뉴
	ID_TRAY_EXIT = 1003,   // 프로그램 종료 메뉴
	ID_TRAY_ZOOMIN = 1004  // 한 단계 확대 메뉴
};

// 배율 단계표: 단계 번호가 곧 배열 위치 (0단계 = 1.0배, 1단계 = 2.0배, ... 5단계 = 8.0배)
// 단계를 늘리거나 줄이고 싶으면 이 표만 고치면 됨 (최대 단계는 표 크기에서 자동 계산)
const float ZOOM_LEVELS[] = { 1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
// 올라갈 수 있는 가장 높은 단계 번호 = 표 칸 수 - 1 (현재 5)
const int MAX_ZOOM_STEP = (int)(sizeof(ZOOM_LEVELS) / sizeof(ZOOM_LEVELS[0])) - 1;
int g_zoomStep = 0; // 현재 확대 단계를 저장하는 전역 변수

// 현재 확대된 화면(카메라)의 왼쪽 위(좌상단) 기준 좌표
// 부드러운 소수점 단위 이동을 누적하기 위해 정수(int) 대신 실수(float) 사용
float g_offX = 0.0f;
float g_offY = 0.0f;
bool g_isZoomed = false; // 현재 확대 모드인지 여부 (처음 확대 켤 때 중앙 정렬용)

HWND g_hwndMain = nullptr;     // 백그라운드에서 메시지를 처리할 투명 메인 윈도우 핸들
NOTIFYICONDATAW g_nid = {};    // 시스템 트레이 아이콘 설정 구조체
int g_screenW = 0;             // 모니터 전체 가로 해상도 (픽셀)
int g_screenH = 0;             // 모니터 전체 세로 해상도 (픽셀)

// ----------------------------------------------------------------------------
// 함수: GetCurrentZoom()
// 역할: 현재 단계(g_zoomStep)에 해당하는 실제 배율(float)을 단계표에서 찾아 반환
// ----------------------------------------------------------------------------
float GetCurrentZoom() {
	return ZOOM_LEVELS[g_zoomStep];
}

// ----------------------------------------------------------------------------
// 함수: UpdateTrayTooltip()
// 역할: 트레이 아이콘에 마우스를 올렸을 때 뜨는 말풍선(툴팁)의 배율 숫자를 갱신
// ----------------------------------------------------------------------------
void UpdateTrayTooltip() {
	swprintf_s(g_nid.szTip, L"Win32 Magnifier (%.1fx)", GetCurrentZoom());
	Shell_NotifyIconW(NIM_MODIFY, &g_nid); // 수정된 정보를 트레이 아이콘에 즉시 반영
}

// ----------------------------------------------------------------------------
// 함수: CenterViewOnCursor()
// 역할: 처음 확대를 시작할 때, 현재 마우스 커서 위치가 확대 화면의 정중앙에 오도록 위치 계산
// ----------------------------------------------------------------------------
void CenterViewOnCursor() {
	float zoom = GetCurrentZoom();
	POINT pt;
	GetCursorPos(&pt); // 현재 마우스 커서의 전체 화면 좌표 가져오기

	// 확대 배율에 따라 실제로 화면에 보여질 영역의 가로/세로 크기 계산
	float viewW = g_screenW / zoom;
	float viewH = g_screenH / zoom;

	// 커서 위치(pt.x, pt.y)에서 보여질 화면 크기의 절반만큼 빼서 좌상단 기준점 계산
	g_offX = pt.x - (viewW / 2.0f);
	g_offY = pt.y - (viewH / 2.0f);

	// 카메라가 이동할 수 있는 최대 한계 좌표 계산 (모니터 밖 검은 영역이 보이지 않도록)
	float maxOffX = g_screenW - viewW;
	float maxOffY = g_screenH - viewH;

	// 계산된 좌표가 모니터 범위를 벗어나지 않도록 보정
	if (g_offX < 0.0f) g_offX = 0.0f;
	if (g_offY < 0.0f) g_offY = 0.0f;
	if (g_offX > maxOffX) g_offX = maxOffX;
	if (g_offY > maxOffY) g_offY = maxOffY;
}

// ----------------------------------------------------------------------------
// 함수: UpdateMagnifier()
// 역할: 16ms(초당 60회)마다 호출되며, 마우스가 화면 가장자리에 닿았는지 검사하고 화면을 이동
// ----------------------------------------------------------------------------
void UpdateMagnifier() {
	// 0단계(1.0배)일 경우 확대 상태를 끄고 원래 화면으로 복구
	if (g_zoomStep == 0) {
		g_isZoomed = false;
		g_offX = 0.0f;
		g_offY = 0.0f;
		MagSetFullscreenTransform(1.0f, 0, 0);
		return;
	}

	float zoom = GetCurrentZoom();
	float viewW = g_screenW / zoom; // 현재 확대 창에 보이는 실제 가로 영역 크기
	float viewH = g_screenH / zoom; // 현재 확대 창에 보이는 실제 세로 영역 크기
	if (viewW < 1.0f) viewW = 1.0f;
	if (viewH < 1.0f) viewH = 1.0f;

	float maxOffX = g_screenW - viewW;
	float maxOffY = g_screenH - viewH;

	// 1.0배 상태에서 막 확대를 켠 순간이라면 커서 중심으로 화면 정렬
	if (!g_isZoomed) {
		CenterViewOnCursor();
		g_isZoomed = true;
	}

	POINT pt;
	GetCursorPos(&pt); // 현재 마우스 커서 위치 조회

	// 현재 확대된 화면(카메라 뷰) 내부에서 마우스 커서가 왼쪽/위쪽 끝으로부터 얼마나 떨어져 있는지 계산
	float relX = pt.x - g_offX;
	float relY = pt.y - g_offY;

	// 가장자리 감지를 시작할 테두리 두께(픽셀 단위) 계산
	float marginX = viewW * EDGE_MARGIN_RATIO;
	float marginY = viewH * EDGE_MARGIN_RATIO;

	// [가로 방향 이동 검사]
	// 1) 커서가 왼쪽 가장자리 여백(marginX) 안으로 들어온 경우 -> 왼쪽으로 시야 이동
	if (relX < marginX && marginX > 0.0f) {
		// 끝에 가까워질수록 ratio 값이 0.0에서 1.0으로 커져 점점 빠르게 스크롤됨
		float ratio = (marginX - relX) / marginX;
		g_offX -= (PAN_SPEED / zoom) * ratio; // 고배율일수록 세밀하게 움직이도록 zoom으로 나눔
	}
	// 2) 커서가 오른쪽 가장자리 여백 안으로 들어온 경우 -> 오른쪽으로 시야 이동
	else if (relX > (viewW - marginX) && marginX > 0.0f) {
		float ratio = (relX - (viewW - marginX)) / marginX;
		g_offX += (PAN_SPEED / zoom) * ratio;
	}

	// [세로 방향 이동 검사]
	// 3) 커서가 위쪽 가장자리 여백(marginY) 안으로 들어온 경우 -> 위쪽으로 시야 이동
	if (relY < marginY && marginY > 0.0f) {
		float ratio = (marginY - relY) / marginY;
		g_offY -= (PAN_SPEED / zoom) * ratio;
	}
	// 4) 커서가 아래쪽 가장자리 여백 안으로 들어온 경우 -> 아래쪽으로 시야 이동
	else if (relY > (viewH - marginY) && marginY > 0.0f) {
		float ratio = (relY - (viewH - marginY)) / marginY;
		g_offY += (PAN_SPEED / zoom) * ratio;
	}

	// 이동 후 좌표가 모니터 전체 영역(0 ~ maxOff)을 벗어나지 않도록 최종 제한
	if (g_offX < 0.0f) g_offX = 0.0f;
	if (g_offY < 0.0f) g_offY = 0.0f;
	if (g_offX > maxOffX) g_offX = maxOffX;
	if (g_offY > maxOffY) g_offY = maxOffY;

	// Windows Magnification API를 호출하여 실제 화면에 배율과 좌표를 즉시 적용
	MagSetFullscreenTransform(zoom, (int)roundf(g_offX), (int)roundf(g_offY));
}

// ----------------------------------------------------------------------------
// 함수: ZoomInOneStep()
// 역할: 확대 단계를 1단계 올림. 이미 확대 중이면 '커서 아래에 있던 내용'이 같은 자리에 머물도록
//       카메라 위치를 보정함 (보정이 없으면 확대할수록 화면이 왼쪽 위 쪽으로 쏠려 보임)
// ----------------------------------------------------------------------------
void ZoomInOneStep() {
	if (g_zoomStep >= MAX_ZOOM_STEP) return; // 이미 최대 단계면 아무것도 안 하고 바로 끝냄

	bool wasZoomed = g_isZoomed;
	float oldZoom = GetCurrentZoom();
	g_zoomStep++;
	float newZoom = GetCurrentZoom();

	if (!wasZoomed) {
		// 1.0배에서 처음 확대하는 순간: 커서가 화면 정중앙에 오도록 정렬
		CenterViewOnCursor();
		g_isZoomed = true;
	}
	else {
		POINT pt;
		GetCursorPos(&pt);

		float oldViewW = g_screenW / oldZoom;
		float oldViewH = g_screenH / oldZoom;
		float newViewW = g_screenW / newZoom;
		float newViewH = g_screenH / newZoom;

		// 커서가 확대 화면 안에서 차지하던 위치 비율(0.0 ~ 1.0)을 구해서, 새 배율에서도 같은 비율 유지
		float fx = (pt.x - g_offX) / oldViewW;
		float fy = (pt.y - g_offY) / oldViewH;
		g_offX = pt.x - fx * newViewW;
		g_offY = pt.y - fy * newViewH;

		// 모니터 밖 검은 영역이 보이지 않도록 보정
		float maxOffX = g_screenW - newViewW;
		float maxOffY = g_screenH - newViewH;
		if (g_offX < 0.0f) g_offX = 0.0f;
		if (g_offY < 0.0f) g_offY = 0.0f;
		if (g_offX > maxOffX) g_offX = maxOffX;
		if (g_offY > maxOffY) g_offY = maxOffY;
	}

	UpdateMagnifier();
	UpdateTrayTooltip();
}

// ----------------------------------------------------------------------------
// 함수: ShowStartupBalloon()
// 역할: 프로그램이 실행됐음을 알리고 단축키를 안내하는 말풍선을 트레이 아이콘 위치에 띄움
//       (윈도우의 '방해 금지' 모드에서는 표시되지 않을 수 있음)
// ----------------------------------------------------------------------------
void ShowStartupBalloon() {
	NOTIFYICONDATAW nid = g_nid;  // 기존 설정(창 핸들, 아이콘 번호)을 복사해서 말풍선 내용만 추가
	nid.uFlags = NIF_INFO;        // 이번에는 말풍선 정보만 갱신
	nid.dwInfoFlags = NIIF_INFO;
	wcscpy_s(nid.szInfoTitle, L"Magnifier is running");
	swprintf_s(nid.szInfo, L"Zoom in: %s\nReset: %s", HOTKEY_ZOOM_TEXT, HOTKEY_RESET_TEXT);
	Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// ----------------------------------------------------------------------------
// 함수: ShowTrayMenu()
// 역할: 트레이 아이콘을 마우스 오른쪽 버튼으로 클릭했을 때 팝업 메뉴를 띄움
// ----------------------------------------------------------------------------
void ShowTrayMenu(HWND hWnd) {
	POINT pt;
	GetCursorPos(&pt); // 메뉴를 띄울 현재 마우스 위치 확인

	HMENU hMenu = CreatePopupMenu(); // 빈 팝업 메뉴 생성

	wchar_t infoBuf[64];
	swprintf_s(infoBuf, L"Current Zoom: %.1fx", GetCurrentZoom());
	// 첫 번째 줄: 현재 배율 표시 (회색 비활성화 텍스트)
	AppendMenuW(hMenu, MF_STRING | MF_GRAYED, ID_TRAY_INFO, infoBuf);
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr); // 구분선
	// 두 번째 줄: 1.0배 복귀 버튼
	// 두 번째 줄: 한 단계 확대 버튼 (단축키 안내를 겸함)
	wchar_t zoomBuf[64];
	swprintf_s(zoomBuf, L"Zoom in (%s)", HOTKEY_ZOOM_TEXT);
	AppendMenuW(hMenu, MF_STRING, ID_TRAY_ZOOMIN, zoomBuf);
	// 세 번째 줄: 1.0배 복귀 버튼
	wchar_t resetBuf[64];
	swprintf_s(resetBuf, L"Reset to 1.0x (%s)", HOTKEY_RESET_TEXT);
	AppendMenuW(hMenu, MF_STRING, ID_TRAY_RESET, resetBuf);
	// 세 번째 줄: 프로그램 완전 종료 버튼
	AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Exit");

	// 메뉴 바깥을 클릭했을 때 메뉴가 정상적으로 닫히도록 포커스 설정 후 메뉴 표시
	SetForegroundWindow(hWnd);
	TrackPopupMenu(hMenu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hWnd, nullptr);
	DestroyMenu(hMenu); // 사용이 끝난 메뉴 메모리 해제
}

// ----------------------------------------------------------------------------
// 함수: WndProc()
// 역할: 단축키 입력, 트레이 아이콘 클릭, 타이머 등 윈도우에 발생하는 모든 이벤트를 처리
// ----------------------------------------------------------------------------
LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_HOTKEY: // 등록한 전역 단축키가 눌렸을 때
		switch (wParam) {
		case HK_ZOOM_IN: // Ctrl + Alt + 1 입력 시
			ZoomInOneStep(); // 배율 1단계 증가
			break;

		case HK_ZOOM_RESET: // Ctrl + Alt + 2 입력 시
			g_zoomStep = 0; // 1.0배로 초기화
			UpdateMagnifier();
			UpdateTrayTooltip();
			break;
		}
		return 0;

	case WM_TRAYICON: // 트레이 아이콘에 마우스 이벤트가 발생했을 때
		if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
			ShowTrayMenu(hWnd); // 우클릭 시 메뉴 표시
		}
		else if (lParam == WM_LBUTTONDBLCLK) {
			// 좌클릭 더블클릭 시 1.0배로 즉시 복귀
			g_zoomStep = 0;
			UpdateMagnifier();
			UpdateTrayTooltip();
		}
		return 0;

	case WM_COMMAND: // 트레이 팝업 메뉴의 항목을 클릭했을 때
		switch (LOWORD(wParam)) {
		case ID_TRAY_ZOOMIN:
			ZoomInOneStep();
			break;
		case ID_TRAY_RESET:
			g_zoomStep = 0;
			UpdateMagnifier();
			UpdateTrayTooltip();
			break;
		case ID_TRAY_EXIT:
			DestroyWindow(hWnd); // 창 닫기 명령 -> WM_DESTROY로 이동
			break;
		}
		return 0;

	case WM_TIMER:
		if (wParam == TIMER_STARTUP_FLASH) {
			// 시작 효과 종료: 한 번만 실행되고 타이머를 끔
			KillTimer(hWnd, TIMER_STARTUP_FLASH);
			// 그 사이 사용자가 직접 조작해서 배율이 바뀐 경우(2배가 아닌 경우)에는 건드리지 않음
			if (g_zoomStep == 1) {
				g_zoomStep = 0;
				UpdateMagnifier();
				UpdateTrayTooltip();
			}
			return 0;
		}
		// 16ms(약 60FPS)마다 주기적으로 실행
		if (g_zoomStep > 0) {
			UpdateMagnifier(); // 확대 상태일 때만 마우스 위치 추적 및 가장자리 이동 수행
		}
		return 0;

	case WM_DESTROY: // 프로그램 종료 시 뒷정리
		KillTimer(hWnd, 1);                           // 타이머 중지
		KillTimer(hWnd, TIMER_STARTUP_FLASH);         // 시작 효과 타이머 중지
		MagSetFullscreenTransform(1.0f, 0, 0);        // 화면 배율을 반드시 1.0배 원래대로 복구
		Shell_NotifyIconW(NIM_DELETE, &g_nid);        // 트레이 아이콘 제거
		UnregisterHotKey(hWnd, HK_ZOOM_IN);           // 단축키 등록 해제
		UnregisterHotKey(hWnd, HK_ZOOM_RESET);        // 단축키 등록 해제
		PostQuitMessage(0);                           // 메시지 루프 종료
		return 0;
	}
	return DefWindowProcW(hWnd, msg, wParam, lParam);
}
// ----------------------------------------------------------------------------
// 함수: wWinMain()
// 역할: GUI 윈도우 프로그램의 시작점 (초기화 -> 트레이 등록 -> 메시지 루프 실행)
// ----------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int) {
	// 중복 실행 방지: 이미 켜져 있으면 아무 알림 없이 바로 종료
	// (이름표(뮤텍스)를 만들어 두고, 이미 같은 이름표가 있으면 두 번째 실행이라고 판단함)
	HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\TrayMagnifier_SingleInstance");
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		if (hMutex) CloseHandle(hMutex);
		return 0;
	}

	// 고해상도 모니터(125%, 150% 배율 등)에서 좌표가 어긋나지 않도록 DPI 인식 활성화
	SetProcessDPIAware();
	// 윈도우 Magnification(돋보기) 엔진 초기화
	if (!MagInitialize()) {
		MessageBoxW(nullptr, L"Failed to initialize Magnification API.", L"Error", MB_ICONERROR);
		return 0;
	}
	// 현재 주 모니터의 전체 가로/세로 해상도 측정
	g_screenW = GetSystemMetrics(SM_CXSCREEN);
	g_screenH = GetSystemMetrics(SM_CYSCREEN);
	// 백그라운드용 투명 윈도우 클래스 등록
	const wchar_t CLASS_NAME[] = L"TrayMagnifierHiddenWnd";
	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(WNDCLASSEXW);
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.lpszClassName = CLASS_NAME;
	RegisterClassExW(&wc);
	// 화면에 보이지 않는 0x0 크기의 백그라운드 윈도우 생성 (메시지 및 단축키 수신 전용)
	g_hwndMain = CreateWindowExW(
		WS_EX_TOOLWINDOW, CLASS_NAME, L"TrayMagnifier", WS_POPUP,
		0, 0, 0, 0,
		nullptr, nullptr, hInstance, nullptr
	);
	if (!g_hwndMain) return 0;
	// 시스템 트레이 아이콘 설정 및 등록
	g_nid.cbSize = sizeof(NOTIFYICONDATAW);
	g_nid.hWnd = g_hwndMain;
	g_nid.uID = 1;
	g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
	g_nid.uCallbackMessage = WM_TRAYICON;
	g_nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION); // 기본 응용프로그램 아이콘 사용
	swprintf_s(g_nid.szTip, L"Win32 Magnifier (1.0x)");
	Shell_NotifyIconW(NIM_ADD, &g_nid);
	// 전역 단축키 등록 (다른 프로그램을 쓰는 중에도 작동함)
	// MOD_NOREPEAT: 키를 꾹 눌러도 연속 입력되지 않고 한 번만 인식 (한 번 누르면 한 단계)
	RegisterHotKey(g_hwndMain, HK_ZOOM_IN, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '1');    // Ctrl+Alt+1
	RegisterHotKey(g_hwndMain, HK_ZOOM_RESET, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '2'); // Ctrl+Alt+2
	// 16밀리초(약 1/60초) 간격으로 타이머 설정 -> 부드러운 60프레임 추적 구현
	SetTimer(g_hwndMain, 1, 16, nullptr);
	// 시작 알림: 실행 옵션에 /silent 가 없을 때만 (자동 실행용 바로가기에는 /silent 를 붙여 사용)
	//  1) 트레이 말풍선으로 단축키 안내  2) 2배로 확대했다가 STARTUP_FLASH_MS 뒤 1배로 복귀
	if (pCmdLine == nullptr || wcsstr(pCmdLine, L"/silent") == nullptr) {
		ShowStartupBalloon();
		ZoomInOneStep(); // 1.0배 -> 2.0배 (커서 위치가 화면 중앙에 오도록 확대됨)
		SetTimer(g_hwndMain, TIMER_STARTUP_FLASH, STARTUP_FLASH_MS, nullptr);
	}
	// 프로그램이 종료될 때까지 윈도우 메시지를 계속 받아 처리하는 메인 루프
	MSG msg;
	while (GetMessageW(&msg, nullptr, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	// 프로그램 종료 전 Magnification 엔진 해제
	MagUninitialize();
	return 0;
}