// ps4_input.cpp -- the DualShock 4 (scePad) for reVC, through the GLFW
// gamepad model the game's input code already has (ControllerConfig.cpp's
// MapIdToButtonId): buttons by GLFW 3.3 number, L2/R2 as mapped buttons 15
// and 16, the sticks into the pad's PCTempJoyState. No mouse or keyboard.

#include "common.h"
#include "rwcore.h"
#include "skeleton.h"
#include "platform.h"
#include "crossplatform.h"
#include "Pad.h"
#include "Timer.h"
#include "ControllerConfig.h"

#include <orbis/Pad.h>
#include <orbis/UserService.h>

#include "ps4_platform.h"

static int s_padHandle = -1;
// scePadReadState writes past the declared OrbisPadData (ioQuake3-PS4, FW 9.00)
static union {
	OrbisPadData data;
	uint8_t raw[512];
} s_pad;
static bool s_padValid;
static uint8 s_lastVibe = 0xFF;

extern "C" void
PS4_PadInit(void)
{
	int32_t ret = scePadInit();
	if(ret < 0)
		PS4_Log("[pad] scePadInit: 0x%08x (may be initialised already)", (unsigned)ret);
	int32_t user = -1;
	if(sceUserServiceGetInitialUser(&user) != 0 || user < 0){
		PS4_Log("[pad] no initial user");
		return;
	}
	s_padHandle = scePadOpen(user, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL);
	PS4_Log("[pad] scePadOpen(user %d): %d (0x%08x)", user, s_padHandle, (unsigned)s_padHandle);
	if(s_padHandle < 0)
		s_padHandle = -1;
}

extern "C" void
PS4_PadRead(void)
{
	s_padValid = false;
	if(s_padHandle < 0)
		return;
	memset(&s_pad, 0, sizeof(s_pad));
	if(scePadReadState(s_padHandle, &s_pad.data) == 0 && s_pad.data.connected)
		s_padValid = true;
}

extern "C" uint32_t
PS4_PadButtons(void)
{
	return s_padValid ? s_pad.data.buttons : 0;
}

extern "C" void
PS4_PadVibrate(int large, int small)
{
	if(s_padHandle < 0)
		return;
	OrbisPadVibeParam v;
	v.lgMotor = (uint8_t)Clamp(large, 0, 255);
	v.smMotor = (uint8_t)Clamp(small, 0, 255);
	scePadSetVibration(s_padHandle, &v);
}

// ---------------------------------------------------------------------------
// the GLFW names the game uses (ps4_glfw.h): no mouse, no keyboard, one pad
// ---------------------------------------------------------------------------

extern "C" {

void glfwGetCursorPos(GLFWwindow *, double *xpos, double *ypos)
{
	if(xpos) *xpos = 0.0;
	if(ypos) *ypos = 0.0;
}
void glfwSetCursorPos(GLFWwindow *, double, double) {}
int glfwGetMouseButton(GLFWwindow *, int) { return GLFW_RELEASE; }
int glfwGetKey(GLFWwindow *, int) { return GLFW_RELEASE; }
int glfwJoystickPresent(int jid) { return jid == 0 && s_padHandle >= 0; }
const char *glfwGetJoystickName(int jid) { return jid == 0 ? "DUALSHOCK 4" : NULL; }
int glfwJoystickIsGamepad(int jid) { return jid == 0; }
void glfwSetInputMode(GLFWwindow *, int, int) {}

static unsigned char s_glfwButtons[GLFW_GAMEPAD_BUTTON_LAST+1];
static float s_glfwAxes[GLFW_GAMEPAD_AXIS_LAST+1];

const unsigned char *glfwGetJoystickButtons(int jid, int *count)
{
	if(count) *count = jid == 0 ? GLFW_GAMEPAD_BUTTON_LAST+1 : 0;
	return jid == 0 ? s_glfwButtons : NULL;
}

const float *glfwGetJoystickAxes(int jid, int *count)
{
	if(count) *count = jid == 0 ? GLFW_GAMEPAD_AXIS_LAST+1 : 0;
	return jid == 0 ? s_glfwAxes : NULL;
}

} // extern "C"

static float
StickAxis(uint8_t v)
{
	float f = ((float)v - 128.0f) / 128.0f;
	return Clamp(f, -1.0f, 1.0f);
}

RwV2d leftStickPos;
RwV2d rightStickPos;

void CapturePad(RwInt32 padID)
{
	if(padID != 0)
		return;
	if(PSGLOBAL(joy1id) == -1)
		return;

	PS4_PadRead();
	uint32_t b = PS4_PadButtons();
	const OrbisPadData &pd = s_pad.data;

	if(ControlsManager.m_bFirstCapture == false)
		memcpy(&ControlsManager.m_OldState, &ControlsManager.m_NewState, sizeof(ControlsManager.m_NewState));

	memset(s_glfwButtons, 0, sizeof(s_glfwButtons));
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_A] = !!(b & ORBIS_PAD_BUTTON_CROSS);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_B] = !!(b & ORBIS_PAD_BUTTON_CIRCLE);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_X] = !!(b & ORBIS_PAD_BUTTON_SQUARE);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_Y] = !!(b & ORBIS_PAD_BUTTON_TRIANGLE);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_LEFT_BUMPER] = !!(b & ORBIS_PAD_BUTTON_L1);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER] = !!(b & ORBIS_PAD_BUTTON_R1);
	// the touch pad click is the PS2's SELECT (change camera view)
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_BACK] = !!(b & ORBIS_PAD_BUTTON_TOUCH_PAD);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_START] = !!(b & ORBIS_PAD_BUTTON_OPTIONS);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_GUIDE] = 0;
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_LEFT_THUMB] = !!(b & ORBIS_PAD_BUTTON_L3);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_RIGHT_THUMB] = !!(b & ORBIS_PAD_BUTTON_R3);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_DPAD_UP] = !!(b & ORBIS_PAD_BUTTON_UP);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_DPAD_RIGHT] = !!(b & ORBIS_PAD_BUTTON_RIGHT);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_DPAD_DOWN] = !!(b & ORBIS_PAD_BUTTON_DOWN);
	s_glfwButtons[GLFW_GAMEPAD_BUTTON_DPAD_LEFT] = !!(b & ORBIS_PAD_BUTTON_LEFT);

	bool l2 = s_padValid && (pd.analogButtons.l2 > 30 || (b & ORBIS_PAD_BUTTON_L2));
	bool r2 = s_padValid && (pd.analogButtons.r2 > 30 || (b & ORBIS_PAD_BUTTON_R2));

	if(s_padValid){
		s_glfwAxes[GLFW_GAMEPAD_AXIS_LEFT_X] = StickAxis(pd.leftStick.x);
		s_glfwAxes[GLFW_GAMEPAD_AXIS_LEFT_Y] = StickAxis(pd.leftStick.y);
		s_glfwAxes[GLFW_GAMEPAD_AXIS_RIGHT_X] = StickAxis(pd.rightStick.x);
		s_glfwAxes[GLFW_GAMEPAD_AXIS_RIGHT_Y] = StickAxis(pd.rightStick.y);
		s_glfwAxes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] = pd.analogButtons.l2/127.5f - 1.0f;
		s_glfwAxes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] = pd.analogButtons.r2/127.5f - 1.0f;
	}else
		memset(s_glfwAxes, 0, sizeof(s_glfwAxes));

	memset(ControlsManager.m_NewState.buttons, 0, sizeof(ControlsManager.m_NewState.buttons));
	memset(ControlsManager.m_NewState.mappedButtons, 0, sizeof(ControlsManager.m_NewState.mappedButtons));
	for(int i = 0; i <= GLFW_GAMEPAD_BUTTON_LAST; i++){
		ControlsManager.m_NewState.buttons[i] = s_glfwButtons[i];
		ControlsManager.m_NewState.mappedButtons[i] = !!s_glfwButtons[i];
	}
	ControlsManager.m_NewState.mappedButtons[15] = l2;
	ControlsManager.m_NewState.mappedButtons[16] = r2;
	ControlsManager.m_NewState.numButtons = GLFW_GAMEPAD_BUTTON_LAST+1;
	ControlsManager.m_NewState.id = 0;
	ControlsManager.m_NewState.isGamepad = true;

	if(ControlsManager.m_bFirstCapture == true){
		memcpy(&ControlsManager.m_OldState, &ControlsManager.m_NewState, sizeof(ControlsManager.m_NewState));
		ControlsManager.m_bFirstCapture = false;
	}

	RsPadButtonStatus bs;
	bs.padID = padID;
	RsPadEventHandler(rsPADBUTTONUP, (void *)&bs);

	leftStickPos.x = s_glfwAxes[GLFW_GAMEPAD_AXIS_LEFT_X];
	leftStickPos.y = s_glfwAxes[GLFW_GAMEPAD_AXIS_LEFT_Y];
	rightStickPos.x = s_glfwAxes[GLFW_GAMEPAD_AXIS_RIGHT_X];
	rightStickPos.y = s_glfwAxes[GLFW_GAMEPAD_AXIS_RIGHT_Y];

	if(CPad::m_bMapPadOneToPadTwo)
		bs.padID = 1;
	RsPadEventHandler(rsPADBUTTONUP, (void *)&bs);
	RsPadEventHandler(rsPADBUTTONDOWN, (void *)&bs);

	CPad *pad = CPad::GetPad(bs.padID);
	if(Abs(leftStickPos.x) > ControlsManager.m_lStickDeadzone)
		pad->PCTempJoyState.LeftStickX = (int32)(leftStickPos.x * 128.0f * ControlsManager.m_lStickSensX);
	if(Abs(leftStickPos.y) > ControlsManager.m_lStickDeadzone)
		pad->PCTempJoyState.LeftStickY = (int32)(leftStickPos.y * 128.0f * ControlsManager.m_lStickSensY);
	if(Abs(rightStickPos.x) > ControlsManager.m_rStickDeadzone)
		pad->PCTempJoyState.RightStickX = (int32)(rightStickPos.x * 128.0f * ControlsManager.m_rStickSensX);
	if(Abs(rightStickPos.y) > ControlsManager.m_rStickDeadzone)
		pad->PCTempJoyState.RightStickY = (int32)(rightStickPos.y * 128.0f * ControlsManager.m_rStickSensY);

	// rumble: the PS2's shake (CPad::StartShake), timed as on the PC (XInput)
	CPad *pad0 = CPad::GetPad(0);
	if(pad0->ShakeDur < CTimer::GetTimeStepInMilliseconds())
		pad0->ShakeDur = 0;
	else
		pad0->ShakeDur -= CTimer::GetTimeStepInMilliseconds();
	if(pad0->ShakeDur == 0)
		pad0->ShakeFreq = 0;
	if(pad0->ShakeFreq != s_lastVibe){
		s_lastVibe = pad0->ShakeFreq;
		PS4_PadVibrate(pad0->ShakeFreq, pad0->ShakeFreq);
	}
}

void joysChangeCB(int, int)
{
}
