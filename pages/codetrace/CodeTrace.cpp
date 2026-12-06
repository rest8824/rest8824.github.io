#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commdlg.h>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <algorithm>

#pragma comment(lib, "comdlg32.lib")

// 메뉴 ID
#define ID_FILE_OPEN 1001
#define ID_FILE_RESTART 1002
#define ID_VIEW_HISTORY 1003

// 전역 상태 구조체
struct TypingApp {
	std::wstring filePath;
	std::wstring fileDir;
	std::wstring fileNameWithoutExt;
	std::wstring fileExt;

	std::vector<std::wstring> targetLines; // 원본 줄 목록
	std::vector<std::wstring> typedLines;  // 사용자가 입력한 줄 목록

	size_t curLine = 0;
	size_t curCol = 0;
	int scrollY = 0;
	int scrollX = 0;
	int maxContentWidth = 0; // 가장 긴 줄의 픽셀 너비

	bool isStarted = false;
	bool isFinished = false;
	DWORD startTime = 0;
	DWORD endTime = 0;

	int totalTypedCount = 0;
	int correctCount = 0;
	int errorCount = 0;

	HFONT hFont = nullptr;
	int charWidth = 10;
	int lineHeight = 26;
} g_App;

// 한글/전각 문자 여부 판별 (화면에서 2칸 폭 차지)
bool IsWideChar(wchar_t ch) {
	return (ch >= 0x1100 && ch <= 0x11FF) || // 한글 자모
		(ch >= 0x3130 && ch <= 0x318F) || // 한글 호환 자모
		(ch >= 0xAC00 && ch <= 0xD7AF) || // 한글 완성형
		(ch >= 0x3000 && ch <= 0x9FFF) || // 한자 및 기호
		(ch >= 0xFF00 && ch <= 0xFFEF);   // 전각 문자
}

// 특정 열(col)까지의 픽셀 X 좌표 계산
int GetXOffsetForCol(const std::wstring& str, size_t col) {
	int x = 0;
	size_t limit = min(col, str.size());
	for (size_t i = 0; i < limit; ++i) {
		x += IsWideChar(str[i]) ? (g_App.charWidth * 2) : g_App.charWidth;
	}
	return x;
}

// 전체 문서 중 가장 긴 줄의 너비 계산
void RecalculateMaxContentWidth() {
	int maxW = 0;
	for (const auto& line : g_App.targetLines) {
		int w = GetXOffsetForCol(line, line.size());
		if (w > maxW) maxW = w;
	}
	g_App.maxContentWidth = maxW + 100;
}

// 스크롤 바 상태 갱신 (긴 줄이 있을 때만 가로 스크롤 표시)
void UpdateScrollBars(HWND hwnd) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	int viewWidth = max(1, (int)(rc.right - rc.left - 60));
	int viewHeight = max(1, (int)(rc.bottom - rc.top - 46));

	// 1. 세로 스크롤 바
	int totalHeight = (int)g_App.targetLines.size() * g_App.lineHeight;
	SCROLLINFO siV = {};
	siV.cbSize = sizeof(siV);
	siV.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	siV.nMin = 0;
	siV.nMax = max(0, totalHeight);
	siV.nPage = viewHeight;
	g_App.scrollY = max(0, min(g_App.scrollY, max(0, totalHeight - viewHeight)));
	siV.nPos = g_App.scrollY;
	SetScrollInfo(hwnd, SB_VERT, &siV, TRUE);

	// 2. 가로 스크롤 바 (내용이 창보다 넓을 때만 자동 표시)
	SCROLLINFO siH = {};
	siH.cbSize = sizeof(siH);
	siH.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	siH.nMin = 0;
	if (g_App.maxContentWidth > viewWidth) {
		siH.nMax = g_App.maxContentWidth;
		siH.nPage = viewWidth;
		g_App.scrollX = max(0, min(g_App.scrollX, g_App.maxContentWidth - viewWidth));
	}
	else {
		siH.nMax = 0;
		siH.nPage = 0;
		g_App.scrollX = 0;
	}
	siH.nPos = g_App.scrollX;
	SetScrollInfo(hwnd, SB_HORZ, &siH, TRUE);
}

// 문자열 변환 유틸리티 (UTF-8 / ANSI -> UTF-16)
std::wstring ConvertToWide(const std::string& raw) {
	if (raw.empty()) return L"";
	int sizeNeeded = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(), (int)raw.size(), nullptr, 0);
	UINT codePage = CP_UTF8;
	if (sizeNeeded == 0) {
		codePage = CP_ACP;
		sizeNeeded = MultiByteToWideChar(codePage, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
	}
	std::wstring wstr(sizeNeeded, 0);
	MultiByteToWideChar(codePage, 0, raw.c_str(), (int)raw.size(), &wstr[0], sizeNeeded);
	return wstr;
}

std::string ConvertToUTF8(const std::wstring& wstr) {
	if (wstr.empty()) return "";
	int sizeNeeded = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), nullptr, 0, nullptr, nullptr);
	std::string str(sizeNeeded, 0);
	WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &str[0], sizeNeeded, nullptr, nullptr);
	return str;
}

// 탭 문자를 공백 4칸으로 변환
std::wstring ExpandTabs(const std::wstring& line) {
	std::wstring res;
	for (wchar_t ch : line) {
		if (ch == L'\t') res += L"    ";
		else if (ch != L'\r') res += ch;
	}
	return res;
}

// 파일 경로 분리
void ParseFilePath(const std::wstring& fullPath) {
	g_App.filePath = fullPath;
	size_t lastSlash = fullPath.find_last_of(L"\\/");
	std::wstring fullName = (lastSlash == std::wstring::npos) ? fullPath : fullPath.substr(lastSlash + 1);
	g_App.fileDir = (lastSlash == std::wstring::npos) ? L"" : fullPath.substr(0, lastSlash + 1);

	size_t lastDot = fullName.find_last_of(L'.');
	if (lastDot == std::wstring::npos) {
		g_App.fileNameWithoutExt = fullName;
		g_App.fileExt = L"";
	}
	else {
		g_App.fileNameWithoutExt = fullName.substr(0, lastDot);
		g_App.fileExt = fullName.substr(lastDot);
	}
}

// 줄 앞부분 들여쓰기 길이 반환
size_t GetIndentLength(const std::wstring& line) {
	size_t firstChar = line.find_first_not_of(L" \t");
	return (firstChar == std::wstring::npos) ? 0 : firstChar;
}

// 다음 유효 코드 위치로 자동 들여쓰기 이동
void AdvanceToNextCodePosition() {
	while (g_App.curLine < g_App.targetLines.size()) {
		const std::wstring& line = g_App.targetLines[g_App.curLine];
		size_t effectiveLen = line.find_last_not_of(L" \t");
		if (effectiveLen == std::wstring::npos) {
			g_App.typedLines[g_App.curLine] = line;
			g_App.curLine++;
			g_App.curCol = 0;
			continue;
		}

		if (g_App.curCol == 0) {
			size_t firstChar = GetIndentLength(line);
			if (firstChar > 0) {
				g_App.typedLines[g_App.curLine] = line.substr(0, firstChar);
				g_App.curCol = firstChar;
			}
		}
		break;
	}
}

// 연습 상태 초기화
void ResetSession(HWND hwnd) {
	g_App.typedLines.clear();
	g_App.typedLines.resize(g_App.targetLines.size(), L"");
	g_App.curLine = 0;
	g_App.curCol = 0;
	g_App.scrollY = 0;
	g_App.scrollX = 0;
	g_App.isStarted = false;
	g_App.isFinished = false;
	g_App.startTime = 0;
	g_App.endTime = 0;
	g_App.totalTypedCount = 0;
	g_App.correctCount = 0;
	g_App.errorCount = 0;

	if (!g_App.targetLines.empty()) {
		AdvanceToNextCodePosition();
	}
	RecalculateMaxContentWidth();
	UpdateScrollBars(hwnd);
}

// 파일 불러오기
bool LoadCodeFile(HWND hwnd, const std::wstring& path) {
	std::ifstream file(path, std::ios::binary);
	if (!file.is_open()) return false;

	std::stringstream buffer;
	buffer << file.rdbuf();
	std::string rawContent = buffer.str();
	file.close();

	if (rawContent.size() >= 3 && (unsigned char)rawContent[0] == 0xEF &&
		(unsigned char)rawContent[1] == 0xBB && (unsigned char)rawContent[2] == 0xBF) {
		rawContent = rawContent.substr(3);
	}

	std::wstring wContent = ConvertToWide(rawContent);
	g_App.targetLines.clear();

	std::wstringstream wss(wContent);
	std::wstring line;
	while (std::getline(wss, line)) {
		g_App.targetLines.push_back(ExpandTabs(line));
	}

	ParseFilePath(path);
	ResetSession(hwnd);
	return true;
}

// 타이핑 결과 파일 저장 (원본파일명_타이핑1.확장자)
std::wstring SaveTypedResultFile() {
	int index = 1;
	std::wstring savePath;
	while (true) {
		savePath = g_App.fileDir + g_App.fileNameWithoutExt + L"_타이핑" + std::to_wstring(index) + g_App.fileExt;
		DWORD attr = GetFileAttributesW(savePath.c_str());
		if (attr == INVALID_FILE_ATTRIBUTES) break;
		index++;
	}

	std::ofstream outFile(savePath, std::ios::binary);
	if (!outFile.is_open()) return L"";

	for (size_t i = 0; i < g_App.typedLines.size(); ++i) {
		std::string utf8Line = ConvertToUTF8(g_App.typedLines[i]);
		outFile.write(utf8Line.c_str(), utf8Line.size());
		if (i + 1 < g_App.typedLines.size()) {
			outFile.write("\r\n", 2);
		}
	}
	outFile.close();
	return savePath;
}

// 이전 직전 타수 조회 및 기록 누적
int SaveAndCompareHistory(double elapsedSec, int cpm, double accuracy) {
	wchar_t exePath[MAX_PATH];
	GetModuleFileNameW(nullptr, exePath, MAX_PATH);
	std::wstring exeDir(exePath);
	exeDir = exeDir.substr(0, exeDir.find_last_of(L"\\/") + 1);
	std::wstring historyPath = exeDir + L"typing_history.txt";

	int lastCpm = -1;
	std::ifstream inHist(historyPath);
	if (inHist.is_open()) {
		std::string line, lastLine;
		while (std::getline(inHist, line)) {
			if (!line.empty()) lastLine = line;
		}
		inHist.close();

		size_t pos = lastLine.find("CPM: ");
		if (pos != std::string::npos) {
			lastCpm = std::stoi(lastLine.substr(pos + 5));
		}
	}

	time_t now = time(nullptr);
	tm localTm;
	localtime_s(&localTm, &now);
	char timeBuf[64];
	strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", &localTm);

	std::ofstream outHist(historyPath, std::ios::app | std::ios::binary);
	if (outHist.is_open()) {
		std::string fileNameUtf8 = ConvertToUTF8(g_App.fileNameWithoutExt + g_App.fileExt);
		std::ostringstream oss;
		oss << "[" << timeBuf << "] 파일: " << fileNameUtf8
			<< " | 시간: " << std::fixed << std::setprecision(1) << elapsedSec << "초"
			<< " | CPM: " << cpm
			<< " | 정확도: " << std::fixed << std::setprecision(1) << accuracy << "%\r\n";
		std::string record = oss.str();
		outHist.write(record.c_str(), record.size());
		outHist.close();
	}

	return lastCpm;
}

// 완료 처리 팝업 (완료 후에도 화면은 그대로 유지됨)
void HandleCompletion(HWND hwnd) {
	g_App.isFinished = true;
	g_App.endTime = GetTickCount();

	double elapsedSec = (g_App.endTime - g_App.startTime) / 1000.0;
	if (elapsedSec < 0.1) elapsedSec = 0.1;

	int cpm = (int)((g_App.totalTypedCount / elapsedSec) * 60.0);
	double accuracy = (g_App.totalTypedCount > 0)

		? ((double)g_App.correctCount / g_App.totalTypedCount) * 100.0
		: 100.0;
	int prevCpm = SaveAndCompareHistory(elapsedSec, cpm, accuracy);
	std::wostringstream msg;
	msg << L"🎉 CodeTrace 연습 완료! 기록이 저장되었습니다.\n\n"
		<< L"• 소요 시간: " << std::fixed << std::setprecision(1) << elapsedSec << L"초\n"
		<< L"• 평균 타수: " << cpm << L" 타/분 (CPM)\n"
		<< L"• 정확도: " << std::fixed << std::setprecision(1) << accuracy << L"% (오타 " << g_App.errorCount << L"개)\n";
	if (prevCpm > 0) {
		int diff = cpm - prevCpm;
		if (diff > 0) msg << L"\n🔥 이전 기록보다 " << diff << L"타 빨라졌습니다!";
		else if (diff < 0) msg << L"\n💪 이전 기록보다 " << -diff << L"타 느렸습니다. 다음엔 더 잘할 수 있어요!";
		else msg << L"\n✨ 이전 기록과 동일한 속도입니다!";
	}
	msg << L"\n\n방금 타이핑한 내용을 파일로 저장하시겠습니까?";
	int choice = MessageBoxW(hwnd, msg.str().c_str(), L"연습 완료", MB_YESNO | MB_ICONINFORMATION);
	if (choice == IDYES) {
		std::wstring savedPath = SaveTypedResultFile();
		if (!savedPath.empty()) {
			std::wstring doneMsg = L"저장 완료:\n" + savedPath;
			MessageBoxW(hwnd, doneMsg.c_str(), L"파일 저장", MB_OK | MB_ICONINFORMATION);
		}
		else {
			MessageBoxW(hwnd, L"파일 저장에 실패했습니다.", L"오류", MB_OK | MB_ICONERROR);
		}
	}
}
// 커서 위치에 맞춰 상하/좌우 스크롤 자동 추적
void EnsureCursorVisible(HWND hwnd) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	int viewHeight = rc.bottom - 46;
	int viewWidth = rc.right - 60;
	// 세로 추적
	int cursorY = (int)g_App.curLine * g_App.lineHeight;
	if (cursorY - g_App.scrollY > viewHeight - g_App.lineHeight * 3) {
		g_App.scrollY = cursorY - viewHeight + g_App.lineHeight * 4;
	}
	else if (cursorY - g_App.scrollY < 0) {
		g_App.scrollY = max(0, cursorY - g_App.lineHeight);
	}
	// 가로 추적
	if (g_App.curLine < g_App.typedLines.size()) {
		int cursorX = GetXOffsetForCol(g_App.typedLines[g_App.curLine], g_App.curCol);
		if (cursorX - g_App.scrollX > viewWidth - 60) {
			g_App.scrollX = cursorX - viewWidth + 100;
		}
		else if (cursorX - g_App.scrollX < 0) {
			g_App.scrollX = max(0, cursorX - 40);
		}
	}
	UpdateScrollBars(hwnd);
}
// 화면 렌더링 (더블 버퍼링)
void RenderScreen(HWND hwnd, HDC hdc) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	int width = rc.right - rc.left;
	int height = rc.bottom - rc.top;
	HDC memDC = CreateCompatibleDC(hdc);
	HBITMAP memBitmap = CreateCompatibleBitmap(hdc, width, height);
	HBITMAP oldBitmap = (HBITMAP)SelectObject(memDC, memBitmap);
	HBRUSH bgBrush = CreateSolidBrush(RGB(30, 30, 30));
	FillRect(memDC, &rc, bgBrush);
	DeleteObject(bgBrush);
	HFONT oldFont = (HFONT)SelectObject(memDC, g_App.hFont);
	SetBkMode(memDC, TRANSPARENT);
	// 상단 상태바 영역
	RECT topBar = { 0, 0, width, 36 };
	HBRUSH barBrush = CreateSolidBrush(RGB(45, 45, 48));
	FillRect(memDC, &topBar, barBrush);
	DeleteObject(barBrush);
	SetTextColor(memDC, RGB(200, 200, 200));
	std::wstring statusText;
	if (g_App.targetLines.empty()) {
		statusText = L" [파일 열기: Ctrl+O] 연습할 코드(.cpp, .java, .lua, .txt 등)를 열어주세요.";
	}
	else {
		double elapsed = g_App.isStarted ? ((g_App.isFinished ? g_App.endTime : GetTickCount()) - g_App.startTime) / 1000.0 : 0.0;
		int curCpm = (elapsed > 0.5) ? (int)((g_App.totalTypedCount / elapsed) * 60.0) : 0;
		std::wostringstream ss;
		ss << L" 파일: " << g_App.fileNameWithoutExt << g_App.fileExt
			<< L"  |  진행: " << (g_App.curLine + (g_App.isFinished ? 0 : 1)) << L"/" << g_App.targetLines.size() << L"줄"
			<< L"  |  현재 타수: " << curCpm << L" CPM"
			<< L"  |  오타: " << g_App.errorCount << L"개  (다시하기: Ctrl+R)";
		statusText = ss.str();
	}
	TextOutW(memDC, 12, 8, statusText.c_str(), (int)statusText.size());
	int marginX = 60; // 줄 번호 영역 너비
	int startY = 46 - g_App.scrollY;
	// 코드 본문 영역 클리핑 (줄 번호 영역 침범 방지)
	HRGN codeClipRgn = CreateRectRgn(marginX, 36, width, height);
	SelectClipRgn(memDC, codeClipRgn);
	for (size_t i = 0; i < g_App.targetLines.size(); ++i) {
		int y = startY + (int)i * g_App.lineHeight;
		if (y + g_App.lineHeight < 36) continue;
		if (y > height) break;
		if (i == g_App.curLine && !g_App.isFinished) {
			RECT lineRect = { marginX, y - 2, width, y + g_App.lineHeight - 2 };
			HBRUSH curLineBrush = CreateSolidBrush(RGB(40, 44, 52));
			FillRect(memDC, &lineRect, curLineBrush);
			DeleteObject(curLineBrush);
		}
		const std::wstring& target = g_App.targetLines[i];
		const std::wstring& typed = g_App.typedLines[i];
		int lineStartX = marginX - g_App.scrollX;
		// 1단계: 원본 텍스트 (어두운 회색)
		SetTextColor(memDC, RGB(105, 105, 105));
		int curDrawX = lineStartX;
		for (size_t c = 0; c < target.size(); ++c) {
			wchar_t tch = target[c];
			int w = IsWideChar(tch) ? (g_App.charWidth * 2) : g_App.charWidth;
			if (curDrawX + w >= marginX && curDrawX <= width) {
				TextOutW(memDC, curDrawX, y, &tch, 1);
			}
			curDrawX += w;
		}
		// 2단계: 타이핑한 텍스트 오버랩
		curDrawX = lineStartX;
		for (size_t c = 0; c < typed.size(); ++c) {
			wchar_t ch = typed[c];
			bool hasTargetChar = (c < target.size());
			int slotWidth = (hasTargetChar && IsWideChar(target[c])) || IsWideChar(ch)
				? (g_App.charWidth * 2) : g_App.charWidth;
			if (curDrawX + slotWidth >= marginX && curDrawX <= width) {
				RECT charRect = { curDrawX, y, curDrawX + slotWidth, y + g_App.lineHeight };
				HBRUSH charBg = CreateSolidBrush((i == g_App.curLine && !g_App.isFinished) ? RGB(40, 44, 52) : RGB(30, 30, 30));
				FillRect(memDC, &charRect, charBg);
				DeleteObject(charBg);
				bool isMatch = (hasTargetChar && ch == target[c]);
				if (isMatch) {
					SetTextColor(memDC, RGB(240, 240, 240));
					TextOutW(memDC, curDrawX, y, &ch, 1);
				}
				else {
					SetTextColor(memDC, RGB(255, 85, 85));
					wchar_t dispChar = (ch == L' ') ? L'·' : ch;
					TextOutW(memDC, curDrawX, y, &dispChar, 1);
					HPEN redPen = CreatePen(PS_SOLID, 2, RGB(255, 85, 85));
					HPEN oldPen = (HPEN)SelectObject(memDC, redPen);
					MoveToEx(memDC, curDrawX, y + g_App.lineHeight - 5, nullptr);
					LineTo(memDC, curDrawX + slotWidth, y + g_App.lineHeight - 5);
					SelectObject(memDC, oldPen);
					DeleteObject(redPen);
				}
			}
			curDrawX += slotWidth;
		}
		// 3단계: 커서 표시
		if (i == g_App.curLine && !g_App.isFinished) {
			int cursorX = lineStartX + GetXOffsetForCol(typed, g_App.curCol);
			if (cursorX >= marginX && cursorX <= width) {
				HPEN cursorPen = CreatePen(PS_SOLID, 2, RGB(86, 156, 214));
				HPEN oldPen = (HPEN)SelectObject(memDC, cursorPen);
				MoveToEx(memDC, cursorX, y + 2, nullptr);
				LineTo(memDC, cursorX, y + g_App.lineHeight - 4);
				SelectObject(memDC, oldPen);
				DeleteObject(cursorPen);
			}
		}
	}
	SelectClipRgn(memDC, nullptr);
	DeleteObject(codeClipRgn);
	// 좌측 줄 번호 영역 (가로 스크롤 시에도 고정됨)
	HRGN gutterClipRgn = CreateRectRgn(0, 36, marginX, height);
	SelectClipRgn(memDC, gutterClipRgn);
	RECT gutterRect = { 0, 36, marginX, height };
	HBRUSH gutterBrush = CreateSolidBrush(RGB(25, 25, 26));
	FillRect(memDC, &gutterRect, gutterBrush);
	DeleteObject(gutterBrush);
	for (size_t i = 0; i < g_App.targetLines.size(); ++i) {
		int y = startY + (int)i * g_App.lineHeight;
		if (y + g_App.lineHeight < 36) continue;
		if (y > height) break;
		if (i == g_App.curLine && !g_App.isFinished) {
			RECT curGutter = { 0, y - 2, marginX, y + g_App.lineHeight - 2 };
			HBRUSH curLineBrush = CreateSolidBrush(RGB(40, 44, 52));
			FillRect(memDC, &curGutter, curLineBrush);
			DeleteObject(curLineBrush);
			SetTextColor(memDC, RGB(210, 210, 210));
		}
		else {
			SetTextColor(memDC, RGB(100, 100, 100));
		}
		std::wstring lineNum = std::to_wstring(i + 1);
		TextOutW(memDC, 15, y, lineNum.c_str(), (int)lineNum.size());
	}
	SelectClipRgn(memDC, nullptr);
	DeleteObject(gutterClipRgn);
	BitBlt(hdc, 0, 0, width, height, memDC, 0, 0, SRCCOPY);
	SelectObject(memDC, oldFont);
	SelectObject(memDC, oldBitmap);
	DeleteObject(memBitmap);
	DeleteDC(memDC);
}
// 파일 열기 다이얼로그
void OpenFileDialog(HWND hwnd) {
	wchar_t fileName[MAX_PATH] = L"";
	OPENFILENAMEW ofn = {};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hwnd;
	ofn.lpstrFilter = L"모든 코드/텍스트 파일\0*.\0C/C++ 파일 (.cpp;.h)\0.cpp;*.h\0";
	ofn.lpstrFile = fileName;
	ofn.nMaxFile = MAX_PATH;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	if (GetOpenFileNameW(&ofn)) {
		if (LoadCodeFile(hwnd, fileName)) {
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		else {
			MessageBoxW(hwnd, L"파일을 열 수 없습니다.", L"오류", MB_OK | MB_ICONERROR);
		}
	}
}
// 성장 기록 전용 팝업 창 프로시저
LRESULT CALLBACK HistoryWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	static HWND hEdit = nullptr;
	switch (msg) {
	case WM_CREATE: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		hEdit = CreateWindowExW(
			0, L"EDIT", L"",
			WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
			10, 10, rc.right - 20, rc.bottom - 20,
			hwnd, nullptr, GetModuleHandle(nullptr), nullptr
		);
		SendMessageW(hEdit, WM_SETFONT, (WPARAM)g_App.hFont, TRUE);
		wchar_t exePath[MAX_PATH];
		GetModuleFileNameW(nullptr, exePath, MAX_PATH);
		std::wstring exeDir(exePath);
		exeDir = exeDir.substr(0, exeDir.find_last_of(L"\\/") + 1);
		std::wstring historyPath = exeDir + L"typing_history.txt";
		std::ifstream file(historyPath, std::ios::binary);
		if (file.is_open()) {
			std::stringstream buf;
			buf << file.rdbuf();
			std::wstring content = ConvertToWide(buf.str());
			SetWindowTextW(hEdit, content.c_str());
		}
		else {
			SetWindowTextW(hEdit, L"아직 저장된 타이핑 기록이 없습니다.");
		}
		break;
	}
	case WM_SIZE:
		if (hEdit) {
			MoveWindow(hEdit, 10, 10, LOWORD(lParam) - 20, HIWORD(lParam) - 20, TRUE);
		}
		break;
	case WM_DESTROY:
		hEdit = nullptr;
		break;
	default:
		return DefWindowProcW(hwnd, msg, wParam, lParam);
	}
	return 0;
}
// 넓은 성장 기록 전용 창 열기
void ShowHistoryWindow(HWND parentHwnd) {
	static bool isRegistered = false;
	if (!isRegistered) {
		WNDCLASSEXW wc = {};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = HistoryWndProc;
		wc.hInstance = GetModuleHandle(nullptr);
		wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
		wc.lpszClassName = L"CodeTraceHistoryClass";
		RegisterClassExW(&wc);
		isRegistered = true;
	}
	HWND hHistWnd = CreateWindowExW(
		0, L"CodeTraceHistoryClass", L"CodeTrace - 누적 성장 기록",
		WS_OVERLAPPEDWINDOW | WS_VISIBLE,
		CW_USEDEFAULT, CW_USEDEFAULT, 880, 500,
		parentHwnd, nullptr, GetModuleHandle(nullptr), nullptr
	);
	ShowWindow(hHistWnd, SW_SHOW);
}
// 폰트 존재 여부 확인 콜백
int CALLBACK EnumFontProc(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lParam) {
	bool* pFound = reinterpret_cast<bool*>(lParam);
	*pFound = true;
	return 0;
}
bool IsFontAvailable(HDC hdc, const wchar_t* fontName) {
	bool found = false;
	EnumFontFamiliesW(hdc, fontName, EnumFontProc, reinterpret_cast<LPARAM>(&found));
	return found;
}
// 메인 윈도우 프로시저
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_CREATE: {
		HDC hdc = GetDC(hwnd);
		const wchar_t* selectedFont = IsFontAvailable(hdc, L"D2Coding") ? L"D2Coding" : L"맑은 고딕";
		g_App.hFont = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
			HANGUL_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
			CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, selectedFont);
		HFONT oldFont = (HFONT)SelectObject(hdc, g_App.hFont);
		SIZE sz;
		GetTextExtentPoint32W(hdc, L"A", 1, &sz);
		g_App.charWidth = sz.cx;
		g_App.lineHeight = sz.cy + 6;
		SelectObject(hdc, oldFont);
		ReleaseDC(hwnd, hdc);
		UpdateScrollBars(hwnd);
		SetTimer(hwnd, 1, 200, nullptr);
		break;
	}
	case WM_SIZE:
		UpdateScrollBars(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	case WM_VSCROLL: {
		SCROLLINFO si = {};
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(hwnd, SB_VERT, &si);
		int yPos = si.nPos;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: yPos -= g_App.lineHeight; break;
		case SB_LINEDOWN: yPos += g_App.lineHeight; break;
		case SB_PAGEUP: yPos -= si.nPage; break;
		case SB_PAGEDOWN: yPos += si.nPage; break;
		case SB_THUMBTRACK: yPos = si.nTrackPos; break;
		}
		g_App.scrollY = max(0, min(yPos, max(0, si.nMax - (int)si.nPage)));
		UpdateScrollBars(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	}
	case WM_HSCROLL: {
		SCROLLINFO si = {};
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(hwnd, SB_HORZ, &si);
		int xPos = si.nPos;
		switch (LOWORD(wParam)) {
		case SB_LINELEFT: xPos -= g_App.charWidth * 4; break;
		case SB_LINERIGHT: xPos += g_App.charWidth * 4; break;
		case SB_PAGELEFT: xPos -= si.nPage; break;
		case SB_PAGERIGHT: xPos += si.nPage; break;
		case SB_THUMBTRACK: xPos = si.nTrackPos; break;
		}
		g_App.scrollX = max(0, min(xPos, max(0, si.nMax - (int)si.nPage)));
		UpdateScrollBars(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	}
	case WM_TIMER:
		if (g_App.isStarted && !g_App.isFinished) {
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		break;
	case WM_COMMAND:
		switch (LOWORD(wParam)) {
		case ID_FILE_OPEN:
			OpenFileDialog(hwnd);
			break;
		case ID_FILE_RESTART:
			if (!g_App.targetLines.empty()) {
				ResetSession(hwnd);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			break;
		case ID_VIEW_HISTORY:
			ShowHistoryWindow(hwnd);
			break;
		}
		break;
	case WM_KEYDOWN:
		if (GetKeyState(VK_CONTROL) & 0x8000) {
			if (wParam == 'O') { OpenFileDialog(hwnd); return 0; }
			if (wParam == 'R') {
				if (!g_App.targetLines.empty()) {
					ResetSession(hwnd);
					InvalidateRect(hwnd, nullptr, FALSE);
				}
				return 0;
			}
		}
		break;
	case WM_CHAR: {
		if (g_App.targetLines.empty() || g_App.isFinished) break;
		if (GetKeyState(VK_CONTROL) & 0x8000) break;
		wchar_t ch = (wchar_t)wParam;
		// 백스페이스 처리
		if (ch == VK_BACK) {
			size_t minCol = GetIndentLength(g_App.targetLines[g_App.curLine]);
			if (g_App.curCol > minCol) {
				g_App.typedLines[g_App.curLine].pop_back();
				g_App.curCol--;
				EnsureCursorVisible(hwnd);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			else if (g_App.curLine > 0) {
				size_t prevLine = g_App.curLine;
				bool foundPrev = false;
				while (prevLine > 0) {
					prevLine--;
					if (g_App.targetLines[prevLine].find_first_not_of(L" \t") != std::wstring::npos) {
						foundPrev = true;
						break;
					}
				}
				if (foundPrev) {
					for (size_t l = prevLine + 1; l <= g_App.curLine; ++l) {
						g_App.typedLines[l].clear();
					}
					g_App.curLine = prevLine;
					g_App.curCol = g_App.typedLines[prevLine].size();
					EnsureCursorVisible(hwnd);
					InvalidateRect(hwnd, nullptr, FALSE);
				}
			}
			break;
		}
		// 첫 입력 시 타이머 시작
		if (!g_App.isStarted) {
			g_App.isStarted = true;
			g_App.startTime = GetTickCount();
		}
		const std::wstring& target = g_App.targetLines[g_App.curLine];
		size_t effectiveLen = target.find_last_not_of(L" \t");
		effectiveLen = (effectiveLen == std::wstring::npos) ? 0 : effectiveLen + 1;
		// 엔터(Enter) 처리: 줄 도중이라도 언제든 다음 줄로 넘어갈 수 있음
		if (ch == VK_RETURN) {
			g_App.curLine++;
			g_App.curCol = 0;
			AdvanceToNextCodePosition();
			if (g_App.curLine >= g_App.targetLines.size()) {
				InvalidateRect(hwnd, nullptr, FALSE);
				HandleCompletion(hwnd);
			}
			else {
				EnsureCursorVisible(hwnd);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			break;
		}
		// 일반 출력 가능 문자 처리
		if (ch >= 32 && g_App.curCol < effectiveLen) {
			g_App.typedLines[g_App.curLine].push_back(ch);
			g_App.totalTypedCount++;
			if (ch == target[g_App.curCol]) {
				g_App.correctCount++;
			}
			else {
				g_App.errorCount++;
			}
			g_App.curCol++;
			if (g_App.curLine == g_App.targetLines.size() - 1 && g_App.curCol >= effectiveLen) {
				InvalidateRect(hwnd, nullptr, FALSE);
				HandleCompletion(hwnd);
			}
			else {
				EnsureCursorVisible(hwnd);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
		}
		break;
	}
	case WM_MOUSEWHEEL: {
		int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		g_App.scrollY -= (delta / WHEEL_DELTA) * g_App.lineHeight * 3;
		UpdateScrollBars(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	}
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RenderScreen(hwnd, hdc);
		EndPaint(hwnd, &ps);
		break;
	}
	case WM_DESTROY:
		KillTimer(hwnd, 1);
		if (g_App.hFont) DeleteObject(g_App.hFont);
		PostQuitMessage(0);
		break;
	default:
		return DefWindowProcW(hwnd, msg, wParam, lParam);
	}
	return 0;
}
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(nullptr, IDC_IBEAM);
	wc.lpszClassName = L"CodeTraceClass";
	RegisterClassExW(&wc);
	HMENU hMenuBar = CreateMenu();
	HMENU hFileMenu = CreatePopupMenu();
	AppendMenuW(hFileMenu, MF_STRING, ID_FILE_OPEN, L"파일 열기 (&O)\tCtrl+O");
	AppendMenuW(hFileMenu, MF_STRING, ID_FILE_RESTART, L"처음부터 다시하기 (&R)\tCtrl+R");
	AppendMenuW(hMenuBar, MF_POPUP, (UINT_PTR)hFileMenu, L"파일(&F)");
	AppendMenuW(hMenuBar, MF_STRING, ID_VIEW_HISTORY, L"성장 기록 보기(&H)");
	HWND hwnd = CreateWindowExW(
		0, L"CodeTraceClass", L"CodeTrace - 코드 오버랩 타자 연습기",
		WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_HSCROLL,
		CW_USEDEFAULT, CW_USEDEFAULT, 1000, 720,
		nullptr, hMenuBar, hInstance, nullptr
	);
	ShowWindow(hwnd, nCmdShow);
	UpdateWindow(hwnd);
	MSG msg;
	while (GetMessage(&msg, nullptr, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}
	return (int)msg.wParam;
}