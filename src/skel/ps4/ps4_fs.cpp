// ps4_fs.cpp -- the file system side of the PS4 layer.
//
// The working directory: reVC (like the PC game) changes directory and opens
// relative paths all the time. Instead of relying on chdir()/getcwd() inside
// the PS4's sandbox, the process keeps its own working directory: the path
// functions are wrapped at link time (ld --wrap, see ps4/Makefile) and a
// relative path is made absolute from it. Absolute paths go through as they
// are.
//
// The game root: the first of the candidate folders (internal /data or a USB
// drive) that has the PC game's files; the checks are case-insensitive, as
// the files come from Windows.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "ps4_platform.h"

#define PS4_PATH_MAX 1024

extern "C" {
FILE *__real_fopen(const char *path, const char *mode);
int __real_open(const char *path, int flags, ...);
int __real_stat(const char *path, struct stat *st);
int __real_lstat(const char *path, struct stat *st);
int __real_access(const char *path, int mode);
DIR *__real_opendir(const char *path);
int __real_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);
int __real_remove(const char *path);
int __real_unlink(const char *path);
int __real_rename(const char *from, const char *to);
}

static char s_cwd[PS4_PATH_MAX] = "/app0";
static char s_gameRoot[PS4_PATH_MAX] = "";

// <path> made absolute (from the working directory), with '\' as '/' and
// without "." and ".." parts. out is PS4_PATH_MAX bytes.
static const char *
Resolve(const char *path, char *out)
{
	char tmp[PS4_PATH_MAX*2];
	if(path == NULL)
		return NULL;
	if(path[0] == '/' || path[0] == '\\')
		snprintf(tmp, sizeof(tmp), "%s", path);
	else
		snprintf(tmp, sizeof(tmp), "%s/%s", s_cwd, path);

	// split into parts and rebuild
	const char *parts[256];
	size_t lens[256];
	int n = 0;
	const char *p = tmp;
	while(*p){
		while(*p == '/' || *p == '\\') p++;
		if(*p == '\0') break;
		const char *start = p;
		while(*p && *p != '/' && *p != '\\') p++;
		size_t len = p - start;
		if(len == 1 && start[0] == '.')
			continue;
		if(len == 2 && start[0] == '.' && start[1] == '.'){
			if(n > 0) n--;
			continue;
		}
		if(n < 256){
			parts[n] = start;
			lens[n] = len;
			n++;
		}
	}
	size_t o = 0;
	for(int i = 0; i < n; i++){
		if(o + 1 + lens[i] >= PS4_PATH_MAX - 1)
			break;
		out[o++] = '/';
		memcpy(out + o, parts[i], lens[i]);
		o += lens[i];
	}
	if(o == 0)
		out[o++] = '/';
	out[o] = '\0';
	return out;
}

static bool
IsDir(const char *abspath)
{
	DIR *d = __real_opendir(abspath);
	if(d == NULL)
		return false;
	closedir(d);
	return true;
}

extern "C" {

FILE *
__wrap_fopen(const char *path, const char *mode)
{
	char buf[PS4_PATH_MAX];
	return __real_fopen(Resolve(path, buf), mode);
}

int
__wrap_open(const char *path, int flags, ...)
{
	char buf[PS4_PATH_MAX];
	int mode = 0;
	if(flags & O_CREAT){
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	return __real_open(Resolve(path, buf), flags, mode);
}

int
__wrap_stat(const char *path, struct stat *st)
{
	char buf[PS4_PATH_MAX];
	return __real_stat(Resolve(path, buf), st);
}

int
__wrap_lstat(const char *path, struct stat *st)
{
	char buf[PS4_PATH_MAX];
	return __real_lstat(Resolve(path, buf), st);
}

int
__wrap_access(const char *path, int mode)
{
	char buf[PS4_PATH_MAX];
	return __real_access(Resolve(path, buf), mode);
}

DIR *
__wrap_opendir(const char *path)
{
	char buf[PS4_PATH_MAX];
	return __real_opendir(Resolve(path, buf));
}

int
__wrap_mkdir(const char *path, mode_t mode)
{
	char buf[PS4_PATH_MAX];
	return __real_mkdir(Resolve(path, buf), mode);
}

int
__wrap_rmdir(const char *path)
{
	char buf[PS4_PATH_MAX];
	return __real_rmdir(Resolve(path, buf));
}

int
__wrap_remove(const char *path)
{
	char buf[PS4_PATH_MAX];
	return __real_remove(Resolve(path, buf));
}

int
__wrap_unlink(const char *path)
{
	char buf[PS4_PATH_MAX];
	return __real_unlink(Resolve(path, buf));
}

int
__wrap_rename(const char *from, const char *to)
{
	char buf1[PS4_PATH_MAX], buf2[PS4_PATH_MAX];
	return __real_rename(Resolve(from, buf1), Resolve(to, buf2));
}

int
__wrap_chdir(const char *path)
{
	char buf[PS4_PATH_MAX];
	if(path == NULL || path[0] == '\0'){
		errno = ENOENT;
		return -1;
	}
	Resolve(path, buf);
	if(!IsDir(buf)){
		errno = ENOENT;
		return -1;
	}
	strcpy(s_cwd, buf);
	return 0;
}

char *
__wrap_getcwd(char *buf, size_t size)
{
	size_t len = strlen(s_cwd);
	if(buf == NULL){
		size_t n = size > len ? size : len + 1;
		buf = (char*)malloc(n);
		if(buf == NULL){
			errno = ENOMEM;
			return NULL;
		}
		size = n;
	}
	if(size <= len){
		errno = ERANGE;
		return NULL;
	}
	memcpy(buf, s_cwd, len + 1);
	return buf;
}

// No symbolic links to follow here: the path made absolute; NULL (with the
// buffer still filled, as glibc does) when it doesn't exist.
char *
__wrap_realpath(const char *path, char *resolved)
{
	char buf[PS4_PATH_MAX];
	if(path == NULL){
		errno = EINVAL;
		return NULL;
	}
	Resolve(path, buf);
	if(resolved == NULL){
		resolved = (char*)malloc(PS4_PATH_MAX);
		if(resolved == NULL){
			errno = ENOMEM;
			return NULL;
		}
	}
	strcpy(resolved, buf);
	if(__real_access(buf, F_OK) != 0){
		errno = ENOENT;
		return NULL;
	}
	return resolved;
}

} // extern "C"

// ---------------------------------------------------------------------------
// the game root
// ---------------------------------------------------------------------------

static const char *s_candidates[] = {
	PS4_DATA_DIR,
	"/mnt/usb0/reVC",
	"/mnt/usb1/reVC",
	"/mnt/usb2/reVC",
	"/mnt/usb3/reVC",
	"/data/GTAVC",
	"/mnt/usb0/GTAVC",
	"/mnt/usb1/GTAVC",
};

struct RequiredFile { const char *path, *desc; };
// What a GTA Vice City PC installation has and the game can't start without.
// (models/generic.txd etc. come with reVC, in the PKG. The PKG's TEXT
// wasn't found on hardware, so the PC game's TEXT is required too.)
static const RequiredFile s_required[] = {
	{ "data/gta_vc.dat",  "data folder" },
	{ "data/main.scm",    "data folder (mission script)" },
	{ "models/gta3.img",  "models folder (gta3.img)" },
	{ "models/gta3.dir",  "models folder (gta3.dir)" },
	{ "models/fonts.txd", "models folder (fonts.txd)" },
	{ "anim/ped.ifp",     "anim folder" },
	{ "audio/sfx.raw",    "audio folder (sfx.raw)" },
	{ "audio/sfx.sdt",    "audio folder (sfx.sdt)" },
	{ "txd/loadsc0.txd",  "txd folder (loading screens)" },
	{ "text/american.gxt", "TEXT folder (game text)" },
};

extern "C" int
PS4_NumRequiredFiles(void)
{
	return (int)(sizeof(s_required)/sizeof(s_required[0]));
}

extern "C" const char *
PS4_RequiredFile(int i)
{
	return s_required[i].path;
}

extern "C" const char *
PS4_RequiredFileDesc(int i)
{
	return s_required[i].desc;
}

// <rel> under <root>, each part matched without regard to case
extern "C" int
PS4_FileExistsCI(const char *root, const char *rel)
{
	char cur[PS4_PATH_MAX];
	snprintf(cur, sizeof(cur), "%s", root);
	const char *p = rel;
	while(*p){
		while(*p == '/' || *p == '\\') p++;
		if(*p == '\0') break;
		char part[256];
		size_t len = 0;
		while(*p && *p != '/' && *p != '\\' && len < sizeof(part)-1)
			part[len++] = *p++;
		part[len] = '\0';

		DIR *d = __real_opendir(cur);
		if(d == NULL)
			return 0;
		struct dirent *e;
		bool found = false;
		while((e = readdir(d)) != NULL){
			if(strcasecmp(e->d_name, part) == 0){
				size_t l = strlen(cur);
				snprintf(cur + l, sizeof(cur) - l, "/%s", e->d_name);
				found = true;
				break;
			}
		}
		closedir(d);
		if(!found)
			return 0;
	}
	// the last part has to be a file (not a folder) that opens
	DIR *dir = __real_opendir(cur);
	if(dir){
		closedir(dir);
		return 0;
	}
	FILE *f = __real_fopen(cur, "rb");
	if(f == NULL)
		return 0;
	fclose(f);
	return 1;
}

extern "C" int
PS4_CheckGameRoots(PS4RootCheck *checks, int *numChecks)
{
	int n = (int)(sizeof(s_candidates)/sizeof(s_candidates[0]));
	if(n > PS4_MAX_ROOTS) n = PS4_MAX_ROOTS;
	int use = -1;
	for(int i = 0; i < n; i++){
		PS4RootCheck *c = &checks[i];
		memset(c, 0, sizeof(*c));
		snprintf(c->root, sizeof(c->root), "%s", s_candidates[i]);
		c->total = PS4_NumRequiredFiles();
		c->present = IsDir(c->root);
		if(!c->present){
			c->missingMask = (1u << c->total) - 1;
			continue;
		}
		for(int f = 0; f < c->total; f++){
			if(PS4_FileExistsCI(c->root, s_required[f].path))
				c->found++;
			else
				c->missingMask |= 1u << f;
		}
		if(use < 0 && c->found == c->total)
			use = i;
	}
	*numChecks = n;
	return use;
}

extern "C" void
PS4_SetGameRoot(const char *root)
{
	char buf[PS4_PATH_MAX];
	Resolve(root, buf);
	strcpy(s_gameRoot, buf);
	strcpy(s_cwd, buf);
}

extern "C" const char *
PS4_GetGameRoot(void)
{
	return s_gameRoot;
}

extern "C" void
PS4_MakeDirs(const char *path)
{
	char buf[PS4_PATH_MAX];
	Resolve(path, buf);
	for(char *p = buf + 1; *p; p++){
		if(*p == '/'){
			*p = '\0';
			__real_mkdir(buf, 0777);
			*p = '/';
		}
	}
	__real_mkdir(buf, 0777);
}
