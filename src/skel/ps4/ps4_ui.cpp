// ps4_ui.cpp -- the screens reVC shows before the game can start:
//  - the set-up screen, while the game files (from the user's own GTA Vice
//    City for PC) or Piglet's shader compiler aren't there: what is missing,
//    where to copy it, checked again with Cross (and every few seconds, for
//    a USB drive plugged in later); Circle quits;
//  - a fatal error (a shader that doesn't compile, ...), Cross quits.
//
// The screen is drawn on the CPU into a 1920x1080 image and shown as one
// texture. It doesn't need the shader compiler: it uses the texture shader of
// the firmware's libScePrecompiledShaders (WebKit's, as OpenOrbis' Piglet
// sample does), our own GLSL when that isn't there and the compiler is, and a
// system message dialog when there is no graphics at all.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <orbis/Pigletv2VSH.h>
#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/CommonDialog.h>
#include <orbis/MsgDialog.h>

#include "ps4_platform.h"
#include "ps4_font.h"

#define W 1920
#define H 1080

static uint8_t *s_canvas;	// RGBA, row 0 at the top
static GLuint s_tex;
static bool s_glReady;

// ---------------------------------------------------------------------------
// drawing on the canvas
// ---------------------------------------------------------------------------

struct Col { uint8_t r, g, b; };

static inline void
Blend(int x, int y, Col c, int a)
{
	if((unsigned)x >= W || (unsigned)y >= H || a <= 0)
		return;
	uint8_t *p = s_canvas + (y*W + x)*4;
	if(a >= 255){
		p[0] = c.r; p[1] = c.g; p[2] = c.b;
	}else{
		p[0] = (uint8_t)((c.r*a + p[0]*(255-a))/255);
		p[1] = (uint8_t)((c.g*a + p[1]*(255-a))/255);
		p[2] = (uint8_t)((c.b*a + p[2]*(255-a))/255);
	}
	p[3] = 255;
}

static void
Background(void)
{
	// a Vice City dusk: purple at the top, teal at the bottom
	for(int y = 0; y < H; y++){
		float t = (float)y/(H-1);
		uint8_t r = (uint8_t)(38*(1-t) + 8*t);
		uint8_t g = (uint8_t)(12*(1-t) + 38*t);
		uint8_t b = (uint8_t)(62*(1-t) + 58*t);
		uint8_t *p = s_canvas + y*W*4;
		for(int x = 0; x < W; x++){
			p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
			p += 4;
		}
	}
}

static void
FillRect(int x0, int y0, int w, int h, Col c, int a)
{
	for(int y = y0; y < y0+h; y++)
		for(int x = x0; x < x0+w; x++)
			Blend(x, y, c, a);
}

// a rectangle with rounded corners (radius r), alpha a
static void
Panel(int x0, int y0, int w, int h, int r, Col c, int a)
{
	for(int y = y0; y < y0+h; y++)
		for(int x = x0; x < x0+w; x++){
			float dx = 0.0f, dy = 0.0f;
			if(x < x0+r) dx = (float)(x0+r - x);
			else if(x >= x0+w-r) dx = (float)(x - (x0+w-r-1));
			if(y < y0+r) dy = (float)(y0+r - y);
			else if(y >= y0+h-r) dy = (float)(y - (y0+h-r-1));
			float d = sqrtf(dx*dx + dy*dy);
			float cov = (float)r + 0.5f - d;
			if(cov <= 0.0f) continue;
			if(cov > 1.0f) cov = 1.0f;
			Blend(x, y, c, (int)(a*cov));
		}
}

struct Font {
	int height, ascent, atlasWidth;
	const PS4Glyph *glyphs;
	const unsigned char *atlas;
};
static const Font s_body = { fontBody_height, fontBody_ascent, fontBody_atlasWidth, fontBody_glyphs, fontBody_atlas };
static const Font s_title = { fontTitle_height, fontTitle_ascent, fontTitle_atlasWidth, fontTitle_glyphs, fontTitle_atlas };

static const PS4Glyph &
Glyph(const Font &f, char c)
{
	unsigned char u = (unsigned char)c;
	if(u < 32 || u > 126) u = '?';
	return f.glyphs[u - 32];
}

static int
TextWidth(const Font &f, const char *s, int len = -1)
{
	int w = 0;
	for(int i = 0; s[i] && (len < 0 || i < len); i++)
		w += Glyph(f, s[i]).advance;
	return w;
}

// returns the x after the text
static int
Text(const Font &f, int x, int y, const char *s, Col c, int len = -1)
{
	for(int i = 0; s[i] && (len < 0 || i < len); i++){
		const PS4Glyph &g = Glyph(f, s[i]);
		int gx = x + g.left;
		for(int yy = 0; yy < f.height; yy++){
			const unsigned char *row = f.atlas + yy*f.atlasWidth + g.x;
			for(int xx = 0; xx < g.w; xx++)
				if(row[xx])
					Blend(gx + xx, y + yy, c, row[xx]);
		}
		x += g.advance;
	}
	return x;
}

// word-wrapped at maxW; '\n' breaks; returns the y after the last line
static int
TextWrapped(const Font &f, int x, int y, int maxW, const char *s, Col c, int lineGap = 6)
{
	while(*s){
		// the longest run of words that fits
		int len = 0, lastSpace = -1;
		while(s[len] && s[len] != '\n'){
			if(s[len] == ' ') lastSpace = len;
			if(TextWidth(f, s, len+1) > maxW){
				if(lastSpace > 0) len = lastSpace;
				break;
			}
			len++;
		}
		if(len == 0 && s[0] && s[0] != '\n') len = 1;
		Text(f, x, y, s, c, len);
		y += f.height + lineGap;
		s += len;
		if(*s == ' ' || *s == '\n') s++;
	}
	return y;
}

static float
SegDist(float px, float py, float ax, float ay, float bx, float by)
{
	float vx = bx-ax, vy = by-ay, wx = px-ax, wy = py-ay;
	float t = (wx*vx + wy*vy)/(vx*vx + vy*vy);
	if(t < 0) t = 0; else if(t > 1) t = 1;
	float dx = ax + t*vx - px, dy = ay + t*vy - py;
	return sqrtf(dx*dx + dy*dy);
}

enum { ICON_CROSS, ICON_CIRCLE };
// a PlayStation button: a dark disc with the symbol in its colour
static void
ButtonIcon(int cx, int cy, int which)
{
	const float R = 24.0f;
	Col disc = { 20, 20, 28 };
	Col sym = which == ICON_CROSS ? Col{ 120, 170, 255 } : Col{ 255, 100, 110 };
	for(int y = cy-26; y <= cy+26; y++)
		for(int x = cx-26; x <= cx+26; x++){
			float dx = x - cx, dy = y - cy;
			float d = sqrtf(dx*dx + dy*dy);
			float cov = R + 0.5f - d;
			if(cov <= 0) continue;
			Blend(x, y, disc, (int)(230*fminf(cov, 1.0f)));
			float s;
			if(which == ICON_CROSS)
				s = fminf(SegDist(x, y, cx-10, cy-10, cx+10, cy+10), SegDist(x, y, cx-10, cy+10, cx+10, cy-10));
			else
				s = fabsf(d - 11.0f);
			float sc = 3.0f + 0.5f - s;
			if(sc > 0)
				Blend(x, y, sym, (int)(255*fminf(sc, 1.0f)));
		}
}

// ---------------------------------------------------------------------------
// showing the canvas
// ---------------------------------------------------------------------------

struct ShaderBlob {
	char *ident;
	unsigned char hash[16];
	uint64_t len;
	unsigned char *code;
};

static GLuint s_prog;
static bool s_progTexmap;	// the firmware's texmap shader (else ours)
static GLint s_uModelView, s_uProjection, s_uTexSpace, s_uOpacity, s_uSampler, s_aVertex, s_aTex;

static bool
LoadTexmapShader(void)
{
	char path[256];
	int handle = -1;
	const char *sw = sceKernelGetFsSandboxRandomWord();
	if(sw){
		snprintf(path, sizeof(path), "/%s/common/lib/libScePrecompiledShaders.sprx", sw);
		handle = sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
	}
	if(handle < 0)
		handle = sceKernelLoadStartModule("/system/common/lib/libScePrecompiledShaders.sprx", 0, NULL, 0, NULL, NULL);
	PS4_Log("[ui] libScePrecompiledShaders: 0x%08x", (unsigned)handle);
	if(handle < 0)
		return false;
	void *addr = NULL;
	if(sceKernelDlsym(handle, "scePrecompiledShaderEntries", &addr) != 0 || addr == NULL){
		PS4_Log("[ui] scePrecompiledShaderEntries not found");
		return false;
	}
	ShaderBlob *entries = (ShaderBlob*)addr;
	ShaderBlob *vs = NULL, *fs = NULL;
	for(ShaderBlob *e = entries; e->ident; e++){
		if(strcmp(e->ident, "texmap/v_2.vert") == 0) vs = e;
		else if(strcmp(e->ident, "texmap/f_2.frag") == 0) fs = e;
	}
	if(vs == NULL || fs == NULL){
		PS4_Log("[ui] texmap shaders not in the table");
		return false;
	}
	GLuint v = glCreateShader(GL_VERTEX_SHADER);
	GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderBinary(1, &v, 0, vs->code, (GLsizei)vs->len);
	glShaderBinary(1, &f, 0, fs->code, (GLsizei)fs->len);
	GLuint p = glCreateProgram();
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	glDeleteShader(v);
	glDeleteShader(f);
	GLint linked = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &linked);
	s_uModelView = glGetUniformLocation(p, "u_modelViewMatrix");
	s_uProjection = glGetUniformLocation(p, "u_projectionMatrix");
	s_uTexSpace = glGetUniformLocation(p, "u_textureSpaceMatrix");
	s_uOpacity = glGetUniformLocation(p, "u_opacity");
	s_uSampler = glGetUniformLocation(p, "s_sampler");
	s_aVertex = glGetAttribLocation(p, "a_vertex");
	if(!linked || s_uModelView < 0 || s_uProjection < 0 || s_uSampler < 0 || s_aVertex < 0){
		PS4_Log("[ui] texmap shader unusable (link %d)", linked);
		glDeleteProgram(p);
		return false;
	}
	s_prog = p;
	s_progTexmap = true;
	return true;
}

static bool
LoadOwnShader(void)
{
	if(!PS4GL_HaveShaderCompiler())
		return false;
	static const char *vsrc =
		"attribute vec2 a_pos;\n"
		"attribute vec2 a_tex;\n"
		"varying vec2 v_tex;\n"
		"void main()\n"
		"{\n"
		"	v_tex = a_tex;\n"
		"	gl_Position = vec4(a_pos, 0.0, 1.0);\n"
		"}\n";
	static const char *fsrc =
		"precision mediump float;\n"
		"varying vec2 v_tex;\n"
		"uniform sampler2D u_tex;\n"
		"void main()\n"
		"{\n"
		"	gl_FragColor = texture2D(u_tex, v_tex);\n"
		"}\n";
	GLuint v = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(v, 1, &vsrc, NULL);
	glCompileShader(v);
	GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(f, 1, &fsrc, NULL);
	glCompileShader(f);
	GLint okv = 0, okf = 0;
	glGetShaderiv(v, GL_COMPILE_STATUS, &okv);
	glGetShaderiv(f, GL_COMPILE_STATUS, &okf);
	GLuint p = glCreateProgram();
	glBindAttribLocation(p, 0, "a_pos");
	glBindAttribLocation(p, 1, "a_tex");
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	glDeleteShader(v);
	glDeleteShader(f);
	GLint linked = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &linked);
	if(!okv || !okf || !linked){
		glDeleteProgram(p);
		return false;
	}
	s_prog = p;
	s_progTexmap = false;
	s_aVertex = 0;
	s_aTex = 1;
	s_uSampler = glGetUniformLocation(p, "u_tex");
	return true;
}

static bool
InitGL(void)
{
#ifdef REVC_PS4_VULKAN
	return false;
#endif
	if(s_glReady)
		return true;
	int w, h;
	if(!PS4GL_Init(&w, &h))
		return false;
#ifdef PS4_GNM
	// the firmware's texmap shader is Piglet's format: ours (precompiled)
	if(!LoadOwnShader()){
#else
	if(!LoadTexmapShader() && !LoadOwnShader()){
#endif
		PS4_Log("[ui] no shader to draw with");
		return false;
	}
	glGenTextures(1, &s_tex);
	glBindTexture(GL_TEXTURE_2D, s_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, 0);
	s_glReady = true;
	return true;
}

static void
Upload(void)
{
	glBindTexture(GL_TEXTURE_2D, s_tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, s_canvas);
	glBindTexture(GL_TEXTURE_2D, 0);
}

static void
Present(void)
{
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glViewport(0, 0, W, H);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glUseProgram(s_prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, s_tex);
	glUniform1i(s_uSampler, 0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	if(s_progTexmap){
		// as OpenOrbis' Piglet sample: a unit quad (x, y, u, v) scaled to the
		// screen by the model-view matrix, y down
		static const GLfloat quad[] = {
			0.0f, 1.0f, 0.0f, 1.0f,
			1.0f, 0.0f, 1.0f, 0.0f,
			0.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 1.0f,
			1.0f, 1.0f, 1.0f, 1.0f,
			1.0f, 0.0f, 1.0f, 0.0f,
		};
		GLfloat ident[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
		GLfloat model[16] = { (float)W,0,0,0, 0,(float)H,0,0, 0,0,1,0, 0,0,0,1 };
		// glm::ortho(0, W, H, 0, -1, 1), column major
		GLfloat proj[16] = { 2.0f/W,0,0,0, 0,-2.0f/H,0,0, 0,0,-1,0, -1,1,0,1 };
		glUniformMatrix4fv(s_uModelView, 1, GL_FALSE, model);
		glUniformMatrix4fv(s_uProjection, 1, GL_FALSE, proj);
		if(s_uTexSpace >= 0) glUniformMatrix4fv(s_uTexSpace, 1, GL_FALSE, ident);
		if(s_uOpacity >= 0) glUniform1f(s_uOpacity, 1.0f);
		glVertexAttribPointer(s_aVertex, 4, GL_FLOAT, GL_FALSE, 4*sizeof(GLfloat), quad);
		glEnableVertexAttribArray(s_aVertex);
		glDrawArrays(GL_TRIANGLES, 0, 6);
		glDisableVertexAttribArray(s_aVertex);
	}else{
		// clip-space positions; texture row 0 is the top of the screen
		static const GLfloat pos[] = { -1,-1, 1,-1, -1,1, 1,1 };
		static const GLfloat tex[] = { 0,1, 1,1, 0,0, 1,0 };
		glVertexAttribPointer(s_aVertex, 2, GL_FLOAT, GL_FALSE, 0, pos);
		glVertexAttribPointer(s_aTex, 2, GL_FLOAT, GL_FALSE, 0, tex);
		glEnableVertexAttribArray(s_aVertex);
		glEnableVertexAttribArray(s_aTex);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisableVertexAttribArray(s_aVertex);
		glDisableVertexAttribArray(s_aTex);
	}
	glBindTexture(GL_TEXTURE_2D, 0);
	glUseProgram(0);
	PS4GL_SwapBuffers();
}

static void
ReleaseGL(void)
{
	if(!s_glReady)
		return;
	glDeleteTextures(1, &s_tex);
	glDeleteProgram(s_prog);
	s_tex = 0;
	s_prog = 0;
	s_glReady = false;
}

// ---------------------------------------------------------------------------
// the system dialog, when there are no graphics
// ---------------------------------------------------------------------------

static void
SystemDialog(const char *msg)
{
	PS4_Log("[ui] system dialog: %s", msg);
	// ioQuake3-PS4's sequence (hardware verified): the common dialog
	// module, then sceMsgDialogInitialize. On hardware, the earlier
	// sceSysmoduleLoadModule(MESSAGE_DIALOG) + sceCommonDialogInitialize
	// crashed (CE-34878-0); sceCommonDialogInitialize is only a retry, when
	// the dialog says it isn't initialised (shadPS4 wants it).
	// Each step logged on its own: the log shows which one a crash is in.
	static bool loaded, commonInit;
	if(!loaded){
		loaded = true;
		PS4_Log("[ui] sceSysmoduleLoadModuleInternal(COMMON_DIALOG)...");
		int r1 = (int)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
		PS4_Log("[ui]   0x%08x", (unsigned)r1);
	}
	PS4_Log("[ui] sceMsgDialogInitialize...");
	int r3 = sceMsgDialogInitialize();
	PS4_Log("[ui]   0x%08x", (unsigned)r3);

	OrbisMsgDialogUserMessageParam userMsg;
	memset(&userMsg, 0, sizeof(userMsg));
	userMsg.buttonType = ORBIS_MSG_DIALOG_BUTTON_TYPE_OK;
	userMsg.msg = msg;

	OrbisMsgDialogParam param;
	memset(&param, 0, sizeof(param));
	param.baseParam.size = sizeof(param.baseParam);
	param.baseParam.magic = ORBIS_COMMON_DIALOG_MAGIC_NUMBER;
	param.size = sizeof(param);
	param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
	param.userMsgParam = &userMsg;

	int r4 = sceMsgDialogOpen(&param);
	PS4_Log("[ui] sceMsgDialogOpen: 0x%08x", (unsigned)r4);
	if(r4 != 0 && !commonInit){
		commonInit = true;
		PS4_Log("[ui] sceCommonDialogInitialize...");
		int r2 = sceCommonDialogInitialize();
		PS4_Log("[ui]   0x%08x; sceMsgDialogInitialize...", (unsigned)r2);
		r3 = sceMsgDialogInitialize();
		PS4_Log("[ui]   0x%08x", (unsigned)r3);
		r4 = sceMsgDialogOpen(&param);
		PS4_Log("[ui] sceMsgDialogOpen: 0x%08x", (unsigned)r4);
	}
	if(r4 == 0){
		while(sceMsgDialogUpdateStatus() != ORBIS_COMMON_DIALOG_STATUS_FINISHED)
			sceKernelUsleep(16000);
		sceMsgDialogClose();
	}
	sceMsgDialogTerminate();
}

// ---------------------------------------------------------------------------
// the screens
// ---------------------------------------------------------------------------

static const Col kWhite = { 240, 240, 245 };
static const Col kDim = { 175, 175, 195 };
static const Col kPink = { 255, 105, 180 };
static const Col kCyan = { 90, 215, 230 };
static const Col kGreen = { 110, 230, 140 };
static const Col kRed = { 255, 110, 110 };
static const Col kBlack = { 0, 0, 0 };

static void
Footer(const char *cross, const char *circle)
{
	int y = H - 100;
	int x = 140;
	if(cross){
		ButtonIcon(x + 24, y + 22, ICON_CROSS);
		x = Text(s_body, x + 60, y, cross, kWhite) + 60;
	}
	if(circle){
		ButtonIcon(x + 24, y + 22, ICON_CIRCLE);
		Text(s_body, x + 60, y, circle, kWhite);
	}
}

static void
Header(const char *subtitle)
{
	FillRect(0, 0, W, 8, kPink, 255);
	int x = Text(s_title, 140, 70, "reVC", kPink);
	Text(s_title, x + 20, 70, "for PS4", kWhite);
	if(subtitle)
		Text(s_body, 140, 70 + s_title.height + 6, subtitle, kCyan);
}

static void
DrawSetupScreen(const PS4RootCheck *checks, int numChecks, bool shacc)
{
	Background();
	Header("GTA Vice City, from your own copy of the PC game");

	// the folder that's closest to being complete (the internal one if none)
	int best = 0;
	for(int i = 1; i < numChecks; i++)
		if(checks[i].present && checks[i].found > checks[best].found)
			best = i;
	const PS4RootCheck &c = checks[best];
	bool filesOk = c.found == c.total;

	Panel(110, 200, W - 220, 750, 24, kBlack, 120);
	int y = 225;
	int x = 150, maxW = W - 300;
	if(!filesOk){
		Text(s_title, x, y, "The game files were not found", kWhite);
		y += s_title.height + 10;
		y = TextWrapped(s_body, x, y, maxW,
			"Copy the anim, audio, data, models, TEXT and txd folders of your GTA Vice City (PC) installation "
			"to " PS4_DATA_DIR " (by FTP, e.g. GoldHEN's FTP server), or to a folder reVC on a USB drive.", kDim);
	}else{
		Text(s_title, x, y, "The game files are there", kGreen);
		y += s_title.height + 14;
	}
	y += 14;

	char line[512];
	if(c.present)
		snprintf(line, sizeof(line), "%s: %d of %d found", c.root, c.found, c.total);
	else
		snprintf(line, sizeof(line), "%s: the folder doesn't exist", c.root);
	Text(s_body, x, y, line, filesOk ? kGreen : kCyan);
	y += s_body.height + 8;

	// the files, in two columns
	int n = PS4_NumRequiredFiles();
	int colW = (maxW - 40) / 2;
	int rows = (n + 1) / 2;
	for(int i = 0; i < n; i++){
		int cx = x + 20 + (i / rows) * colW;
		int cy = y + (i % rows) * (s_body.height + 4);
		bool ok = (c.missingMask & (1u << i)) == 0;
		Text(s_body, cx, cy, ok ? "OK" : "--", ok ? kGreen : kRed);
		snprintf(line, sizeof(line), "%s", PS4_RequiredFileDesc(i));
		Text(s_body, cx + 70, cy, line, ok ? kWhite : kDim);
	}
	y += rows * (s_body.height + 4) + 24;

#ifdef PS4_GNM
	// (the GNM build's shaders are precompiled: nothing to show)
	if(shacc){
	}else
#endif
	if(shacc){
		Text(s_body, x, y, "Shader compiler (libSceShaccVSH.sprx): found", kGreen);
		y += s_body.height + 8;
	}else{
		Text(s_body, x, y, "Shader compiler (libSceShaccVSH.sprx): not found", kRed);
		y += s_body.height + 6;
		y = TextWrapped(s_body, x + 20, y, maxW - 20,
			"The graphics driver needs it for the game's shaders; it isn't in the retail firmware. Copy "
			"the one RetroArch for PS4 uses to " PS4_DATA_DIR "/modules/ and start reVC again.", kDim);
	}

	Footer("Check again", "Quit");
}

extern "C" int
PS4_RunSetupScreen(void)
{
	PS4RootCheck checks[PS4_MAX_ROOTS];
	int numChecks = 0;
	int use = PS4_CheckGameRoots(checks, &numChecks);
	#if defined(REVC_PS4_VULKAN)
	const bool shacc = true;
#else
	bool shacc = PS4GL_HaveShaderCompiler();
#endif
	if(use >= 0 && shacc){
		PS4_SetGameRoot(checks[use].root);
		return 1;
	}

	if(s_canvas == NULL)
		s_canvas = (uint8_t*)malloc(W*H*4);
	if(s_canvas == NULL || !InitGL()){
		// no graphics: the same in a system dialog, the files checked again
		// after each OK. Once they're there, the caller reports what else is
		// wrong (the graphics driver, the shader compiler).
		while(use < 0){
			int best = 0;
			for(int i = 1; i < numChecks; i++)
				if(checks[i].present && checks[i].found > checks[best].found)
					best = i;
			const PS4RootCheck &c = checks[best];
			char missing[512] = "";
			for(int i = 0; i < PS4_NumRequiredFiles(); i++)
				if(c.missingMask & (1u << i)){
					size_t l = strlen(missing);
					snprintf(missing + l, sizeof(missing) - l, "%s%s", l ? ", " : "", PS4_RequiredFile(i));
				}
			char msg[1024];
			snprintf(msg, sizeof(msg),
				"The GTA Vice City (PC) game files were not found.\n\n"
				"Copy the folders anim, audio, data, models, TEXT and txd of your PC installation to "
				PS4_DATA_DIR " (or to a folder reVC on a USB drive).\n\n"
				"%s: %d of %d found. Missing: %s\n\n"
				"Press OK to check again (the HOME button quits).",
				c.root, c.found, c.total, missing);
			PS4_Log("[ui] game files missing (%s: %d of %d)", c.root, c.found, c.total);
			SystemDialog(msg);
			use = PS4_CheckGameRoots(checks, &numChecks);
		}
		PS4_Log("[ui] game files found in %s", checks[use].root);
		PS4_SetGameRoot(checks[use].root);
		return 1;
	}

	PS4_Log("[ui] set-up screen: game files %s, shader compiler %s",
		use >= 0 ? "found" : "missing", shacc ? "found" : "missing");
	DrawSetupScreen(checks, numChecks, shacc);
	Upload();

	uint32_t prev = 0xFFFFFFFF;	// no edge for a button held at start-up
	uint64_t lastCheck = sceKernelGetProcessTime();
	for(;;){
		PS4_PadRead();
		uint32_t b = PS4_PadButtons();
		uint32_t pressed = b & ~prev;
		prev = b;

		bool recheck = false;
		if(pressed & ORBIS_PAD_BUTTON_CIRCLE){
			PS4_Log("[ui] quit from the set-up screen");
			ReleaseGL();
			return 0;
		}
		if(pressed & ORBIS_PAD_BUTTON_CROSS)
			recheck = true;
		uint64_t now = sceKernelGetProcessTime();
		if(now - lastCheck > 4000000)	// every 4 s: a USB drive plugged in
			recheck = true;
		if(recheck){
			lastCheck = now;
			use = PS4_CheckGameRoots(checks, &numChecks);
			if(use >= 0 && shacc){
				PS4_Log("[ui] game files found in %s", checks[use].root);
				PS4_SetGameRoot(checks[use].root);
				ReleaseGL();
				return 1;
			}
			DrawSetupScreen(checks, numChecks, shacc);
			Upload();
		}
		Present();
		sceKernelUsleep(16000);
	}
}

extern "C" void
PS4_FatalError(const char *title, const char *message)
{
	PS4_Log("[fatal] %s: %s", title, message);
	PS4_LogFlush();
	// GL state may be anything (librw was drawing): start from a clean slate
	if(s_canvas == NULL)
		s_canvas = (uint8_t*)malloc(W*H*4);
	if(s_canvas && (s_glReady || InitGL())){
		Background();
		Header(NULL);
		Panel(110, 200, W - 220, 750, 24, kBlack, 120);
		Text(s_title, 150, 225, title, kRed);
		TextWrapped(s_body, 150, 225 + s_title.height + 20, W - 300, message, kWhite);
		Text(s_body, 150, 880, "The log is in " PS4_DATA_DIR "/revc.log", kDim);
		Footer("Quit", NULL);
		Upload();
		uint32_t prev = 0xFFFFFFFF;
		for(;;){
			PS4_PadRead();
			uint32_t b = PS4_PadButtons();
			if(b & ~prev & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE))
				break;
			prev = b;
			Present();
			sceKernelUsleep(16000);
		}
	}else{
		char msg[2048];
		snprintf(msg, sizeof(msg), "%s\n\n%s", title, message);
		SystemDialog(msg);
	}
	PS4_Exit(1);
}
