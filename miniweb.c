/////////////////////////////////////////////////////////////////////////////
//
// miniweb.c
//
// MiniWeb start-up code
//
// MiniWeb Reloaded additions:
//  - choice of the network interface (IP address) to listen on, at start-up
//    (interactive menu, or -i option)
//  - file upload from the web page into <webroot>/files, with a JSON API
//    used by htdocs/index.htm to show the list of downloadable files
//
/////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "httppil.h"
#include "httpapi.h"
#include "revision.h"

#ifdef WIN32
#include <iphlpapi.h>
#include <direct.h>
#define MW_MKDIR(d) _mkdir(d)
#define MW_ISATTY() _isatty(_fileno(stdin))
#define MW_FILEMODE (_S_IREAD | _S_IWRITE)
#define DIRSEP '\\'
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <dirent.h>
#define MW_MKDIR(d) mkdir(d, 0755)
#define MW_ISATTY() isatty(fileno(stdin))
#define MW_FILEMODE 0644
#define DIRSEP '/'
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define UPLOAD_SUBDIR "files"
#define MAX_IFACES 32

int uhStats(UrlHandlerParam* param);
static int uhFileList(UrlHandlerParam* param);
static int uhFileDelete(UrlHandlerParam* param);
static int uhServerInfo(UrlHandlerParam* param);

UrlHandler urlHandlerList[]={
	{"stats", uhStats, NULL},
	{"api/files", uhFileList, NULL},
	{"api/upload", uhFileList, NULL},	// POST target: after the upload, answer with the new list
	{"api/delete", uhFileDelete, NULL},
	{"api/info", uhServerInfo, NULL},
	{NULL},
};

#ifndef DISABLE_BASIC_WWWAUTH
AuthHandler authHandlerList[]={
	{"stats", "user", "pass", "group=admin", ""},
	{NULL}
};
#endif

HttpParam httpParam;
static char uploadDir[MAX_PATH];
static int allowDelete = 1;

extern FILE *fpLog;

typedef struct {
	char name[128];
	char ip[16];
} NetIface;

static NetIface ifaces[MAX_IFACES];
static int ifaceCount = 0;

//////////////////////////////////////////////////////////////////////////
// callback from the web server whenever it needs to substitute variables
//////////////////////////////////////////////////////////////////////////
int DefaultWebSubstCallback(SubstParam* sp)
{
	return -1;
}

//////////////////////////////////////////////////////////////////////////
// callback from the web server whenever it recevies posted data
//////////////////////////////////////////////////////////////////////////
int DefaultWebPostCallback(PostParam* pp)
{
	return WEBPOST_OK;
}

//////////////////////////////////////////////////////////////////////////
// File names: keep only characters that every device, shell and file
// system handles (letters, digits, '.', '-', '_'), drop any path part.
//////////////////////////////////////////////////////////////////////////
static void SanitizeFileName(const char* in, char* out, size_t outSize)
{
	const char* base = in;
	const char* p;
	size_t n = 0;
	// browsers may send a full path (old IE): keep only the last part
	for (p = in; *p; p++) {
		if (*p == '/' || *p == '\\') base = p + 1;
	}
	// skip leading dots/spaces (no hidden files, no "..")
	while (*base == '.' || *base == ' ') base++;
	for (p = base; *p && n < outSize - 1; p++) {
		unsigned char c = (unsigned char)*p;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
			c == '.' || c == '-' || c == '_') {
			// collapse ".." sequences
			if (c == '.' && n > 0 && out[n - 1] == '.') continue;
			// "name_.txt" -> "name.txt"
			if (c == '.' && n > 1 && out[n - 1] == '_') n--;
			out[n++] = (char)c;
		} else if (n > 0 && out[n - 1] != '_') {
			out[n++] = '_';
		}
	}
	// no trailing '_' or '.'
	while (n > 0 && (out[n - 1] == '_' || out[n - 1] == '.')) n--;
	out[n] = 0;
	if (n == 0) {
		snprintf(out, outSize, "file_%lu", (unsigned long)time(NULL));
	}
}

static int FileExists(const char* path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

//////////////////////////////////////////////////////////////////////////
// Upload: data goes to a temporary "<name>.N.part" file, which is renamed
// when the upload is complete. Incomplete uploads are deleted.
//////////////////////////////////////////////////////////////////////////
typedef struct {
	int fd;
	size_t bytes;
	char tmpPath[MAX_PATH];
	char name[MAX_PATH];
} UploadCtx;

static void UploadAbort(UploadCtx* ctx)
{
	if (ctx->fd >= 0) close(ctx->fd);
	remove(ctx->tmpPath);
	printf("Upload interrotto: %s\n", ctx->name);
	fflush(stdout);
	free(ctx);
}

static int UploadFinish(UploadCtx* ctx)
{
	char finalPath[MAX_PATH];
	char base[MAX_PATH];
	const char* ext;
	int i;

	close(ctx->fd);
	ctx->fd = -1;

	// find a free name: name.ext, name_1.ext, name_2.ext ...
	ext = strrchr(ctx->name, '.');
	if (!ext || ext == ctx->name) ext = ctx->name + strlen(ctx->name);
	snprintf(base, sizeof(base), "%.*s", (int)(ext - ctx->name), ctx->name);
	for (i = 0; i < 10000; i++) {
		if (i == 0)
			snprintf(finalPath, sizeof(finalPath), "%s%c%s", uploadDir, DIRSEP, ctx->name);
		else
			snprintf(finalPath, sizeof(finalPath), "%s%c%s_%d%s", uploadDir, DIRSEP, base, i, ext);
		if (!FileExists(finalPath) && rename(ctx->tmpPath, finalPath) == 0) {
			printf("File ricevuto: %s (%lu byte)\n", strrchr(finalPath, DIRSEP) + 1, (unsigned long)ctx->bytes);
			fflush(stdout);
			free(ctx);
			return 0;
		}
	}
	UploadAbort(ctx);
	return -1;
}

int DefaultWebFileUploadCallback(HttpMultipart *pxMP, OCTET *poData, size_t dwDataChunkSize)
{
	UploadCtx* ctx = (UploadCtx*)pxMP->pxCallBackData;

	if (!poData) {
		// connection closed: if the upload is still open it was not completed
		if (ctx) {
			UploadAbort(ctx);
			pxMP->pxCallBackData = NULL;
		}
		return 0;
	}

	if (!ctx) {
		static unsigned int seq = 0;
		ctx = (UploadCtx*)calloc(1, sizeof(UploadCtx));
		if (!ctx) return -1;
		SanitizeFileName(pxMP->pchFilename, ctx->name, sizeof(ctx->name));
		snprintf(ctx->tmpPath, sizeof(ctx->tmpPath), "%s%c%s.%u.part", uploadDir, DIRSEP, ctx->name, ++seq);
		ctx->fd = open(ctx->tmpPath, O_CREAT | O_TRUNC | O_WRONLY | O_BINARY, MW_FILEMODE);
		if (ctx->fd < 0) {
			printf("Impossibile creare il file %s\n", ctx->tmpPath);
			fflush(stdout);
			free(ctx);
			return -1;
		}
		pxMP->pxCallBackData = ctx;
		printf("Ricezione file: %s\n", ctx->name);
		fflush(stdout);
	}

	while (dwDataChunkSize > 0) {
		int n = write(ctx->fd, poData, (unsigned int)dwDataChunkSize);
		if (n <= 0) {
			printf("Errore di scrittura (disco pieno?)\n");
			UploadAbort(ctx);
			pxMP->pxCallBackData = NULL;
			return -1;
		}
		poData += n;
		dwDataChunkSize -= n;
		ctx->bytes += n;
	}

	if (pxMP->oFileuploadStatus & HTTPUPLOAD_LASTCHUNK) {
		pxMP->pxCallBackData = NULL;
		return UploadFinish(ctx);
	}
	return 0;
}

//////////////////////////////////////////////////////////////////////////
// JSON helpers
//////////////////////////////////////////////////////////////////////////
typedef struct {
	char* buf;
	size_t len;
	size_t cap;
} StrBuf;

static void sbAppend(StrBuf* sb, const char* s, size_t n)
{
	if (sb->len + n + 1 > sb->cap) {
		size_t cap = sb->cap ? sb->cap : 4096;
		char* nb;
		while (cap < sb->len + n + 1) cap *= 2;
		nb = (char*)realloc(sb->buf, cap);
		if (!nb) return;
		sb->buf = nb;
		sb->cap = cap;
	}
	memcpy(sb->buf + sb->len, s, n);
	sb->len += n;
	sb->buf[sb->len] = 0;
}

static void sbPrintf(StrBuf* sb, const char* fmt, ...)
{
	char tmp[1024];
	int n;
	va_list ap;
	va_start(ap, fmt);
	n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
	sbAppend(sb, tmp, n);
}

static void sbJsonString(StrBuf* sb, const char* s)
{
	sbAppend(sb, "\"", 1);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			char e[2];
			e[0] = '\\';
			e[1] = (char)c;
			sbAppend(sb, e, 2);
		} else if (c < 0x20) {
			sbPrintf(sb, "\\u%04x", c);
		} else {
			sbAppend(sb, s, 1);
		}
	}
	sbAppend(sb, "\"", 1);
}

static int SendJson(UrlHandlerParam* param, StrBuf* sb)
{
	if (!sb->buf) sbAppend(sb, "{}", 2);
	param->pucBuffer = sb->buf;
	param->dataBytes = (int)sb->len;
	param->fileType = HTTPFILETYPE_TEXT;
	return FLAG_DATA_RAW | FLAG_TO_FREE;
}

static int IsPartFile(const char* name)
{
	size_t l = strlen(name);
	return l > 5 && !strcmp(name + l - 5, ".part");
}

//////////////////////////////////////////////////////////////////////////
// GET /api/files  (and the answer to POST /api/upload)
// {"dir":"files","canDelete":true,"files":[{"name":"a.bin","size":123,"mtime":1700000000},...]}
//////////////////////////////////////////////////////////////////////////
static int uhFileList(UrlHandlerParam* param)
{
	StrBuf sb = { 0 };
	int first = 1;

	sbPrintf(&sb, "{\"dir\":\"%s\",\"canDelete\":%s,\"files\":[", UPLOAD_SUBDIR, allowDelete ? "true" : "false");
#ifdef WIN32
	{
		WIN32_FIND_DATAA fd;
		HANDLE h;
		char pattern[MAX_PATH];
		snprintf(pattern, sizeof(pattern), "%s\\*", uploadDir);
		h = FindFirstFileA(pattern, &fd);
		if (h != INVALID_HANDLE_VALUE) {
			do {
				unsigned long long size;
				unsigned long long t;
				if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
				if (fd.cFileName[0] == '.' || IsPartFile(fd.cFileName)) continue;
				size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
				t = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
				t = t / 10000000ULL - 11644473600ULL;	// FILETIME -> unix time
				if (!first) sbAppend(&sb, ",", 1);
				first = 0;
				sbAppend(&sb, "{\"name\":", 8);
				sbJsonString(&sb, fd.cFileName);
				sbPrintf(&sb, ",\"size\":%I64u,\"mtime\":%I64u}", size, t);
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
	}
#else
	{
		DIR* d = opendir(uploadDir);
		struct dirent* de;
		if (d) {
			while ((de = readdir(d)) != NULL) {
				char path[MAX_PATH * 2];
				struct stat st;
				if (de->d_name[0] == '.' || IsPartFile(de->d_name)) continue;
				snprintf(path, sizeof(path), "%s/%s", uploadDir, de->d_name);
				if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
				if (!first) sbAppend(&sb, ",", 1);
				first = 0;
				sbAppend(&sb, "{\"name\":", 8);
				sbJsonString(&sb, de->d_name);
				sbPrintf(&sb, ",\"size\":%llu,\"mtime\":%llu}", (unsigned long long)st.st_size, (unsigned long long)st.st_mtime);
			}
			closedir(d);
		}
	}
#endif
	sbAppend(&sb, "]}", 2);
	return SendJson(param, &sb);
}

//////////////////////////////////////////////////////////////////////////
// GET /api/delete?name=<file>
//////////////////////////////////////////////////////////////////////////
static int uhFileDelete(UrlHandlerParam* param)
{
	StrBuf sb = { 0 };
	char* name = mwGetVarValue(param->pxVars, "name", NULL);
	char clean[MAX_PATH];
	char path[MAX_PATH * 2];
	int ok = 0;

	if (allowDelete && name && *name) {
		SanitizeFileName(name, clean, sizeof(clean));
		// only exact, already-safe names inside the upload folder
		if (!strcmp(clean, name) && !IsPartFile(clean)) {
			snprintf(path, sizeof(path), "%s%c%s", uploadDir, DIRSEP, clean);
			if (remove(path) == 0) {
				ok = 1;
				printf("File eliminato: %s\n", clean);
				fflush(stdout);
			}
		}
	}
	sbPrintf(&sb, "{\"ok\":%s}", ok ? "true" : "false");
	return SendJson(param, &sb);
}

//////////////////////////////////////////////////////////////////////////
// GET /api/info : addresses the server can be reached at
//////////////////////////////////////////////////////////////////////////
static int uhServerInfo(UrlHandlerParam* param)
{
	StrBuf sb = { 0 };
	HttpParam* hp = (HttpParam*)param->hp;
	int i, first = 1;
	sbPrintf(&sb, "{\"port\":%d,\"addresses\":[", hp->httpPort);
	if (hp->hlBindIP == INADDR_ANY) {
		for (i = 0; i < ifaceCount; i++) {
			if (!strncmp(ifaces[i].ip, "127.", 4)) continue;
			if (!first) sbAppend(&sb, ",", 1);
			first = 0;
			sbJsonString(&sb, ifaces[i].ip);
		}
	} else {
		struct in_addr a;
		a.s_addr = hp->hlBindIP;
		sbJsonString(&sb, inet_ntoa(a));
	}
	sbAppend(&sb, "]}", 2);
	return SendJson(param, &sb);
}

//////////////////////////////////////////////////////////////////////////
// Network interfaces (IPv4 only)
//////////////////////////////////////////////////////////////////////////
static int ListInterfaces(NetIface* list, int max)
{
	int n = 0;
#ifdef WIN32
	ULONG size = 16 * 1024;
	IP_ADAPTER_ADDRESSES* addrs = NULL;
	IP_ADAPTER_ADDRESSES* a;
	ULONG ret = 0;
	int tries;
	for (tries = 0; tries < 3; tries++) {
		addrs = (IP_ADAPTER_ADDRESSES*)malloc(size);
		if (!addrs) return 0;
		ret = GetAdaptersAddresses(AF_INET,
			GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
			NULL, addrs, &size);
		if (ret == ERROR_BUFFER_OVERFLOW) {
			free(addrs);
			addrs = NULL;
			continue;
		}
		break;
	}
	if (!addrs) return 0;
	if (ret == NO_ERROR) {
		for (a = addrs; a && n < max; a = a->Next) {
			IP_ADAPTER_UNICAST_ADDRESS* u;
			if (a->OperStatus != IfOperStatusUp) continue;
			for (u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
				struct sockaddr_in* sin = (struct sockaddr_in*)u->Address.lpSockaddr;
				if (sin->sin_family != AF_INET) continue;
				WideCharToMultiByte(GetConsoleOutputCP(), 0, a->FriendlyName, -1,
					list[n].name, sizeof(list[n].name), NULL, NULL);
				list[n].name[sizeof(list[n].name) - 1] = 0;
				strncpy(list[n].ip, inet_ntoa(sin->sin_addr), sizeof(list[n].ip) - 1);
				list[n].ip[sizeof(list[n].ip) - 1] = 0;
				n++;
			}
		}
	}
	free(addrs);
#else
	struct ifaddrs *ifa, *p;
	if (getifaddrs(&ifa) != 0) return 0;
	for (p = ifa; p && n < max; p = p->ifa_next) {
		if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
		if (!(p->ifa_flags & IFF_UP)) continue;
		strncpy(list[n].name, p->ifa_name, sizeof(list[n].name) - 1);
		list[n].name[sizeof(list[n].name) - 1] = 0;
		strncpy(list[n].ip, inet_ntoa(((struct sockaddr_in*)p->ifa_addr)->sin_addr), sizeof(list[n].ip) - 1);
		list[n].ip[sizeof(list[n].ip) - 1] = 0;
		n++;
	}
	freeifaddrs(ifa);
#endif
	return n;
}

static void PrintInterfaces(void)
{
	int i;
	printf("Interfacce di rete disponibili:\n");
	printf("  0) Tutte le interfacce (0.0.0.0)\n");
	for (i = 0; i < ifaceCount; i++) {
		printf("  %d) %-15s  %s\n", i + 1, ifaces[i].ip, ifaces[i].name);
	}
	fflush(stdout);
}

// returns 0 and sets *ip (network byte order) on success
static int ParseInterfaceChoice(const char* s, u_long* ip)
{
	char* end;
	long idx;
	while (*s == ' ' || *s == '\t') s++;
	if (!*s || *s == '\r' || *s == '\n' || !strncmp(s, "all", 3) || !strncmp(s, "tutte", 5)) {
		*ip = INADDR_ANY;
		return 0;
	}
	if (strchr(s, '.')) {
		char tmp[32];
		size_t l = strcspn(s, " \t\r\n");
		u_long a;
		if (l >= sizeof(tmp)) return -1;
		memcpy(tmp, s, l);
		tmp[l] = 0;
		a = inet_addr(tmp);
		if (a == INADDR_NONE) return -1;
		*ip = a;
		return 0;
	}
	idx = strtol(s, &end, 10);
	if (end == s) return -1;
	if (idx == 0) {
		*ip = INADDR_ANY;
		return 0;
	}
	if (idx < 1 || idx > ifaceCount) return -1;
	*ip = inet_addr(ifaces[idx - 1].ip);
	return 0;
}

static void ChooseInterfaceInteractive(void)
{
	char line[64];
	PrintInterfaces();
	for (;;) {
		printf("Scegli l'interfaccia su cui mettere in ascolto il server [0-%d, Invio = 0]: ", ifaceCount);
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin)) {
			httpParam.hlBindIP = INADDR_ANY;
			return;
		}
		if (!ParseInterfaceChoice(line, &httpParam.hlBindIP)) return;
		printf("Scelta non valida.\n");
	}
}

void Shutdown()
{
	//shutdown server
	mwServerShutdown(&httpParam);
	fclose(fpLog);
	UninitSocket();
}

int MiniWebQuit(int arg) {
	static int quitting = 0;
	if (quitting) return 0;
	quitting = 1;
	if (arg) printf("\nCaught signal (%d). MiniWeb shutting down...\n",arg);
	Shutdown();
	return 0;
}

void GetFullPath(char* buffer, char* argv0, char* path)
{
	char* p = strrchr(argv0, '/');
	if (!p) p = strrchr(argv0, '\\');
	if (!p) {
		strcpy(buffer, path);
	} else {
		int l = (int)(p - argv0 + 1);
		memcpy(buffer, argv0, l);
		strcpy(buffer + l, path);
	}
}

int main(int argc,char* argv[])
{
	const char* ifaceArg = NULL;
	int listIfaces = 0;

	fprintf(stderr,"MiniWeb Reloaded (built on %s)\nBased on MiniWeb (C)2005-2013 Stanley Huang\n\n", __DATE__);

#ifdef WIN32
	SetConsoleCtrlHandler( (PHANDLER_ROUTINE) MiniWebQuit, TRUE );
#else
	signal(SIGINT, (void *) MiniWebQuit);
	signal(SIGTERM, (void *) MiniWebQuit);
	signal(SIGPIPE, SIG_IGN);
#endif

	//fill in default settings
	mwInitParam(&httpParam);
	httpParam.maxClients=32;
	httpParam.httpPort = 8000;
	GetFullPath(httpParam.pchWebPath, argv[0], "htdocs");
#ifndef DISABLE_BASIC_WWWAUTH
	httpParam.pxAuthHandler = authHandlerList;
#endif
	httpParam.pxUrlHandler=urlHandlerList;
	httpParam.flags=FLAG_DIR_LISTING;
	httpParam.tmSocketExpireTime = 60;
	httpParam.pfnPost = DefaultWebPostCallback;
	httpParam.pfnFileUpload = DefaultWebFileUploadCallback;
	httpParam.hlBindIP = INADDR_ANY;

	//parsing command line arguments
	{
		int i;
		for (i=1;i<argc;i++) {
			if (argv[i][0]=='-') {
				switch (argv[i][1]) {
				case 'h':
					fprintf(stderr,"Usage: miniweb	-h	: display this help screen\n"
						       "		-i	: interface to listen on: number from the list (-I),\n"
						       "		  	  IP address, or 'all' [default: ask at start-up]\n"
						       "		-I	: list network interfaces and exit\n"
						       "		-p	: specify http port [default 8000]\n"
						       "		-r	: specify http document directory [default htdocs]\n"
						       "		-l	: specify log file\n"
						       "		-m	: specifiy max clients [default 32]\n"
						       "		-M	: specifiy max clients per IP\n"
							   "		-s	: specifiy download speed limit in KB/s [default: none]\n"
							   "		-n	: disallow multi-part download [default: allow]\n"
							   "		-x	: do not allow deleting uploaded files from the web page\n"
						       "		-d	: disallow directory listing [default ON]\n\n");
					fflush(stderr);
					exit(1);

				case 'i':
					if ((++i)<argc) ifaceArg = argv[i];
					break;
				case 'I':
					listIfaces = 1;
					break;
				case 'p':
					if ((++i)<argc) httpParam.httpPort=atoi(argv[i]);
					break;
				case 'r':
					if ((++i)<argc) strncpy(httpParam.pchWebPath, argv[i], sizeof(httpParam.pchWebPath) - 1);
					break;
				case 'l':
					if ((++i)<argc) fpLog=freopen(argv[i],"w",stderr);
					break;
				case 'm':
					if ((++i)<argc) httpParam.maxClients=atoi(argv[i]);
					break;
				case 'M':
					if ((++i)<argc) httpParam.maxClientsPerIP=atoi(argv[i]);
					break;
				case 's':
					if ((++i)<argc) httpParam.maxDownloadSpeed=atoi(argv[i]);
					break;
				case 'n':
					httpParam.flags |= FLAG_DISABLE_RANGE;
					break;
				case 'x':
					allowDelete = 0;
					break;
				case 'd':
					httpParam.flags &= ~FLAG_DIR_LISTING;
					break;
				}
			}
		}
	}

	InitSocket();

	// choose the network interface
	ifaceCount = ListInterfaces(ifaces, MAX_IFACES);
	if (listIfaces) {
		PrintInterfaces();
		UninitSocket();
		return 0;
	}
	if (ifaceArg) {
		if (ParseInterfaceChoice(ifaceArg, &httpParam.hlBindIP)) {
			fprintf(stderr, "Interfaccia non valida: %s\n\n", ifaceArg);
			PrintInterfaces();
			UninitSocket();
			return -1;
		}
	} else if (MW_ISATTY()) {
		ChooseInterfaceInteractive();
	}

	// upload folder inside the web root, so uploaded files can be downloaded
	snprintf(uploadDir, sizeof(uploadDir), "%s%c%s", httpParam.pchWebPath, DIRSEP, UPLOAD_SUBDIR);
	MW_MKDIR(uploadDir);

	{
		int n;
		printf("\n");
		if (httpParam.hlBindIP == INADDR_ANY) {
			printf("In ascolto su tutte le interfacce, porta %d. Indirizzi:\n", httpParam.httpPort);
			for (n = 0; n < ifaceCount; n++) {
				printf("  http://%s:%d/   (%s)\n", ifaces[n].ip, httpParam.httpPort, ifaces[n].name);
			}
		} else {
			struct in_addr a;
			a.s_addr = httpParam.hlBindIP;
			printf("In ascolto su: http://%s:%d/\n", inet_ntoa(a), httpParam.httpPort);
		}
		printf("Web root: %s\n",httpParam.pchWebPath);
		printf("Cartella file caricati: %s\n", uploadDir);
		printf("Max clients (per IP): %d (%d)\n",httpParam.maxClients, httpParam.maxClientsPerIP);
		for (n=0;urlHandlerList[n].pchUrlPrefix;n++);
		printf("URL handlers: %d\n",n);
		if (httpParam.flags & FLAG_DIR_LISTING) printf("Dir listing enabled\n");
		if (httpParam.flags & FLAG_DISABLE_RANGE) printf("Byte-range disabled\n");
		printf("Premi Ctrl+C per fermare il server.\n\n");
		fflush(stdout);

		//start server
		if (mwServerStart(&httpParam)) {
			printf("Errore: impossibile avviare il server (porta %d gia' in uso o indirizzo non valido)\n", httpParam.httpPort);
#ifdef WIN32
			if (MW_ISATTY()) {
				printf("Premi Invio per uscire.\n");
				getchar();
			}
#endif
		} else {
			mwHttpLoop(&httpParam);
		}
	}

	Shutdown();
	return 0;
}
////////////////////////////// END OF FILE //////////////////////////////
