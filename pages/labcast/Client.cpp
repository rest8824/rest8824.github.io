// LabCast Client v2 - main.cpp   (H.264 / Windows Media Foundation 기본 내장 코덱)
// 실습실 화면 공유 클라이언트 (교수님/학생/관리자 모두 동일한 Client.exe)
//
// 빌드: Visual Studio 2022, 구성 Release / x64, 추가 라이브러리(vcpkg 등) 필요 없음.
// 서버: LabCast Server v2 (TCP 9520 / UDP 9521)
//
// 구조:
//  - 네트워크 스레드 : 서버 자동 탐색(UDP) -> server_ip.txt -> 127.0.0.1 순으로 접속, 패킷 수신
//  - 디코드 스레드   : 시청 중 H.264 디코딩(Media Foundation) -> BGRA 이미지
//  - 캡처 스레드     : 발표 중 DXGI 화면 캡처 -> 커서 합성 -> (큰 화면은 축소) -> NV12 -> H.264 인코딩 -> 전송
//  - UI(메인) 스레드 : Win32 창 / 버튼 / 렌더링
//
// 문제가 생기면 %TEMP%\LabCastClient.log 파일에 원인이 기록됩니다.

#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define NOMINMAX

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "strmiids.lib")

using Microsoft::WRL::ComPtr;

// ------------------------------------------------------------------ 설정값
constexpr uint16_t TCP_PORT = 9520;
constexpr uint16_t UDP_PORT = 9521;
constexpr uint32_t PACKET_MAGIC = 0x4C434132; // "LCA2"

constexpr int TARGET_FPS = 30;                 // 최대 전송 FPS
constexpr int MAX_ENCODE_W = 1920;             // 이보다 큰 화면은 이 크기 안으로 축소해서 전송
constexpr int MAX_ENCODE_H = 1080;
constexpr int VIDEO_BITRATE = 6000000;         // 평균 비트레이트 (bps)
constexpr int VIDEO_MAX_BITRATE = 12000000;    // 최대 비트레이트 (bps)
constexpr size_t MAX_VIDEO_QUEUE = 90;         // 디코딩이 이만큼 밀리면 건너뛰고 다음 키프레임부터 다시
constexpr int CURSOR_AREA = 160;               // 마우스 커서를 그릴 때 사용하는 작업 영역(px)

enum PacketType : uint8_t {
	PKT_START_SHARE = 1,
	PKT_STOP_SHARE = 2,
	PKT_SHARE_GRANT = 3,
	PKT_SHARE_DENY = 4,
	PKT_STATE_IDLE = 5,
	PKT_STATE_WATCH = 6,
	PKT_VIDEO_FRAME = 7,
	PKT_PING = 8,
	PKT_REQUEST_KEYFRAME = 9
};

#pragma pack(push, 1)
struct PacketHeader {
	uint32_t magic;
	uint8_t  type;
	uint32_t payloadSize;
};
struct VideoFrameHeader {
	uint8_t  flags; // bit0 = 키프레임
	uint16_t width;
	uint16_t height;
};
#pragma pack(pop)

enum ShareState : uint8_t {
	STATE_IDLE = 0,
	STATE_HOSTING = 1,
	STATE_WATCHING = 2
};

constexpr int ID_BTN_SHARE = 1001;
constexpr int ID_BTN_CHANGE_MON = 1002;
constexpr int ID_BTN_STOP = 1003;
constexpr int ID_MENU_MON_BASE = 2000;
constexpr int TOOLBAR_HEIGHT = 40;

constexpr UINT WM_APP_FRAME = WM_APP + 1;   // 새 이미지 -> 다시 그리기
constexpr UINT WM_APP_STATE = WM_APP + 2;   // 상태 변경 -> UI 갱신
constexpr UINT WM_APP_DENIED = WM_APP + 3;  // 공유 거절 안내
constexpr UINT WM_APP_CAPFAIL = WM_APP + 4; // 캡처/인코더 실패 안내

struct MonitorInfoItem {
	int index = 0;
	UINT adapterIdx = 0;
	UINT outputIdx = 0;
	std::wstring name;
	int width = 0;
	int height = 0;
	RECT desktopCoords = {};
};

using ImagePtr = std::shared_ptr<const std::vector<uint8_t>>;

struct VideoPacket {
	bool key = false;
	int w = 0;
	int h = 0;
	std::vector<uint8_t> data;
};

struct AppState {
	HWND hwnd = nullptr;
	HWND btnShare = nullptr;
	HWND btnChangeMon = nullptr;
	HWND btnStop = nullptr;

	std::atomic<SOCKET> tcpSock{ INVALID_SOCKET };
	std::atomic<bool> isConnected{ false };
	std::atomic<bool> isRunning{ true };

	std::atomic<ShareState> shareState{ STATE_IDLE };
	std::atomic<int> activeMonitorIdx{ 0 };
	std::atomic<uint64_t> captureGeneration{ 0 };
	std::atomic<bool> forceKeyframe{ false }; // 서버가 키프레임을 요청하면 true (발표자)
	std::atomic<bool> dropUntilKey{ true };   // true 이면 다음 키프레임이 올 때까지 영상 패킷을 버림 (시청자)

	std::mutex monMutex;
	std::vector<MonitorInfoItem> monitors;

	std::mutex imgMutex; // 화면에 그릴 이미지 (BGRA)
	ImagePtr displayImg;
	int displayW = 0;
	int displayH = 0;

	std::mutex vidMutex; // 수신한 영상 패킷 대기열 (네트워크 스레드 -> 디코드 스레드)
	std::condition_variable vidCv;
	std::deque<std::shared_ptr<VideoPacket>> vidQueue;

	std::mutex infoMutex;
	std::wstring serverInfo;

	bool isFullscreen = false;
	WINDOWPLACEMENT prevPlacement = { sizeof(WINDOWPLACEMENT) };
	DWORD prevStyle = 0;

	std::mutex sendMutex;
} g_App;

// ------------------------------------------------------------------ 로그 (%TEMP%\LabCastClient.log)
void Log(const char* fmt, ...) {
	static std::mutex mtx;
	static int count = 0;
	std::lock_guard<std::mutex> lock(mtx);
	if (++count > 3000) return; // 로그 파일이 무한정 커지지 않도록

	char msg[600];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	msg[sizeof(msg) - 1] = '\0';

	wchar_t tmp[MAX_PATH] = {};
	GetTempPathW(MAX_PATH, tmp);
	std::wstring path = std::wstring(tmp) + L"LabCastClient.log";
	FILE* f = nullptr;
	if (_wfopen_s(&f, path.c_str(), L"a") == 0 && f) {
		SYSTEMTIME t;
		GetLocalTime(&t);
		fprintf(f, "%02d:%02d:%02d.%03d  %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
		fclose(f);
	}
	OutputDebugStringA(msg);
	OutputDebugStringA("\n");
}

// ------------------------------------------------------------------ 네트워크 유틸
bool RecvAll(SOCKET sock, void* buf, size_t len) {
	char* ptr = static_cast<char*>(buf);
	size_t total = 0;
	while (total < len) {
		int r = recv(sock, ptr + total, static_cast<int>(len - total), 0);
		if (r <= 0) return false;
		total += static_cast<size_t>(r);
	}
	return true;
}

bool SendExact(SOCKET sock, const void* buf, size_t len) {
	const char* ptr = static_cast<const char*>(buf);
	size_t sent = 0;
	while (sent < len) {
		int r = send(sock, ptr + sent, static_cast<int>(len - sent), 0);
		if (r <= 0) return false;
		sent += static_cast<size_t>(r);
	}
	return true;
}

// payload 를 두 조각(part1 + part2)으로 받아서 복사 없이 이어 보낸다.
bool SendPacketParts(uint8_t type, const void* p1, uint32_t n1, const void* p2, uint32_t n2) {
	std::lock_guard<std::mutex> lock(g_App.sendMutex);
	SOCKET s = g_App.tcpSock.load();
	if (s == INVALID_SOCKET || !g_App.isConnected) return false;

	PacketHeader hdr{ PACKET_MAGIC, type, n1 + n2 };
	if (!SendExact(s, &hdr, sizeof(hdr))) return false;
	if (n1 > 0 && p1 != nullptr && !SendExact(s, p1, n1)) return false;
	if (n2 > 0 && p2 != nullptr && !SendExact(s, p2, n2)) return false;
	return true;
}

bool SendPacket(uint8_t type, const void* payload = nullptr, uint32_t payloadSize = 0) {
	return SendPacketParts(type, payload, payloadSize, nullptr, 0);
}

// ------------------------------------------------------------------ 모니터 목록
void EnumerateDxgiMonitors() {
	std::vector<MonitorInfoItem> list;

	ComPtr<IDXGIFactory1> factory;
	if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
		int globalIdx = 0;
		for (UINT a = 0; ; ++a) {
			ComPtr<IDXGIAdapter1> adapter;
			if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

			for (UINT o = 0; ; ++o) {
				ComPtr<IDXGIOutput> output;
				if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;

				DXGI_OUTPUT_DESC desc;
				if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop) {
					MonitorInfoItem item;
					item.index = globalIdx++;
					item.adapterIdx = a;
					item.outputIdx = o;
					item.desktopCoords = desc.DesktopCoordinates;
					item.width = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
					item.height = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
					item.name = L"모니터 " + std::to_wstring(item.index + 1) +
						L" (" + std::to_wstring(item.width) + L"x" + std::to_wstring(item.height) + L")";
					list.push_back(item);
				}
			}
		}
	}

	std::lock_guard<std::mutex> lock(g_App.monMutex);
	g_App.monitors.swap(list);
}

std::vector<MonitorInfoItem> GetMonitorsCopy() {
	std::lock_guard<std::mutex> lock(g_App.monMutex);
	return g_App.monitors;
}

bool GetMonitorCopy(int idx, MonitorInfoItem& out) {
	std::lock_guard<std::mutex> lock(g_App.monMutex);
	if (idx < 0 || idx >= static_cast<int>(g_App.monitors.size())) return false;
	out = g_App.monitors[idx];
	return true;
}

std::wstring GetMonitorLabel(int idx) {
	MonitorInfoItem m;
	if (GetMonitorCopy(idx, m)) return m.name;
	return L"모니터 " + std::to_wstring(idx + 1);
}

// ------------------------------------------------------------------ 색 변환 (BT.709, 제한 범위 16~235) / NAL 검사
static inline uint8_t Clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

// BGRA(또는 BGRX) -> NV12.  w, h 는 짝수여야 한다.  srcStride 는 입력 한 줄의 바이트 수.
void BGRAtoNV12(const uint8_t* bgra, int srcStride, int w, int h, std::vector<uint8_t>& nv12) {
	nv12.resize(static_cast<size_t>(w) * h * 3 / 2);
	uint8_t* yPlane = nv12.data();
	uint8_t* uvPlane = yPlane + static_cast<size_t>(w) * h;

	for (int y = 0; y < h; y += 2) {
		const uint8_t* p0 = bgra + static_cast<size_t>(y) * srcStride;
		const uint8_t* p1 = p0 + srcStride;
		uint8_t* y0 = yPlane + static_cast<size_t>(y) * w;
		uint8_t* y1 = y0 + w;
		uint8_t* uv = uvPlane + static_cast<size_t>(y / 2) * w;

		for (int x = 0; x < w; x += 2) {
			const int b00 = p0[0], g00 = p0[1], r00 = p0[2];
			const int b01 = p0[4], g01 = p0[5], r01 = p0[6];
			const int b10 = p1[0], g10 = p1[1], r10 = p1[2];
			const int b11 = p1[4], g11 = p1[5], r11 = p1[6];

			y0[0] = static_cast<uint8_t>(16 + ((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8));
			y0[1] = static_cast<uint8_t>(16 + ((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8));
			y1[0] = static_cast<uint8_t>(16 + ((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8));
			y1[1] = static_cast<uint8_t>(16 + ((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8));

			// 색차는 2x2 평균 (글자 가장자리 번짐 감소)
			const int r = (r00 + r01 + r10 + r11 + 2) >> 2;
			const int g = (g00 + g01 + g10 + g11 + 2) >> 2;
			const int b = (b00 + b01 + b10 + b11 + 2) >> 2;
			uv[0] = Clamp8(128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8));
			uv[1] = Clamp8(128 + ((112 * r - 102 * g - 10 * b + 128) >> 8));

			p0 += 8;
			p1 += 8;
			y0 += 2;
			y1 += 2;
			uv += 2;
		}
	}
}

// NV12(디코더 출력: stride, paddedH 는 디코더가 알려준 값) -> BGRA, 좌상단 w x h 만 잘라서 변환
bool NV12toBGRA(const uint8_t* src, size_t srcLen, int stride, int paddedH, int w, int h,
	std::vector<uint8_t>& dst) {
	if (!src || stride <= 0 || paddedH <= 0 || w <= 0 || h <= 0) return false;
	if (w > stride || h > paddedH) return false;
	if (srcLen < static_cast<size_t>(stride) * paddedH * 3 / 2) return false;

	dst.resize(static_cast<size_t>(w) * h * 4);
	const uint8_t* yPlane = src;
	const uint8_t* uvPlane = src + static_cast<size_t>(stride) * paddedH;

	for (int y = 0; y < h; ++y) {
		const uint8_t* yr = yPlane + static_cast<size_t>(y) * stride;
		const uint8_t* uvr = uvPlane + static_cast<size_t>(y >> 1) * stride;
		uint8_t* d = dst.data() + static_cast<size_t>(y) * w * 4;

		for (int x = 0; x < w; ++x) {
			int Y = static_cast<int>(yr[x]) - 16;
			if (Y < 0) Y = 0;
			const int U = static_cast<int>(uvr[x & ~1]) - 128;
			const int V = static_cast<int>(uvr[(x & ~1) + 1]) - 128;
			const int c = 298 * Y;
			d[0] = Clamp8((c + 541 * U + 128) >> 8);
			d[1] = Clamp8((c - 55 * U - 136 * V + 128) >> 8);
			d[2] = Clamp8((c + 459 * V + 128) >> 8);
			d[3] = 255;
			d += 4;
		}
	}
	return true;
}

// Annex B 스트림에서 SPS(7) / IDR(5) NAL 유무 검사
void ScanNalTypes(const std::vector<uint8_t>& d, bool& hasSps, bool& hasIdr) {
	hasSps = false;
	hasIdr = false;
	const size_t n = d.size();
	for (size_t i = 0; i + 3 < n; ++i) {
		if (d[i] != 0 || d[i + 1] != 0) continue;
		size_t nal = 0;
		if (d[i + 2] == 1) nal = i + 3;
		else if (d[i + 2] == 0 && i + 4 < n && d[i + 3] == 1) nal = i + 4;
		else continue;
		if (nal >= n) break;
		const int type = d[nal] & 0x1F;
		if (type == 7) hasSps = true;
		else if (type == 5) hasIdr = true;
		i = nal;
	}
}

// ------------------------------------------------------------------ 이미지 축소 (WIC Fant: 글자가 또렷하게 줄어든다)
bool ScaleBGRA(IWICImagingFactory* factory, const uint8_t* src, int sw, int sh, int dw, int dh,
	std::vector<uint8_t>& dst) {
	ComPtr<IWICBitmap> bmp;
	HRESULT hr = factory->CreateBitmapFromMemory(static_cast<UINT>(sw), static_cast<UINT>(sh),
		GUID_WICPixelFormat32bppBGR, static_cast<UINT>(sw) * 4,
		static_cast<UINT>(static_cast<size_t>(sw) * sh * 4), const_cast<BYTE*>(src), &bmp);
	if (FAILED(hr)) { Log("ScaleBGRA: CreateBitmapFromMemory failed hr=0x%08X", static_cast<unsigned>(hr)); return false; }

	ComPtr<IWICBitmapScaler> scaler;
	hr = factory->CreateBitmapScaler(&scaler);
	if (FAILED(hr)) return false;
	hr = scaler->Initialize(bmp.Get(), static_cast<UINT>(dw), static_cast<UINT>(dh), WICBitmapInterpolationModeFant);
	if (FAILED(hr)) { Log("ScaleBGRA: Initialize failed hr=0x%08X", static_cast<unsigned>(hr)); return false; }

	dst.resize(static_cast<size_t>(dw) * dh * 4);
	hr = scaler->CopyPixels(nullptr, static_cast<UINT>(dw) * 4, static_cast<UINT>(dst.size()), dst.data());
	if (FAILED(hr)) { Log("ScaleBGRA: CopyPixels failed hr=0x%08X", static_cast<unsigned>(hr)); return false; }
	return true;
}

// ------------------------------------------------------------------ H.264 인코더 (Media Foundation, Windows 기본 내장 소프트웨어 인코더)
struct EncodedFrame {
	bool key = false;
	std::vector<uint8_t> data; // Annex B (키프레임은 SPS/PPS 포함)
};

class H264Encoder {
public:
	~H264Encoder() { Shutdown(); }

	bool Init(int width, int height, int fps, int bitrate, int maxBitrate) {
		Shutdown();
		w_ = width;
		h_ = height;
		fps_ = fps;

		MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Video, MFVideoFormat_H264 };
		IMFActivate** acts = nullptr;
		UINT32 count = 0;
		HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
			MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
			nullptr, &outInfo, &acts, &count);
		if (FAILED(hr) || count == 0) {
			Log("Encoder: no H.264 encoder MFT found hr=0x%08X count=%u (Windows N edition? Media Feature Pack needed)",
				static_cast<unsigned>(hr), count);
			if (acts) CoTaskMemFree(acts);
			return false;
		}
		hr = acts[0]->ActivateObject(IID_PPV_ARGS(&mft_));
		for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
		CoTaskMemFree(acts);
		if (FAILED(hr) || !mft_) {
			Log("Encoder: ActivateObject failed hr=0x%08X", static_cast<unsigned>(hr));
			mft_.Reset();
			return false;
		}

		mft_.As(&codec_); // 실패해도 계속 진행 (일부 설정을 못 할 뿐)
		ApplyCodecSettings(bitrate, maxBitrate);

		// 1) 출력 타입(H.264) 먼저
		bool outOk = false;
		const eAVEncH264VProfile profiles[] = { eAVEncH264VProfile_High, eAVEncH264VProfile_Main, eAVEncH264VProfile_Base };
		for (size_t i = 0; i < 3 && !outOk; ++i) {
			ComPtr<IMFMediaType> t;
			if (FAILED(MFCreateMediaType(&t))) break;
			t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
			t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
			t->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(bitrate));
			t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
			MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(w_), static_cast<UINT32>(h_));
			MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
			MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
			t->SetUINT32(MF_MT_MPEG2_PROFILE, static_cast<UINT32>(profiles[i]));
			hr = mft_->SetOutputType(0, t.Get(), 0);
			if (SUCCEEDED(hr)) outOk = true;
			else Log("Encoder: SetOutputType(profile %d) failed hr=0x%08X", static_cast<int>(profiles[i]), static_cast<unsigned>(hr));
		}
		if (!outOk) { mft_.Reset(); codec_.Reset(); return false; }

		// 2) 입력 타입(NV12)
		bool inOk = false;
		for (int attempt = 0; attempt < 2 && !inOk; ++attempt) {
			ComPtr<IMFMediaType> t;
			if (FAILED(MFCreateMediaType(&t))) break;
			t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
			t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
			t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
			MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(w_), static_cast<UINT32>(h_));
			MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
			MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
			if (attempt == 0) { // 색 정보 명시 (BT.709, 16~235). 거부하면 두 번째 시도에서 생략
				t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
				t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
			}
			hr = mft_->SetInputType(0, t.Get(), 0);
			if (SUCCEEDED(hr)) inOk = true;
			else Log("Encoder: SetInputType(attempt %d) failed hr=0x%08X", attempt, static_cast<unsigned>(hr));
		}
		if (!inOk) { mft_.Reset(); codec_.Reset(); return false; }

		ApplyCodecSettings(bitrate, maxBitrate); // 타입 설정 후 한 번 더 (일부 인코더는 이 순서를 요구)

		MFT_OUTPUT_STREAM_INFO info = {};
		mft_->GetOutputStreamInfo(0, &info);
		providesSamples_ = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
		outBufSize_ = info.cbSize;

		// SPS/PPS (키프레임에 없을 경우를 대비해 보관)
		ComPtr<IMFMediaType> cur;
		if (SUCCEEDED(mft_->GetOutputCurrentType(0, &cur))) {
			UINT32 sz = 0;
			if (SUCCEEDED(cur->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sz)) && sz > 0) {
				seqHeader_.resize(sz);
				UINT32 got = 0;
				if (FAILED(cur->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqHeader_.data(), sz, &got))) seqHeader_.clear();
			}
		}

		mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
		mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
		mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

		lastTime_ = -1;
		inCount_ = 0;
		outCount_ = 0;
		Log("Encoder: ready %dx%d @%dfps bitrate=%d seqHeader=%u bytes providesSamples=%d outBuf=%lu",
			w_, h_, fps_, bitrate, static_cast<unsigned>(seqHeader_.size()), providesSamples_ ? 1 : 0,
			static_cast<unsigned long>(outBufSize_));
		return true;
	}

	void Shutdown() {
		if (mft_) {
			mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
			mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
		}
		codec_.Reset();
		mft_.Reset();
		seqHeader_.clear();
	}

	// nv12: w x h NV12 프레임.  결과 프레임(0개 이상)이 out 에 추가된다.
	bool Encode(const std::vector<uint8_t>& nv12, LONGLONG timeHns, bool forceKey, std::vector<EncodedFrame>& out) {
		if (!mft_) return false;

		if (forceKey && codec_) {
			VARIANT v;
			VariantInit(&v);
			v.vt = VT_UI4;
			v.ulVal = 1;
			codec_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
		}

		ComPtr<IMFMediaBuffer> buf;
		HRESULT hr = MFCreateMemoryBuffer(static_cast<DWORD>(nv12.size()), &buf);
		if (FAILED(hr)) return false;
		BYTE* p = nullptr;
		hr = buf->Lock(&p, nullptr, nullptr);
		if (FAILED(hr)) return false;
		std::memcpy(p, nv12.data(), nv12.size());
		buf->Unlock();
		buf->SetCurrentLength(static_cast<DWORD>(nv12.size()));

		if (timeHns <= lastTime_) timeHns = lastTime_ + 1;
		lastTime_ = timeHns;

		ComPtr<IMFSample> sample;
		if (FAILED(MFCreateSample(&sample))) return false;
		sample->AddBuffer(buf.Get());
		sample->SetSampleTime(timeHns);
		sample->SetSampleDuration(10000000LL / fps_);

		hr = mft_->ProcessInput(0, sample.Get(), 0);
		if (hr == MF_E_NOTACCEPTING) {
			Drain(out);
			hr = mft_->ProcessInput(0, sample.Get(), 0);
		}
		if (FAILED(hr)) {
			Log("Encoder: ProcessInput failed hr=0x%08X", static_cast<unsigned>(hr));
			return false;
		}
		++inCount_;
		Drain(out);
		return true;
	}

private:
	bool SetU32(const GUID& api, ULONG v) {
		if (!codec_) return false;
		VARIANT var;
		VariantInit(&var);
		var.vt = VT_UI4;
		var.ulVal = v;
		return SUCCEEDED(codec_->SetValue(&api, &var));
	}

	bool SetBool(const GUID& api, bool v) {
		if (!codec_) return false;
		VARIANT var;
		VariantInit(&var);
		var.vt = VT_BOOL;
		var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
		return SUCCEEDED(codec_->SetValue(&api, &var));
	}

	void ApplyCodecSettings(int bitrate, int maxBitrate) {
		if (!codec_) return;
		SetU32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR);
		SetU32(CODECAPI_AVEncCommonMeanBitRate, static_cast<ULONG>(bitrate));
		SetU32(CODECAPI_AVEncCommonMaxBitRate, static_cast<ULONG>(maxBitrate));
		SetBool(CODECAPI_AVLowLatencyMode, true);
		SetU32(CODECAPI_AVEncMPVGOPSize, static_cast<ULONG>(fps_ * 2)); // 2초마다 키프레임
		SetU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);               // B프레임 없음 (지연 최소화)
		SetU32(CODECAPI_AVEncCommonQualityVsSpeed, 30);                 // 낮을수록 빠름(CPU 부담 감소)
	}

	void Drain(std::vector<EncodedFrame>& out) {
		for (int guard = 0; guard < 32; ++guard) {
			MFT_OUTPUT_DATA_BUFFER ob = {};
			ob.dwStreamID = 0;
			ComPtr<IMFSample> own;
			if (!providesSamples_) {
				DWORD sz = outBufSize_;
				const DWORD minSz = static_cast<DWORD>(w_) * static_cast<DWORD>(h_);
				if (sz < minSz) sz = minSz;
				ComPtr<IMFMediaBuffer> b;
				if (FAILED(MFCreateMemoryBuffer(sz, &b))) return;
				if (FAILED(MFCreateSample(&own))) return;
				own->AddBuffer(b.Get());
				ob.pSample = own.Get();
			}

			DWORD status = 0;
			HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
			if (ob.pEvents) { ob.pEvents->Release(); ob.pEvents = nullptr; }

			if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
				return;
			}
			if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { // 출력 타입이 바뀌었다고 알리면 다시 설정하고 계속
				ComPtr<IMFMediaType> nt;
				if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &nt))) mft_->SetOutputType(0, nt.Get(), 0);
				continue;
			}
			if (FAILED(hr)) {
				Log("Encoder: ProcessOutput failed hr=0x%08X", static_cast<unsigned>(hr));
				if (providesSamples_ && ob.pSample) ob.pSample->Release();
				return;
			}

			IMFSample* s = ob.pSample;
			if (s) {
				ComPtr<IMFMediaBuffer> mb;
				if (SUCCEEDED(s->ConvertToContiguousBuffer(&mb))) {
					BYTE* d = nullptr;
					DWORD len = 0;
					if (SUCCEEDED(mb->Lock(&d, nullptr, &len))) {
						if (d && len > 0) {
							EncodedFrame f;
							f.data.assign(d, d + len);

							bool hasSps = false, hasIdr = false;
							ScanNalTypes(f.data, hasSps, hasIdr);
							f.key = hasIdr;
							if (f.key && !hasSps && !seqHeader_.empty()) {
								f.data.insert(f.data.begin(), seqHeader_.begin(), seqHeader_.end());
							}
							++outCount_;
							if (outCount_ <= 5) {
								Log("Encoder: out #%d size=%u key=%d sps=%d (in=%d)", outCount_,
									static_cast<unsigned>(f.data.size()), f.key ? 1 : 0, hasSps ? 1 : 0, inCount_);
							}
							out.push_back(std::move(f));
						}
						mb->Unlock();
					}
				}
			}
			if (providesSamples_ && s) s->Release();
		}
	}

	ComPtr<IMFTransform> mft_;
	ComPtr<ICodecAPI> codec_;
	std::vector<uint8_t> seqHeader_;
	bool providesSamples_ = false;
	DWORD outBufSize_ = 0;
	int w_ = 0, h_ = 0, fps_ = 30;
	LONGLONG lastTime_ = -1;
	int inCount_ = 0, outCount_ = 0;
};

// ------------------------------------------------------------------ H.264 디코더 (Media Foundation, Windows 기본 내장)
class H264Decoder {
public:
	~H264Decoder() { Shutdown(); }

	bool Init() {
		Shutdown();

		MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Video, MFVideoFormat_H264 };
		IMFActivate** acts = nullptr;
		UINT32 count = 0;
		HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
			MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
			&inInfo, nullptr, &acts, &count);
		if (FAILED(hr) || count == 0) {
			Log("Decoder: no H.264 decoder MFT found hr=0x%08X count=%u", static_cast<unsigned>(hr), count);
			if (acts) CoTaskMemFree(acts);
			return false;
		}
		hr = acts[0]->ActivateObject(IID_PPV_ARGS(&mft_));
		for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
		CoTaskMemFree(acts);
		if (FAILED(hr) || !mft_) {
			Log("Decoder: ActivateObject failed hr=0x%08X", static_cast<unsigned>(hr));
			mft_.Reset();
			return false;
		}

		ComPtr<IMFAttributes> attrs;
		if (SUCCEEDED(mft_->GetAttributes(&attrs)) && attrs) {
			attrs->SetUINT32(MF_LOW_LATENCY, TRUE); // 출력 지연 최소화
		}

		ComPtr<IMFMediaType> t;
		if (FAILED(MFCreateMediaType(&t))) { mft_.Reset(); return false; }
		t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
		t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
		t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
		hr = mft_->SetInputType(0, t.Get(), 0);
		if (FAILED(hr)) {
			Log("Decoder: SetInputType failed hr=0x%08X", static_cast<unsigned>(hr));
			mft_.Reset();
			return false;
		}

		NegotiateOutput(); // 아직 SPS 를 못 봤으면 실패할 수 있다 -> 첫 프레임 후 STREAM_CHANGE 에서 다시 설정

		mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
		mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
		mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
		time_ = 0;
		Log("Decoder: ready");
		return true;
	}

	void Shutdown() {
		if (mft_) {
			mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
			mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
		}
		mft_.Reset();
		srcW_ = srcH_ = stride_ = 0;
		providesSamples_ = false;
		outBufSize_ = 0;
	}

	// data: Annex B H.264 한 프레임.  wantImage=false 이면 변환 없이 디코더만 진행시킨다(밀린 프레임 건너뛰기용).
	// img/got: 새 이미지가 나왔으면 img 에 담고 got=true.  false 반환 = 복구 불가 오류 (디코더 재생성 필요)
	bool Decode(const uint8_t* data, size_t size, int dispW, int dispH, bool wantImage,
		std::shared_ptr<std::vector<uint8_t>>& img, bool& got) {
		got = false;
		if (!mft_ || size == 0) return false;

		ComPtr<IMFMediaBuffer> buf;
		if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &buf))) return false;
		BYTE* p = nullptr;
		if (FAILED(buf->Lock(&p, nullptr, nullptr))) return false;
		std::memcpy(p, data, size);
		buf->Unlock();
		buf->SetCurrentLength(static_cast<DWORD>(size));

		ComPtr<IMFSample> sample;
		if (FAILED(MFCreateSample(&sample))) return false;
		sample->AddBuffer(buf.Get());
		sample->SetSampleTime(time_);
		sample->SetSampleDuration(333333);
		time_ += 333333;

		HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
		if (hr == MF_E_NOTACCEPTING) {
			if (!DrainOutputs(dispW, dispH, wantImage, img, got)) return false;
			hr = mft_->ProcessInput(0, sample.Get(), 0);
		}
		if (FAILED(hr)) {
			Log("Decoder: ProcessInput failed hr=0x%08X", static_cast<unsigned>(hr));
			return false;
		}
		return DrainOutputs(dispW, dispH, wantImage, img, got);
	}

private:
	bool NegotiateOutput() {
		bool set = false;
		for (DWORD i = 0; ; ++i) {
			ComPtr<IMFMediaType> t;
			if (FAILED(mft_->GetOutputAvailableType(0, i, &t))) break;
			GUID sub = {};
			if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &sub))) continue;
			if (IsEqualGUID(sub, MFVideoFormat_NV12)) {
				if (SUCCEEDED(mft_->SetOutputType(0, t.Get(), 0))) set = true;
				break;
			}
		}
		if (!set) return false;

		ComPtr<IMFMediaType> cur;
		if (FAILED(mft_->GetOutputCurrentType(0, &cur))) return false;
		UINT32 fw = 0, fh = 0;
		MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &fw, &fh);
		UINT32 st = 0;
		if (FAILED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) st = fw;
		int stride = static_cast<int>(st);
		if (stride < 0) stride = -stride;
		if (stride == 0) stride = static_cast<int>(fw);

		srcW_ = static_cast<int>(fw);
		srcH_ = static_cast<int>(fh);
		stride_ = stride;

		MFT_OUTPUT_STREAM_INFO info = {};
		mft_->GetOutputStreamInfo(0, &info);
		providesSamples_ = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
		outBufSize_ = info.cbSize;
		Log("Decoder: output NV12 frame=%dx%d stride=%d providesSamples=%d outBuf=%lu",
			srcW_, srcH_, stride_, providesSamples_ ? 1 : 0, static_cast<unsigned long>(outBufSize_));
		return true;
	}

	bool DrainOutputs(int dispW, int dispH, bool wantImage,
		std::shared_ptr<std::vector<uint8_t>>& img, bool& got) {
		for (int guard = 0; guard < 16; ++guard) {
			MFT_OUTPUT_DATA_BUFFER ob = {};
			ob.dwStreamID = 0;
			ComPtr<IMFSample> own;
			if (!providesSamples_) {
				DWORD sz = outBufSize_;
				const DWORD minSz = static_cast<DWORD>(stride_) * static_cast<DWORD>(srcH_) * 3 / 2;
				if (sz < minSz) sz = minSz;
				if (sz == 0) sz = 8u * 1024u * 1024u; // 출력 타입이 아직 없을 때의 임시 크기
				ComPtr<IMFMediaBuffer> b;
				if (FAILED(MFCreateAlignedMemoryBuffer(sz, MF_64_BYTE_ALIGNMENT, &b))) return false;
				if (FAILED(MFCreateSample(&own))) return false;
				own->AddBuffer(b.Get());
				ob.pSample = own.Get();
			}

			DWORD status = 0;
			HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
			if (ob.pEvents) { ob.pEvents->Release(); ob.pEvents = nullptr; }

			if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
			if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
				if (providesSamples_ && ob.pSample) ob.pSample->Release();
				if (!NegotiateOutput()) {
					Log("Decoder: output type negotiation failed");
					return false;
				}
				continue;
			}
			if (FAILED(hr)) {
				Log("Decoder: ProcessOutput failed hr=0x%08X", static_cast<unsigned>(hr));
				if (providesSamples_ && ob.pSample) ob.pSample->Release();
				return false;
			}

			IMFSample* s = ob.pSample;
			if (wantImage && s) {
				ComPtr<IMFMediaBuffer> mb;
				if (SUCCEEDED(s->ConvertToContiguousBuffer(&mb))) {
					BYTE* d = nullptr;
					DWORD len = 0;
					if (SUCCEEDED(mb->Lock(&d, nullptr, &len))) {
						auto out = std::make_shared<std::vector<uint8_t>>();
						if (NV12toBGRA(d, len, stride_, srcH_, dispW, dispH, *out)) {
							img = out;
							got = true;
						}
						else {
							Log("Decoder: NV12toBGRA failed (len=%lu stride=%d srcH=%d disp=%dx%d)",
								static_cast<unsigned long>(len), stride_, srcH_, dispW, dispH);
						}
						mb->Unlock();
					}
				}
			}
			if (providesSamples_ && s) s->Release();
		}
		return true;
	}

	ComPtr<IMFTransform> mft_;
	int srcW_ = 0, srcH_ = 0, stride_ = 0;
	bool providesSamples_ = false;
	DWORD outBufSize_ = 0;
	LONGLONG time_ = 0;
};

// ------------------------------------------------------------------ 마우스 커서 합성
// 프레임 전체가 아니라 커서 주변의 작은 영역만 DIB 로 복사해서 그린다 (빠름).
// 주 버튼(보통 왼쪽)이 눌려 있는가. 마우스 버튼을 서로 바꿔 쓰는 설정도 고려한다.
bool IsPrimaryButtonDown() {
	const int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
	return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// 왼쪽 버튼을 누르는 동안 포인터 위치에 반투명 파란 원을 깐다 (포인터는 그 위에 그려진다).
void DrawButtonHighlight(uint8_t* bgra, int width, int height, int cx, int cy) {
	const int R = std::max(12, height / 70); // 1080p 약 15px, 4K 약 30px
	const float fr = static_cast<float>(R);
	const int y0 = std::max(0, cy - R - 1), y1 = std::min(height - 1, cy + R + 1);
	const int x0 = std::max(0, cx - R - 1), x1 = std::min(width - 1, cx + R + 1);
	for (int y = y0; y <= y1; ++y) {
		for (int x = x0; x <= x1; ++x) {
			const float dx = static_cast<float>(x - cx);
			const float dy = static_cast<float>(y - cy);
			const float d = std::sqrt(dx * dx + dy * dy);
			if (d > fr + 0.5f) continue;
			float a = 0.45f; // 투명도
			if (d > fr - 1.0f) a *= (fr + 0.5f - d) / 1.5f; // 가장자리 부드럽게
			if (a <= 0.0f) continue;
			uint8_t* px = bgra + (static_cast<size_t>(y) * width + x) * 4;
			px[0] = static_cast<uint8_t>(px[0] * (1.0f - a) + 255.0f * a); // B
			px[1] = static_cast<uint8_t>(px[1] * (1.0f - a) + 120.0f * a); // G
			px[2] = static_cast<uint8_t>(px[2] * (1.0f - a));              // R
		}
	}
}

void DrawMouseCursorOnBGRA(uint8_t* bgra, int width, int height, const RECT& monRect, bool highlightPrimary) {
	CURSORINFO ci = { sizeof(CURSORINFO) };
	if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return;

	if (ci.ptScreenPos.x < monRect.left || ci.ptScreenPos.x >= monRect.right ||
		ci.ptScreenPos.y < monRect.top || ci.ptScreenPos.y >= monRect.bottom) {
		return;
	}

	if (highlightPrimary) {
		DrawButtonHighlight(bgra, width, height,
			ci.ptScreenPos.x - monRect.left, ci.ptScreenPos.y - monRect.top);
	}

	ICONINFO ii = {};
	if (!GetIconInfo(ci.hCursor, &ii)) return;

	const int drawX = (ci.ptScreenPos.x - monRect.left) - static_cast<int>(ii.xHotspot);
	const int drawY = (ci.ptScreenPos.y - monRect.top) - static_cast<int>(ii.yHotspot);

	const int rx = std::max(0, drawX);
	const int ry = std::max(0, drawY);
	const int rx2 = std::min(width, drawX + CURSOR_AREA);
	const int ry2 = std::min(height, drawY + CURSOR_AREA);

	if (rx2 > rx && ry2 > ry) {
		const int rw = rx2 - rx;
		const int rh = ry2 - ry;

		HDC screenDC = GetDC(nullptr);
		HDC memDC = CreateCompatibleDC(screenDC);

		BITMAPINFO bmi = {};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = rw;
		bmi.bmiHeader.biHeight = -rh;
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		void* pBits = nullptr;
		HBITMAP hDib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &pBits, nullptr, 0);
		if (hDib && pBits) {
			uint8_t* dib = static_cast<uint8_t*>(pBits);
			for (int y = 0; y < rh; ++y) {
				std::memcpy(dib + static_cast<size_t>(y) * rw * 4,
					bgra + (static_cast<size_t>(ry + y) * width + rx) * 4,
					static_cast<size_t>(rw) * 4);
			}
			HGDIOBJ oldObj = SelectObject(memDC, hDib);
			DrawIconEx(memDC, drawX - rx, drawY - ry, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
			GdiFlush();
			for (int y = 0; y < rh; ++y) {
				std::memcpy(bgra + (static_cast<size_t>(ry + y) * width + rx) * 4,
					dib + static_cast<size_t>(y) * rw * 4,
					static_cast<size_t>(rw) * 4);
			}
			SelectObject(memDC, oldObj);
		}
		if (hDib) DeleteObject(hDib);
		DeleteDC(memDC);
		ReleaseDC(nullptr, screenDC);
	}

	if (ii.hbmMask) DeleteObject(ii.hbmMask);
	if (ii.hbmColor) DeleteObject(ii.hbmColor);
}

// ------------------------------------------------------------------ UI 상태
void UpdateUIForState() {
	if (!g_App.hwnd) return;
	ShareState st = g_App.shareState.load();

	if (st == STATE_IDLE) {
		ShowWindow(g_App.btnShare, SW_SHOW);
		ShowWindow(g_App.btnChangeMon, SW_HIDE);
		ShowWindow(g_App.btnStop, SW_HIDE);
		MoveWindow(g_App.btnShare, 10, 6, 130, 28, TRUE);

		std::wstring title = g_App.isConnected ? L"실습실 화면 공유 - [대기 중 / 연결됨]"
			: L"실습실 화면 공유 - [서버 탐색 중...]";
		SetWindowTextW(g_App.hwnd, title.c_str());
	}
	else if (st == STATE_HOSTING) {
		ShowWindow(g_App.btnShare, SW_HIDE);
		ShowWindow(g_App.btnChangeMon, SW_SHOW);
		ShowWindow(g_App.btnStop, SW_SHOW);
		MoveWindow(g_App.btnChangeMon, 10, 6, 135, 28, TRUE);
		MoveWindow(g_App.btnStop, 155, 6, 110, 28, TRUE);

		std::wstring title = L"실습실 화면 공유 - [공유 중: " + GetMonitorLabel(g_App.activeMonitorIdx.load()) + L"]";
		SetWindowTextW(g_App.hwnd, title.c_str());
	}
	else { // STATE_WATCHING
		ShowWindow(g_App.btnShare, SW_HIDE);
		ShowWindow(g_App.btnChangeMon, SW_HIDE);
		ShowWindow(g_App.btnStop, SW_HIDE);
		SetWindowTextW(g_App.hwnd, L"실습실 화면 공유 - [시청 중] (F11 / 더블클릭: 전체화면)");
		SetFocus(g_App.hwnd); // 숨겨진 버튼에 포커스가 남아 F11 이 안 먹는 것을 방지
	}
	InvalidateRect(g_App.hwnd, nullptr, FALSE);
}

void ToggleFullscreen(HWND hwnd) {
	if (!g_App.isFullscreen) {
		g_App.prevStyle = static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE));
		GetWindowPlacement(hwnd, &g_App.prevPlacement);
		MONITORINFO mi = { sizeof(mi) };
		GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
		SetWindowLongW(hwnd, GWL_STYLE, static_cast<LONG>(g_App.prevStyle & ~WS_OVERLAPPEDWINDOW));
		SetWindowPos(hwnd, HWND_TOP,
			mi.rcMonitor.left, mi.rcMonitor.top,
			mi.rcMonitor.right - mi.rcMonitor.left,
			mi.rcMonitor.bottom - mi.rcMonitor.top,
			SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		g_App.isFullscreen = true;
	}
	else {
		SetWindowLongW(hwnd, GWL_STYLE, static_cast<LONG>(g_App.prevStyle));
		SetWindowPlacement(hwnd, &g_App.prevPlacement);
		SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		g_App.isFullscreen = false;
	}
}

// ------------------------------------------------------------------ 캡처 + 인코딩 스레드 (발표자)
void CaptureThreadFunc() {
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	{
		ComPtr<IWICImagingFactory> wic;
		CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

		const auto frameInterval = std::chrono::milliseconds(1000 / TARGET_FPS);
		int failCount = 0;

		// 캡처/인코더 시작이 계속 실패하면 서버 잠금을 풀고(다른 사람이 공유할 수 있게) 사용자에게 알린다
		auto onFail = [&]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			if (++failCount >= 10) {
				failCount = 0;
				SendPacket(PKT_STOP_SHARE);
				PostMessageW(g_App.hwnd, WM_APP_CAPFAIL, 0, 0);
			}
			};

		while (g_App.isRunning) {
			if (g_App.shareState.load() != STATE_HOSTING || !g_App.isConnected || !wic) {
				failCount = 0;
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
				continue;
			}

			const uint64_t currentGen = g_App.captureGeneration.load();
			MonitorInfoItem mon;
			if (!GetMonitorCopy(g_App.activeMonitorIdx.load(), mon)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				continue;
			}

			ComPtr<IDXGIFactory1> factory;
			if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) { Log("Capture: CreateDXGIFactory1 failed"); onFail(); continue; }

			ComPtr<IDXGIAdapter1> adapter;
			if (FAILED(factory->EnumAdapters1(mon.adapterIdx, &adapter))) { Log("Capture: EnumAdapters1 failed"); onFail(); continue; }

			ComPtr<IDXGIOutput> output;
			if (FAILED(adapter->EnumOutputs(mon.outputIdx, &output))) { Log("Capture: EnumOutputs failed"); onFail(); continue; }

			ComPtr<IDXGIOutput1> output1;
			if (FAILED(output.As(&output1))) { Log("Capture: IDXGIOutput1 not available"); onFail(); continue; }

			D3D_FEATURE_LEVEL featureLevel;
			ComPtr<ID3D11Device> d3dDevice;
			ComPtr<ID3D11DeviceContext> d3dContext;
			HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
				nullptr, 0, D3D11_SDK_VERSION, &d3dDevice, &featureLevel, &d3dContext);
			if (FAILED(hr)) { Log("Capture: D3D11CreateDevice failed hr=0x%08X", static_cast<unsigned>(hr)); onFail(); continue; }

			ComPtr<IDXGIOutputDuplication> deskDupl;
			hr = output1->DuplicateOutput(d3dDevice.Get(), &deskDupl);
			if (FAILED(hr)) { Log("Capture: DuplicateOutput failed hr=0x%08X", static_cast<unsigned>(hr)); onFail(); continue; }

			DXGI_OUTDUPL_DESC dupDesc = {};
			deskDupl->GetDesc(&dupDesc);
			const int capW = static_cast<int>(dupDesc.ModeDesc.Width);
			const int capH = static_cast<int>(dupDesc.ModeDesc.Height);
			if (capW <= 0 || capH <= 0) { onFail(); continue; }

			// 인코딩 크기: 큰 화면은 1920x1080 안으로 비율 유지 축소, 항상 짝수
			int encW = capW, encH = capH;
			bool needScale = false;
			if (capW > MAX_ENCODE_W || capH > MAX_ENCODE_H) {
				const double sc = std::min(static_cast<double>(MAX_ENCODE_W) / capW, static_cast<double>(MAX_ENCODE_H) / capH);
				encW = static_cast<int>(capW * sc);
				encH = static_cast<int>(capH * sc);
				needScale = true;
			}
			encW &= ~1;
			encH &= ~1;
			if (encW < 64 || encH < 64) { Log("Capture: bad encode size %dx%d", encW, encH); onFail(); continue; }
			Log("Capture: monitor %dx%d -> encode %dx%d (scale=%d)", capW, capH, encW, encH, needScale ? 1 : 0);

			D3D11_TEXTURE2D_DESC stagingDesc = {};
			stagingDesc.Width = static_cast<UINT>(capW);
			stagingDesc.Height = static_cast<UINT>(capH);
			stagingDesc.MipLevels = 1;
			stagingDesc.ArraySize = 1;
			stagingDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			stagingDesc.SampleDesc.Count = 1;
			stagingDesc.Usage = D3D11_USAGE_STAGING;
			stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

			ComPtr<ID3D11Texture2D> stagingTex;
			if (FAILED(d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &stagingTex))) { Log("Capture: CreateTexture2D failed"); onFail(); continue; }

			H264Encoder encoder;
			if (!encoder.Init(encW, encH, TARGET_FPS, VIDEO_BITRATE, VIDEO_MAX_BITRATE)) { onFail(); continue; }
			failCount = 0;

			std::vector<uint8_t> rawBGRA(static_cast<size_t>(capW) * capH * 4);
			std::vector<uint8_t> scaledBGRA;
			std::vector<uint8_t> nv12;
			std::vector<EncodedFrame> frames;
			bool firstSnapshotTaken = false;
			bool sentFirst = false;
			bool encodeFailed = false;
			POINT lastCursorPos = { -99999, -99999 };
			bool lastLeftDown = false;
			const auto sessionStart = std::chrono::steady_clock::now();

			while (g_App.isRunning && g_App.isConnected &&
				g_App.shareState.load() == STATE_HOSTING &&
				g_App.captureGeneration.load() == currentGen) {

				const auto loopStart = std::chrono::steady_clock::now();

				DXGI_OUTDUPL_FRAME_INFO frameInfo = {};
				ComPtr<IDXGIResource> desktopResource;
				hr = deskDupl->AcquireNextFrame(33, &frameInfo, &desktopResource); // 짧게 기다려 버튼 변화를 빨리 감지

				bool hasScreenUpdate = false;
				if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
					// 화면 변화 없음 -> 커서/키프레임 요청만 확인
				}
				else if (FAILED(hr)) {
					Log("Capture: AcquireNextFrame failed hr=0x%08X (session restart)", static_cast<unsigned>(hr));
					break; // ACCESS_LOST 등: 바깥 루프에서 캡처 세션을 다시 만든다
				}
				else {
					ComPtr<ID3D11Texture2D> acquiredTex;
					if (SUCCEEDED(desktopResource.As(&acquiredTex))) {
						d3dContext->CopyResource(stagingTex.Get(), acquiredTex.Get());
						hasScreenUpdate = (frameInfo.LastPresentTime.QuadPart != 0);
					}
					deskDupl->ReleaseFrame();
				}

				CURSORINFO ci = { sizeof(CURSORINFO) };
				GetCursorInfo(&ci);
				const bool cursorMoved = (ci.ptScreenPos.x != lastCursorPos.x || ci.ptScreenPos.y != lastCursorPos.y);
				const bool keyRequested = g_App.forceKeyframe.load();
				const bool leftDown = IsPrimaryButtonDown();
				const bool buttonChanged = (leftDown != lastLeftDown);

				if (!firstSnapshotTaken || hasScreenUpdate || cursorMoved || keyRequested || buttonChanged) {
					D3D11_MAPPED_SUBRESOURCE mapped = {};
					if (SUCCEEDED(d3dContext->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
						const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
						for (int y = 0; y < capH; ++y) {
							std::memcpy(rawBGRA.data() + static_cast<size_t>(y) * capW * 4,
								src + static_cast<size_t>(y) * mapped.RowPitch,
								static_cast<size_t>(capW) * 4);
						}
						d3dContext->Unmap(stagingTex.Get(), 0);

						DrawMouseCursorOnBGRA(rawBGRA.data(), capW, capH, mon.desktopCoords, leftDown);
						lastCursorPos = ci.ptScreenPos;
						lastLeftDown = leftDown;

						// 발표자 본인 창에는 시작 시점 스냅샷 1장만 고정 표시 (거울 현상 방지)
						if (!firstSnapshotTaken) {
							auto snap = std::make_shared<std::vector<uint8_t>>(rawBGRA);
							{
								std::lock_guard<std::mutex> lock(g_App.imgMutex);
								g_App.displayImg = snap;
								g_App.displayW = capW;
								g_App.displayH = capH;
							}
							firstSnapshotTaken = true;
							PostMessageW(g_App.hwnd, WM_APP_FRAME, 0, 0);
						}

						const uint8_t* srcPtr = rawBGRA.data();
						int srcStride = capW * 4;
						if (needScale) {
							if (!ScaleBGRA(wic.Get(), rawBGRA.data(), capW, capH, encW, encH, scaledBGRA)) {
								encodeFailed = true;
								break;
							}
							srcPtr = scaledBGRA.data();
							srcStride = encW * 4;
						}
						BGRAtoNV12(srcPtr, srcStride, encW, encH, nv12);

						const bool forceKey = !sentFirst || g_App.forceKeyframe.exchange(false);
						const LONGLONG ts = static_cast<LONGLONG>(
							std::chrono::duration_cast<std::chrono::microseconds>(
								std::chrono::steady_clock::now() - sessionStart).count()) * 10;

						frames.clear();
						if (!encoder.Encode(nv12, ts, forceKey, frames)) {
							encodeFailed = true;
							break;
						}
						sentFirst = true;

						bool connectionLost = false;
						for (auto& f : frames) {
							VideoFrameHeader vh;
							vh.flags = f.key ? 1 : 0;
							vh.width = static_cast<uint16_t>(encW);
							vh.height = static_cast<uint16_t>(encH);
							if (!SendPacketParts(PKT_VIDEO_FRAME, &vh, sizeof(vh),
								f.data.data(), static_cast<uint32_t>(f.data.size()))) {
								connectionLost = true;
								break;
							}
						}
						if (connectionLost) break; // 연결 끊김 -> 바깥 루프가 상태를 확인
					}
				}

				const auto elapsed = std::chrono::steady_clock::now() - loopStart;
				if (elapsed < frameInterval) {
					std::this_thread::sleep_for(frameInterval - elapsed);
				}
			}

			if (encodeFailed) onFail();
		}
	}
	CoUninitialize();
}

// ------------------------------------------------------------------ 서버 탐색 / 접속
std::string DiscoverServerIP() {
	SOCKET udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (udpSock == INVALID_SOCKET) return "";

	BOOL bBroadcast = TRUE;
	setsockopt(udpSock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bBroadcast), sizeof(bBroadcast));
	DWORD timeout = 600;
	setsockopt(udpSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

	sockaddr_in destAddr = {};
	destAddr.sin_family = AF_INET;
	destAddr.sin_port = htons(UDP_PORT);
	destAddr.sin_addr.s_addr = INADDR_BROADCAST;

	std::string result;
	const char* probeMsg = "DISCOVER_LABCAST_V2";
	for (int attempt = 0; attempt < 2 && result.empty() && g_App.isRunning; ++attempt) {
		sendto(udpSock, probeMsg, static_cast<int>(std::strlen(probeMsg)), 0,
			reinterpret_cast<sockaddr*>(&destAddr), sizeof(destAddr));

		char recvBuf[128] = {};
		sockaddr_in fromAddr = {};
		int fromLen = sizeof(fromAddr);
		int r = recvfrom(udpSock, recvBuf, sizeof(recvBuf) - 1, 0,
			reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
		if (r > 0 && std::string(recvBuf, static_cast<size_t>(r)) == "LABCAST_SERVER_V2") {
			char ip[INET_ADDRSTRLEN] = {};
			inet_ntop(AF_INET, &fromAddr.sin_addr, ip, sizeof(ip));
			result = ip;
		}
	}
	closesocket(udpSock);
	return result;
}

// 실행 파일과 같은 폴더의 server_ip.txt (첫 줄에 서버 IP). 브로드캐스트가 막힌 환경용.
std::string ReadServerIpFile() {
	wchar_t path[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	std::wstring p = path;
	size_t slash = p.find_last_of(L"\\/");
	if (slash != std::wstring::npos) p.resize(slash + 1);
	p += L"server_ip.txt";

	std::ifstream f(p);
	if (!f.is_open()) return "";
	std::string line;
	std::getline(f, line);

	// BOM / 공백 / 개행 제거
	if (line.size() >= 3 && static_cast<uint8_t>(line[0]) == 0xEF &&
		static_cast<uint8_t>(line[1]) == 0xBB && static_cast<uint8_t>(line[2]) == 0xBF) {
		line.erase(0, 3);
	}
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t'))
		line.pop_back();
	size_t start = line.find_first_not_of(" \t");
	if (start == std::string::npos) return "";
	line = line.substr(start);

	in_addr tmp = {};
	if (inet_pton(AF_INET, line.c_str(), &tmp) != 1) return "";
	return line;
}

bool ConnectWithTimeout(SOCKET s, const sockaddr_in& addr, int timeoutMs) {
	u_long nonBlocking = 1;
	ioctlsocket(s, FIONBIO, &nonBlocking);
	int r = connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
	if (r == SOCKET_ERROR) {
		if (WSAGetLastError() != WSAEWOULDBLOCK) return false;
		fd_set wfds, efds;
		FD_ZERO(&wfds);
		FD_ZERO(&efds);
		FD_SET(s, &wfds);
		FD_SET(s, &efds);
		timeval tv;
		tv.tv_sec = timeoutMs / 1000;
		tv.tv_usec = (timeoutMs % 1000) * 1000;
		r = select(0, nullptr, &wfds, &efds, &tv);
		if (r <= 0 || FD_ISSET(s, &efds) || !FD_ISSET(s, &wfds)) return false;
	}
	nonBlocking = 0;
	ioctlsocket(s, FIONBIO, &nonBlocking);
	return true;
}

void SetServerInfo(const std::wstring& text) {
	std::lock_guard<std::mutex> lock(g_App.infoMutex);
	g_App.serverInfo = text;
}

void ClearDisplayImage() {
	std::lock_guard<std::mutex> lock(g_App.imgMutex);
	g_App.displayImg.reset();
	g_App.displayW = 0;
	g_App.displayH = 0;
}

void ResetVideoQueue(bool dropUntilKey) {
	std::lock_guard<std::mutex> lock(g_App.vidMutex);
	g_App.vidQueue.clear();
	g_App.dropUntilKey = dropUntilKey;
}

void PushVideoPacket(std::shared_ptr<VideoPacket> p) {
	bool overflow = false;
	{
		std::lock_guard<std::mutex> lock(g_App.vidMutex);
		if (g_App.dropUntilKey.load()) {
			if (!p->key) return;           // 키프레임 이전의 프레임은 디코딩 불가 -> 버림
			g_App.dropUntilKey = false;
			g_App.vidQueue.clear();
		}
		g_App.vidQueue.push_back(std::move(p));
		if (g_App.vidQueue.size() > MAX_VIDEO_QUEUE) { // 이 PC의 디코딩이 너무 밀림 -> 건너뛰고 다음 키프레임부터
			g_App.vidQueue.clear();
			g_App.dropUntilKey = true;
			overflow = true;
		}
	}
	g_App.vidCv.notify_one();
	if (overflow) SendPacket(PKT_REQUEST_KEYFRAME);
}

void NetworkThreadFunc() {
	while (g_App.isRunning) {
		std::string serverIP = DiscoverServerIP();
		std::wstring how = L"자동 탐색";
		if (serverIP.empty()) {
			serverIP = ReadServerIpFile();
			how = L"server_ip.txt";
		}
		if (serverIP.empty()) {
			serverIP = "127.0.0.1";
			how = L"기본값";
		}
		if (!g_App.isRunning) break;

		SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (sock == INVALID_SOCKET) {
			std::this_thread::sleep_for(std::chrono::seconds(1));
			continue;
		}
		BOOL nodelay = TRUE;
		setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

		sockaddr_in srvAddr = {};
		srvAddr.sin_family = AF_INET;
		srvAddr.sin_port = htons(TCP_PORT);
		inet_pton(AF_INET, serverIP.c_str(), &srvAddr.sin_addr);

		std::wstring ipW(serverIP.begin(), serverIP.end());
		SetServerInfo(L"서버 주소: " + ipW + L" (" + how + L")");

		if (!ConnectWithTimeout(sock, srvAddr, 3000)) {
			closesocket(sock);
			PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);
			std::this_thread::sleep_for(std::chrono::seconds(1));
			continue;
		}
		if (!g_App.isRunning) { closesocket(sock); break; }

		g_App.tcpSock = sock;
		g_App.isConnected = true;
		g_App.shareState = STATE_IDLE;
		ResetVideoQueue(true);
		Log("Network: connected to %s", serverIP.c_str());
		PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);

		while (g_App.isRunning && g_App.isConnected) {
			PacketHeader hdr{};
			if (!RecvAll(sock, &hdr, sizeof(hdr))) break;
			if (hdr.magic != PACKET_MAGIC || hdr.payloadSize > 20u * 1024u * 1024u) break;

			std::vector<uint8_t> payload(hdr.payloadSize);
			if (hdr.payloadSize > 0 && !RecvAll(sock, payload.data(), hdr.payloadSize)) break;

			if (hdr.type == PKT_SHARE_GRANT) {
				g_App.forceKeyframe = false;
				g_App.shareState = STATE_HOSTING;
				g_App.captureGeneration++;
				PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);
			}
			else if (hdr.type == PKT_SHARE_DENY) {
				PostMessageW(g_App.hwnd, WM_APP_DENIED, 0, 0); // 메시지 박스는 UI 스레드에서
			}
			else if (hdr.type == PKT_STATE_IDLE) {
				g_App.shareState = STATE_IDLE;
				ResetVideoQueue(true);
				ClearDisplayImage();
				PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);
			}
			else if (hdr.type == PKT_STATE_WATCH) {
				ResetVideoQueue(true);
				g_App.shareState = STATE_WATCHING;
				PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);
			}
			else if (hdr.type == PKT_REQUEST_KEYFRAME) {
				if (g_App.shareState.load() == STATE_HOSTING) g_App.forceKeyframe = true;
			}
			else if (hdr.type == PKT_VIDEO_FRAME && payload.size() > sizeof(VideoFrameHeader)) {
				if (g_App.shareState.load() == STATE_WATCHING) {
					VideoFrameHeader vh;
					std::memcpy(&vh, payload.data(), sizeof(vh));
					auto pkt = std::make_shared<VideoPacket>();
					pkt->key = (vh.flags & 1) != 0;
					pkt->w = vh.width;
					pkt->h = vh.height;
					pkt->data.assign(payload.begin() + sizeof(VideoFrameHeader), payload.end());
					PushVideoPacket(std::move(pkt));
				}
			}
		}

		Log("Network: disconnected");
		g_App.isConnected = false;
		g_App.tcpSock = INVALID_SOCKET;
		closesocket(sock);
		g_App.shareState = STATE_IDLE;
		ResetVideoQueue(true);
		ClearDisplayImage();
		PostMessageW(g_App.hwnd, WM_APP_STATE, 0, 0);
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
}

// ------------------------------------------------------------------ 디코드 스레드 (시청자)
void DecodeThreadFunc() {
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	{
		H264Decoder decoder;
		bool decoderOk = false;
		int decW = 0, decH = 0;
		int shown = 0;

		while (g_App.isRunning) {
			std::shared_ptr<VideoPacket> pkt;
			bool isLastInQueue = false;
			{
				std::unique_lock<std::mutex> lock(g_App.vidMutex);
				g_App.vidCv.wait_for(lock, std::chrono::milliseconds(200),
					[] { return !g_App.vidQueue.empty() || !g_App.isRunning; });
				if (!g_App.isRunning) break;
				if (g_App.vidQueue.empty()) continue;
				pkt = g_App.vidQueue.front();
				g_App.vidQueue.pop_front();
				isLastInQueue = g_App.vidQueue.empty();
			}
			if (g_App.shareState.load() != STATE_WATCHING) continue;

			// 해상도가 바뀌었거나(발표 모니터 변경) 디코더가 없으면 키프레임에서 새로 만든다
			if (!decoderOk || pkt->w != decW || pkt->h != decH) {
				if (!pkt->key) continue;
				decoder.Shutdown();
				decoderOk = decoder.Init();
				decW = pkt->w;
				decH = pkt->h;
				if (!decoderOk) {
					std::this_thread::sleep_for(std::chrono::milliseconds(500));
					continue;
				}
			}

			std::shared_ptr<std::vector<uint8_t>> img;
			bool got = false;
			// 밀려 있을 때는 마지막 프레임만 변환/표시 (나머지는 디코더만 진행시켜 따라잡는다)
			if (!decoder.Decode(pkt->data.data(), pkt->data.size(), pkt->w, pkt->h, isLastInQueue, img, got)) {
				Log("Decode thread: decode failed -> reset decoder and ask for keyframe");
				decoderOk = false;
				ResetVideoQueue(true);
				SendPacket(PKT_REQUEST_KEYFRAME);
				continue;
			}
			if (got && g_App.shareState.load() == STATE_WATCHING) {
				{
					std::lock_guard<std::mutex> lock(g_App.imgMutex);
					g_App.displayImg = img;
					g_App.displayW = pkt->w;
					g_App.displayH = pkt->h;
				}
				if (++shown <= 3) Log("Decode thread: first image #%d shown (%dx%d)", shown, pkt->w, pkt->h);
				PostMessageW(g_App.hwnd, WM_APP_FRAME, 0, 0);
			}
		}
		decoder.Shutdown();
	}
	CoUninitialize();
}

// ------------------------------------------------------------------ 모니터 선택 메뉴
void ShowMonitorPopupMenu(HWND hwnd, HWND anchorBtn, bool isChanging) {
	EnumerateDxgiMonitors();
	std::vector<MonitorInfoItem> mons = GetMonitorsCopy();
	if (mons.empty()) {
		MessageBoxW(hwnd, L"연결된 모니터를 찾을 수 없습니다.", L"오류", MB_OK | MB_ICONERROR);
		return;
	}

	HMENU hMenu = CreatePopupMenu();
	const int currentIdx = g_App.activeMonitorIdx.load();
	for (size_t i = 0; i < mons.size(); ++i) {
		UINT flags = MF_STRING;
		if (isChanging && static_cast<int>(i) == currentIdx) flags |= MF_CHECKED;
		AppendMenuW(hMenu, flags, static_cast<UINT_PTR>(ID_MENU_MON_BASE) + i, mons[i].name.c_str());
	}

	RECT btnRect;
	GetWindowRect(anchorBtn, &btnRect);
	SetForegroundWindow(hwnd);
	int cmd = static_cast<int>(TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
		btnRect.left, btnRect.bottom, 0, hwnd, nullptr));
	DestroyMenu(hMenu);

	if (cmd >= ID_MENU_MON_BASE && cmd < ID_MENU_MON_BASE + static_cast<int>(mons.size())) {
		int selectedIdx = cmd - ID_MENU_MON_BASE;
		g_App.activeMonitorIdx = selectedIdx;
		if (isChanging && g_App.shareState.load() == STATE_HOSTING) {
			g_App.captureGeneration++; // 캡처 스레드가 새 모니터로 다시 시작
			UpdateUIForState();
		}
		else {
			SendPacket(PKT_START_SHARE);
		}
	}
}

// ------------------------------------------------------------------ 렌더링
void RenderWindow(HWND hwnd, HDC hdc) {
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int winW = rc.right - rc.left;
	const int winH = rc.bottom - rc.top;
	if (winW <= 0 || winH <= 0) return;

	HDC memDC = CreateCompatibleDC(hdc);
	HBITMAP memBmp = CreateCompatibleBitmap(hdc, winW, winH);
	HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

	HBRUSH bgBrush = CreateSolidBrush(RGB(24, 24, 28));
	FillRect(memDC, &rc, bgBrush);
	DeleteObject(bgBrush);

	const ShareState st = g_App.shareState.load();
	const int topOffset = (st == STATE_WATCHING) ? 0 : TOOLBAR_HEIGHT;
	if (topOffset > 0) {
		RECT barRect = { 0, 0, winW, TOOLBAR_HEIGHT };
		HBRUSH barBrush = CreateSolidBrush(RGB(38, 40, 46));
		FillRect(memDC, &barRect, barBrush);
		DeleteObject(barBrush);
	}

	const int viewW = winW;
	const int viewH = std::max(1, winH - topOffset);

	ImagePtr img;
	int imgW = 0, imgH = 0;
	{
		std::lock_guard<std::mutex> lock(g_App.imgMutex);
		if (g_App.displayImg && g_App.displayW > 0 && g_App.displayH > 0) {
			img = g_App.displayImg; // 포인터만 복사 (이미지 복사 없음)
			imgW = g_App.displayW;
			imgH = g_App.displayH;
		}
	}

	SetBkMode(memDC, TRANSPARENT);
	HFONT hFont = CreateFontW(18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
		HANGUL_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"맑은 고딕");
	HGDIOBJ oldFont = SelectObject(memDC, hFont);

	if (img && st != STATE_IDLE) {
		const double scale = std::min(static_cast<double>(viewW) / imgW, static_cast<double>(viewH) / imgH);
		const int dstW = std::max(1, static_cast<int>(imgW * scale));
		const int dstH = std::max(1, static_cast<int>(imgH * scale));
		const int dstX = (viewW - dstW) / 2;
		const int dstY = topOffset + (viewH - dstH) / 2;

		BITMAPINFO bmi = {};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = imgW;
		bmi.bmiHeader.biHeight = -imgH;
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		// 축소할 때만 고품질(HALFTONE) 사용: 글자가 또렷하고, 등배일 때는 빠르게
		SetStretchBltMode(memDC, scale < 0.999 ? HALFTONE : COLORONCOLOR);
		SetBrushOrgEx(memDC, 0, 0, nullptr);
		StretchDIBits(memDC, dstX, dstY, dstW, dstH,
			0, 0, imgW, imgH, img->data(), &bmi, DIB_RGB_COLORS, SRCCOPY);

		if (st == STATE_HOSTING) {
			RECT bannerRect = { 0, topOffset, winW, topOffset + 42 };
			HBRUSH bannerBrush = CreateSolidBrush(RGB(18, 65, 115));
			FillRect(memDC, &bannerRect, bannerBrush);
			DeleteObject(bannerBrush);

			std::wstring guide = L"● 현재 [" + GetMonitorLabel(g_App.activeMonitorIdx.load()) +
				L"] 화면을 공유 중입니다. (아래는 공유 시작 시점의 스냅샷입니다)";
			SetTextColor(memDC, RGB(240, 248, 255));
			DrawTextW(memDC, guide.c_str(), -1, &bannerRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		}
	}
	else {
		RECT textRect = { 20, topOffset, winW - 20, winH };
		SetTextColor(memDC, RGB(190, 195, 205));

		std::wstring info;
		{
			std::lock_guard<std::mutex> lock(g_App.infoMutex);
			info = g_App.serverInfo;
		}
		std::wstring msg = g_App.isConnected
			? L"서버에 연결되었습니다.\n상단의 [화면 공유] 버튼을 눌러 공유할 모니터를 선택하거나, 다른 발표자의 공유를 기다려 주세요."
			: L"실습실 화면 공유 서버를 찾는 중입니다...\n(서버 프로그램이 실행 중인지 확인해 주세요. 자동 탐색이 안 되면 Client.exe 옆에 server_ip.txt 를 만들고 서버 IP를 적어 주세요.)";
		if (!info.empty()) msg += L"\n\n" + info;
		DrawTextW(memDC, msg.c_str(), -1, &textRect, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
	}

	SelectObject(memDC, oldFont);
	DeleteObject(hFont);

	BitBlt(hdc, 0, 0, winW, winH, memDC, 0, 0, SRCCOPY);
	SelectObject(memDC, oldBmp);
	DeleteObject(memBmp);
	DeleteDC(memDC);
}

// ------------------------------------------------------------------ 윈도우 프로시저
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	switch (msg) {
	case WM_CREATE: {
		HFONT btnFont = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
			HANGUL_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"맑은 고딕");

		g_App.btnShare = CreateWindowW(L"BUTTON", L"화면 공유 ▼",
			WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 10, 6, 130, 28,
			hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_SHARE)), nullptr, nullptr);
		g_App.btnChangeMon = CreateWindowW(L"BUTTON", L"모니터 변경 ▼",
			WS_CHILD | BS_PUSHBUTTON, 10, 6, 135, 28,
			hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_CHANGE_MON)), nullptr, nullptr);
		g_App.btnStop = CreateWindowW(L"BUTTON", L"공유 중지",
			WS_CHILD | BS_PUSHBUTTON, 155, 6, 110, 28,
			hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_STOP)), nullptr, nullptr);

		SendMessageW(g_App.btnShare, WM_SETFONT, reinterpret_cast<WPARAM>(btnFont), TRUE);
		SendMessageW(g_App.btnChangeMon, WM_SETFONT, reinterpret_cast<WPARAM>(btnFont), TRUE);
		SendMessageW(g_App.btnStop, WM_SETFONT, reinterpret_cast<WPARAM>(btnFont), TRUE);

		g_App.hwnd = hwnd;
		EnumerateDxgiMonitors();
		UpdateUIForState();
		return 0;
	}
	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		if (id == ID_BTN_SHARE) {
			if (!g_App.isConnected) {
				MessageBoxW(hwnd, L"아직 서버에 연결되지 않았습니다.", L"알림", MB_OK | MB_ICONINFORMATION);
			}
			else {
				ShowMonitorPopupMenu(hwnd, g_App.btnShare, false);
			}
		}
		else if (id == ID_BTN_CHANGE_MON) {
			ShowMonitorPopupMenu(hwnd, g_App.btnChangeMon, true);
		}
		else if (id == ID_BTN_STOP) {
			SendPacket(PKT_STOP_SHARE);
		}
		SetFocus(hwnd);
		return 0;
	}
	case WM_KEYDOWN:
		if (wParam == VK_F11) {
			ToggleFullscreen(hwnd);
		}
		else if (wParam == VK_ESCAPE && g_App.isFullscreen) {
			ToggleFullscreen(hwnd);
		}
		return 0;
	case WM_LBUTTONDOWN:
		SetFocus(hwnd);
		return 0;
	case WM_LBUTTONDBLCLK:
		if (g_App.shareState.load() == STATE_WATCHING) {
			ToggleFullscreen(hwnd);
		}
		return 0;
	case WM_SIZE:
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_ERASEBKGND:
		return 1; // 깜빡임 방지 (WM_PAINT 에서 전체를 그린다)
	case WM_APP_FRAME:
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_APP_STATE:
		UpdateUIForState();
		return 0;
	case WM_APP_DENIED:
		MessageBoxW(hwnd, L"이미 다른 사용자가 화면을 공유 중입니다.", L"알림", MB_OK | MB_ICONINFORMATION);
		return 0;
	case WM_APP_CAPFAIL:
		MessageBoxW(hwnd,
			L"화면 캡처를 시작하지 못해 공유를 취소했습니다.\n"
			L"(다른 화면 녹화/공유 프로그램이 실행 중이거나, 원격 데스크톱/보안 화면에서는 캡처가 안 될 수 있습니다.\n"
			L"H.264 인코더 문제일 수도 있습니다. 자세한 원인: %TEMP%\\LabCastClient.log)",
			L"화면 공유 실패", MB_OK | MB_ICONWARNING);
		return 0;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RenderWindow(hwnd, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_DESTROY: {
		g_App.isRunning = false;
		SOCKET s = g_App.tcpSock.load();
		if (s != INVALID_SOCKET) shutdown(s, SD_BOTH); // 소켓 정리는 네트워크 스레드가 한다 (recv 를 깨움)
		g_App.vidCv.notify_all();
		PostQuitMessage(0);
		return 0;
	}
	default:
		return DefWindowProcW(hwnd, msg, wParam, lParam);
	}
}

// ------------------------------------------------------------------ 진입점
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
	// DPI 배율(125%, 150% 등)과 상관없이 실제 픽셀 좌표를 쓰도록 설정 (캡처/커서 좌표 일치)
	if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
		SetProcessDPIAware();
	}

	WSADATA wsaData;
	WSAStartup(MAKEWORD(2, 2), &wsaData);

	HRESULT mfHr = MFStartup(MF_VERSION);
	Log("==== LabCast Client v2 start (MFStartup hr=0x%08X) ====", static_cast<unsigned>(mfHr));

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.lpszClassName = L"LabCastClientV2Class";
	RegisterClassExW(&wc);

	HWND hwnd = CreateWindowExW(
		0, L"LabCastClientV2Class", L"실습실 화면 공유",
		WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT, 1024, 640,
		nullptr, nullptr, hInstance, nullptr);
	if (!hwnd) {
		MFShutdown();
		WSACleanup();
		return 1;
	}
	g_App.hwnd = hwnd;

	ShowWindow(hwnd, nCmdShow);
	UpdateWindow(hwnd);

	std::thread netThread(NetworkThreadFunc);
	std::thread capThread(CaptureThreadFunc);
	std::thread decThread(DecodeThreadFunc);

	MSG msg;
	while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	g_App.isRunning = false;
	g_App.vidCv.notify_all();
	if (netThread.joinable()) netThread.join();
	if (capThread.joinable()) capThread.join();
	if (decThread.joinable()) decThread.join();
	MFShutdown();
	WSACleanup();
	return static_cast<int>(msg.wParam);
}

// 프로젝트가 "콘솔" 서브시스템으로 만들어져 있어도 링크 오류 없이 빌드되도록 하는 보조 진입점
// (이 경우 검은 콘솔 창이 같이 뜬다. 링커 > 시스템 > SubSystem 을 Windows 로 바꾸면 사라진다.)
int main() {
	return WinMain(GetModuleHandleW(nullptr), nullptr, GetCommandLineA(), SW_SHOWDEFAULT);
}