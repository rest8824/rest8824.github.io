// LabCast Server v2 - main.cpp
// 실습실 화면 공유 중계 서버 (H.264 영상 스트림 중계)
//
// 빌드: Visual Studio 2022, 구성 Release / x64, 추가 라이브러리 필요 없음.
// 포트: TCP 9520 (영상/제어), UDP 9521 (서버 자동 탐색)   ※ v1(9500/9501)과 동시에 켜도 충돌하지 않음
//
// 동작 요약
//  - 발표자 1명이 H.264 프레임을 보내면, 서버는 내용을 해석하지 않고 시청자에게 그대로 중계
//  - 서버는 "마지막 키프레임부터 지금까지의 프레임(GOP)"을 보관 -> 늦게 접속한 PC도 즉시 현재 화면 표시
//  - 시청자마다 송신 큐/스레드가 따로 있어서 느린 PC 한 대가 다른 PC나 발표자를 막지 않음
//  - 어떤 시청자가 너무 밀리면 그 PC만 큐를 비우고, 발표자에게 키프레임을 요청해 다음 키프레임부터 이어서 받게 함

#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

constexpr uint16_t TCP_PORT = 9520;
constexpr uint16_t UDP_DISCOVERY_PORT = 9521;
constexpr uint32_t PACKET_MAGIC = 0x4C434132; // "LCA2"
constexpr uint32_t MAX_PAYLOAD = 20u * 1024u * 1024u;

constexpr size_t MAX_QUEUE_BYTES = 12u * 1024u * 1024u; // 시청자 1명당 송신 대기 한도
constexpr size_t MAX_QUEUE_FRAMES = 150;
constexpr size_t MAX_GOP_BYTES = 48u * 1024u * 1024u;   // 늦은 접속자용 캐시 한도

enum PacketType : uint8_t {
	PKT_START_SHARE = 1,
	PKT_STOP_SHARE = 2,
	PKT_SHARE_GRANT = 3,
	PKT_SHARE_DENY = 4,
	PKT_STATE_IDLE = 5,
	PKT_STATE_WATCH = 6,
	PKT_VIDEO_FRAME = 7, // payload: VideoFrameHeader + H.264(Annex B)
	PKT_PING = 8,
	PKT_REQUEST_KEYFRAME = 9  // 시청자 -> 서버 -> 발표자: 키프레임을 새로 만들어 달라
};

#pragma pack(push, 1)
struct PacketHeader {
	uint32_t magic;
	uint8_t  type;
	uint32_t payloadSize;
};
struct VideoFrameHeader {
	uint8_t  flags;  // bit0 = 키프레임
	uint16_t width;
	uint16_t height;
};
#pragma pack(pop)

using FramePtr = std::shared_ptr<const std::vector<uint8_t>>;

struct ClientSession {
	SOCKET sock;
	std::string ip;
	std::atomic<bool> alive{ true };

	std::mutex qMtx;
	std::condition_variable qCv;
	std::deque<uint8_t> ctrlQueue;      // 제어 패킷 (항상 먼저, 순서대로)
	std::deque<FramePtr> videoQueue;    // 영상 프레임 (순서 유지, 너무 밀리면 통째로 비움)
	size_t queuedBytes = 0;
	bool needKey = true;                // true 이면 다음 키프레임이 올 때까지 프레임을 받지 않음

	ClientSession(SOCKET s, const std::string& addr) : sock(s), ip(addr) {}
};
using SessionPtr = std::shared_ptr<ClientSession>;

struct CachedFrame {
	FramePtr data;
	bool key;
};

// 전역 상태 (g_stateMtx 로 보호)
std::mutex g_stateMtx;
std::vector<SessionPtr> g_clients;
SessionPtr g_currentPresenter;
std::deque<CachedFrame> g_gop;
size_t g_gopBytes = 0;
bool g_gopValid = false;
std::chrono::steady_clock::time_point g_lastKeyRequest;

// ---------------------------------------------------------------- 콘솔 출력 (소스 인코딩/콘솔 코드페이지와 무관하게 한글 출력)
std::mutex g_printMtx;
void Print(const std::wstring& s) {
	std::lock_guard<std::mutex> lk(g_printMtx);
	HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD mode = 0;
	if (h != INVALID_HANDLE_VALUE && h != nullptr && GetConsoleMode(h, &mode)) {
		DWORD written = 0;
		WriteConsoleW(h, s.c_str(), static_cast<DWORD>(s.size()), &written, nullptr);
	}
	else {
		OutputDebugStringW(s.c_str());
	}
}
std::wstring ToW(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// ---------------------------------------------------------------- 소켓 유틸
bool RecvExact(SOCKET s, void* buf, size_t len) {
	char* p = static_cast<char*>(buf);
	size_t got = 0;
	while (got < len) {
		int r = recv(s, p + got, static_cast<int>(len - got), 0);
		if (r <= 0) return false;
		got += static_cast<size_t>(r);
	}
	return true;
}

bool SendExact(SOCKET s, const void* buf, size_t len) {
	const char* p = static_cast<const char*>(buf);
	size_t sent = 0;
	while (sent < len) {
		int r = send(s, p + sent, static_cast<int>(len - sent), 0);
		if (r <= 0) return false;
		sent += static_cast<size_t>(r);
	}
	return true;
}

bool SendRaw(SOCKET s, uint8_t type, const void* data, uint32_t size) {
	PacketHeader hdr{ PACKET_MAGIC, type, size };
	if (!SendExact(s, &hdr, sizeof(hdr))) return false;
	if (size > 0 && data) return SendExact(s, data, size);
	return true;
}

void EnableKeepAlive(SOCKET s) {
	BOOL on = TRUE;
	setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof(on));
	tcp_keepalive ka{};
	ka.onoff = 1;
	ka.keepalivetime = 10000;
	ka.keepaliveinterval = 3000;
	DWORD bytes = 0;
	WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), nullptr, 0, &bytes, nullptr, nullptr);
}

// ---------------------------------------------------------------- 세션 송신 큐
void KillClient(const SessionPtr& c) {
	{
		std::lock_guard<std::mutex> lk(c->qMtx);
		c->alive = false;
	}
	shutdown(c->sock, SD_BOTH);
	c->qCv.notify_all();
}

// 아래 Enqueue* 함수들은 g_stateMtx 를 잡은 상태에서 호출한다 (큐에 넣기만 하므로 블록되지 않음).
void EnqueueControl(const SessionPtr& c, uint8_t type) {
	{
		std::lock_guard<std::mutex> lk(c->qMtx);
		if (!c->alive) return;
		if (type == PKT_STATE_IDLE || type == PKT_STATE_WATCH) {
			c->videoQueue.clear();
			c->queuedBytes = 0;
			c->needKey = (type == PKT_STATE_WATCH);
		}
		c->ctrlQueue.push_back(type);
	}
	c->qCv.notify_one();
}

// 반환값 true = 이 시청자가 너무 밀려서 큐를 비웠다(= 발표자에게 키프레임 요청 필요)
bool EnqueueVideo(const SessionPtr& c, const FramePtr& frame, bool isKey) {
	bool overflow = false;
	{
		std::lock_guard<std::mutex> lk(c->qMtx);
		if (!c->alive) return false;
		if (c->needKey) {
			if (!isKey) return false; // 키프레임 전의 P프레임은 디코딩할 수 없으므로 버림
			c->needKey = false;
			c->videoQueue.clear();
			c->queuedBytes = 0;
		}
		c->videoQueue.push_back(frame);
		c->queuedBytes += frame->size();
		if (c->queuedBytes > MAX_QUEUE_BYTES || c->videoQueue.size() > MAX_QUEUE_FRAMES) {
			c->videoQueue.clear();
			c->queuedBytes = 0;
			c->needKey = true;
			overflow = true;
		}
	}
	c->qCv.notify_one();
	return overflow;
}

// g_stateMtx 보유 상태에서 호출. 너무 자주 요청하지 않도록 0.5초 간격 제한.
void RequestKeyframeLocked() {
	if (!g_currentPresenter) return;
	auto now = std::chrono::steady_clock::now();
	if (now - g_lastKeyRequest < std::chrono::milliseconds(500)) return;
	g_lastKeyRequest = now;
	EnqueueControl(g_currentPresenter, PKT_REQUEST_KEYFRAME);
}

void SenderLoop(SessionPtr c) {
	while (c->alive) {
		uint8_t ctrl = 0;
		FramePtr frame;
		{
			std::unique_lock<std::mutex> lk(c->qMtx);
			c->qCv.wait(lk, [&] { return !c->alive || !c->ctrlQueue.empty() || !c->videoQueue.empty(); });
			if (!c->alive) break;
			if (!c->ctrlQueue.empty()) {
				ctrl = c->ctrlQueue.front();
				c->ctrlQueue.pop_front();
			}
			else {
				frame = c->videoQueue.front();
				c->videoQueue.pop_front();
				c->queuedBytes -= frame->size();
			}
		}

		bool ok = true;
		if (ctrl != 0) ok = SendRaw(c->sock, ctrl, nullptr, 0);
		else if (frame) ok = SendRaw(c->sock, PKT_VIDEO_FRAME, frame->data(), static_cast<uint32_t>(frame->size()));

		if (!ok) {
			KillClient(c);
			break;
		}
	}
}

// ---------------------------------------------------------------- 공유 잠금 해제
void ResetGop() {
	g_gop.clear();
	g_gopBytes = 0;
	g_gopValid = false;
}

void ReleasePresenterLock(const SessionPtr& who) {
	std::lock_guard<std::mutex> lk(g_stateMtx);
	if (g_currentPresenter != who) return;
	Print(L"[공유 종료] 발표자(" + ToW(who->ip) + L") 공유 해제 -> 전체 대기 전환\n");
	g_currentPresenter.reset();
	ResetGop();
	for (auto& c : g_clients) EnqueueControl(c, PKT_STATE_IDLE);
}

// ---------------------------------------------------------------- UDP 자동 탐색
void UdpDiscoveryThread() {
	SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (udp == INVALID_SOCKET) return;

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(UDP_DISCOVERY_PORT);
	if (bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
		Print(L"[오류] UDP 탐색 포트 바인딩 실패\n");
		closesocket(udp);
		return;
	}

	char buf[128];
	while (true) {
		sockaddr_in from{};
		int fromLen = sizeof(from);
		int r = recvfrom(udp, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
		if (r <= 0) continue;
		buf[r] = '\0';
		if (std::string(buf) == "DISCOVER_LABCAST_V2") {
			const char* reply = "LABCAST_SERVER_V2";
			sendto(udp, reply, static_cast<int>(std::strlen(reply)), 0,
				reinterpret_cast<sockaddr*>(&from), fromLen);
		}
	}
}

// ---------------------------------------------------------------- 클라이언트 처리
void HandleClient(SessionPtr client) {
	Print(L"[접속] " + ToW(client->ip) + L"\n");
	std::thread sender(SenderLoop, client);

	// 현재 공유 상태 동기화 + 목록 등록 (늦게 접속한 PC도 즉시 현재 화면을 받는다)
	{
		std::lock_guard<std::mutex> lk(g_stateMtx);
		if (g_currentPresenter) {
			EnqueueControl(client, PKT_STATE_WATCH);
			if (g_gopValid) {
				for (auto& f : g_gop) EnqueueVideo(client, f.data, f.key);
			}
			else {
				RequestKeyframeLocked();
			}
		}
		else {
			EnqueueControl(client, PKT_STATE_IDLE);
		}
		g_clients.push_back(client);
	}

	while (client->alive) {
		PacketHeader hdr{};
		if (!RecvExact(client->sock, &hdr, sizeof(hdr))) break;
		if (hdr.magic != PACKET_MAGIC || hdr.payloadSize > MAX_PAYLOAD) break;

		std::vector<uint8_t> payload(hdr.payloadSize);
		if (hdr.payloadSize > 0 && !RecvExact(client->sock, payload.data(), hdr.payloadSize)) break;

		switch (hdr.type) {
		case PKT_START_SHARE: {
			std::lock_guard<std::mutex> lk(g_stateMtx);
			if (g_currentPresenter == nullptr) {
				g_currentPresenter = client;
				ResetGop();
				Print(L"[공유 시작] 발표자: " + ToW(client->ip) + L"\n");
				EnqueueControl(client, PKT_SHARE_GRANT);
				for (auto& c : g_clients)
					if (c != client) EnqueueControl(c, PKT_STATE_WATCH);
			}
			else if (g_currentPresenter != client) {
				EnqueueControl(client, PKT_SHARE_DENY);
			}
			break;
		}
		case PKT_STOP_SHARE:
			ReleasePresenterLock(client);
			break;

		case PKT_REQUEST_KEYFRAME: {
			std::lock_guard<std::mutex> lk(g_stateMtx);
			if (g_currentPresenter != client) RequestKeyframeLocked();
			break;
		}
		case PKT_VIDEO_FRAME: {
			if (payload.size() <= sizeof(VideoFrameHeader)) break;
			const bool isKey = (payload[0] & 1) != 0;
			FramePtr frame = std::make_shared<const std::vector<uint8_t>>(std::move(payload));

			std::lock_guard<std::mutex> lk(g_stateMtx);
			if (g_currentPresenter != client) break; // 권한 없는 프레임 무시

			if (isKey) {
				g_gop.clear();
				g_gopBytes = 0;
				g_gopValid = true;
			}
			if (g_gopValid) {
				g_gop.push_back(CachedFrame{ frame, isKey });
				g_gopBytes += frame->size();
				if (g_gopBytes > MAX_GOP_BYTES) ResetGop(); // 너무 길어지면 폐기 (다음 키프레임부터 다시 캐시)
			}

			bool needRequest = false;
			for (auto& c : g_clients)
				if (c != client && EnqueueVideo(c, frame, isKey)) needRequest = true;
			if (needRequest) RequestKeyframeLocked();
			break;
		}
		case PKT_PING:
		default:
			break;
		}
	}

	KillClient(client);
	ReleasePresenterLock(client);
	{
		std::lock_guard<std::mutex> lk(g_stateMtx);
		g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), client), g_clients.end());
	}
	sender.join();
	closesocket(client->sock);
	Print(L"[종료] " + ToW(client->ip) + L"\n");
}

void PrintLocalIPs() {
	char host[256] = {};
	if (gethostname(host, sizeof(host)) != 0) return;
	addrinfo hints{};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* res = nullptr;
	if (getaddrinfo(host, nullptr, &hints, &res) != 0) return;
	for (addrinfo* p = res; p; p = p->ai_next) {
		char ip[INET_ADDRSTRLEN] = {};
		inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr, ip, sizeof(ip));
		Print(L"   - 이 PC의 IP: " + ToW(ip) + L"\n");
	}
	freeaddrinfo(res);
}

int main() {
	WSADATA wsa{};
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		Print(L"WSAStartup 실패\n");
		return 1;
	}

	Print(L"========================================================\n");
	Print(L"   LabCast 서버 v2 (H.264 화면 공유 중계)\n");
	Print(L"   - TCP 포트: " + std::to_wstring(TCP_PORT) + L" | UDP 자동탐색 포트: " + std::to_wstring(UDP_DISCOVERY_PORT) + L"\n");
	Print(L"   - Windows 방화벽 창이 뜨면 [액세스 허용]을 눌러주세요.\n");
	PrintLocalIPs();
	Print(L"========================================================\n\n");

	std::thread(UdpDiscoveryThread).detach();

	SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (listenSock == INVALID_SOCKET) {
		Print(L"소켓 생성 실패\n");
		WSACleanup();
		return 1;
	}

	BOOL excl = TRUE;
	setsockopt(listenSock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));

	sockaddr_in serverAddr{};
	serverAddr.sin_family = AF_INET;
	serverAddr.sin_addr.s_addr = INADDR_ANY;
	serverAddr.sin_port = htons(TCP_PORT);
	if (bind(listenSock, reinterpret_cast<sockaddr*>(&serverAddr), sizeof(serverAddr)) == SOCKET_ERROR) {
		Print(L"[오류] TCP 포트 바인딩 실패 (이미 서버가 켜져 있는지 확인하세요)\n");
		closesocket(listenSock);
		WSACleanup();
		return 1;
	}
	if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
		Print(L"listen 실패\n");
		closesocket(listenSock);
		WSACleanup();
		return 1;
	}

	Print(L"[대기 중] 클라이언트 접속을 기다립니다...\n");

	while (true) {
		sockaddr_in clientAddr{};
		int addrLen = sizeof(clientAddr);
		SOCKET s = accept(listenSock, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
		if (s == INVALID_SOCKET) continue;

		BOOL nodelay = TRUE;
		setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
		DWORD sndTimeout = 10000;
		setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTimeout), sizeof(sndTimeout));
		EnableKeepAlive(s);

		char ipStr[INET_ADDRSTRLEN] = {};
		inet_ntop(AF_INET, &clientAddr.sin_addr, ipStr, sizeof(ipStr));

		auto session = std::make_shared<ClientSession>(s, ipStr);
		std::thread(HandleClient, session).detach();
	}

	closesocket(listenSock);
	WSACleanup();
	return 0;
}
