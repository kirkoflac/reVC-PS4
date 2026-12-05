// ps4.cpp -- reVC's platform skeleton for the PS4 (OpenOrbis homebrew):
// start-up, the RenderWare (librw) device, the main loop. Modelled on the
// SDL2 skeleton (src/skel/sdl2/sdl2.cpp); the PS4 parts are in the other
// files of this folder.

#if defined(LIBRW_PS4) && (defined(RW_GL3) || defined(RW_VULKAN))

long _dwOperatingSystemVersion;

#include <errno.h>
#include <locale.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <dirent.h>

#include "common.h"
#include "rwcore.h"
#include "skeleton.h"
#include "platform.h"
#include "crossplatform.h"

#include "main.h"
#include "FileMgr.h"
#include "Text.h"
#include "Pad.h"
#include "Timer.h"
#include "DMAudio.h"
#include "ControllerConfig.h"
#include "Frontend.h"
#include "Game.h"
#include "PCSave.h"
#include "MemoryCard.h"
#include "Sprite2d.h"
#include "AnimViewer.h"
#include "Font.h"
#include "MemoryMgr.h"

#include <orbis/libkernel.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/Sysmodule.h>

#include "ps4_platform.h"

#ifdef PS4_GNM
extern "C" void PS4_GnmBoot(const char *label);
#else
static inline void PS4_GnmBoot(const char *) {}
#endif
#ifdef REVC_HOST_VULKAN
void HostVulkanFrame();
#endif

#define MAX_SUBSYSTEMS		(16)

rw::EngineOpenParams openParams;

static RwBool		  ForegroundApp = TRUE;
static RwBool		  RwInitialised = FALSE;

static RwSubSystemInfo GsubSysInfo[MAX_SUBSYSTEMS];
static RwInt32		GnumSubSystems = 0;
static RwInt32		GcurSel = 0, GcurSelVM = 0;

static RwBool useDefault;
static RwBool defaultFullscreenRes = FALSE;

static psGlobalType PsGlobal;
#ifdef RW_VULKAN
static SDL_Window *VulkanWindow;
#endif

#define PSGLOBAL(var) (((psGlobalType *)(RsGlobal.ps))->var)

size_t _dwMemAvailPhys;
RwUInt32 gGameState;

static char gUserFilesFolder[512];

/*
 *****************************************************************************
 */
void _psCreateFolder(const char *path)
{
	PS4_MakeDirs(path);
}

const char *_psGetUserFilesFolder()
{
	// saves and settings, in the game folder (an absolute path: the working
	// directory changes all the time)
	if(gUserFilesFolder[0] == '\0'){
		snprintf(gUserFilesFolder, sizeof(gUserFilesFolder), "%s/userfiles", PS4_GetGameRoot());
		_psCreateFolder(gUserFilesFolder);
	}
	return gUserFilesFolder;
}

RwBool
psCameraBeginUpdate(RwCamera *camera)
{
	if(!RwCameraBeginUpdate(Scene.camera)){
		ForegroundApp = FALSE;
		RsEventHandler(rsACTIVATE, (void *)FALSE);
		return FALSE;
	}
	return TRUE;
}

void
psCameraShowRaster(RwCamera *camera)
{
#ifdef LEGACY_MENU_OPTIONS
	if(FrontEndMenuManager.m_PrefsVsync || FrontEndMenuManager.m_bMenuActive)
#else
	if(FrontEndMenuManager.m_PrefsFrameLimiter || FrontEndMenuManager.m_bMenuActive)
#endif
		RwCameraShowRaster(camera, PSGLOBAL(window), rwRASTERFLIPWAITVSYNC);
	else
		RwCameraShowRaster(camera, PSGLOBAL(window), rwRASTERFLIPDONTWAIT);
#if defined(REVC_PS4_VULKAN)
	PS4_PerfFrame();
#elif defined(REVC_HOST_VULKAN)
	HostVulkanFrame();
#endif
}

RwImage *
psGrabScreen(RwCamera *pCamera)
{
	rw::Image *image = RwCameraGetRaster(pCamera)->toImage();
	if(image){
		image->removeMask();
		return image;
	}
	return nil;
}

// milliseconds. sceKernelGetProcessTime (µs): the libc clock ids of the
// toolchain's headers are Linux's, not the PS4 kernel's
double
psTimer(void)
{
	return (double)sceKernelGetProcessTime() / 1000.0;
}

void
psMouseSetPos(RwV2d *pos)
{
	PSGLOBAL(lastMousePos.x) = (RwInt32)pos->x;
	PSGLOBAL(lastMousePos.y) = (RwInt32)pos->y;
}

RwMemoryFunctions*
psGetMemoryFunctions(void)
{
#ifdef USE_CUSTOM_ALLOCATOR
	return &memFuncs;
#else
	return nil;
#endif
}

RwBool
psInstallFileSystem(void)
{
	return TRUE;
}

RwBool
psNativeTextureSupport(void)
{
	return TRUE;
}

RwBool
psInitialize(void)
{
	PsGlobal.lastMousePos.x = PsGlobal.lastMousePos.y = 0.0f;
	RsGlobal.ps = &PsGlobal;
	PsGlobal.fullScreen = TRUE;
	PsGlobal.cursorIsInWindow = FALSE;
	PsGlobal.joy1id = -1;
	PsGlobal.joy2id = -1;

	CFileMgr::Initialise();

	C_PcSave::SetSaveDirectory(_psGetUserFilesFolder());

	InitialiseLanguage();

	gGameState = GS_START_UP;
	TRACE("gGameState = GS_START_UP");
	_dwOperatingSystemVersion = OS_WINXP; // To fool other classes

	PS4_Log("[start] menu settings");
	FrontEndMenuManager.LoadSettings();

	size_t total = 0, used = 0;
	PS4_MemStats(&total, &used);
	_dwMemAvailPhys = total - used;
	PS4_Log("[mem] heap %zu MB, %zu MB used", total>>20, used>>20);

	TheText.Unload();

	return TRUE;
}

void
psTerminate(void)
{
}

static RwChar **_VMList;

RwInt32 _psGetNumVideModes()
{
	return RwEngineGetNumVideoModes();
}

RwBool _psFreeVideoModeList()
{
	RwInt32 numModes = _psGetNumVideModes();
	if(_VMList == nil)
		return TRUE;
	for(RwInt32 i = 0; i < numModes; i++)
		RwFree(_VMList[i]);
	RwFree(_VMList);
	_VMList = nil;
	return TRUE;
}

RwChar **_psGetVideoModeList()
{
	if(_VMList != nil)
		return _VMList;
	RwInt32 numModes = RwEngineGetNumVideoModes();
	_VMList = (RwChar **)RwCalloc(numModes, sizeof(RwChar*));
	for(RwInt32 i = 0; i < numModes; i++){
		RwVideoMode vm;
		RwEngineGetVideoModeInfo(&vm, i);
		_VMList[i] = (RwChar*)RwCalloc(100, sizeof(RwChar));
		rwsprintf(_VMList[i], "%d X %d X %d", vm.width, vm.height, vm.depth);
	}
	return _VMList;
}

void _psSelectScreenVM(RwInt32 videoMode)
{
	RwTexDictionarySetCurrent(nil);
	FrontEndMenuManager.UnloadTextures();
	if(!_psSetVideoMode(RwEngineGetCurrentSubSystem(), videoMode)){
		RsGlobal.quit = TRUE;
		PS4_Log("ERROR: Failed to select new screen resolution");
	}else
		FrontEndMenuManager.LoadAllTextures();
}

RwBool IsForegroundApp()
{
	return !!ForegroundApp;
}

extern "C" int
PS4GL_UseNativeResolution(void)
{
	FILE *marker = fopen(PS4_DATA_DIR "/render1080p.txt", "r");
	if(!marker)
		return 0;
	fclose(marker);
	return 1;
}

extern "C" int
PS4GL_UseFXAA(void)
{
	FILE *marker = fopen(PS4_DATA_DIR "/nofxaa.txt", "r");
	if(!marker)
		return 1;
	fclose(marker);
	return 0;
}

// Piglet exposes one game mode, chosen when librw opens the renderer.
RwBool
psSelectDevice()
{
	RwVideoMode vm;

	if(!useDefault){
		GnumSubSystems = RwEngineGetNumSubSystems();
		if(!GnumSubSystems)
			return FALSE;
		GnumSubSystems = (GnumSubSystems > MAX_SUBSYSTEMS) ? MAX_SUBSYSTEMS : GnumSubSystems;
		for(RwInt32 i = 0; i < GnumSubSystems; i++)
			RwEngineGetSubSystemInfo(&GsubSysInfo[i], i);
		GcurSel = 0;
	}
	if(!RwEngineSetSubSystem(GcurSel))
		return FALSE;
#ifdef IMPROVED_VIDEOMODE
	FrontEndMenuManager.m_nPrefsSubsystem = GcurSel;
#endif

	GcurSelVM = 0;
	RwEngineGetVideoModeInfo(&vm, GcurSelVM);

#ifdef IMPROVED_VIDEOMODE
	FrontEndMenuManager.m_nPrefsWidth = vm.width;
	FrontEndMenuManager.m_nPrefsHeight = vm.height;
	FrontEndMenuManager.m_nPrefsDepth = vm.depth;
	FrontEndMenuManager.m_nPrefsWindowed = 0;
	FrontEndMenuManager.m_nSelectedScreenMode = 0;
#endif
	FrontEndMenuManager.m_nDisplayVideoMode = GcurSelVM;
	FrontEndMenuManager.m_nPrefsVideoMode = GcurSelVM;

	if(!useDefault)
		FrontEndMenuManager.m_nCurrOption = 0;

	if(!RwEngineSetVideoMode(GcurSelVM))
		return FALSE;

	RsGlobal.maximumWidth = vm.width;
	RsGlobal.maximumHeight = vm.height;
	RsGlobal.width = vm.width;
	RsGlobal.height = vm.height;
	PSGLOBAL(fullScreen) = TRUE;
	return TRUE;
}

void _InputInitialiseJoys()
{
	PSGLOBAL(joy1id) = 0;	// the DualShock 4 of the user who started the game
	PSGLOBAL(joy2id) = -1;
	ControlsManager.InitDefaultControlConfigJoyPad(GLFW_GAMEPAD_BUTTON_LAST+1);
}

long _InputInitialiseMouse(bool exclusive)
{
	return 0;
}

void _InputShutdownMouse()
{
}

bool _InputMouseNeedsExclusive()
{
	return false;
}

void _InputTranslateShiftKeyUpDown(RsKeyCodes *rs)
{
}

void psPostRWinit(void)
{
	_InputInitialiseJoys();
	_InputInitialiseMouse(false);
	CPad::GetPad(0)->Clear(true);
	CPad::GetPad(1)->Clear(true);
}

RwBool _psSetVideoMode(RwInt32 subSystem, RwInt32 videoMode)
{
	RwInitialised = FALSE;
	RsEventHandler(rsRWTERMINATE, nil);

	GcurSel = subSystem;
	GcurSelVM = videoMode;
	useDefault = TRUE;

	if(RsEventHandler(rsRWINITIALIZE, &openParams) == rsEVENTERROR)
		return FALSE;

	RwInitialised = TRUE;
	useDefault = FALSE;

	RwRect r;
	r.x = 0;
	r.y = 0;
	r.w = RsGlobal.maximumWidth;
	r.h = RsGlobal.maximumHeight;
	RsEventHandler(rsCAMERASIZE, &r);

	psPostRWinit();
	PS4_Log("[start] RenderWare started");
	return TRUE;
}

// the language of the PS4's system settings
void InitialiseLanguage()
{
	int32_t sysLang = ORBIS_SYSTEM_PARAM_LANG_ENGLISH_US;
	sceSystemServiceParamGetInt(ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG, &sysLang);
	PS4_Log("[lang] system language %d", sysLang);

	CGame::nastyGame = true;
	FrontEndMenuManager.m_PrefsAllowNastyGame = true;
	CGame::germanGame = false;
	CGame::frenchGame = false;
	CGame::noProstitutes = false;

	switch(sysLang){
	case ORBIS_SYSTEM_PARAM_LANG_FRENCH:
	case ORBIS_SYSTEM_PARAM_LANG_FRENCH_CA:
		FrontEndMenuManager.OS_Language = LANG_FRENCH;
		FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_FRENCH;
		break;
	case ORBIS_SYSTEM_PARAM_LANG_GERMAN:
		FrontEndMenuManager.OS_Language = LANG_GERMAN;
		FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_GERMAN;
		break;
	case ORBIS_SYSTEM_PARAM_LANG_SPANISH:
	case ORBIS_SYSTEM_PARAM_LANG_SPANISH_LA:
		FrontEndMenuManager.OS_Language = LANG_SPANISH;
		FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_SPANISH;
		break;
	case ORBIS_SYSTEM_PARAM_LANG_ITALIAN:
		FrontEndMenuManager.OS_Language = LANG_ITALIAN;
		FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_ITALIAN;
		break;
	default:
		FrontEndMenuManager.OS_Language = LANG_ENGLISH;
		FrontEndMenuManager.m_PrefsLanguage = CMenuManager::LANGUAGE_AMERICAN;
		break;
	}

	PS4_Log("[start] setlocale");
	setlocale(LC_CTYPE, "C");
	setlocale(LC_COLLATE, "C");
	setlocale(LC_NUMERIC, "C");

	PS4_Log("[start] loading the game text");
	TheText.Unload();
	TheText.Load();
	PS4_Log("[start] game text loaded");
}

void HandleExit()
{
}

/*
 *****************************************************************************
 * the game
 *****************************************************************************
 */
static int
GameMain(void)
{
	RwV2d pos;

	PS4_Log("[start] rsINITIALIZE");
	if(RsEventHandler(rsINITIALIZE, nil) == rsEVENTERROR){
		PS4_FatalError("Start-up error", "The game couldn't initialise (rsINITIALIZE).");
	}

	openParams.width = RsGlobal.maximumWidth;
	openParams.height = RsGlobal.maximumHeight;
#ifdef RW_VULKAN
	openParams.fullscreen = FALSE;
#endif
	openParams.windowtitle = RsGlobal.appName;
#ifdef RW_VULKAN
	openParams.window = &VulkanWindow;
#else
	openParams.window = &PSGLOBAL(window);
#endif

	ControlsManager.MakeControllerActionsBlank();
	ControlsManager.InitDefaultControlConfiguration();

	PS4_GnmBoot("RenderWare (librw)");
	PS4_Log("[start] RenderWare (librw)");
	if(rsEVENTERROR == RsEventHandler(rsRWINITIALIZE, &openParams)){
		RsEventHandler(rsTERMINATE, nil);
		PS4_FatalError("Graphics error", "RenderWare (librw) couldn't start on the PS4's graphics driver. See the log for the details.");
	}

	psPostRWinit();

	ControlsManager.InitDefaultControlConfigMouse(MousePointerStateHelper.GetMouseSetUp());

	{
		RwRect r;
		r.x = 0;
		r.y = 0;
		r.w = RsGlobal.maximumWidth;
		r.h = RsGlobal.maximumHeight;
		RsEventHandler(rsCAMERASIZE, &r);
	}

	{
		CFileMgr::SetDirMyDocuments();
#ifdef LOAD_INI_SETTINGS
		int connectedPadButtons = ControlsManager.ms_padButtonsInited;
#endif
		int32 gta3set = CFileMgr::OpenFile("gta_vc.set", "r");
		if(gta3set){
			ControlsManager.LoadSettings(gta3set);
			CFileMgr::CloseFile(gta3set);
		}
		CFileMgr::SetDir("");
#ifdef LOAD_INI_SETTINGS
		LoadINIControllerSettings();
		if(connectedPadButtons != 0)
			ControlsManager.InitDefaultControlConfigJoyPad(connectedPadButtons);
		SaveINISettings();
		SaveINIControllerSettings();
#endif
	}

	while(TRUE){
		RwInitialised = TRUE;

		pos.x = RsGlobal.maximumWidth * 0.5f;
		pos.y = RsGlobal.maximumHeight * 0.5f;
		RsMouseSetPos(&pos);

		while(!RsGlobal.quit && !FrontEndMenuManager.m_bWantToRestart){
			if(ForegroundApp){
				switch(gGameState){
				case GS_START_UP:
					gGameState = GS_INIT_ONCE;
					TRACE("gGameState = GS_INIT_ONCE");
					break;

				case GS_INIT_LOGO_MPEG:
				case GS_LOGO_MPEG:
				case GS_INIT_INTRO_MPEG:
				case GS_INTRO_MPEG:
					gGameState = GS_INIT_ONCE;
					break;

				case GS_INIT_ONCE:
					PS4_Log("[start] loading screen");
					LoadingScreen(nil, nil, "loadsc0");
					PS4_Log("[start] CGame::InitialiseOnceAfterRW");
					if(!CGame::InitialiseOnceAfterRW())
						RsGlobal.quit = TRUE;
					PS4_GnmBoot("front end");
					PS4_Log("[start] front end");
					gGameState = GS_INIT_FRONTEND;
					TRACE("gGameState = GS_INIT_FRONTEND;");
					break;

				case GS_INIT_FRONTEND:
					LoadingScreen(nil, nil, "loadsc0");
					FrontEndMenuManager.m_bGameNotLoaded = true;
					FrontEndMenuManager.m_bStartUpFrontEndRequested = true;
					if(defaultFullscreenRes){
						defaultFullscreenRes = FALSE;
						FrontEndMenuManager.m_nPrefsVideoMode = GcurSelVM;
						FrontEndMenuManager.m_nDisplayVideoMode = GcurSelVM;
					}
					gGameState = GS_FRONTEND;
					TRACE("gGameState = GS_FRONTEND;");
					break;

				case GS_FRONTEND:
					RsEventHandler(rsFRONTENDIDLE, nil);
					if(!FrontEndMenuManager.m_bMenuActive || FrontEndMenuManager.m_bWantToLoad){
						gGameState = GS_INIT_PLAYING_GAME;
						TRACE("gGameState = GS_INIT_PLAYING_GAME;");
					}
					if(FrontEndMenuManager.m_bWantToLoad){
						InitialiseGame();
						FrontEndMenuManager.m_bGameNotLoaded = false;
						gGameState = GS_PLAYING_GAME;
						TRACE("gGameState = GS_PLAYING_GAME;");
					}
					break;

				case GS_INIT_PLAYING_GAME:
					PS4_GnmBoot("loading the game");
					PS4_Log("[start] loading the game");
					InitialiseGame();
					PS4_GnmBoot("game loaded");
					PS4_Log("[start] game loaded");
					FrontEndMenuManager.m_bGameNotLoaded = false;
					gGameState = GS_PLAYING_GAME;
					TRACE("gGameState = GS_PLAYING_GAME;");
					break;

				case GS_PLAYING_GAME:
				{
					float ms = (float)CTimer::GetCurrentTimeInCycles() / (float)CTimer::GetCyclesPerMillisecond();
					if(RwInitialised){
						if(!FrontEndMenuManager.m_PrefsFrameLimiter || (1000.0f / (float)RsGlobal.maxFPS) < ms)
							RsEventHandler(rsIDLE, (void *)TRUE);
						else
							sceKernelUsleep(500);	// don't spin at full speed waiting for the frame
					}
					break;
				}
				}
			}else{
				if(RwCameraBeginUpdate(Scene.camera)){
					RwCameraEndUpdate(Scene.camera);
					ForegroundApp = TRUE;
					RsEventHandler(rsACTIVATE, (void *)TRUE);
				}
			}
		}

		RwInitialised = FALSE;
		FrontEndMenuManager.UnloadTextures();
		if(!FrontEndMenuManager.m_bWantToRestart)
			break;

		CPad::ResetCheats();
		CPad::StopPadsShaking();
		DMAudio.ChangeMusicMode(MUSICMODE_DISABLE);
		CTimer::Stop();

		if(FrontEndMenuManager.m_bWantToLoad){
			CGame::ShutDownForRestart();
			CGame::InitialiseWhenRestarting();
			DMAudio.ChangeMusicMode(MUSICMODE_GAME);
			LoadSplash(GetLevelSplashScreen(CGame::currLevel));
			FrontEndMenuManager.m_bWantToLoad = false;
		}else{
			if(gGameState == GS_PLAYING_GAME)
				CGame::ShutDown();
			CTimer::Stop();
			if(FrontEndMenuManager.m_bFirstTime == true){
				gGameState = GS_INIT_FRONTEND;
				TRACE("gGameState = GS_INIT_FRONTEND;");
			}else{
				gGameState = GS_INIT_PLAYING_GAME;
				TRACE("gGameState = GS_INIT_PLAYING_GAME;");
			}
		}

		FrontEndMenuManager.m_bFirstTime = false;
		FrontEndMenuManager.m_bWantToRestart = false;
	}

	if(gGameState == GS_PLAYING_GAME)
		CGame::ShutDown();

	DMAudio.Terminate();
	_psFreeVideoModeList();
	RsEventHandler(rsRWTERMINATE, nil);
	RsEventHandler(rsTERMINATE, nil);
	return 0;
}

/*
 *****************************************************************************
 * start-up
 *****************************************************************************
 */

// system modules, from the sandbox's /common/lib (as ioQuake3-PS4)
static void
LoadSystemModules(void)
{
	static const char *modules[] = {
		"libSceSysCore",
		"libSceMbus",
		"libSceIpmi",
		"libSceSystemService",
		"libSceUserService",
		"libSceAudioOut",
		"libScePad",
		"libSceVideoOut",
	};
	char path[256];
	const char *sw = sceKernelGetFsSandboxRandomWord();
	for(size_t i = 0; i < sizeof(modules)/sizeof(modules[0]); i++){
		if(sw)
			snprintf(path, sizeof(path), "/%s/common/lib/%s.sprx", sw, modules[i]);
		else
			snprintf(path, sizeof(path), "/system/common/lib/%s.sprx", modules[i]);
		int ret = 0;
		int handle = sceKernelLoadStartModule(path, 0, NULL, 0, NULL, &ret);
		PS4_Log("[sys] %s: 0x%08x", modules[i], (unsigned)handle);
	}
}

extern "C" void
PS4_Exit(int code)
{
	PS4_Log("[exit] %d", code);
	PS4_LogFlush();
	// back to the home screen, as ioQuake3-PS4 (hardware verified); exit()
	// if that returns
	sceSystemServiceLoadExec("exit", NULL);
	// not exit(): the game's static destructors (CColModel ...) free through
	// RenderWare, which may be shut down or never started (a crash on a null
	// function); the log is flushed, there's nothing else to save
	_Exit(code);
}

// The game runs on a thread of its own with a big stack: the main thread's
// stack is the firmware's default, the game was made for the PC's 1 MB+
#define GAME_STACK_SIZE (8*1024*1024)

// GL started on the main thread (PS4GL_Init in main, as ioQuake3-PS4 and
// RetroArch do), its context handed to the game thread
#ifndef __GLIBC__
extern "C" int pthread_attr_get_np(pthread_t, pthread_attr_t *);	// libkernel (pthread.h: _GNU_SOURCE only)
#endif
#ifdef RW_VULKAN
static void*
RunVulkanGame(void *)
{
	PS4_CrashHandlerThisThread();
	GameMain();
	return nil;
}
#else
static bool s_glStarted;
static volatile bool s_threadNoContext;

static void*
GameThread(void *onMain)
{
	bool gl = s_glStarted;
	if(!onMain)
		PS4_CrashHandlerThisThread();
	if(gl && !onMain && !PS4GL_MakeCurrent()){
		// the game runs on the main thread instead (main() sees this)
		s_threadNoContext = true;
		return nil;
	}
	// the game files first: the set-up screen (a system dialog without
	// graphics) says what's missing and waits for it
	if(!PS4_RunSetupScreen())
		PS4_Exit(0);
	if(!gl){
		char msg[1024];
#ifdef PS4_GNM
		snprintf(msg, sizeof(msg), "The graphics driver (PS4GL_GNM) couldn't be started.\n\n%s", PS4GL_GetError());
#else
		snprintf(msg, sizeof(msg), "The PS4's graphics driver (Piglet) couldn't be started.\n\n%s", PS4GL_GetError());
#endif
		PS4_FatalError("Graphics error", msg);
	}
	if(!PS4GL_HaveShaderCompiler())
		PS4_FatalError("Shader compiler missing",
			"The shader compiler libSceShaccVSH.sprx wasn't found. It isn't in the retail firmware: copy the one "
			"RetroArch for PS4 uses to " PS4_DATA_DIR "/modules/ (or /data/self/system/common/lib/) and start reVC again.");

	PS4_Log("[main] game folder: %s", PS4_GetGameRoot());
	PS4_LogFlush();
	PS4_PlayIntro();
	GameMain();
	PS4_Exit(0);
	return nil;
}

#endif

extern "C" const char *g_PS4_BUILD;	// GitSHA1.cpp, made at every build

// What the installed package says about itself (/app0/sce_sys/param.sfo):
// the log then shows which PKG ran, and its CATEGORY (Piglet wants gde)
static void
LogParamSfo(void)
{
	FILE *f = fopen("/app0/sce_sys/param.sfo", "rb");
	if(f == NULL){
		PS4_Log("[sfo] /app0/sce_sys/param.sfo not readable");
		return;
	}
	static uint8_t d[16384];
	size_t n = fread(d, 1, sizeof(d), f);
	fclose(f);
	#define U16(o) ((uint32_t)d[o] | (uint32_t)d[(o)+1]<<8)
	#define U32(o) (U16(o) | U16((o)+2)<<16)
	if(n < 20 || memcmp(d, "\0PSF", 4) != 0){
		PS4_Log("[sfo] not a param.sfo (%zu bytes)", n);
		return;
	}
	uint32_t keys = U32(8), data = U32(12), count = U32(16);
	char line[512];
	int len = 0;
	line[0] = '\0';
	for(uint32_t i = 0; i < count && 20 + i*16 + 16 <= n; i++){
		uint32_t e = 20 + i*16;
		uint32_t k = keys + U16(e), fmt = U16(e+2), vlen = U32(e+4), v = data + U32(e+12);
		if(k >= n || v + vlen > n)
			break;
		const char *key = (const char*)&d[k];
		if(strcmp(key, "CATEGORY") && strcmp(key, "TITLE_ID") && strcmp(key, "APP_VER") &&
		   strcmp(key, "ATTRIBUTE") && strcmp(key, "SYSTEM_VER"))
			continue;
		if(fmt == 0x0404)
			len += snprintf(line + len, sizeof(line) - len, " %s=0x%x", key, U32(v));
		else
			len += snprintf(line + len, sizeof(line) - len, " %s=%.*s", key, (int)strnlen((const char*)&d[v], vlen), (const char*)&d[v]);
		if(len >= (int)sizeof(line))
			break;
	}
	#undef U16
	#undef U32
	PS4_Log("[sfo]%s", line);
}

int
main(int argc, char *argv[])
{
	int memErr = PS4_MemInit();

	PS4_LogOpen(PS4_DATA_DIR);
	PS4_Log("reVC for PS4 (build %s)", g_PS4_BUILD);
	PS4_InstallCrashHandler();
	PS4_GnmBoot("log and crash handler ready");
#ifdef PS4_CRASHTEST
	{ volatile int *p = (volatile int*)16; *p = 1; }
#endif
	PS4_Log("[mem] heap: %s, %zu MB of %s memory, %s (error 0x%08x)", memErr == 0 ? "ok" : "FAILED",
		PS4_MemSize()>>20, PS4_MemIsDirect() ? "direct" : "flexible",
		PS4_MemIsFallback() ? "dlmalloc" : "SceLibcInternal mspace",
		(unsigned)PS4_MemLastError());

	{
		size_t d, f;
		PS4_MemFree(&d, &f);
		PS4_Log("[mem] free for the system: %zu MB direct (largest block), %zu MB flexible", d>>20, f>>20);
	}
	{
		// aligned allocation (OpenAL's al_malloc is posix_memalign) on the heap
		static const size_t aligns[] = { 16, 64, 4096 };
		for(size_t a : aligns){
			void *p = NULL;
			int r = posix_memalign(&p, a, 1000);
			PS4_Log("[mem] posix_memalign(%zu): %d %p%s", a, r, p,
				p && ((uintptr_t)p & (a-1)) ? " MISALIGNED" : "");
			if(r == 0 && p) free(p);
		}
	}
	// OpenAL's warnings too (stderr, in the log)
	setenv("ALSOFT_LOGLEVEL", "2", 0);
	LogParamSfo();
	// can the PKG's own files be read? (on hardware param.sfo couldn't, and
	// the bundled TEXT wasn't found)
	{
		const char *paths[] = { "/app0/eboot.bin", "/app0/gamefiles/TEXT/american.gxt", "/app0/gamefiles/neo/neo.txd" };
		for(size_t i = 0; i < sizeof(paths)/sizeof(paths[0]); i++){
			errno = 0;
			FILE *f = fopen(paths[i], "rb");
			PS4_Log("[app0] fopen %s: %s (errno %d)", paths[i], f ? "ok" : "FAILED", f ? 0 : errno);
			if(f) fclose(f);
		}
		const char *dirs[] = { "/app0", "/app0/gamefiles", "/app0/gamefiles/TEXT" };
		for(size_t i = 0; i < sizeof(dirs)/sizeof(dirs[0]); i++){
			errno = 0;
			DIR *d = opendir(dirs[i]);
			int n = 0;
			char names[256] = "";
			if(d){
				struct dirent *e;
				while((e = readdir(d)) != NULL){
					if(n++ < 8){
						strncat(names, " ", sizeof(names) - strlen(names) - 1);
						strncat(names, e->d_name, sizeof(names) - strlen(names) - 1);
					}
				}
				closedir(d);
			}
			PS4_Log("[app0] opendir %s: %s (errno %d), %d entries:%s", dirs[i], d ? "ok" : "FAILED", d ? 0 : errno, n, names);
		}
	}
	LoadSystemModules();
	// as the toolchain's Piglet sample, before the system service is used
	PS4_Log("[sys] internal SystemService: 0x%08x",
		(unsigned)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE));
	sceSystemServiceHideSplashScreen();
	{
		OrbisUserServiceInitializeParams params;
		memset(&params, 0, sizeof(params));
		params.priority = 700;
		sceUserServiceInitialize(&params);
	}
	PS4_PadInit();

	{
		pthread_attr_t a;
		size_t sz = 0;
		pthread_attr_init(&a);
#ifdef __GLIBC__
		if(pthread_getattr_np(pthread_self(), &a) == 0){
#else
		if(pthread_attr_get_np(pthread_self(), &a) == 0){
#endif
			pthread_attr_getstacksize(&a, &sz);
			pthread_attr_destroy(&a);
		}
		PS4_Log("[main] main thread stack: %zu KB", sz >> 10);
	}
#if PS4_AUDIO_SELFTEST
	PS4_AudioSelfTest();
#endif
#ifdef RW_VULKAN
	if(!PS4_RunSetupScreen())
		PS4_Exit(0);
	PS4_Log("[main] game folder: %s", PS4_GetGameRoot());
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, GAME_STACK_SIZE);
	pthread_t thread;
	int ret = pthread_create(&thread, &attr, RunVulkanGame, nil);
	pthread_attr_destroy(&attr);
	if(ret != 0){
		PS4_Log("[main] couldn't create Vulkan game thread (%d)", ret);
		PS4_FatalError("Startup error", "The Vulkan game thread could not start. See revc.log.");
		PS4_Exit(1);
	}
	pthread_join(thread, nil);
	PS4_Exit(0);
#else
	s_glStarted = PS4GL_Init(NULL, NULL) != 0;
	if(s_glStarted)
		PS4GL_ReleaseCurrent();

	if(!s_glStarted){
		// no graphics: only the set-up check and the error dialog run, on
		// the main thread as ioQuake3-PS4's error dialog (on hardware the
		// dialog crashed when opened from the game thread)
		PS4_Log("[main] no graphics: the error/set-up dialog runs on the main thread");
		GameThread((void*)1);
		PS4_Exit(0);
	}

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, GAME_STACK_SIZE);
	pthread_t thread;
	int ret = pthread_create(&thread, &attr, GameThread, nil);
	pthread_attr_destroy(&attr);
	if(ret == 0){
		pthread_join(thread, nil);
		if(!s_threadNoContext)
			PS4_Exit(0);
		PS4_Log("[main] the GL context couldn't move to the game thread: the game runs on the main thread");
	}else
		PS4_Log("[main] the game thread wasn't created (%d): the game runs on the main thread", ret);
	if(s_glStarted)
		PS4GL_MakeCurrent();
	GameThread((void*)1);
	PS4_Exit(0);
#endif
	return 0;
}

#endif
