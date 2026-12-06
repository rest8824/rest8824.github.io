// ============================================================================
// 트레이 기반 실시간 대화형 화면 돋보기 프로그램 (Windows Win32 API)
// - 확대 범위: 1.0배 ~ 20.0배 (0.2배 단위로 단계별 증가)
// - 전역 단축키:
//   * Ctrl + Shift + 1 : 화면 확대 (+0.2배)
//   * Ctrl + Shift + 2 : 원래 배율(1.0배)로 즉시 복귀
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

// 트레이 아이콘 우클릭 팝업 메뉴 항목 ID
enum TrayMenuID {
    ID_TRAY_INFO = 1001,   // 현재 배율 표시 (클릭 불가 안내용)
    ID_TRAY_RESET = 1002,  // 1.0배로 초기화 메뉴
    ID_TRAY_EXIT = 1003    // 프로그램 종료 메뉴
};

// 배율 단계 설정: 0단계 = 1.0배, 95단계 = 20.0배 (1단계당 0.2배씩 증가: 1.0 + 95 * 0.2 = 20.0)
const int MAX_ZOOM_STEP = 95;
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
// 역할: 현재 단계(g_zoomStep)를 실제 배율(float)로 계산하여 반환
// ----------------------------------------------------------------------------
float GetCurrentZoom() {
    float z = 1.0f + (g_zoomStep * 1.0f);
    // 부동소수점 오차(예: 1.399999f)를 방지하기 위해 소수점 첫째 자리에서 깔끔하게 반올림
    return roundf(z * 10.0f) / 10.0f;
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
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_RESET, L"Reset to 1.0x (Ctrl+Shift+2)");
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
        case HK_ZOOM_IN: // Ctrl + Shift + 1 입력 시
            if (g_zoomStep < MAX_ZOOM_STEP) {
                g_zoomStep++; // 배율 1단계(+0.2배) 증가
                if (!g_isZoomed) {
                    CenterViewOnCursor();
                    g_isZoomed = true;
                }
                UpdateMagnifier();
                UpdateTrayTooltip();
            }
            break;

        case HK_ZOOM_RESET: // Ctrl + Shift + 2 입력 시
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

    case WM_TIMER: // 16ms(약 60FPS)마다 주기적으로 실행
        if (g_zoomStep > 0) {
            UpdateMagnifier(); // 확대 상태일 때만 마우스 위치 추적 및 가장자리 이동 수행
        }
        return 0;

    case WM_DESTROY: // 프로그램 종료 시 뒷정리
        KillTimer(hWnd, 1);                           // 타이머 중지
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
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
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
    RegisterHotKey(g_hwndMain, HK_ZOOM_IN, MOD_CONTROL | MOD_SHIFT, '1');    // Ctrl+Shift+1
    RegisterHotKey(g_hwndMain, HK_ZOOM_RESET, MOD_CONTROL | MOD_SHIFT, '2'); // Ctrl+Shift+2
    // 16밀리초(약 1/60초) 간격으로 타이머 설정 -> 부드러운 60프레임 추적 구현
    SetTimer(g_hwndMain, 1, 16, nullptr);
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