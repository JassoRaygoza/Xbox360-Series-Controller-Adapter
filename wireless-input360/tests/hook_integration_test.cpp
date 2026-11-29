
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include "../plugin/GuideMenuShortcut.h"
#if __has_include("../plugin/GuideButtonPulse.h")
#include "../plugin/GuideButtonPulse.h"
#define HAVE_GUIDE_PULSE 1
static Wireless::GuideButtonPulse guideButtonPulse;
#endif
typedef uint32_t DWORD;
typedef int32_t LONG;
const DWORD ERROR_SUCCESS=0, ERROR_DEVICE_NOT_CONNECTED=1167;
const uint16_t XINPUT_GAMEPAD_A=0x1000, XINPUT_GAMEPAD_B=0x2000, XINPUT_GAMEPAD_X=0x4000,
 XINPUT_GAMEPAD_Y=0x8000, XINPUT_GAMEPAD_START=0x10, XINPUT_GAMEPAD_BACK=0x20,
 XINPUT_GAMEPAD_RIGHT_THUMB=0x80, XINPUT_GAMEPAD_LEFT_THUMB=0x40,
 XINPUT_GAMEPAD_RIGHT_SHOULDER=0x200, XINPUT_GAMEPAD_LEFT_SHOULDER=0x100,
 XINPUT_GAMEPAD_DPAD_UP=1, XINPUT_GAMEPAD_DPAD_RIGHT=8,
 XINPUT_GAMEPAD_DPAD_DOWN=2, XINPUT_GAMEPAD_DPAD_LEFT=4;
struct Pad { uint16_t wButtons; uint8_t bLeftTrigger,bRightTrigger;
 int16_t sThumbLX,sThumbLY,sThumbRX,sThumbRY; };
struct XINPUT_STATE { DWORD dwPacketNumber; Pad Gamepad; };
namespace Wireless { struct Snapshot { unsigned user; unsigned generation; unsigned char report[11]; }; }
static DWORD nativeStatus;
static XINPUT_STATE nativeState;
static bool haveVirtual;
static unsigned virtualUser;
static unsigned char virtualReport[11];
static DWORD XampInputRoutedToSysapp[4];
static LONG packetNumbers[4];
static DWORD Original(DWORD,DWORD,XINPUT_STATE* out) {if(out)*out=nativeState;return nativeStatus;}
struct FakeDetour {template<typename T>T GetOriginal(){return reinterpret_cast<T>(&Original);}};
static FakeDetour XamInputGetStateDetour;
static DWORD currentTick=2000;
static unsigned guidePresses[4]={};
static DWORD GetTickCount() __attribute__((unused));
static DWORD GetTickCount(){return currentTick;}
static void XamInputSendXenonButtonPress(DWORD user){assert(user<4);++guidePresses[user];}
static LONG InterlockedIncrement(volatile LONG* value){return ++*value;}
static LONG InterlockedCompareExchange(volatile LONG* value,LONG after,LONG before){
 LONG old=*value;if(old==before)*value=after;return old;}
static void DbgPrint(const char*,...){}
static bool FindController(DWORD,Wireless::Snapshot& out,int& slot){
 if(!haveVirtual)return false;
 out.user=virtualUser;out.generation=1;memcpy(out.report,virtualReport,11);slot=0;return true;}
#pragma pack(push,1)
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


static XINPUT_STATE initial(){XINPUT_STATE s={77,{0x20,255,111,123,-456,234,-567}};return s;}
static void reset(){nativeStatus=0;nativeState=initial();haveVirtual=false;virtualUser=0;
 memset(XampInputRoutedToSysapp,0,sizeof(XampInputRoutedToSysapp));}
int main(){
 XINPUT_STATE out;unsigned count=0;
 reset();XampInputRoutedToSysapp[0]=1;
 assert(XamInputGetStateHook(0,0,&out)==0);
 assert(out.Gamepad.wButtons==0x82&&out.Gamepad.bLeftTrigger==0&&out.Gamepad.bRightTrigger==0);
 assert(!out.Gamepad.sThumbLX&&!out.Gamepad.sThumbLY&&!out.Gamepad.sThumbRX&&!out.Gamepad.sThumbRY);
 assert(out.dwPacketNumber==77);++count;
 reset();assert(XamInputGetStateHook(0,0,&out)==0);assert(!memcmp(&out,&nativeState,sizeof(out)));++count;
 reset();XampInputRoutedToSysapp[0]=1;assert(XamInputGetStateHook(0,1,&out)==0);
 assert(!memcmp(&out,&nativeState,sizeof(out)));++count;
 reset();XampInputRoutedToSysapp[0]=1;assert(XamInputGetStateHook(255,0,&out)==0);
 assert(!memcmp(&out,&nativeState,sizeof(out)));++count;
 reset();assert(XamInputGetStateHook(4,0,&out)==0);assert(!memcmp(&out,&nativeState,sizeof(out)));++count;
 reset();assert(XamInputGetStateHook(0,0,0)==0);++count;
 reset();nativeStatus=5;XampInputRoutedToSysapp[0]=1;
 assert(XamInputGetStateHook(0,0,&out)==5);assert(!memcmp(&out,&nativeState,sizeof(out)));++count;
 reset();nativeStatus=1167;assert(XamInputGetStateHook(0,0,&out)==1167);++count;
 reset();nativeStatus=1167;haveVirtual=true;
 ButtonsReport b={};b.x=b.y=b.z=b.rz=128;b.hat_switch=8;b.share=1;b.rx=255;
 memcpy(virtualReport,&b,sizeof(b));XampInputRoutedToSysapp[0]=1;
 assert(XamInputGetStateHook(0,0,&out)==0);assert(out.Gamepad.wButtons==0x82);
 assert(!out.Gamepad.bLeftTrigger&&!out.Gamepad.sThumbLX);++count;
 assert(XamInputGetStateHook(0,1,&out)==0);Pad zero={};
 assert(!memcmp(&out.Gamepad,&zero,sizeof(zero)));++count;
 XampInputRoutedToSysapp[0]=0;assert(XamInputGetStateHook(0,0,&out)==0);
 assert(out.Gamepad.wButtons==0x20&&out.Gamepad.bLeftTrigger==255);++count;
 // Guide owns ordinary mode0 input; retain the separate Back+LT exception above.
 reset();nativeStatus=1167;haveVirtual=true;
 b.share=0;b.rx=0;b.cross=1;b.ps=0;
 memcpy(virtualReport,&b,sizeof(b));XampInputRoutedToSysapp[0]=1;
 assert(XamInputGetStateHook(0,0,&out)==0);
 assert(!memcmp(&out.Gamepad,&zero,sizeof(zero)));++count;
 // Holding Guide for seconds must produce one injection across all polls.
 b.cross=0;b.ps=1;memcpy(virtualReport,&b,sizeof(b));
#ifdef HAVE_GUIDE_PULSE
 guideButtonPulse.Report(0,0,1,true);
#endif
 assert(XamInputGetStateHook(0,2,&out)==0);
 for(unsigned i=0;i<5;++i){currentTick+=1500;assert(XamInputGetStateHook(0,2,&out)==0);}
 assert(guidePresses[0]==1);++count;
#ifdef HAVE_GUIDE_PULSE
 guideButtonPulse.Report(0,0,1,false);guideButtonPulse.Report(0,0,1,true);
#endif
 currentTick+=16;assert(XamInputGetStateHook(0,2,&out)==0);
 assert(guidePresses[0]==2);++count;
 printf("%u actual hook cases passed\n",count);
}
