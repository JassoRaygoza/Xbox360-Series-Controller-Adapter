#include <xtl.h>
#include <time.h>
#include <string>
#include <vector>
#include <stdio.h>
#include <sstream>
#include <fstream>
#include <xkelib.h>
#include "Detours.h"
#include "WirelessCore.h"
#include "GuideMenuShortcut.h"
#include "GuideButtonPulse.h"
#include <winsockx.h>
#include <sys/stat.h>
#pragma comment(lib, "xnet.lib")

// internal hard disk
#define MOUNT_HDD "Hdd:"
#define DEVICE_HARDISK0_PART1 "\\Device\\Harddisk0\\Partition1"
// usb memory stick
#define MOUNT_USB "Usb:"
#define MOUNT_USB0 "Usb0:"
#define DEVICE_USB0 "\\Device\\Mass0"    
#define MOUNT_USB1 "Usb1:"
#define DEVICE_USB1 "\\Device\\Mass1"
#define MOUNT_USB2 "Usb2:"
#define DEVICE_USB2 "\\Device\\Mass2"
// internal slim trinity mu
#define MOUNT_INTMU "IntMu:"
#define DEVICE_INTMEM "\\Device\\BuiltInMuUsb\\Storage"
// CD / DVD 
#define MOUNT_DVD "Dvd:"
#define DEVICE_CDROM0 "\\Device\\Cdrom0"
// Nand Flash
#define MOUNT_FLASH "Flash:"
#define DEVICE_NAND_FLASH "\\Device\\Flash"
// DEVKIT folder on Hdd
#define MOUNT_DEVKIT "DEVKIT:"
#define DEVICE_DEVKIT "\\Device\\Harddisk0\\Partition1\\DEVKIT"
// Games folder on Hdd
#define MOUNT_HDDGAMES "HddGames:"
#define DEVICE_HDDGAMES "\\Device\\Harddisk0\\Partition1\\Games"
// Apps folder on Hdd
#define MOUNT_HDDAPPS "HddApps:"
#define DEVICE_HDDAPPS "\\Device\\Harddisk0\\Partition1\\Apps"
// Network share using connectx
#define DEVICE_NETSHARE "Netshare:"
#define DEVICE_SMB "\\Network\\Smb"
// internal corona 4g mu
#define MOUNT_MMCMU "MmcMu:"
#define DEVICE_MMCMU "\\Device\\BuiltInMuMmc\\Storage"
// big block NAND mu
#define MOUNT_FLASHMU "FlashMu:"
#define DEVICE_FLASHMU "\\Device\\BuiltInMuSfc"
// memory unit
#define MOUNT_MU "Mu:"
#define DEVICE_MEMORY_UNIT0 "\\Device\\Mu0"
#define MOUNT_MU1 "Mu1:"
#define DEVICE_MEMORY_UNIT1 "\\Device\\Mu1"    
// USB memory unit
#define MOUNT_USBMU0 "UsbMu0:"
#define DEVICE_USBMU0 "\\Device\\Mass0PartitionFile\\Storage"
#define MOUNT_USBMU1 "UsbMu1:"
#define DEVICE_USBMU1 "\\Device\\Mass1PartitionFile\\Storage"
#define MOUNT_USBMU2 "UsbMu2:"
#define DEVICE_USBMU2 "\\Device\\Mass2PartitionFile\\Storage"

PLDR_DATA_TABLE_ENTRY pDataTable = nullptr;
char pluginPath[MAX_PATH];
char ip[64] = "192.168.1.1";
int port = 3000;
bool gotIp = false;
static bool configMountOwned = false;
static const char configMountName[] = "\\System??\\Wi360Cfg:";

Detour XamInputGetStateDetour;
Detour XamInputGetCapabilitiesDetour;
Detour XamInactivityDetectRecentActivityDetour;
Detour XamInputSetStateDetour;

// Hooks publish bounded state only; the connection worker owns its socket.
Wireless::Store controllerStore;
Wireless::GuideButtonPulse guideButtonPulse;
volatile int32_t vibrationState[4] = {0,0,0,0};
volatile LONG packetNumbers[4] = {0,0,0,0};

uint16_t swap_endianness_16(uint16_t val) {
	return (val >> 8) | (val << 8);
}

BOOL IsTrayOpen() {
	BYTE Input[0x10] = { 0 }, Output[0x10] = { 0 };
	Input[0] = 0xA;
	HalSendSMCMessage(Input, Output);
	return (Output[1] == 0x60);
}

enum ControllerStatus {
	INACTIVE,
	ACTIVE,
};

#pragma pack(push, 1)
struct Report {
	uint8_t reportId;
};

struct ButtonsReport : Report {
	uint8_t x;
	uint8_t y;
	uint8_t z;
	uint8_t rz;
	uint8_t triangle : 1;
	uint8_t circle : 1;
	uint8_t cross : 1;
	uint8_t square : 1;
	uint8_t hat_switch : 4;
	uint8_t r3 : 1;
	uint8_t l3 : 1;
	uint8_t options : 1;
	uint8_t share : 1;
	uint8_t r2 : 1;
	uint8_t l2 : 1;
	uint8_t r1 : 1;
	uint8_t l1 : 1;
	uint8_t : 6;
	uint8_t touchpad : 1;
	uint8_t ps : 1;
	uint8_t rx;
	uint8_t ry;
	uint8_t vendor_defined;
};
#pragma pack(pop)

typedef struct _XINPUT_VIBRATIONEX
{
	WORD                                wLeftMotorSpeed;
	WORD                                wRightMotorSpeed;
} XINPUT_VIBRATION_EX, *PXINPUT_VIBRATION_EX;

typedef struct _XINPUT_CAPABILITIESEX
{
	BYTE                                Type;
	BYTE                                SubType;
	WORD                                Flags;
	XINPUT_GAMEPAD                      Gamepad;
	XINPUT_VIBRATION                    Vibration;
	DWORD unk1;
	DWORD unk2;
	DWORD unk3;
} XINPUT_CAPABILITIES_EX, *PXINPUT_CAPABILITIES_EX;

typedef int(*xam_user_bind_device_callback_func_t)(unsigned int controllerId, unsigned int context, unsigned __int8 category, bool disconnect, unsigned __int8* userIndex);
typedef void(*mm_free_physical_memory_func_t)(DWORD type, DWORD address);

xam_user_bind_device_callback_func_t XamUserBindDeviceCallback = nullptr;
mm_free_physical_memory_func_t MmFreePhysicalMemory = nullptr;

DWORD* XampInputRoutedToSysapp = nullptr;

volatile int32_t g_ClientThreadRunning = 1;
bool ClientRunning() { return Wireless::Load(&g_ClientThreadRunning) != 0; }

bool FindController(DWORD user, Wireless::Snapshot& snapshot, int& slot) {
    if (user >= 4) return false;
    for (int i = 0; i < 4; ++i) {
        Wireless::Snapshot next;
        if (controllerStore.Read(i, next) && next.active && next.user == user) {
            snapshot = next; slot = i; return true;
        }
    }
    return false;
}

// Only the network worker binds devices and publishes controller reports.
void RemoveDevice(int slot) {
    if (slot < 0 || slot >= 4) return;
    Wireless::Snapshot previous;
    bool active = controllerStore.Read(slot, previous) && previous.active;
    guideButtonPulse.Reset(slot);
    controllerStore.Publish(slot, 0, NULL, false);
    if (active && previous.user < 4) Wireless::Save(&vibrationState[previous.user], 0);
    if (active) XamUserBindDeviceCallback(0xa7553952 + slot, 0x10000005 + slot, 0, true, 0);
}

static bool PublishReport(unsigned slot, unsigned user, const unsigned char* report) {
    if (!controllerStore.Publish(slot, user, report, true)) return false;
    ButtonsReport buttons;
    memcpy(&buttons, report, sizeof(buttons));
    Wireless::Snapshot published;
    if (controllerStore.Read(slot, published))
        guideButtonPulse.Report(slot, published.user, published.generation, buttons.ps != 0);
    return true;
}

bool PublishDevice(unsigned slot, const unsigned char* report) {
    if (slot >= 4 || !report) return false;
    Wireless::Snapshot previous;
    if (controllerStore.Read(slot, previous) && previous.active)
        return PublishReport(slot, previous.user, report);
    uint8_t userIndex = 255;
    XamUserBindDeviceCallback(0xa7553952 + slot, 0x10000005 + slot, 0, false, &userIndex);
    if (userIndex >= 4) {
        XamUserBindDeviceCallback(0xa7553952 + slot, 0x10000005 + slot, 0, true, 0);
        return false;
    }
    InterlockedExchange(&packetNumbers[slot], 0);
    guideButtonPulse.Reset(slot);
    return PublishReport(slot, userIndex, report);
}

int16_t ConvertToFullRange(uint8_t input, bool invert_y = false) {
	if (!invert_y)
		return static_cast<int16_t>((input - 128) * 256);
	else
		return static_cast<int16_t>((~(input)-128) * 256);
}

static volatile LONG guideShortcutLogged[4] = {0,0,0,0};

static void ApplyGuideMenuShortcut(DWORD user, DWORD flags, XINPUT_STATE* state) {
    if (user >= 4 || !state) return;
    if (!Wireless::RemapGuideMenu(XampInputRoutedToSysapp[user] != 0, flags,
                                 state->Gamepad.wButtons, state->Gamepad.bLeftTrigger)) return;
    state->Gamepad.bRightTrigger = 0;
    state->Gamepad.sThumbLX = state->Gamepad.sThumbLY = 0;
    state->Gamepad.sThumbRX = state->Gamepad.sThumbRY = 0;
    if (InterlockedCompareExchange(&guideShortcutLogged[user], 1, 0) == 0)
        DbgPrint("[WirelessInput360] Guide alias Back+LT -> RS+Down user=%u mode=%u\n", user, flags);
}

DWORD XamInputGetStateHook(DWORD user, DWORD flags, XINPUT_STATE* input_state) {
	const DWORD requestedUser = user;
	DWORD status = XamInputGetStateDetour.GetOriginal<decltype(&XamInputGetStateHook)>()(user, flags, input_state);

	if ((user & 0xFF) == 0xFF)
		user = 0;

	if (!input_state)
		return status;

	if (status == ERROR_DEVICE_NOT_CONNECTED) {
        Wireless::Snapshot c; int slot;
        if (!FindController(user, c, slot)) return status;
        ButtonsReport b; memcpy(&b, c.report, sizeof(b));
        memset(&input_state->Gamepad, 0, sizeof(input_state->Gamepad));

        const bool guide = XampInputRoutedToSysapp[c.user] != 0;
        const bool shortcut = b.share && b.rx >= 128;
        if (!Wireless::ForwardVirtualInput(guide, flags, shortcut))
            return ERROR_SUCCESS;

		if (!(guide && flags == 0) && guideButtonPulse.Take(slot, c.user, c.generation))
			XamInputSendXenonButtonPress(user);

		if (b.cross)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_A;

		if (b.circle)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_B;

		if (b.triangle)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_Y;

		if (b.square)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_X;

		if (b.options)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_START;

		if (b.share)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_BACK;

		if (b.r3)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;

		if (b.l3)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;

		if (b.r1)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;

		if (b.l1)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;

		if (b.hat_switch == 0)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_UP;

		if (b.hat_switch == 2)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_RIGHT;

		if (b.hat_switch == 4)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_DOWN;

		if (b.hat_switch == 6)
			input_state->Gamepad.wButtons |= XINPUT_GAMEPAD_DPAD_LEFT;

		input_state->Gamepad.sThumbRX = ConvertToFullRange(b.z);
		input_state->Gamepad.sThumbRY = ConvertToFullRange(b.rz, true);

		input_state->Gamepad.sThumbLX = ConvertToFullRange(b.x);
		input_state->Gamepad.sThumbLY = ConvertToFullRange(b.y, true);

		input_state->Gamepad.bRightTrigger = b.ry;
		input_state->Gamepad.bLeftTrigger = b.rx;
		input_state->dwPacketNumber = InterlockedIncrement(&packetNumbers[slot]);

        ApplyGuideMenuShortcut(user, flags, input_state);
		return ERROR_SUCCESS;
	}
    if (status == ERROR_SUCCESS && requestedUser < 4) {
        ApplyGuideMenuShortcut(requestedUser, flags, input_state);
    }
	return status;
}

DWORD XamInputGetCapabilitiesExHook(DWORD unk, DWORD user, DWORD flags, XINPUT_CAPABILITIES_EX* capabilities) {
	DWORD status = XamInputGetCapabilitiesDetour.GetOriginal<decltype(&XamInputGetCapabilitiesExHook)>()(unk, user, flags, capabilities);

	if ((user & 0xFF) == 0xFF)
		user = 0;

	if (!capabilities)
		return status;

	if (status == ERROR_DEVICE_NOT_CONNECTED) {
        Wireless::Snapshot c; int slot;
        if (!FindController(user, c, slot)) return status;

		capabilities->Type = XINPUT_DEVTYPE_GAMEPAD;
		capabilities->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
		capabilities->Flags = 0;

		XINPUT_STATE state;
		memset(&state, 0, sizeof(XINPUT_STATE));
		XamInputGetStateHook(user, 0, &state);
		capabilities->Gamepad = state.Gamepad;
		capabilities->Vibration.wLeftMotorSpeed = 0;
		capabilities->Vibration.wRightMotorSpeed = 0;
		return ERROR_SUCCESS;
	}
    return status;
}

DWORD XamInputSetStateHook(DWORD user, DWORD flags, PXINPUT_VIBRATION pVibration, BYTE bAmplitude, BYTE bFrequency, BYTE bOffset) {
    DWORD status = XamInputSetStateDetour.GetOriginal<decltype(&XamInputSetStateHook)>()(user, flags, pVibration, bAmplitude, bFrequency, bOffset);
    if ((user & 0xFF) == 0xFF) user = 0;
    if (status != ERROR_DEVICE_NOT_CONNECTED) return status;
    Wireless::Snapshot snapshot; int slot;
    if (!FindController(user, snapshot, slot)) return status;
    unsigned left = pVibration ? pVibration->wLeftMotorSpeed : 0;
    unsigned right = pVibration ? pVibration->wRightMotorSpeed : 0;
    // One aligned atomic store: no allocation, framing, network or waiting.
    Wireless::Save(&vibrationState[user], (int32_t)((left << 16) | right));
    return ERROR_SUCCESS;
}

// fix for inactivity (screen dimming)
int XamInactivityDetectRecentActivityHook(DWORD r3) {
	// check if a controller is connected
	for (int i = 0; i < 4; i++) {
		Wireless::Snapshot snapshot;
		if (controllerStore.Read(i, snapshot) && snapshot.active) {
			// return active
			return 1;
		}
	}
	return XamInactivityDetectRecentActivityDetour.GetOriginal<decltype(&XamInactivityDetectRecentActivityHook)>()(r3);
}

bool ReadConfig()
{
	if (gotIp) return true;

	DbgPrint("[WirelessInput360] Config path=%s\n", pluginPath);
	FILE* file = fopen(pluginPath, "r");
    DbgPrint("[WirelessInput360] Config opened=%d\n", file != NULL);
	if (!file)
	{
		OutputDebugStringA("Failed to open config file.\n");
		return false;
	}

	char buffer[256];

	while (fgets(buffer, sizeof(buffer), file))
	{
		buffer[strcspn(buffer, "\r\n")] = 0;

		if (strlen(buffer) == 0 || buffer[0] == '#')
			continue;

		char lower[256];
		strcpy(lower, buffer);
		for (char* p = lower; *p; ++p)
			*p = (char)tolower(*p);

		if (strncmp(lower, "ip=", 3) == 0)
		{
			if (strlen(buffer + 3) >= sizeof(ip)) { fclose(file); return false; }
            strcpy(ip, buffer + 3);
		}
		else if (strncmp(lower, "port=", 5) == 0)
		{
			port = atoi(buffer + 5);
            if (port < 1 || port > 65535) { fclose(file); return false; }
		}
	}

	fclose(file);
	gotIp = true;

	return TRUE;
}

static const XNCALLER_TYPE networkCaller = static_cast<XNCALLER_TYPE>(XNCALLER_SYSAPP);
static const DWORD NetworkTimeoutMilliseconds = 5000;
static bool WouldBlock() { return NetDll_WSAGetLastError() == WSAEWOULDBLOCK; }

bool ConnectNonBlocking(SOCKET sock, SOCKADDR_IN& target) {
    u_long mode = 1;
    if (NetDll_ioctlsocket(networkCaller, sock, FIONBIO, &mode) == SOCKET_ERROR) return false;
    if (NetDll_connect(networkCaller, sock, (SOCKADDR*)&target, sizeof(target)) == 0) return true;
    int error = NetDll_WSAGetLastError();
    if (error != WSAEWOULDBLOCK && error != WSAEINPROGRESS && error != WSAEALREADY) return false;
    DWORD start = GetTickCount();
    while (ClientRunning() && GetTickCount() - start < NetworkTimeoutMilliseconds) {
        fd_set writeSet, errorSet;
        FD_ZERO(&writeSet);
        FD_ZERO(&errorSet);
        FD_SET(sock, &writeSet);
        FD_SET(sock, &errorSet);
        timeval wait = {0, 10000};
        int ready = NetDll_select(networkCaller, 0, NULL, &writeSet, &errorSet, &wait);
        if (ready == SOCKET_ERROR) return false;
        if (!ready) continue;
        // XDK select documents exceptfds first: a refused connect can appear
        // in both sets. Xbox does not support getsockopt(SO_ERROR).
        return !FD_ISSET(sock, &errorSet) && FD_ISSET(sock, &writeSet);
    }
    return false;
}

struct WorkerInput {
    unsigned char pong[Wireless::MaxControlBytes];
    unsigned pongSize;
    bool havePong;

    WorkerInput() : pongSize(0), havePong(false) {}

    static bool OnFrame(void* context, unsigned opcode, const unsigned char* text, unsigned length) {
        WorkerInput& self = *(WorkerInput*)context;
        if (opcode == Wireless::Ping) {
            memcpy(self.pong, text, length);
            self.pongSize = length;
            self.havePong = true;
            return true;
        }
        if (opcode != Wireless::Text) return true;
        Wireless::Message message;
        if (!Wireless::Decode(text, length, message)) return true;
        if (message.remove) RemoveDevice(message.slot);
        else PublishDevice(message.slot, message.report);
        return true;
    }
};

bool UpgradeConnection(SOCKET sock, Wireless::Stream& stream, WorkerInput& input) {
    char request[512];
    int length = sprintf(request,
        "GET / HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", ip, port);
    unsigned offset = 0;
    DWORD progress = GetTickCount();
    while (ClientRunning() && offset < (unsigned)length) {
        int sent = NetDll_send(networkCaller, sock, request + offset, length - offset, 0);
        if (sent > 0) {
            offset += sent;
            progress = GetTickCount();
        } else if (sent == 0 || !WouldBlock()) {
            return false;
        }
        if (GetTickCount() - progress >= NetworkTimeoutMilliseconds) return false;
        if (offset < (unsigned)length) Sleep(2);
    }
    if (!ClientRunning()) return false;

    char response[2048];
    unsigned used = 0;
    DWORD start = GetTickCount();
    while (ClientRunning() && GetTickCount() - start < NetworkTimeoutMilliseconds) {
        if (used == sizeof(response) - 1) return false;
        int received = NetDll_recv(networkCaller, sock, response + used,
            sizeof(response) - 1 - used, 0);
        if (received == 0) return false;
        if (received < 0) {
            if (!WouldBlock()) return false;
            Sleep(2);
            continue;
        }
        used += received;
        response[used] = 0;
        char* end = strstr(response, "\r\n\r\n");
        if (!end) continue;
        if (used < 13 || (memcmp(response, "HTTP/1.1 101 ", 13) != 0 &&
            memcmp(response, "HTTP/1.0 101 ", 13) != 0)) return false;
        unsigned header = (unsigned)(end - response) + 4;
        return stream.Feed((const unsigned char*)response + header, used - header,
            WorkerInput::OnFrame, &input);
    }
    return false;
}

// Eight milliseconds bounds vibration observation latency without polling recv.
static const unsigned WorkerWaitMicroseconds = 8000;

bool RunConnection(SOCKET sock, Wireless::Stream& stream, WorkerInput& input) {
    Wireless::Outbound output;
    uint32_t sentValues[Wireless::ControllerCount] = {0, 0, 0, 0};
    unsigned nextUser = 0;
    bool active = true;
    while (active && ClientRunning()) {
        // One owner frames and sends. Pending bytes remain immutable until
        // their cursor completes; state changes coalesce behind that cursor.
        if (!output.Pending()) {
            unsigned char mask[4];
            for (unsigned i = 0; i < 4; ++i) mask[i] = (unsigned char)(rand() % 0xFF);
            if (input.havePong) {
                output.Queue(Wireless::Pong, input.pong, input.pongSize, mask, GetTickCount());
                input.havePong = false;
            } else {
                for (unsigned i = 0; i < Wireless::ControllerCount; ++i) {
                    unsigned user = (nextUser + i) % Wireless::ControllerCount;
                    uint32_t value = (uint32_t)Wireless::Load(&vibrationState[user]);
                    if (value == sentValues[user]) continue;
                    output.QueueVibration(user, (unsigned short)(value >> 16),
                        (unsigned short)value, mask, GetTickCount());
                    sentValues[user] = value;
                    nextUser = (user + 1) % Wireless::ControllerCount;
                    break;
                }
            }
        }

        fd_set readSet, writeSet;
        FD_ZERO(&readSet);
        FD_ZERO(&writeSet);
        FD_SET(sock, &readSet);
        if (output.Pending()) FD_SET(sock, &writeSet);
        timeval wait = {0, WorkerWaitMicroseconds};
        int ready = NetDll_select(networkCaller, 0, &readSet,
            output.Pending() ? &writeSet : NULL, NULL, &wait);
        if (ready == SOCKET_ERROR) break;
        if (output.Stalled(GetTickCount(), NetworkTimeoutMilliseconds)) break;

        if (ready > 0 && output.Pending() && FD_ISSET(sock, &writeSet)) {
            int sent = NetDll_send(networkCaller, sock,
                (const char*)output.Data(), output.Remaining(), 0);
            if (sent > 0) active = output.Accept(sent, GetTickCount());
            else if (sent == 0 || !WouldBlock()) active = false;
        }
        if (!active) break;
        if (ready > 0 && FD_ISSET(sock, &readSet)) {
            unsigned char bytes[512];
            int received = NetDll_recv(networkCaller, sock, (char*)bytes, sizeof(bytes), 0);
            if (received > 0)
                active = stream.Feed(bytes, received, WorkerInput::OnFrame, &input);
            else if (received == 0 || !WouldBlock())
                active = false;
        }
    }
    // Worker-local output and its unsent tail are discarded on every return.
    return false;
}

DWORD WINAPI StartWSConnection(LPVOID) {
    DbgPrint("[WirelessInput360] Worker entered\n");
    WSADATA wsaData;
    // Match every socket and cleanup call; preserve the linked XDK version request.
    int startupResult = NetDll_WSAStartupEx(networkCaller, MAKEWORD(2, 2), &wsaData, 0x20530800);
    DbgPrint("[WirelessInput360] WSAStartup result=%d\n", startupResult);
    if (startupResult != 0) return 0;
    if (!ReadConfig()) {
        NetDll_WSACleanup(networkCaller);
        return 0;
    }
    while (ClientRunning()) {
        SOCKET sock = NetDll_socket(networkCaller, AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) {
            Sleep(3000);
            continue;
        }
        BOOL allow = TRUE;
        NetDll_setsockopt(networkCaller, sock, SOL_SOCKET, 0x5801, (PCSTR)&allow, sizeof(allow));
        SOCKADDR_IN target;
        memset(&target, 0, sizeof(target));
        target.sin_family = AF_INET;
        target.sin_port = htons((u_short)port);
        target.sin_addr.s_addr = inet_addr(ip);
        Wireless::Stream stream;
        WorkerInput input;
        if (ConnectNonBlocking(sock, target) && UpgradeConnection(sock, stream, input)) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            RunConnection(sock, stream, input);
        }
        // No old TCP bytes or active report survives reconnect.
        for (int i = 0; i < 4; ++i) RemoveDevice(i);
        NetDll_closesocket(networkCaller, sock);
        if (ClientRunning()) Sleep(3000);
    }
    NetDll_WSACleanup(networkCaller);
    return 0;
}

void* XamInputGetState = nullptr;
void* XamInputGetCapabilitiesEx = nullptr;
void* XamInputSetState = nullptr;
bool isDevkit = true;

bool initFunctionPointers() {
	isDevkit = *(uint32_t*)(0x8010D334) == 0x00000000;
	HANDLE kernelHandle = GetModuleHandleA("xboxkrnl.exe");

	if (!kernelHandle) {
		DbgPrint("[WirelessInput360] COULDNT GET KERNEL HANDLE!\n");
		return false;
	}

	HANDLE xamHandle = GetModuleHandleA("xam.xex");

	XexGetProcedureAddress(kernelHandle, 189, &MmFreePhysicalMemory);

	XexGetProcedureAddress(xamHandle, 685, &XamInputGetCapabilitiesEx);
	XexGetProcedureAddress(xamHandle, 401, &XamInputGetState);
	XexGetProcedureAddress(xamHandle, 402, &XamInputSetState);

	if (isDevkit) {
		DbgPrint("[WirelessInput360] Running in devkit mode\n");
		XamUserBindDeviceCallback = (xam_user_bind_device_callback_func_t)0x817A34B8; // 7C 8B 23 78 7C A4 2B 78 54 CA 06 3F
		XampInputRoutedToSysapp = (DWORD*)0x81D4F650;
	}
	else {
		DbgPrint("[WirelessInput360] Running in retail mode\n");
		XamUserBindDeviceCallback = (xam_user_bind_device_callback_func_t)0x816D9060; // 7C 8B 23 78 7C A4 2B 78 54 CA 06 3F
		XampInputRoutedToSysapp = (DWORD*)0x81AAC2A0;
	}
	return true;
}

void NormalizePath(char* pluginPath)
{
	// 1. Define struct locally
	typedef struct {
		const char* mount;
		const char* device;
	} MountMapping;

	// 2. Define data locally as STATIC (initialized only once)
	// Put the longest paths (like DEVKIT or Games) ABOVE generic Hdd/Mass paths
	static const MountMapping driveMappings[] = {
		{ MOUNT_DEVKIT,    DEVICE_DEVKIT },
		{ MOUNT_HDDGAMES,  DEVICE_HDDGAMES },
		{ MOUNT_HDDAPPS,   DEVICE_HDDAPPS },
		{ MOUNT_USBMU0,    DEVICE_USBMU0 },
		{ MOUNT_USBMU1,    DEVICE_USBMU1 },
		{ MOUNT_USBMU2,    DEVICE_USBMU2 },
		{ MOUNT_HDD,       DEVICE_HARDISK0_PART1 },
		{ MOUNT_USB0,      DEVICE_USB0 },
		{ MOUNT_USB1,      DEVICE_USB1 },
		{ MOUNT_USB2,      DEVICE_USB2 },
		{ MOUNT_INTMU,     DEVICE_INTMEM },
		{ MOUNT_DVD,       DEVICE_CDROM0 },
		{ MOUNT_FLASH,     DEVICE_NAND_FLASH },
		{ MOUNT_MMCMU,     DEVICE_MMCMU },
		{ MOUNT_FLASHMU,   DEVICE_FLASHMU },
		{ MOUNT_MU,        DEVICE_MEMORY_UNIT0 },
		{ MOUNT_MU1,       DEVICE_MEMORY_UNIT1 },
		{ NULL, NULL }
	};

	int i;

	// 3. The Loop
	for (i = 0; driveMappings[i].mount != NULL; i++)
	{
		const char* devicePrefix = driveMappings[i].device;
		const char* mountPoint = driveMappings[i].mount;
		size_t devLen = strlen(devicePrefix);

		if (strncmp(pluginPath, devicePrefix, devLen) == 0)
		{
			// Ensure we matched a full directory name
			if (pluginPath[devLen] == '\\' || pluginPath[devLen] == '\0')
			{
				char temp[MAX_PATH];
				const char* remainingPath = pluginPath + devLen;

				// Skip the leading slash if present so we don't get "Hdd:\\folder"
				if (*remainingPath == '\\') {
					remainingPath++;
				}

				// Combine: "Hdd:" + "\" + "MyPath"
				sprintf(temp, "%s\\%s", mountPoint, remainingPath);

				strcpy(pluginPath, temp);
				return; // Stop processing once match is found
			}
		}
	}
}

static void WirelessThreadStartup(LPTHREAD_START_ROUTINE entry, LPVOID context) {
    DbgPrint("[WirelessInput360] Startup entered\n");
    entry(context);
    ExTerminateThread(0);
}

bool StartInputWorker() {
    Detour* hooks[] = { &XamInputGetStateDetour, &XamInputGetCapabilitiesDetour,
        &XamInputSetStateDetour, &XamInactivityDetectRecentActivityDetour };
    unsigned installed = 0;
    while (installed < sizeof(hooks) / sizeof(hooks[0])) {
        if (!hooks[installed]->Install()) break;
        ++installed;
    }
    if (installed == sizeof(hooks) / sizeof(hooks[0])) {
        HANDLE worker = NULL;
        NTSTATUS status = ExCreateThread(&worker, 65536, NULL, (PVOID)WirelessThreadStartup, StartWSConnection, NULL, 0x10000002);
        if (status >= 0 && worker != NULL) {
            // The kernel owns the running thread. Close only our creation handle.
            NtClose(worker);
            DbgPrint("[WirelessInput360] Hooks and input worker installed\n");
            return true;
        }
    }
    while (installed > 0) hooks[--installed]->Remove();
    DbgPrint("[WirelessInput360] Input startup failed; installed hooks restored\n");
    return false;
}

BOOL DllMain(HINSTANCE hModule, DWORD reason, void* pReserved)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if ((XboxKrnlVersion->Build != 17559 && XboxKrnlVersion->Build != 17489) || IsTrayOpen()) {
			DbgPrint("[WirelessInput360] Only 17559 and 17489 dashboards are currently supported or the disk tray is open. Aborting launch...\n");
			return FALSE;
		}

		if (!initFunctionPointers())
			return FALSE;

		if (isDevkit) {
			XamInactivityDetectRecentActivityDetour = Detour((void*)0x81750588, (void*)XamInactivityDetectRecentActivityHook); // 3D 60 81 ?? 3D 40 81 ?? E8 6B ?? ?? E9 6A ?? ?? 7F 23 58 40 40 98 00 0C
		}
		else {
			XamInactivityDetectRecentActivityDetour = Detour((void*)0x81695DE8, (void*)XamInactivityDetectRecentActivityHook); // 3D 60 81 ?? 3D 40 81 ?? E8 6B ?? ?? E9 6A ?? ?? 7F 23 58 40 40 98 00 0C
		}

		LDR_DATA_TABLE_ENTRY* pDataTable = reinterpret_cast<LDR_DATA_TABLE_ENTRY*>(hModule);

		WideCharToMultiByte(CP_ACP, 0, pDataTable->FullDllName.Buffer, -1, pluginPath, MAX_PATH, nullptr, nullptr);

		char* lastSlash = strrchr(pluginPath, '\\');
		if (lastSlash)
		{
			*(lastSlash + 1) = '\0';
		}

        if (strncmp(pluginPath, "\\Device\\Mass", 12) == 0) {
            size_t length = strlen(pluginPath);
            if (length && pluginPath[length - 1] == '\\') pluginPath[length - 1] = 0;
            ANSI_STRING linkName, deviceName;
            RtlInitAnsiString(&linkName, configMountName);
            RtlInitAnsiString(&deviceName, pluginPath);
            HRESULT mountStatus = ObCreateSymbolicLink(&linkName, &deviceName);
            DbgPrint("[WirelessInput360] Config mount=%08X target=%s\n", mountStatus, pluginPath);
            if (mountStatus < 0) return FALSE;
            configMountOwned = true;
            strcpy(pluginPath, "Wi360Cfg:\\");
        } else {
            NormalizePath(pluginPath);
        }
        strcat(pluginPath, "WirelessInput360.ini");

		XamInputGetStateDetour = Detour(XamInputGetState, (void*)XamInputGetStateHook);
		XamInputGetCapabilitiesDetour = Detour(XamInputGetCapabilitiesEx, (void*)XamInputGetCapabilitiesExHook);
		XamInputSetStateDetour = Detour(XamInputSetState, (void*)XamInputSetStateHook);

        if (!StartInputWorker()) return FALSE;

	}
	else if (reason == DLL_PROCESS_DETACH) {
        if (configMountOwned) {
            ANSI_STRING linkName;
            RtlInitAnsiString(&linkName, configMountName);
            ObDeleteSymbolicLink(&linkName);
            configMountOwned = false;
        }
		XamInputGetStateDetour.Remove();
		XamInputGetCapabilitiesDetour.Remove();
		XamInputSetStateDetour.Remove();
		XamInactivityDetectRecentActivityDetour.Remove();

		port = 3000;
		gotIp = false;
		Wireless::Save(&g_ClientThreadRunning, 0);

        // The worker removes bindings after it observes the stop request.

	}
	return TRUE;
}
