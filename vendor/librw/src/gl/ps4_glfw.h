// ps4_glfw.h -- PS4 (LIBRW_PS4): the few GLFW names reVC's input code uses
// (Pad.cpp, ControllerConfig.cpp, Frontend.cpp, MenuScreensCustom.cpp).
// There is no window, mouse or keyboard on the PS4: these are implemented in
// src/skel/ps4/ps4_input.cpp and return "nothing there". The gamepad uses the
// GLFW 3.3 button numbering, filled from scePad by CapturePad().
#pragma once

typedef struct GLFWwindow GLFWwindow;

#define GLFW_PRESS 1
#define GLFW_RELEASE 0

#define GLFW_KEY_D 68
#define GLFW_KEY_R 82

#define GLFW_MOUSE_BUTTON_1 0
#define GLFW_MOUSE_BUTTON_2 1
#define GLFW_MOUSE_BUTTON_3 2
#define GLFW_MOUSE_BUTTON_4 3
#define GLFW_MOUSE_BUTTON_5 4
#define GLFW_MOUSE_BUTTON_LEFT GLFW_MOUSE_BUTTON_1
#define GLFW_MOUSE_BUTTON_RIGHT GLFW_MOUSE_BUTTON_2
#define GLFW_MOUSE_BUTTON_MIDDLE GLFW_MOUSE_BUTTON_3

#define GLFW_CURSOR 0x00033001
#define GLFW_CURSOR_NORMAL 0x00034001
#define GLFW_CURSOR_HIDDEN 0x00034002
#define GLFW_CURSOR_DISABLED 0x00034003

#define GLFW_JOYSTICK_1 0
#define GLFW_JOYSTICK_LAST 15

#define GLFW_GAMEPAD_BUTTON_A 0
#define GLFW_GAMEPAD_BUTTON_B 1
#define GLFW_GAMEPAD_BUTTON_X 2
#define GLFW_GAMEPAD_BUTTON_Y 3
#define GLFW_GAMEPAD_BUTTON_LEFT_BUMPER 4
#define GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER 5
#define GLFW_GAMEPAD_BUTTON_BACK 6
#define GLFW_GAMEPAD_BUTTON_START 7
#define GLFW_GAMEPAD_BUTTON_GUIDE 8
#define GLFW_GAMEPAD_BUTTON_LEFT_THUMB 9
#define GLFW_GAMEPAD_BUTTON_RIGHT_THUMB 10
#define GLFW_GAMEPAD_BUTTON_DPAD_UP 11
#define GLFW_GAMEPAD_BUTTON_DPAD_RIGHT 12
#define GLFW_GAMEPAD_BUTTON_DPAD_DOWN 13
#define GLFW_GAMEPAD_BUTTON_DPAD_LEFT 14
#define GLFW_GAMEPAD_BUTTON_LAST GLFW_GAMEPAD_BUTTON_DPAD_LEFT

#define GLFW_GAMEPAD_AXIS_LEFT_X 0
#define GLFW_GAMEPAD_AXIS_LEFT_Y 1
#define GLFW_GAMEPAD_AXIS_RIGHT_X 2
#define GLFW_GAMEPAD_AXIS_RIGHT_Y 3
#define GLFW_GAMEPAD_AXIS_LEFT_TRIGGER 4
#define GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER 5
#define GLFW_GAMEPAD_AXIS_LAST GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER

#ifdef __cplusplus
extern "C" {
#endif
void glfwGetCursorPos(GLFWwindow *window, double *xpos, double *ypos);
void glfwSetCursorPos(GLFWwindow *window, double xpos, double ypos);
int glfwGetMouseButton(GLFWwindow *window, int button);
int glfwGetKey(GLFWwindow *window, int key);
int glfwJoystickPresent(int jid);
const char *glfwGetJoystickName(int jid);
const unsigned char *glfwGetJoystickButtons(int jid, int *count);
const float *glfwGetJoystickAxes(int jid, int *count);
int glfwJoystickIsGamepad(int jid);
void glfwSetInputMode(GLFWwindow *window, int mode, int value);

// Piglet / EGL, implemented by the PS4 layer (src/skel/ps4/ps4_gl.cpp)
int PS4GL_Init(int *width, int *height);	// 1 when the GLES2 context is current
int PS4GL_UseNativeResolution(void);
int PS4GL_UseFXAA(void);	// 0 with /data/reVC/nofxaa.txt
void PS4GL_SwapBuffers(void);
void *PS4GL_GetProcAddress(const char *name);
int PS4GL_HaveShaderCompiler(void);
// a GLSL compile/link error: shown on screen by the PS4 layer, then exits
void PS4GL_ShaderError(const char *what, const char *log);
#ifdef __cplusplus
}
#endif
