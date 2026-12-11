// CodeTrace - 코드 오버랩 타자 연습기 (Win32 / GDI)
//
//  - 시선 고정: 커서가 화면 가로·세로 중앙에 고정되고 글이 커서 밑으로 지나갑니다.
//  - 한글 조합 중인 글자도 커서 칸에 바로 보입니다.
//  - 오타: 친 글자는 빨갛게, 정답은 그 줄 위쪽 여백에 작게 표시됩니다.
//  - 다 치면 원본과 내가 친 내용을 좌우로 비교하는 화면으로 자동 전환됩니다.
//  - 저장은 사용자가 직접 (Ctrl+S). 파일 이름은 "원본_타이핑.확장자" 로 미리 채워집니다.
//  - 열기 할 때 같은 폴더에 "원본_타이핑.확장자" 가 있으면 이어치기/비교를 합니다.
//  - 설정(글자 크기, 테마, 창 크기)은 exe 옆의 CodeTrace.ini 에 저장됩니다.

#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <imm.h>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <cwchar>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "imm32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

// ============================================================
//  ID / 상수
// ============================================================
enum {
	ID_FILE_OPEN = 1001,
	ID_FILE_SAVE,
	ID_FILE_COMPARE,
	ID_FILE_COMPARE_PICK,
	ID_FILE_RESTART,
	ID_FILE_EXIT,
	ID_VIEW_FONT_INC = 1101,
	ID_VIEW_FONT_DEC,
	ID_VIEW_FONT_RESET,
	ID_THEME_DARK = 1201,
	ID_THEME_LIGHT
};

#define WM_APP_CHECKCOMP (WM_APP + 1)

static const wchar_t kTypedSuffix[] = L"_타이핑";
static const int kTopBar = 30;     // 위쪽 상태 줄 높이
static const int kHeaderH = 24;    // 비교 화면의 "원본 / 내가 친 내용" 줄 높이
static const int kDefaultFontSize = 18;
static const int kMinFontSize = 12;
static const int kMaxFontSize = 60;

// ============================================================
//  구조체
// ============================================================
struct Theme {
	COLORREF bg, bar, barText, barDim, gutter, lineNum, lineNumCur, curLine, nextBg, guide;
	COLORREF untyped, typed, wrong, wrongBg, missingBg, hint, cursor, comp, divider;
};

struct Settings {
	int fontSize = kDefaultFontSize;
	int theme = 0;                       // 0 = 어두운, 1 = 밝은
	int winX = CW_USEDEFAULT;
	int winY = CW_USEDEFAULT;
	int winW = 1000;
	int winH = 720;
	bool maximized = false;
	// 아직 안 친 글자 / 친 글자의 밝기 (0~255 회색 단계). CodeTrace.ini 에서 바꿀 수 있습니다.
	int darkUntyped = 150;
	int darkTyped = 235;
	int lightUntyped = 100;
	int lightTyped = 25;
};

enum ViewMode { VIEW_TYPING = 0, VIEW_COMPARE = 1 };

struct AppState {
	// 파일
	std::wstring originalPath, typedPath, fileDir, fileStem, fileExt;
	std::vector<std::wstring> targetLines;
	std::vector<std::wstring> typedLines;
	int lastCodeLine = -1;

	// 진행
	size_t curLine = 0;
	size_t curCol = 0;
	bool isFinished = false;
	bool dirty = false;
	std::wstring compStr;            // 조합 중인 글자 (한글)

	// 화면
	ViewMode view = VIEW_TYPING;
	int scrollY = 0;                 // 타이핑 화면: 중앙 고정 기준 위치
	bool peeking = false;            // 스크롤바로 훑어보는 중
	int peekTop = 0;
	int cmpScrollX = 0;
	int cmpScrollY = 0;
	int cmpFocusLine = -1;

	// 비교 결과
	std::vector<int> diffLines;
	std::vector<char> lineDiff;
	int wrongChars = 0;
	int missingChars = 0;
	int untypedLines = 0;
	int maxLineW = 0;

	// 글꼴 / 치수
	HFONT fonts[4] = { nullptr, nullptr, nullptr, nullptr };  // 0 영문, 1 한글, 2 영문 작게, 3 한글 작게
	HFONT hStatus = nullptr;
	bool ownStatusFont = false;
	int cw = 10;
	int asc = 18;
	int desc = 5;
	int th = 23;
	int hintAsc = 9;
	int hintH = 12;
	int lineHeight = 40;
	int cmpLineHeight = 30;
	int gutterW = 56;

	Settings st;
	Theme theme;
	std::wstring statusMsg;
};

static AppState g;
static HMENU g_hViewMenu = nullptr;
static std::unordered_map<unsigned, int> g_wcache;

// ============================================================
//  앞선 선언
// ============================================================
static void RefreshView(HWND hwnd);
static void UpdateScrollBars(HWND hwnd);
static void SetViewMode(HWND hwnd, ViewMode m);
static bool SaveTyped(HWND hwnd);
static void ShowStatus(HWND hwnd, const std::wstring& msg, UINT ms = 3500);
static void UpdateTitle(HWND hwnd);

// ============================================================
//  글자 / 문자열 유틸
// ============================================================
static bool IsWide(wchar_t c) {
	return (c >= 0x1100 && c <= 0x11FF) ||   // 한글 자모
		(c >= 0x2E80 && c <= 0x9FFF) ||   // CJK, 한글 호환 자모, 가나 등
		(c >= 0xAC00 && c <= 0xD7AF) ||   // 한글 음절
		(c >= 0xF900 && c <= 0xFAFF) ||   // CJK 호환 한자
		(c >= 0xFF00 && c <= 0xFF60) ||   // 전각 형태
		(c >= 0xFFE0 && c <= 0xFFE6);
}

static inline int SlotW(wchar_t c) { return IsWide(c) ? g.cw * 2 : g.cw; }

static size_t EffLen(const std::wstring& s) {
	size_t p = s.find_last_not_of(L" \t");
	return p == std::wstring::npos ? 0 : p + 1;
}

static size_t GetIndentLength(const std::wstring& s) {
	size_t p = s.find_first_not_of(L" \t");
	return p == std::wstring::npos ? 0 : p;
}

static int ColX(const std::wstring& s, size_t col) {
	int x = 0;
	size_t n = std::min(col, s.size());
	for (size_t i = 0; i < n; ++i) x += SlotW(s[i]);
	return x;
}

static std::wstring ExpandTabs(const std::wstring& s) {
	std::wstring out;
	out.reserve(s.size());
	for (wchar_t c : s) {
		if (c == L'\t') out += L"    ";
		else if (c != L'\r') out += c;
	}
	return out;
}

static std::wstring ConvertToWide(const std::string& raw) {
	if (raw.empty()) return L"";
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), nullptr, 0);
	UINT cp = CP_UTF8;
	DWORD flags = MB_ERR_INVALID_CHARS;
	if (n <= 0) {            // UTF-8 이 아니면 시스템 기본 코드 페이지(한국어: CP949)로 해석
		cp = CP_ACP;
		flags = 0;
		n = MultiByteToWideChar(cp, flags, raw.data(), (int)raw.size(), nullptr, 0);
	}
	if (n <= 0) return L"";
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(cp, flags, raw.data(), (int)raw.size(), &w[0], n);
	return w;
}

static std::string ConvertToUtf8(const std::wstring& w) {
	if (w.empty()) return "";
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return "";
	std::string s((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

struct PathParts { std::wstring dir, stem, ext; };

static PathParts SplitPath(const std::wstring& full) {
	PathParts p;
	size_t slash = full.find_last_of(L"\\/");
	std::wstring name = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
	p.dir = (slash == std::wstring::npos) ? L"" : full.substr(0, slash + 1);
	size_t dot = name.find_last_of(L'.');
	if (dot == std::wstring::npos || dot == 0) {
		p.stem = name;
		p.ext.clear();
	}
	else {
		p.stem = name.substr(0, dot);
		p.ext = name.substr(dot);
	}
	return p;
}

static bool FileExists(const std::wstring& path) {
	DWORD a = GetFileAttributesW(path.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool ReadFileBytes(const std::wstring& path, std::string& out) {
	HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	LARGE_INTEGER sz;
	if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 64LL * 1024 * 1024) {
		CloseHandle(h);
		return false;
	}
	out.assign((size_t)sz.QuadPart, '\0');
	size_t done = 0;
	while (done < out.size()) {
		DWORD got = 0;
		DWORD want = (DWORD)std::min<size_t>(out.size() - done, 1u << 24);
		if (!ReadFile(h, &out[done], want, &got, nullptr) || got == 0) break;
		done += got;
	}
	CloseHandle(h);
	out.resize(done);
	return true;
}

static bool WriteFileBytes(const std::wstring& path, const std::string& data) {
	HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	size_t done = 0;
	bool ok = true;
	while (done < data.size()) {
		DWORD put = 0;
		DWORD want = (DWORD)std::min<size_t>(data.size() - done, 1u << 24);
		if (!WriteFile(h, data.data() + done, want, &put, nullptr) || put == 0) { ok = false; break; }
		done += put;
	}
	CloseHandle(h);
	return ok;
}

static bool ReadLines(const std::wstring& path, std::vector<std::wstring>& lines) {
	std::string raw;
	if (!ReadFileBytes(path, raw)) return false;
	if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF)
		raw.erase(0, 3);
	std::wstring w = ConvertToWide(raw);
	lines.clear();
	size_t start = 0;
	while (start < w.size()) {
		size_t nl = w.find(L'\n', start);
		if (nl == std::wstring::npos) {
			lines.push_back(ExpandTabs(w.substr(start)));
			break;
		}
		lines.push_back(ExpandTabs(w.substr(start, nl - start)));
		start = nl + 1;
	}
	return true;
}

static int LastCodeLine(const std::vector<std::wstring>& lines) {
	for (int i = (int)lines.size() - 1; i >= 0; --i)
		if (EffLen(lines[(size_t)i]) > 0) return i;
	return -1;
}

// ============================================================
//  테마 / 설정
// ============================================================
static COLORREF Gray(int v) {
	v = std::max(0, std::min(255, v));
	return RGB(v, v, v);
}

static Theme MakeTheme(int idx) {
	Theme t;
	if (idx == 0) {   // 어두운 테마
		t.bg = RGB(30, 30, 30);
		t.bar = RGB(45, 45, 48);
		t.barText = RGB(215, 215, 215);
		t.barDim = RGB(150, 150, 150);
		t.gutter = RGB(25, 25, 26);
		t.lineNum = RGB(130, 130, 130);
		t.lineNumCur = RGB(220, 220, 220);
		t.curLine = RGB(40, 44, 52);
		t.nextBg = RGB(56, 62, 76);
		t.guide = RGB(52, 56, 64);
		t.untyped = Gray(g.st.darkUntyped);
		t.typed = Gray(g.st.darkTyped);
		t.wrong = RGB(255, 110, 110);
		t.wrongBg = RGB(78, 34, 34);
		t.missingBg = RGB(74, 62, 26);
		t.hint = RGB(120, 205, 140);
		t.cursor = RGB(100, 170, 235);
		t.comp = RGB(100, 170, 235);
		t.divider = RGB(70, 70, 74);
	}
	else {          // 밝은 테마
		t.bg = RGB(250, 249, 246);
		t.bar = RGB(232, 231, 227);
		t.barText = RGB(40, 40, 40);
		t.barDim = RGB(100, 100, 100);
		t.gutter = RGB(238, 237, 233);
		t.lineNum = RGB(105, 105, 105);
		t.lineNumCur = RGB(30, 30, 30);
		t.curLine = RGB(238, 241, 248);
		t.nextBg = RGB(206, 220, 244);
		t.guide = RGB(225, 225, 230);
		t.untyped = Gray(g.st.lightUntyped);
		t.typed = Gray(g.st.lightTyped);
		t.wrong = RGB(200, 30, 30);
		t.wrongBg = RGB(252, 220, 220);
		t.missingBg = RGB(253, 238, 196);
		t.hint = RGB(20, 115, 50);
		t.cursor = RGB(0, 100, 190);
		t.comp = RGB(0, 100, 190);
		t.divider = RGB(205, 205, 210);
	}
	return t;
}

static std::wstring IniPath() {
	wchar_t p[MAX_PATH * 2] = L"";
	GetModuleFileNameW(nullptr, p, MAX_PATH * 2);
	std::wstring s(p);
	size_t k = s.find_last_of(L"\\/");
	return (k == std::wstring::npos ? std::wstring() : s.substr(0, k + 1)) + L"CodeTrace.ini";
}

static int IniInt(const wchar_t* sec, const wchar_t* key, int def, const std::wstring& ini) {
	return (int)GetPrivateProfileIntW(sec, key, (UINT)def, ini.c_str());
}

static void IniPut(const wchar_t* sec, const wchar_t* key, int v, const std::wstring& ini) {
	WritePrivateProfileStringW(sec, key, std::to_wstring(v).c_str(), ini.c_str());
}

static void LoadSettings() {
	std::wstring ini = IniPath();
	Settings& s = g.st;
	s.fontSize = std::max(kMinFontSize, std::min(kMaxFontSize, IniInt(L"Settings", L"FontSize", kDefaultFontSize, ini)));
	s.theme = IniInt(L"Settings", L"Theme", 0, ini) == 1 ? 1 : 0;
	s.winX = IniInt(L"Window", L"X", CW_USEDEFAULT, ini);
	s.winY = IniInt(L"Window", L"Y", CW_USEDEFAULT, ini);
	s.winW = IniInt(L"Window", L"Width", 1000, ini);
	s.winH = IniInt(L"Window", L"Height", 720, ini);
	s.maximized = IniInt(L"Window", L"Maximized", 0, ini) != 0;
	s.darkUntyped = std::max(0, std::min(255, IniInt(L"Colors", L"DarkUntyped", 150, ini)));
	s.darkTyped = std::max(0, std::min(255, IniInt(L"Colors", L"DarkTyped", 235, ini)));
	s.lightUntyped = std::max(0, std::min(255, IniInt(L"Colors", L"LightUntyped", 100, ini)));
	s.lightTyped = std::max(0, std::min(255, IniInt(L"Colors", L"LightTyped", 25, ini)));

	// 화면 밖에 있거나 너무 작은 창은 기본값으로
	if (s.winW < 480 || s.winH < 320) { s.winW = 1000; s.winH = 720; }
	int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
	int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	if (s.winX != CW_USEDEFAULT && s.winY != CW_USEDEFAULT) {
		if (s.winX < vx - 100 || s.winY < vy - 100 || s.winX > vx + vw - 100 || s.winY > vy + vh - 100) {
			s.winX = CW_USEDEFAULT;
			s.winY = CW_USEDEFAULT;
		}
	}
}

static void SaveBasicSettings() {
	std::wstring ini = IniPath();
	IniPut(L"Settings", L"FontSize", g.st.fontSize, ini);
	IniPut(L"Settings", L"Theme", g.st.theme, ini);
}

static void SaveAllSettings(HWND hwnd) {
	std::wstring ini = IniPath();
	SaveBasicSettings();
	WINDOWPLACEMENT wp = {};
	wp.length = sizeof(wp);
	if (GetWindowPlacement(hwnd, &wp)) {
		RECT r = wp.rcNormalPosition;
		IniPut(L"Window", L"X", r.left, ini);
		IniPut(L"Window", L"Y", r.top, ini);
		IniPut(L"Window", L"Width", r.right - r.left, ini);
		IniPut(L"Window", L"Height", r.bottom - r.top, ini);
		IniPut(L"Window", L"Maximized", wp.showCmd == SW_SHOWMAXIMIZED ? 1 : 0, ini);
	}
	IniPut(L"Colors", L"DarkUntyped", g.st.darkUntyped, ini);
	IniPut(L"Colors", L"DarkTyped", g.st.darkTyped, ini);
	IniPut(L"Colors", L"LightUntyped", g.st.lightUntyped, ini);
	IniPut(L"Colors", L"LightTyped", g.st.lightTyped, ini);
}

// ============================================================
//  글꼴
// ============================================================
static int CALLBACK EnumFontProc(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) {
	*(bool*)lp = true;
	return 0;   // 하나라도 있으면 중단
}

static bool FontExists(HDC hdc, const wchar_t* name) {
	bool found = false;
	EnumFontFamiliesW(hdc, name, (FONTENUMPROCW)EnumFontProc, (LPARAM)&found);
	return found;
}

static const wchar_t* ChooseFace(HDC hdc, const wchar_t* const* names, int count) {
	for (int i = 0; i < count; ++i)
		if (FontExists(hdc, names[i])) return names[i];
	return names[count - 1];
}

static HFONT MakeFont(int px, const wchar_t* face, bool fixed) {
	return CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
		OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		(fixed ? FIXED_PITCH : VARIABLE_PITCH) | FF_DONTCARE, face);
}

static void BuildStatusFont() {
	NONCLIENTMETRICSW ncm = {};
	ncm.cbSize = sizeof(ncm);
	if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
		LOGFONTW lf = ncm.lfMessageFont;
		lf.lfQuality = CLEARTYPE_QUALITY;
		g.hStatus = CreateFontIndirectW(&lf);
		g.ownStatusFont = (g.hStatus != nullptr);
	}
	if (!g.hStatus) {
		g.hStatus = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
		g.ownStatusFont = false;
	}
}

static void RecalcGutter() {
	int digits = (int)std::to_wstring(std::max<size_t>(1, g.targetLines.size())).size();
	g.gutterW = std::max(56, digits * g.cw + 28);
}

static void RecalcMaxLineW() {
	int m = 0;
	for (const auto& l : g.targetLines) m = std::max(m, ColX(l, l.size()));
	for (const auto& l : g.typedLines) m = std::max(m, ColX(l, l.size()));
	g.maxLineW = m;
}

static void BuildFonts(HWND hwnd) {
	for (int i = 0; i < 4; ++i) {
		if (g.fonts[i]) { DeleteObject(g.fonts[i]); g.fonts[i] = nullptr; }
	}
	g_wcache.clear();

	HDC hdc = GetDC(hwnd);
	static const wchar_t* const enNames[] = { L"Consolas", L"Lucida Console", L"Courier New" };
	static const wchar_t* const koNames[] = { L"Malgun Gothic", L"맑은 고딕", L"Gulim", L"굴림" };
	const wchar_t* en = ChooseFace(hdc, enNames, 3);
	const wchar_t* ko = ChooseFace(hdc, koNames, 4);

	int px = g.st.fontSize;
	int useSmall = std::max(10, (px * 55 + 50) / 100);
	g.fonts[0] = MakeFont(px, en, true);
	g.fonts[1] = MakeFont(px, ko, false);
	g.fonts[2] = MakeFont(useSmall, en, true);
	g.fonts[3] = MakeFont(useSmall, ko, false);

	TEXTMETRICW tm;
	SIZE sz;
	HGDIOBJ old = SelectObject(hdc, g.fonts[0]);
	GetTextMetricsW(hdc, &tm);
	int enAsc = tm.tmAscent, enDesc = tm.tmDescent;
	GetTextExtentPoint32W(hdc, L"A", 1, &sz);
	g.cw = std::max(4, (int)sz.cx);

	SelectObject(hdc, g.fonts[1]);
	GetTextMetricsW(hdc, &tm);
	int koAsc = tm.tmAscent, koDesc = tm.tmDescent;

	SelectObject(hdc, g.fonts[2]);
	GetTextMetricsW(hdc, &tm);
	int sEnAsc = tm.tmAscent, sEnDesc = tm.tmDescent;
	SelectObject(hdc, g.fonts[3]);
	GetTextMetricsW(hdc, &tm);
	int sKoAsc = tm.tmAscent, sKoDesc = tm.tmDescent;

	SelectObject(hdc, old);
	ReleaseDC(hwnd, hdc);

	g.asc = std::max(enAsc, koAsc);
	g.desc = std::max(enDesc, koDesc);
	g.th = g.asc + g.desc;
	g.hintAsc = std::max(sEnAsc, sKoAsc);
	g.hintH = g.hintAsc + std::max(sEnDesc, sKoDesc);
	g.lineHeight = g.hintH + g.th + 4;
	g.cmpLineHeight = g.th + 6;
	RecalcGutter();
	RecalcMaxLineW();
}

static void ApplyFontSize(HWND hwnd, int size, bool save) {
	g.st.fontSize = std::max(kMinFontSize, std::min(kMaxFontSize, size));
	BuildFonts(hwnd);
	if (save) SaveBasicSettings();
	RefreshView(hwnd);
}

static void ApplyTheme(HWND hwnd, int idx, bool save) {
	g.st.theme = idx == 1 ? 1 : 0;
	g.theme = MakeTheme(g.st.theme);
	if (g_hViewMenu)
		CheckMenuRadioItem(g_hViewMenu, ID_THEME_DARK, ID_THEME_LIGHT,
			g.st.theme == 1 ? ID_THEME_LIGHT : ID_THEME_DARK, MF_BYCOMMAND);
	if (save) SaveBasicSettings();
	InvalidateRect(hwnd, nullptr, FALSE);
}

// ============================================================
//  그리기 도구
// ============================================================
static void FillRc(HDC dc, int l, int t, int r, int b, COLORREF c) {
	if (r <= l || b <= t) return;
	RECT rc = { l, t, r, b };
	SetDCBrushColor(dc, c);
	FillRect(dc, &rc, (HBRUSH)GetStockObject(DC_BRUSH));
}

static int GlyphWidth(HDC dc, int fi, wchar_t ch) {
	unsigned key = ((unsigned)fi << 16) | (unsigned)ch;
	auto it = g_wcache.find(key);
	if (it != g_wcache.end()) return it->second;
	int w = 0;
	if (!GetCharWidth32W(dc, (UINT)ch, (UINT)ch, &w)) {
		SIZE sz = { 0, 0 };
		GetTextExtentPoint32W(dc, &ch, 1, &sz);
		w = sz.cx;
	}
	g_wcache[key] = w;
	return w;
}

// 한 칸(slot)의 가운데에 글자를 그립니다. 영문은 Consolas, 한글은 맑은 고딕을 씁니다.
static void DrawGlyph(HDC dc, wchar_t ch, int slotX, int slotW, int baseline, COLORREF col, bool useSmall) {
	if (ch == L' ') return;
	int fi = (IsWide(ch) ? 1 : 0) + (useSmall ? 2 : 0);
	SelectObject(dc, g.fonts[fi]);
	int w = GlyphWidth(dc, fi, ch);
	int x = slotX + (slotW - w) / 2;
	if (w > slotW) x = slotX;
	SetTextAlign(dc, TA_LEFT | TA_BASELINE);
	SetTextColor(dc, col);
	TextOutW(dc, x, baseline, &ch, 1);
}

static void DrawTopBar(HDC dc, int W, const std::wstring& left, const std::wstring& right) {
	const Theme& T = g.theme;
	FillRc(dc, 0, 0, W, kTopBar, T.bar);
	SelectObject(dc, g.hStatus);
	SetBkMode(dc, TRANSPARENT);
	SetTextAlign(dc, TA_LEFT | TA_TOP);
	SIZE rs = { 0, 0 };
	GetTextExtentPoint32W(dc, right.c_str(), (int)right.size(), &rs);
	RECT rrc = { 12, 0, W - 12, kTopBar };
	SetTextColor(dc, T.barDim);
	DrawTextW(dc, right.c_str(), -1, &rrc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	RECT lrc = { 12, 0, std::max(13, W - 12 - (int)rs.cx - 24), kTopBar };
	SetTextColor(dc, T.barText);
	DrawTextW(dc, left.c_str(), -1, &lrc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// ============================================================
//  타이핑 화면
// ============================================================
static void DrawTypingLine(HDC dc, size_t i, int y0, int originX, int W, int marginX, int centerX) {
	const Theme& T = g.theme;
	const std::wstring& target = g.targetLines[i];
	const std::wstring& typed = g.typedLines[i];
	bool isCur = (i == g.curLine && !g.isFinished);
	int textTop = y0 + g.hintH;
	int baseline = textTop + g.asc;
	int hintBase = y0 + g.hintAsc;

	if (isCur) FillRc(dc, marginX, y0, W, y0 + g.lineHeight, T.curLine);

	size_t effT = EffLen(target);
	size_t n = target.size(), tn = typed.size();
	size_t maxc = std::max(n, tn);
	size_t compEnd = isCur ? g.curCol + g.compStr.size() : 0;
	int x = originX;

	for (size_t c = 0; c < maxc; ++c) {
		bool hasT = c < n, hasTyped = c < tn;
		wchar_t tch = hasT ? target[c] : L' ';
		wchar_t ych = hasTyped ? typed[c] : L' ';
		int sw = SlotW(hasT ? tch : ych);
		if (x + sw < marginX) { x += sw; continue; }
		if (x > W) break;

		if (!hasTyped) {
			bool inComp = isCur && c >= g.curCol && c < compEnd;
			if (isCur && (c == g.curCol || inComp) && c < effT)
				FillRc(dc, x, textTop, x + sw, textTop + g.th, T.nextBg);
			if (!inComp && c < effT)
				DrawGlyph(dc, tch, x, sw, baseline, T.untyped, false);
		}
		else {
			bool ok = hasT && ych == tch;
			if (ok) {
				DrawGlyph(dc, ych, x, sw, baseline, T.typed, false);
			}
			else {
				FillRc(dc, x, textTop, x + sw, textTop + g.th, T.wrongBg);
				wchar_t shown = (ych == L' ') ? L'\u00B7' : ych;
				bool useSmall = IsWide(shown) && sw < g.cw * 2;
				DrawGlyph(dc, shown, x, sw, baseline, T.wrong, useSmall);
				FillRc(dc, x + 1, baseline + 2, x + sw - 1, baseline + 4, T.wrong);
				if (hasT) {
					wchar_t hs = (tch == L' ') ? L'\u00B7' : tch;
					DrawGlyph(dc, hs, x, sw, hintBase, T.hint, true);
				}
			}
		}
		x += sw;
	}

	// 조합 중인 글자 (한글)
	if (isCur && !g.compStr.empty()) {
		int cx = centerX;
		for (size_t k = 0; k < g.compStr.size(); ++k) {
			size_t c = g.curCol + k;
			if (c >= effT) break;
			int sw = SlotW(target[c]);
			wchar_t cch = g.compStr[k];
			FillRc(dc, cx, textTop, cx + sw, textTop + g.th, T.nextBg);
			bool useSmall = IsWide(cch) && sw < g.cw * 2;
			DrawGlyph(dc, cch, cx, sw, baseline, T.comp, useSmall);
			FillRc(dc, cx + 1, baseline + 2, cx + sw - 1, baseline + 4, T.comp);
			cx += sw;
		}
	}

	if (isCur) FillRc(dc, centerX - 1, textTop, centerX + 1, textTop + g.th, T.cursor);
}

static std::wstring ThemeName() { return g.st.theme == 1 ? L"밝은 테마" : L"어두운 테마"; }

static void RenderTyping(HDC dc, int W, int H) {
	const Theme& T = g.theme;
	FillRc(dc, 0, 0, W, H, T.bg);
	SetBkMode(dc, TRANSPARENT);

	if (g.targetLines.empty()) {
		SelectObject(dc, g.fonts[1]);
		SetTextAlign(dc, TA_LEFT | TA_TOP);
		SetTextColor(dc, T.untyped);
		RECT rc = { 0, kTopBar, W, H };
		DrawTextW(dc, L"Ctrl+O 를 눌러 연습할 파일을 열어 보세요.", -1, &rc,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		std::wstring left = g.statusMsg.empty()
			? L" 연습할 파일이 없습니다  |  글자 크기 " + std::to_wstring(g.st.fontSize) + L"  |  " + ThemeName()
			: L" " + g.statusMsg;
		DrawTopBar(dc, W, left, L"Ctrl+O 열기");
		return;
	}

	int marginX = g.gutterW;
	int viewW = std::max(1, W - marginX);
	int centerX = marginX + viewW / 2;
	int viewTop = g.peeking ? g.peekTop : g.scrollY;
	size_t n = g.targetLines.size();
	size_t cl = std::min(g.curLine, n - 1);
	int originX = centerX - ColX(g.targetLines[cl], g.curCol);

	IntersectClipRect(dc, marginX, kTopBar, W, H);
	FillRc(dc, centerX, kTopBar, centerX + 1, H, T.guide);
	int first = std::max(0, viewTop / g.lineHeight - 1);
	for (size_t i = (size_t)first; i < n; ++i) {
		int y0 = kTopBar + (int)i * g.lineHeight - viewTop;
		if (y0 > H) break;
		if (y0 + g.lineHeight < kTopBar) continue;
		DrawTypingLine(dc, i, y0, originX, W, marginX, centerX);
	}
	SelectClipRgn(dc, nullptr);

	// 줄 번호
	FillRc(dc, 0, kTopBar, marginX, H, T.gutter);
	IntersectClipRect(dc, 0, kTopBar, marginX, H);
	SelectObject(dc, g.fonts[0]);
	SetTextAlign(dc, TA_RIGHT | TA_BASELINE);
	for (size_t i = (size_t)first; i < n; ++i) {
		int y0 = kTopBar + (int)i * g.lineHeight - viewTop;
		if (y0 > H) break;
		if (y0 + g.lineHeight < kTopBar) continue;
		bool isCur = (i == g.curLine && !g.isFinished);
		if (isCur) FillRc(dc, 0, y0, marginX, y0 + g.lineHeight, T.curLine);
		std::wstring s = std::to_wstring(i + 1);
		SetTextColor(dc, isCur ? T.lineNumCur : T.lineNum);
		TextOutW(dc, marginX - 12, y0 + g.hintH + g.asc, s.c_str(), (int)s.size());
	}
	SelectClipRgn(dc, nullptr);

	// 상태 줄
	std::wstring left;
	if (!g.statusMsg.empty()) {
		left = L" " + g.statusMsg;
	}
	else {
		left = L" 파일: " + g.fileStem + g.fileExt + L"  |  ";
		if (g.isFinished) left += L"완료";
		else left += L"진행 " + std::to_wstring(g.curLine + 1) + L"/" + std::to_wstring(n) + L"줄";
		left += L"  |  글자 크기 " + std::to_wstring(g.st.fontSize) + L"  |  " + ThemeName();
		if (g.peeking) left += L"  |  훑어보는 중 (입력하면 돌아옵니다)";
	}
	DrawTopBar(dc, W, left, L"Ctrl+O 열기   Ctrl+S 저장   Ctrl+B 비교   Ctrl+R 다시");
}

// ============================================================
//  비교 화면
// ============================================================
static void BuildDiff() {
	g.diffLines.clear();
	g.wrongChars = g.missingChars = g.untypedLines = 0;
	size_t n = g.targetLines.size();
	g.lineDiff.assign(n, 0);
	for (size_t i = 0; i < n; ++i) {
		const std::wstring& t = g.targetLines[i];
		const std::wstring& y = g.typedLines[i];
		size_t effT = EffLen(t);
		bool fullVisited = g.isFinished || i < g.curLine;
		bool partial = !g.isFinished && i == g.curLine;
		if (!fullVisited && !partial) {
			if (effT > 0) g.untypedLines++;
			continue;
		}
		int w = 0, m = 0;
		for (size_t c = 0; c < y.size(); ++c) {
			if (c >= t.size() || y[c] != t[c]) w++;
		}
		if (fullVisited && y.size() < effT) m = (int)(effT - y.size());
		g.wrongChars += w;
		g.missingChars += m;
		if (w + m > 0) {
			g.diffLines.push_back((int)i);
			g.lineDiff[i] = 1;
		}
	}
	RecalcMaxLineW();
}

static void DrawCompareLine(HDC dc, size_t i, int y0, int originX, bool isLeft, int paneL, int paneR) {
	const Theme& T = g.theme;
	const std::wstring& target = g.targetLines[i];
	const std::wstring& typed = g.typedLines[i];
	bool fullVisited = g.isFinished || i < g.curLine;
	bool partial = !g.isFinished && i == g.curLine;
	bool untypedLine = !fullVisited && !partial;
	size_t effT = EffLen(target);
	int clh = g.cmpLineHeight;
	int baseline = y0 + 3 + g.asc;
	size_t n = target.size(), tn = typed.size();
	size_t maxc = std::max(n, tn);
	int x = originX;

	for (size_t c = 0; c < maxc; ++c) {
		bool hasT = c < n, hasTyped = c < tn;
		wchar_t tch = hasT ? target[c] : L' ';
		wchar_t ych = hasTyped ? typed[c] : L' ';
		int sw = SlotW(hasT ? tch : ych);
		if (x + sw < paneL) { x += sw; continue; }
		if (x > paneR) break;

		bool wrong = hasTyped && (!hasT || ych != tch);
		bool missing = hasT && !hasTyped && c < effT && fullVisited;

		if (isLeft) {
			if (hasT) {
				if (wrong) FillRc(dc, x, y0, x + sw, y0 + clh, T.wrongBg);
				else if (missing) FillRc(dc, x, y0, x + sw, y0 + clh, T.missingBg);
				COLORREF col = untypedLine ? T.untyped : ((wrong || missing) ? T.hint : T.typed);
				DrawGlyph(dc, tch, x, sw, baseline, col, false);
			}
		}
		else {
			if (hasTyped) {
				if (wrong) {
					FillRc(dc, x, y0, x + sw, y0 + clh, T.wrongBg);
					wchar_t shown = (ych == L' ') ? L'\u00B7' : ych;
					bool useSmall = IsWide(shown) && sw < g.cw * 2;
					DrawGlyph(dc, shown, x, sw, baseline, T.wrong, useSmall);
					FillRc(dc, x + 1, baseline + 2, x + sw - 1, baseline + 4, T.wrong);
				}
				else {
					DrawGlyph(dc, ych, x, sw, baseline, T.typed, false);
				}
			}
			else if (missing) {
				FillRc(dc, x, y0, x + sw, y0 + clh, T.missingBg);
			}
		}
		x += sw;
	}
}

static void RenderCompare(HDC dc, int W, int H) {
	const Theme& T = g.theme;
	FillRc(dc, 0, 0, W, H, T.bg);
	SetBkMode(dc, TRANSPARENT);

	int gx = g.gutterW;
	int bodyTop = kTopBar + kHeaderH;
	int usable = std::max(2, W - gx);
	int paneW = (usable - 1) / 2;
	int leftX = gx;
	int rightX = gx + paneW + 1;
	int clh = g.cmpLineHeight;
	size_t n = g.targetLines.size();
	int first = std::max(0, g.cmpScrollY / clh - 1);

	// 포커스 줄 띠
	for (size_t i = (size_t)first; i < n; ++i) {
		int y0 = bodyTop + (int)i * clh - g.cmpScrollY;
		if (y0 > H) break;
		if ((int)i == g.cmpFocusLine) FillRc(dc, gx, y0, W, y0 + clh, T.curLine);
	}

	// 왼쪽(원본) / 오른쪽(내가 친 내용)
	for (int pass = 0; pass < 2; ++pass) {
		bool isLeft = (pass == 0);
		int px = isLeft ? leftX : rightX;
		IntersectClipRect(dc, px, bodyTop, px + paneW, H);
		for (size_t i = (size_t)first; i < n; ++i) {
			int y0 = bodyTop + (int)i * clh - g.cmpScrollY;
			if (y0 > H) break;
			if (y0 + clh < bodyTop) continue;
			DrawCompareLine(dc, i, y0, px + 8 - g.cmpScrollX, isLeft, px, px + paneW);
		}
		SelectClipRgn(dc, nullptr);
	}
	FillRc(dc, gx + paneW, bodyTop, gx + paneW + 1, H, T.divider);

	// 머리글
	FillRc(dc, 0, kTopBar, W, bodyTop, T.bar);
	SelectObject(dc, g.hStatus);
	SetTextAlign(dc, TA_LEFT | TA_TOP);
	SetTextColor(dc, T.barText);
	RECT lh = { leftX, kTopBar, leftX + paneW, bodyTop };
	RECT rh = { rightX, kTopBar, rightX + paneW, bodyTop };
	DrawTextW(dc, L"원본", -1, &lh, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	DrawTextW(dc, L"내가 친 내용", -1, &rh, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	FillRc(dc, gx + paneW, kTopBar, gx + paneW + 1, bodyTop, T.divider);

	// 줄 번호와 차이 표시
	FillRc(dc, 0, bodyTop, gx, H, T.gutter);
	IntersectClipRect(dc, 0, bodyTop, gx, H);
	SelectObject(dc, g.fonts[0]);
	SetTextAlign(dc, TA_RIGHT | TA_BASELINE);
	for (size_t i = (size_t)first; i < n; ++i) {
		int y0 = bodyTop + (int)i * clh - g.cmpScrollY;
		if (y0 > H) break;
		if (y0 + clh < bodyTop) continue;
		bool focus = ((int)i == g.cmpFocusLine);
		if (focus) FillRc(dc, 0, y0, gx, y0 + clh, T.curLine);
		if (i < g.lineDiff.size() && g.lineDiff[i]) FillRc(dc, 0, y0, 4, y0 + clh, T.wrong);
		std::wstring s = std::to_wstring(i + 1);
		SetTextColor(dc, focus ? T.lineNumCur : T.lineNum);
		TextOutW(dc, gx - 12, y0 + 3 + g.asc, s.c_str(), (int)s.size());
	}
	SelectClipRgn(dc, nullptr);

	// 상태 줄
	std::wstring left;
	if (!g.statusMsg.empty()) {
		left = L" " + g.statusMsg;
	}
	else {
		left = L" 비교 화면  |  파일: " + g.fileStem + g.fileExt;
		left += L"  |  다른 글자 " + std::to_wstring(g.wrongChars) + L"개";
		left += L"  |  빠진 글자 " + std::to_wstring(g.missingChars) + L"개";
		if (g.untypedLines > 0) left += L"  |  아직 안 친 줄 " + std::to_wstring(g.untypedLines) + L"줄";
		if (g.cmpFocusLine >= 0) {
			auto it = std::find(g.diffLines.begin(), g.diffLines.end(), g.cmpFocusLine);
			if (it != g.diffLines.end())
				left += L"  |  차이 " + std::to_wstring((it - g.diffLines.begin()) + 1) + L"/" + std::to_wstring(g.diffLines.size());
		}
	}
	DrawTopBar(dc, W, left, L"F8 다음 차이   Shift+F8 이전   Esc 돌아가기");
}

static void RenderScreen(HWND hwnd, HDC hdc) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	int W = rc.right, H = rc.bottom;
	if (W <= 0 || H <= 0) return;
	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
	HGDIOBJ old = SelectObject(mem, bmp);
	SetBkMode(mem, TRANSPARENT);
	if (g.view == VIEW_COMPARE && !g.targetLines.empty()) RenderCompare(mem, W, H);
	else RenderTyping(mem, W, H);
	BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
	SelectObject(mem, old);
	DeleteObject(bmp);
	DeleteDC(mem);
}

// ============================================================
//  스크롤 / 화면 갱신
// ============================================================
static void UpdateScrollBars(HWND hwnd) {
	static bool busy = false;
	if (busy) return;
	busy = true;

	RECT rc;
	GetClientRect(hwnd, &rc);
	int W = rc.right, H = rc.bottom;
	size_t n = g.targetLines.size();
	SCROLLINFO si = {};
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;

	if (g.view == VIEW_TYPING) {
		int viewH = std::max(1, H - kTopBar);
		int total = (int)n * g.lineHeight;
		int minTop = -(viewH / 2);
		int maxTop = std::max(minTop, total - viewH / 2);
		int pos = g.peeking ? g.peekTop : g.scrollY;
		pos = std::max(minTop, std::min(maxTop, pos));
		if (g.peeking) g.peekTop = pos;
		si.nMin = minTop;
		si.nMax = maxTop + viewH;
		si.nPage = (UINT)viewH;
		si.nPos = pos;
		SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
	}
	else {
		int viewH = std::max(1, H - kTopBar - kHeaderH);
		int total = (int)n * g.cmpLineHeight;
		int maxY = std::max(0, total - viewH);
		g.cmpScrollY = std::max(0, std::min(maxY, g.cmpScrollY));
		si.nMin = 0;
		si.nMax = std::max(total, 1);
		si.nPage = (UINT)viewH;
		si.nPos = g.cmpScrollY;
		SetScrollInfo(hwnd, SB_VERT, &si, TRUE);

		int usable = std::max(2, W - g.gutterW);
		int paneW = (usable - 1) / 2;
		int contentW = g.maxLineW + 16 + 2 * g.cw;
		int maxX = std::max(0, contentW - paneW);
		g.cmpScrollX = std::max(0, std::min(maxX, g.cmpScrollX));
		SCROLLINFO sh = {};
		sh.cbSize = sizeof(sh);
		sh.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
		sh.nMin = 0;
		sh.nMax = std::max(contentW, 1);
		sh.nPage = (UINT)std::max(1, paneW);
		sh.nPos = g.cmpScrollX;
		SetScrollInfo(hwnd, SB_HORZ, &sh, TRUE);
	}
	busy = false;
}

static void RefreshView(HWND hwnd) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	int H = rc.bottom - rc.top;
	if (g.view == VIEW_TYPING && !g.targetLines.empty() && g.curLine < g.targetLines.size()) {
		int viewH = std::max(1, H - kTopBar);
		g.scrollY = (int)g.curLine * g.lineHeight + g.lineHeight / 2 - viewH / 2;
	}
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static void SetViewMode(HWND hwnd, ViewMode m) {
	g.view = m;
	g.compStr.clear();
	ShowScrollBar(hwnd, SB_HORZ, m == VIEW_COMPARE ? TRUE : FALSE);
	if (m == VIEW_COMPARE) {
		BuildDiff();
		g.cmpScrollX = 0;
		g.cmpScrollY = 0;
		g.cmpFocusLine = -1;
	}
	else {
		g.peeking = false;
	}
	RefreshView(hwnd);
}

static void ShowStatus(HWND hwnd, const std::wstring& msg, UINT ms) {
	g.statusMsg = msg;
	SetTimer(hwnd, 1, ms, nullptr);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static void UpdateTitle(HWND hwnd) {
	std::wstring t = L"CodeTrace - 코드 오버랩 타자 연습기";
	if (!g.targetLines.empty())
		t = L"CodeTrace - " + g.fileStem + g.fileExt + (g.dirty ? L" *" : L"");
	SetWindowTextW(hwnd, t.c_str());
}

static void MarkDirty(HWND hwnd) {
	if (!g.dirty) {
		g.dirty = true;
		UpdateTitle(hwnd);
	}
}

static void JumpDiff(HWND hwnd, int dir) {
	if (g.diffLines.empty()) {
		ShowStatus(hwnd, L"다른 곳이 없습니다.");
		return;
	}
	int cur = g.cmpFocusLine;
	int target = -1;
	if (dir > 0) {
		for (int l : g.diffLines) if (l > cur) { target = l; break; }
		if (target < 0) target = g.diffLines.front();
	}
	else {
		for (auto it = g.diffLines.rbegin(); it != g.diffLines.rend(); ++it)
			if (*it < cur) { target = *it; break; }
		if (target < 0) target = g.diffLines.back();
	}
	g.cmpFocusLine = target;
	RECT rc;
	GetClientRect(hwnd, &rc);
	int viewH = std::max(1, (int)rc.bottom - kTopBar - kHeaderH);
	g.cmpScrollY = target * g.cmpLineHeight - viewH / 3;
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

// ============================================================
//  타이핑 진행 로직
// ============================================================
static void AdvanceToNextCodePosition() {
	while (g.curLine < g.targetLines.size()) {
		const std::wstring& line = g.targetLines[g.curLine];
		if (EffLen(line) == 0) {                     // 빈 줄은 자동으로 채우고 넘어감
			g.typedLines[g.curLine] = line;
			g.curLine++;
			g.curCol = 0;
			continue;
		}
		if (g.curCol == 0) {                         // 들여쓰기는 자동으로 채움
			size_t indent = GetIndentLength(line);
			g.typedLines[g.curLine] = line.substr(0, indent);
			g.curCol = indent;
		}
		break;
	}
}

static void FinishSession(HWND hwnd) {
	size_t n = g.targetLines.size();
	g.isFinished = true;
	g.curLine = (size_t)g.lastCodeLine;
	g.curCol = g.typedLines[g.curLine].size();
	for (size_t l = (size_t)g.lastCodeLine + 1; l < n; ++l) g.typedLines[l] = g.targetLines[l];
	g.compStr.clear();
	SetViewMode(hwnd, VIEW_COMPARE);
	ShowStatus(hwnd, L"끝까지 쳤습니다!  저장은 Ctrl+S 입니다.", 7000);
}

static void DoBackspace(HWND hwnd) {
	if (g.curLine >= g.targetLines.size()) return;
	size_t minCol = GetIndentLength(g.targetLines[g.curLine]);
	if (g.curCol > minCol && !g.typedLines[g.curLine].empty()) {
		g.typedLines[g.curLine].pop_back();
		g.curCol--;
	}
	else if (g.curLine > 0) {
		int prev = (int)g.curLine - 1;
		while (prev >= 0 && EffLen(g.targetLines[(size_t)prev]) == 0) prev--;
		if (prev < 0) return;
		for (size_t l = (size_t)prev + 1; l <= g.curLine; ++l) g.typedLines[l].clear();
		g.curLine = (size_t)prev;
		g.curCol = g.typedLines[g.curLine].size();
	}
	else {
		return;
	}
	g.peeking = false;
	MarkDirty(hwnd);
	RefreshView(hwnd);
}

static void DoEnter(HWND hwnd) {
	g.curLine++;
	g.curCol = 0;
	AdvanceToNextCodePosition();
	g.peeking = false;
	MarkDirty(hwnd);
	if (g.curLine >= g.targetLines.size()) FinishSession(hwnd);
	else RefreshView(hwnd);
}

static void ProcessChar(HWND hwnd, wchar_t ch) {
	if (g.targetLines.empty() || g.isFinished || g.view != VIEW_TYPING) return;
	if (g.curLine >= g.targetLines.size()) return;
	if (ch == L'\b') { DoBackspace(hwnd); return; }
	if (ch == L'\r') { DoEnter(hwnd); return; }
	if (ch < 32 || ch == 127) return;

	size_t eff = EffLen(g.targetLines[g.curLine]);
	if (g.curCol >= eff) return;                     // 줄 끝: Enter 로 다음 줄로
	g.typedLines[g.curLine].push_back(ch);
	g.curCol++;
	g.peeking = false;
	MarkDirty(hwnd);
	if ((int)g.curLine == g.lastCodeLine && g.curCol >= eff) { FinishSession(hwnd); return; }
	RefreshView(hwnd);
}

static void CommitComposition(HWND hwnd) {
	if (g.compStr.empty()) return;
	HIMC himc = ImmGetContext(hwnd);
	if (himc) {
		ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
		ImmReleaseContext(hwnd, himc);
	}
}

static bool CompositionCompletesLastChar() {
	if (g.view != VIEW_TYPING || g.isFinished || g.targetLines.empty()) return false;
	if ((int)g.curLine != g.lastCodeLine || g.compStr.size() != 1) return false;
	const std::wstring& t = g.targetLines[g.curLine];
	size_t eff = EffLen(t);
	return eff > 0 && g.curCol + 1 == eff && g.compStr[0] == t[g.curCol];
}

static std::wstring ReadImeString(HIMC himc, DWORD idx) {
	LONG bytes = ImmGetCompositionStringW(himc, idx, nullptr, 0);
	if (bytes <= 0) return L"";
	std::wstring s((size_t)bytes / sizeof(wchar_t), L'\0');
	ImmGetCompositionStringW(himc, idx, &s[0], (DWORD)bytes);
	return s;
}

// ============================================================
//  세션(파일) 처리
// ============================================================
struct ResumeInfo {
	size_t line = 0;
	size_t col = 0;
	bool finished = false;
	bool any = false;       // 이미 친 내용이 있는가
};

// 저장된 타이핑 파일 내용을 보고 어디까지 쳤는지 판단합니다.
static ResumeInfo ComputeResume(const std::vector<std::wstring>& target, std::vector<std::wstring>& typed, int lastCode) {
	ResumeInfo r;
	size_t n = target.size();
	typed.resize(n);
	int k = -1;
	for (int i = (int)n - 1; i >= 0; --i) {
		size_t si = (size_t)i;
		if (EffLen(target[si]) == 0) continue;
		if (typed[si].size() > GetIndentLength(target[si])) { k = i; break; }
	}
	if (k < 0) {
		for (auto& t : typed) t.clear();
		return r;
	}
	r.any = true;
	size_t sk = (size_t)k;
	size_t effK = EffLen(target[sk]);
	if (typed[sk].size() >= effK) {
		if (k >= lastCode) {
			r.finished = true;
			r.line = (size_t)lastCode;
			r.col = typed[(size_t)lastCode].size();
		}
		else {
			r.line = sk + 1;
			r.col = 0;
			for (size_t l = sk + 1; l < n; ++l) typed[l].clear();
		}
	}
	else {
		r.line = sk;
		r.col = typed[sk].size();
		for (size_t l = sk + 1; l < n; ++l) typed[l].clear();
	}
	return r;
}

static bool ConfirmLeave(HWND hwnd) {
	if (!g.dirty) return true;
	int r = MessageBoxW(hwnd,
		L"저장하지 않은 타이핑이 있습니다.\n\n"
		L"예: 저장하고 계속\n"
		L"아니오: 저장하지 않고 계속\n"
		L"취소: 돌아가기",
		L"CodeTrace", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
	if (r == IDCANCEL) return false;
	if (r == IDYES) return SaveTyped(hwnd);
	return true;
}

enum OpenMode { OPEN_AUTO, OPEN_COMPARE };

static bool StartSession(HWND hwnd, const std::wstring& origPath, const std::wstring& typedPath, OpenMode mode) {
	std::vector<std::wstring> tgt;
	if (!ReadLines(origPath, tgt)) {
		MessageBoxW(hwnd, L"원본 파일을 열 수 없습니다.", L"CodeTrace", MB_OK | MB_ICONWARNING);
		return false;
	}
	int lastCode = LastCodeLine(tgt);
	if (lastCode < 0) {
		MessageBoxW(hwnd, L"연습할 내용이 없는 파일입니다.", L"CodeTrace", MB_OK | MB_ICONINFORMATION);
		return false;
	}

	std::vector<std::wstring> typed;
	bool hasTyped = FileExists(typedPath) && ReadLines(typedPath, typed);
	ResumeInfo ri;
	ViewMode view = VIEW_TYPING;

	if (hasTyped) {
		ri = ComputeResume(tgt, typed, lastCode);
		if (!ri.any) {
			hasTyped = false;
			if (mode == OPEN_COMPARE) {
				MessageBoxW(hwnd, L"타이핑 파일에 친 내용이 없습니다.", L"CodeTrace", MB_OK | MB_ICONINFORMATION);
				return false;
			}
		}
		else if (ri.finished || mode == OPEN_COMPARE) {
			view = VIEW_COMPARE;
		}
		else {
			int r = MessageBoxW(hwnd,
				L"이전에 치던 파일이 있습니다.\n\n"
				L"예: 이어서 치기\n"
				L"아니오: 비교만 보기\n"
				L"취소: 열지 않음",
				L"CodeTrace", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
			if (r == IDCANCEL) return false;
			view = (r == IDYES) ? VIEW_TYPING : VIEW_COMPARE;
		}
	}
	else if (mode == OPEN_COMPARE) {
		MessageBoxW(hwnd, L"타이핑 파일을 열 수 없습니다.", L"CodeTrace", MB_OK | MB_ICONWARNING);
		return false;
	}

	if (!ConfirmLeave(hwnd)) return false;

	if (!hasTyped) {
		typed.assign(tgt.size(), std::wstring());
		ri = ResumeInfo();
	}

	PathParts p = SplitPath(origPath);
	g.originalPath = origPath;
	g.typedPath = typedPath;
	g.fileDir = p.dir;
	g.fileStem = p.stem;
	g.fileExt = p.ext;
	g.targetLines = tgt;
	g.typedLines = typed;
	g.lastCodeLine = lastCode;
	g.isFinished = ri.finished;
	g.curLine = ri.line;
	g.curCol = ri.col;
	g.compStr.clear();
	g.dirty = false;
	g.peeking = false;
	g.cmpFocusLine = -1;
	g.statusMsg.clear();

	if (g.isFinished) {
		for (size_t l = (size_t)lastCode + 1; l < g.targetLines.size(); ++l) g.typedLines[l] = g.targetLines[l];
		g.curLine = (size_t)lastCode;
		g.curCol = g.typedLines[g.curLine].size();
	}
	else {
		AdvanceToNextCodePosition();
	}
	RecalcGutter();
	RecalcMaxLineW();
	UpdateTitle(hwnd);
	SetViewMode(hwnd, view);
	return true;
}

static bool PickFile(HWND hwnd, const wchar_t* title, std::wstring& outPath, const std::wstring& initDir) {
	wchar_t buf[MAX_PATH * 2] = L"";
	OPENFILENAMEW ofn = {};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hwnd;
	ofn.lpstrFilter = L"모든 파일 (*.*)\0*.*\0C/C++ 소스 (*.cpp;*.c;*.h;*.hpp)\0*.cpp;*.c;*.h;*.hpp\0텍스트 (*.txt)\0*.txt\0";
	ofn.lpstrFile = buf;
	ofn.nMaxFile = MAX_PATH * 2;
	ofn.lpstrTitle = title;
	ofn.lpstrInitialDir = initDir.empty() ? nullptr : initDir.c_str();
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
	if (!GetOpenFileNameW(&ofn)) return false;
	outPath = buf;
	return true;
}

static void DoOpen(HWND hwnd) {
	std::wstring path;
	if (!PickFile(hwnd, L"연습할 파일 열기", path, g.fileDir)) return;
	PathParts p = SplitPath(path);
	size_t sl = wcslen(kTypedSuffix);
	std::wstring orig, typed;
	if (p.stem.size() > sl && p.stem.compare(p.stem.size() - sl, sl, kTypedSuffix) == 0) {
		// "원본_타이핑.확장자" 를 직접 연 경우 → 같은 폴더의 원본을 찾음
		orig = p.dir + p.stem.substr(0, p.stem.size() - sl) + p.ext;
		typed = path;
		if (!FileExists(orig)) {
			MessageBoxW(hwnd, L"같은 폴더에서 원본 파일을 찾을 수 없습니다.\n원본 파일을 직접 골라 주세요.",
				L"CodeTrace", MB_OK | MB_ICONINFORMATION);
			if (!PickFile(hwnd, L"원본 파일 선택", orig, p.dir)) return;
		}
	}
	else {
		orig = path;
		typed = p.dir + p.stem + kTypedSuffix + p.ext;
	}
	StartSession(hwnd, orig, typed, OPEN_AUTO);
}

static void DoComparePick(HWND hwnd) {
	std::wstring orig, typed;
	if (!PickFile(hwnd, L"원본 파일 선택", orig, g.fileDir)) return;
	PathParts p = SplitPath(orig);
	if (!PickFile(hwnd, L"내가 타이핑한 파일 선택", typed, p.dir)) return;
	StartSession(hwnd, orig, typed, OPEN_COMPARE);
}

static void DoToggleCompare(HWND hwnd) {
	if (g.targetLines.empty()) {
		ShowStatus(hwnd, L"먼저 파일을 열어 주세요. (Ctrl+O)");
		return;
	}
	CommitComposition(hwnd);
	SetViewMode(hwnd, g.view == VIEW_TYPING ? VIEW_COMPARE : VIEW_TYPING);
}

static void DoRestart(HWND hwnd) {
	if (g.targetLines.empty()) {
		ShowStatus(hwnd, L"먼저 파일을 열어 주세요. (Ctrl+O)");
		return;
	}
	if (!ConfirmLeave(hwnd)) return;
	for (auto& t : g.typedLines) t.clear();
	g.curLine = 0;
	g.curCol = 0;
	g.isFinished = false;
	g.compStr.clear();
	g.dirty = false;
	g.peeking = false;
	AdvanceToNextCodePosition();
	UpdateTitle(hwnd);
	SetViewMode(hwnd, VIEW_TYPING);
	ShowStatus(hwnd, L"처음부터 다시 시작합니다.");
}

static bool SaveTyped(HWND hwnd) {
	if (g.targetLines.empty()) {
		ShowStatus(hwnd, L"저장할 내용이 없습니다.");
		return false;
	}
	CommitComposition(hwnd);

	int last = -1;
	for (int i = (int)g.typedLines.size() - 1; i >= 0; --i)
		if (!g.typedLines[(size_t)i].empty()) { last = i; break; }
	if (last < 0) {
		MessageBoxW(hwnd, L"아직 친 내용이 없어서 저장할 내용이 없습니다.", L"CodeTrace", MB_OK | MB_ICONINFORMATION);
		return false;
	}

	wchar_t buf[MAX_PATH * 2] = L"";
	wcsncpy(buf, g.typedPath.c_str(), MAX_PATH * 2 - 1);
	OPENFILENAMEW ofn = {};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hwnd;
	ofn.lpstrFilter = L"모든 파일 (*.*)\0*.*\0";
	ofn.lpstrFile = buf;
	ofn.nMaxFile = MAX_PATH * 2;
	ofn.lpstrInitialDir = g.fileDir.empty() ? nullptr : g.fileDir.c_str();
	ofn.lpstrTitle = L"타이핑한 내용 저장";
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
	if (!GetSaveFileNameW(&ofn)) return false;

	std::wstring all;
	for (int i = 0; i <= last; ++i) {
		all += g.typedLines[(size_t)i];
		if (i < last) all += L"\r\n";
	}
	if (!WriteFileBytes(buf, ConvertToUtf8(all))) {
		MessageBoxW(hwnd, L"파일을 저장하지 못했습니다.", L"CodeTrace", MB_OK | MB_ICONWARNING);
		return false;
	}
	g.typedPath = buf;
	g.dirty = false;
	UpdateTitle(hwnd);
	PathParts p = SplitPath(g.typedPath);
	ShowStatus(hwnd, L"저장했습니다: " + p.stem + p.ext);
	return true;
}

// ============================================================
//  창 프로시저
// ============================================================
static void HandleVScroll(HWND hwnd, WPARAM wParam) {
	SCROLLINFO si = {};
	si.cbSize = sizeof(si);
	si.fMask = SIF_ALL;
	GetScrollInfo(hwnd, SB_VERT, &si);
	int pos = si.nPos;
	int lh = (g.view == VIEW_TYPING) ? g.lineHeight : g.cmpLineHeight;
	switch (LOWORD(wParam)) {
	case SB_LINEUP:        pos -= lh; break;
	case SB_LINEDOWN:      pos += lh; break;
	case SB_PAGEUP:        pos -= (int)si.nPage; break;
	case SB_PAGEDOWN:      pos += (int)si.nPage; break;
	case SB_THUMBTRACK:
	case SB_THUMBPOSITION: pos = si.nTrackPos; break;
	case SB_TOP:           pos = si.nMin; break;
	case SB_BOTTOM:        pos = si.nMax; break;
	default: return;
	}
	if (g.view == VIEW_TYPING) {
		if (g.targetLines.empty()) return;
		g.peeking = true;
		g.peekTop = pos;
	}
	else {
		g.cmpScrollY = pos;
	}
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static void HandleHScroll(HWND hwnd, WPARAM wParam) {
	if (g.view != VIEW_COMPARE) return;
	SCROLLINFO si = {};
	si.cbSize = sizeof(si);
	si.fMask = SIF_ALL;
	GetScrollInfo(hwnd, SB_HORZ, &si);
	int pos = si.nPos;
	switch (LOWORD(wParam)) {
	case SB_LINELEFT:      pos -= g.cw * 4; break;
	case SB_LINERIGHT:     pos += g.cw * 4; break;
	case SB_PAGELEFT:      pos -= (int)si.nPage; break;
	case SB_PAGERIGHT:     pos += (int)si.nPage; break;
	case SB_THUMBTRACK:
	case SB_THUMBPOSITION: pos = si.nTrackPos; break;
	case SB_LEFT:          pos = si.nMin; break;
	case SB_RIGHT:         pos = si.nMax; break;
	default: return;
	}
	g.cmpScrollX = pos;
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static void HandleKeyDown(HWND hwnd, WPARAM vk) {
	bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
	bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

	if (ctrl) {
		switch (vk) {
		case 'O': DoOpen(hwnd); return;
		case 'S': SaveTyped(hwnd); return;
		case 'B': DoToggleCompare(hwnd); return;
		case 'R': DoRestart(hwnd); return;
		case VK_OEM_PLUS:
		case VK_ADD:      ApplyFontSize(hwnd, g.st.fontSize + 2, true); return;
		case VK_OEM_MINUS:
		case VK_SUBTRACT: ApplyFontSize(hwnd, g.st.fontSize - 2, true); return;
		case '0':
		case VK_NUMPAD0:  ApplyFontSize(hwnd, kDefaultFontSize, true); return;
		}
		return;
	}

	if (g.view != VIEW_COMPARE) return;
	RECT rc;
	GetClientRect(hwnd, &rc);
	int viewH = std::max(1, (int)rc.bottom - kTopBar - kHeaderH);
	switch (vk) {
	case VK_ESCAPE: SetViewMode(hwnd, VIEW_TYPING); return;
	case VK_F8:     JumpDiff(hwnd, shift ? -1 : 1); return;
	case VK_UP:     g.cmpScrollY -= g.cmpLineHeight; break;
	case VK_DOWN:   g.cmpScrollY += g.cmpLineHeight; break;
	case VK_PRIOR:  g.cmpScrollY -= viewH; break;
	case VK_NEXT:   g.cmpScrollY += viewH; break;
	case VK_HOME:   g.cmpScrollY = 0; g.cmpScrollX = 0; break;
	case VK_END:    g.cmpScrollY = (int)g.targetLines.size() * g.cmpLineHeight; break;
	case VK_LEFT:   g.cmpScrollX -= g.cw * 4; break;
	case VK_RIGHT:  g.cmpScrollX += g.cw * 4; break;
	default: return;
	}
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static void HandleWheel(HWND hwnd, WPARAM wParam) {
	int delta = GET_WHEEL_DELTA_WPARAM(wParam);
	if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) {
		ApplyFontSize(hwnd, g.st.fontSize + (delta > 0 ? 2 : -2), true);
		return;
	}
	if (g.targetLines.empty()) return;
	int lines = delta / WHEEL_DELTA;
	if (lines == 0) lines = delta > 0 ? 1 : -1;
	if (g.view == VIEW_TYPING) {
		if (!g.peeking) { g.peeking = true; g.peekTop = g.scrollY; }
		g.peekTop -= lines * g.lineHeight * 3;
	}
	else {
		g.cmpScrollY -= lines * g.cmpLineHeight * 3;
	}
	UpdateScrollBars(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_CREATE:
		BuildStatusFont();
		ApplyTheme(hwnd, g.st.theme, false);
		ApplyFontSize(hwnd, g.st.fontSize, false);
		UpdateTitle(hwnd);
		return 0;

	case WM_ERASEBKGND:
		return 1;

	case WM_SIZE:
		RefreshView(hwnd);
		return 0;

	case WM_VSCROLL:
		HandleVScroll(hwnd, wParam);
		return 0;

	case WM_HSCROLL:
		HandleHScroll(hwnd, wParam);
		return 0;

	case WM_MOUSEWHEEL:
		HandleWheel(hwnd, wParam);
		return 0;

	case WM_MOUSEHWHEEL:
		if (g.view == VIEW_COMPARE) {
			g.cmpScrollX += (GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA) * g.cw * 6;
			UpdateScrollBars(hwnd);
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;

	case WM_TIMER:
		if (wParam == 1) {
			KillTimer(hwnd, 1);
			g.statusMsg.clear();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;

	case WM_COMMAND:
		switch (LOWORD(wParam)) {
		case ID_FILE_OPEN:         DoOpen(hwnd); break;
		case ID_FILE_SAVE:         SaveTyped(hwnd); break;
		case ID_FILE_COMPARE:      DoToggleCompare(hwnd); break;
		case ID_FILE_COMPARE_PICK: DoComparePick(hwnd); break;
		case ID_FILE_RESTART:      DoRestart(hwnd); break;
		case ID_FILE_EXIT:         SendMessageW(hwnd, WM_CLOSE, 0, 0); break;
		case ID_VIEW_FONT_INC:     ApplyFontSize(hwnd, g.st.fontSize + 2, true); break;
		case ID_VIEW_FONT_DEC:     ApplyFontSize(hwnd, g.st.fontSize - 2, true); break;
		case ID_VIEW_FONT_RESET:   ApplyFontSize(hwnd, kDefaultFontSize, true); break;
		case ID_THEME_DARK:        ApplyTheme(hwnd, 0, true); break;
		case ID_THEME_LIGHT:       ApplyTheme(hwnd, 1, true); break;
		}
		return 0;

	case WM_KEYDOWN:
		HandleKeyDown(hwnd, wParam);
		return 0;

	case WM_CHAR:
		if (GetKeyState(VK_CONTROL) & 0x8000) return 0;
		ProcessChar(hwnd, (wchar_t)wParam);
		return 0;

		// ---- 한글 조합(IME) ----
	case WM_IME_SETCONTEXT:
		lParam &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW;     // IME 기본 조합 창은 숨기고 직접 그림
		return DefWindowProcW(hwnd, msg, wParam, lParam);

	case WM_IME_STARTCOMPOSITION:
		return 0;

	case WM_IME_COMPOSITION: {
		HIMC himc = ImmGetContext(hwnd);
		if (himc) {
			if (lParam & GCS_RESULTSTR) {
				std::wstring res = ReadImeString(himc, GCS_RESULTSTR);
				for (wchar_t c : res) ProcessChar(hwnd, c);
			}
			if (lParam & GCS_COMPSTR) g.compStr = ReadImeString(himc, GCS_COMPSTR);
			else g.compStr.clear();
			ImmReleaseContext(hwnd, himc);
		}
		if (g.view != VIEW_TYPING || g.isFinished) g.compStr.clear();
		InvalidateRect(hwnd, nullptr, FALSE);
		if (CompositionCompletesLastChar()) PostMessageW(hwnd, WM_APP_CHECKCOMP, 0, 0);
		return 0;
	}

	case WM_IME_ENDCOMPOSITION:
		g.compStr.clear();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_APP_CHECKCOMP:
		if (CompositionCompletesLastChar()) CommitComposition(hwnd);
		return 0;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RenderScreen(hwnd, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_CLOSE:
		if (!ConfirmLeave(hwnd)) return 0;
		SaveAllSettings(hwnd);
		DestroyWindow(hwnd);
		return 0;

	case WM_DESTROY:
		for (int i = 0; i < 4; ++i)
			if (g.fonts[i]) { DeleteObject(g.fonts[i]); g.fonts[i] = nullptr; }
		if (g.ownStatusFont && g.hStatus) DeleteObject(g.hStatus);
		g.hStatus = nullptr;
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================
//  시작
// ============================================================
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
	SetProcessDPIAware();
	LoadSettings();

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
	wc.hbrBackground = nullptr;
	wc.lpszClassName = L"CodeTraceWnd";
	wc.hIcon = LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
	wc.hIconSm = wc.hIcon;
	if (!RegisterClassExW(&wc)) return 1;

	HMENU bar = CreateMenu();
	HMENU file = CreatePopupMenu();
	AppendMenuW(file, MF_STRING, ID_FILE_OPEN, L"열기 (&O)\tCtrl+O");
	AppendMenuW(file, MF_STRING, ID_FILE_SAVE, L"저장 (&S)\tCtrl+S");
	AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(file, MF_STRING, ID_FILE_COMPARE, L"비교하기 (&C)\tCtrl+B");
	AppendMenuW(file, MF_STRING, ID_FILE_COMPARE_PICK, L"두 파일을 골라 비교하기... (&P)");
	AppendMenuW(file, MF_STRING, ID_FILE_RESTART, L"처음부터 다시 치기 (&R)\tCtrl+R");
	AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(file, MF_STRING, ID_FILE_EXIT, L"종료 (&X)\tAlt+F4");
	AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"파일 (&F)");

	HMENU view = CreatePopupMenu();
	AppendMenuW(view, MF_STRING, ID_VIEW_FONT_INC, L"글자 크게\tCtrl++");
	AppendMenuW(view, MF_STRING, ID_VIEW_FONT_DEC, L"글자 작게\tCtrl+-");
	AppendMenuW(view, MF_STRING, ID_VIEW_FONT_RESET, L"기본 글자 크기\tCtrl+0");
	AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(view, MF_STRING, ID_THEME_DARK, L"어두운 테마");
	AppendMenuW(view, MF_STRING, ID_THEME_LIGHT, L"밝은 테마");
	AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"보기 (&V)");
	g_hViewMenu = view;

	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"CodeTrace - 코드 오버랩 타자 연습기",
		WS_OVERLAPPEDWINDOW | WS_VSCROLL,
		g.st.winX, g.st.winY, g.st.winW, g.st.winH,
		nullptr, bar, hInstance, nullptr);
	if (!hwnd) return 1;

	ShowWindow(hwnd, g.st.maximized ? SW_SHOWMAXIMIZED : nCmdShow);
	UpdateWindow(hwnd);

	MSG m;
	while (GetMessageW(&m, nullptr, 0, 0) > 0) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	return (int)m.wParam;
}