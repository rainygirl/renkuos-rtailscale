// R Tailscale tray: the Tailscale state in the Deskbar tray, next to the clock.
//
// A small dark tile with three-by-three dots, the middle row and the dot
// below it lit, and a badge in its corner for the state: green connected,
// blue connecting, amber sign-in needed, red the service is not running (the
// dots go dark too); a disconnected node is a gray tile with dark dots and no
// badge. It is drawn on whole pixels for the Deskbar's 16 px. Its tooltip has
// the state, this device's tailnet IP, its name and the tailnet; clicking it
// opens a menu: connect or disconnect, sign in (opens the sign-in page), copy
// the IP, open the admin console, open R Tailscale, start the service.
//
// Like the other R tray items (rtemperature, rweather), this one executable is
// both the program that puts the item into the tray and the Deskbar add-on
// that Deskbar loads to draw it (instantiate_deskbar_item). On a 32-bit x86
// hybrid Deskbar is a gcc2 program and loads only gcc2 add-ons, so this file
// is C++98 and is built with the primary gcc2 compiler there; on arm64 and
// x86_64 it is built like the rest of R Tailscale. No libstdc++ types cross
// the add-on boundary: strings are BString, everything else is C.
//
// The state comes from tailscaled's LocalAPI on its Unix socket, read by one
// thread of its own with short timeouts, so a daemon that stops answering can
// never freeze Deskbar. Menu actions that talk to the daemon go through the
// same thread.
//
//   RTailscaleTray            add the item to the tray (and forget an earlier removal)
//   RTailscaleTray --login    what the package's launch job runs at each login:
//                             add it unless it was removed from its menu
//   RTailscaleTray --remove   take it out of the tray; it stays out at login
//   RTailscaleTray --status   print the state as the item sees it
//
// Removed from the tray, it stays removed: ~/config/settings/tailscale/tray
// then says "off". Running RTailscaleTray by hand puts it back.

#include <Application.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Deskbar.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <LocaleRoster.h>
#include <Menu.h>
#include <MenuItem.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <String.h>
#include <View.h>
#include <Window.h>
#include <image.h>

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

extern char** environ;

#define TRAY_SIGNATURE "application/x-vnd.rainygirl-RTailscaleTray"
#define APP_SIGNATURE "application/x-vnd.rainygirl-RTailscale"
#define REPLICANT_NAME "RTailscaleTray"
#define ADMIN_URL "https://login.tailscale.com/admin/machines"

static const bigtime_t kPollInterval = 3000000;
static const int kTimeoutSeconds = 2;

enum {
	kMsgState = 'tsst',
	kMsgConnect = 'tscn',
	kMsgDisconnect = 'tsdc',
	kMsgCopyIp = 'tsip',
	kMsgAdmin = 'tsad',
	kMsgOpenApp = 'tsap',
	kMsgStartService = 'tssv',
	kMsgSignIn = 'tssi',
	kMsgRemove = 'tsrm'
};

enum {
	kStateStopped = 0,     // the service is not running, or disconnected
	kStateConnecting = 1,
	kStateConnected = 2,
	kStateLoggedOut = 3,
	kStateNoService = 4    // tailscaled does not answer
};

enum {
	kActionNone = 0,
	kActionConnect = 1,
	kActionDisconnect = 2,
	kActionSignIn = 3
};


// #pragma mark - strings (English and Korean, as R Tailscale)


struct Translation {
	const char* en;
	const char* ko;
};

static const Translation kTranslations[] = {
	{ "Connected", "연결됨" },
	{ "Connecting…", "연결 중…" },
	{ "Stopped", "중지됨" },
	{ "Disconnected", "연결 끊김" },
	{ "Sign-in required", "로그인 필요" },
	{ "Service not running", "서비스가 실행 중이 아님" },
	{ "Starting…", "시작하는 중…" },
	{ "Click to sign in", "클릭해서 로그인하세요" },
	{ "Click to start the service", "클릭해서 서비스를 시작하세요" },
	{ "Connect", "연결" },
	{ "Disconnect", "연결 끊기" },
	{ "Copy IP", "IP 복사" },
	{ "Open admin console", "관리 콘솔 열기" },
	{ "Open R Tailscale…", "R Tailscale 열기…" },
	{ "Sign in…", "로그인…" },
	{ "Start service", "서비스 시작" },
	{ "Remove from Deskbar", "Deskbar에서 제거" },
};


static bool
UseKorean()
{
	static int cached = -1;
	if (cached < 0) {
		cached = 0;
		BMessage languages;
		const char* first = NULL;
		if (BLocaleRoster::Default()->GetPreferredLanguages(&languages) == B_OK
			&& languages.FindString("language", &first) == B_OK && first != NULL
			&& strncmp(first, "ko", 2) == 0) {
			cached = 1;
		}
	}
	return cached == 1;
}


static const char*
T(const char* english)
{
	if (!UseKorean())
		return english;
	for (size_t i = 0; i < sizeof(kTranslations) / sizeof(kTranslations[0]); i++) {
		if (strcmp(kTranslations[i].en, english) == 0)
			return kTranslations[i].ko;
	}
	return english;
}


// #pragma mark - paths


static BString
SettingsDirectory()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return BString("/boot/home/config/settings/tailscale");
	path.Append("tailscale");
	return BString(path.Path());
}


static BString
SocketPath()
{
	const char* override = getenv("TS_SOCKET");
	if (override != NULL && override[0] != '\0')
		return BString(override);
	return SettingsDirectory() << "/tailscaled.sock";
}


static BString
OptOutPath()
{
	return SettingsDirectory() << "/tray";
}


static bool
OptedOut()
{
	FILE* file = fopen(OptOutPath().String(), "r");
	if (file == NULL)
		return false;
	char line[16] = "";
	fgets(line, sizeof(line), file);
	fclose(file);
	return strncmp(line, "off", 3) == 0 || strncmp(line, "OFF", 3) == 0
		|| strncmp(line, "no", 2) == 0 || line[0] == '0';
}


static void
SetOptedOut(bool off)
{
	if (!off) {
		unlink(OptOutPath().String());
		return;
	}
	mkdir(SettingsDirectory().String(), 0755);
	FILE* file = fopen(OptOutPath().String(), "w");
	if (file != NULL) {
		fputs("off\n", file);
		fclose(file);
	}
}


static BString
FindBinary(const char* name)
{
	static const char* const kDirectories[] = {
		"/boot/home/config/non-packaged/bin",
		"/boot/home/config/bin",
		"/boot/system/non-packaged/bin",
		"/boot/system/bin",
	};
	for (size_t i = 0; i < sizeof(kDirectories) / sizeof(kDirectories[0]); i++) {
		BString path(kDirectories[i]);
		path << "/" << name;
		if (access(path.String(), X_OK) == 0)
			return path;
	}
	return BString();
}


// #pragma mark - LocalAPI


// One HTTP/1.0 request on the daemon's socket. Returns the status code, or -1
// when the daemon is not there or does not answer in time.
static int
Request(const char* method, const char* path, const char* body, BString* response)
{
	response->SetTo("");
	BString socketPath = SocketPath();
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if ((size_t)socketPath.Length() >= sizeof(address.sun_path))
		return -1;
	strcpy(address.sun_path, socketPath.String());

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	struct timeval timeout;
	timeout.tv_sec = kTimeoutSeconds;
	timeout.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
	if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		close(fd);
		return -1;
	}

	size_t bodyLength = body != NULL ? strlen(body) : 0;
	BString request;
	request << method << " " << path << " HTTP/1.0\r\n"
		<< "Host: local-tailscaled.sock\r\n"
		<< "Content-Type: application/json\r\n"
		<< "Content-Length: " << (int32)bodyLength << "\r\n\r\n";
	if (body != NULL)
		request << body;
	const char* data = request.String();
	size_t left = request.Length();
	while (left > 0) {
		ssize_t sent = send(fd, data, left, 0);
		if (sent < 0 && errno == EINTR)
			continue;
		if (sent <= 0) {
			close(fd);
			return -1;
		}
		data += sent;
		left -= sent;
	}

	BString raw;
	char buffer[4096];
	while (raw.Length() < 1024 * 1024) {
		ssize_t got = recv(fd, buffer, sizeof(buffer), 0);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		raw.Append(buffer, got);
	}
	close(fd);

	int status = -1;
	if (sscanf(raw.String(), "HTTP/%*d.%*d %d", &status) != 1)
		return -1;
	int32 start = raw.FindFirst("\r\n\r\n");
	if (start >= 0)
		raw.CopyInto(*response, start + 4, raw.Length() - start - 4);
	return status;
}


// #pragma mark - just enough JSON


struct Cursor {
	const char* p;
};


static void
SkipSpace(Cursor* c)
{
	while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')
		c->p++;
}


static bool
ReadString(Cursor* c, BString* out)
{
	if (*c->p != '"')
		return false;
	c->p++;
	if (out != NULL)
		out->SetTo("");
	while (*c->p != '\0' && *c->p != '"') {
		char ch = *c->p++;
		if (ch == '\\') {
			char e = *c->p;
			if (e == '\0')
				return false;
			c->p++;
			switch (e) {
				case 'n': ch = '\n'; break;
				case 't': ch = '\t'; break;
				case 'r': ch = '\r'; break;
				case 'b': ch = '\b'; break;
				case 'f': ch = '\f'; break;
				case 'u':
					// Only ASCII names matter here; anything else shows as '?'.
					for (int i = 0; i < 4 && *c->p != '\0'; i++)
						c->p++;
					ch = '?';
					break;
				default: ch = e; break;
			}
		}
		if (out != NULL)
			out->Append(ch, 1);
	}
	if (*c->p != '"')
		return false;
	c->p++;
	return true;
}


static bool
SkipValue(Cursor* c, int depth)
{
	if (depth > 64)
		return false;
	SkipSpace(c);
	char ch = *c->p;
	if (ch == '"')
		return ReadString(c, NULL);
	if (ch == '{' || ch == '[') {
		char close = ch == '{' ? '}' : ']';
		c->p++;
		SkipSpace(c);
		if (*c->p == close) {
			c->p++;
			return true;
		}
		while (true) {
			if (ch == '{') {
				SkipSpace(c);
				if (!ReadString(c, NULL))
					return false;
				SkipSpace(c);
				if (*c->p != ':')
					return false;
				c->p++;
			}
			if (!SkipValue(c, depth + 1))
				return false;
			SkipSpace(c);
			if (*c->p == ',') {
				c->p++;
				continue;
			}
			if (*c->p == close) {
				c->p++;
				return true;
			}
			return false;
		}
	}
	// true, false, null, numbers
	const char* start = c->p;
	while (*c->p != '\0' && strchr(",}] \t\r\n", *c->p) == NULL)
		c->p++;
	return c->p != start;
}


// With c at an object, moves it to the value of member "name".
static bool
FindMember(Cursor* c, const char* name)
{
	SkipSpace(c);
	if (*c->p != '{')
		return false;
	c->p++;
	BString key;
	while (true) {
		SkipSpace(c);
		if (!ReadString(c, &key))
			return false;
		SkipSpace(c);
		if (*c->p != ':')
			return false;
		c->p++;
		SkipSpace(c);
		if (key == name)
			return true;
		if (!SkipValue(c, 0))
			return false;
		SkipSpace(c);
		if (*c->p != ',')
			return false;
		c->p++;
	}
}


// The string at root.first[.second]; for an array, its first element.
static BString
StringAt(const BString& json, const char* first, const char* second = NULL)
{
	Cursor c;
	c.p = json.String();
	BString value;
	if (!FindMember(&c, first))
		return value;
	if (second != NULL && !FindMember(&c, second))
		return value;
	SkipSpace(&c);
	if (*c.p == '[') {
		c.p++;
		SkipSpace(&c);
	}
	ReadString(&c, &value);
	return value;
}


// #pragma mark - state


struct TailscaleState {
	bool reachable;
	BString backend;
	BString ip;
	BString name;
	BString tailnet;
	BString authUrl;

	TailscaleState() : reachable(false) {}

	int Kind() const
	{
		if (!reachable)
			return kStateNoService;
		if (backend == "Running")
			return kStateConnected;
		if (backend == "NeedsLogin" || backend == "NeedsMachineAuth")
			return kStateLoggedOut;
		if (backend == "Stopped")
			return kStateStopped;
		return kStateConnecting; // NoState, Starting
	}

	const char* Label() const
	{
		if (!reachable)
			return T("Service not running");
		switch (Kind()) {
			case kStateConnected: return T("Connected");
			case kStateConnecting: return T("Connecting…");
			case kStateLoggedOut: return T("Sign-in required");
			default: return T("Disconnected");
		}
	}
};


static TailscaleState
FetchState()
{
	TailscaleState state;
	BString json;
	if (Request("GET", "/localapi/v0/status?peers=false", NULL, &json) != 200)
		return state;
	state.reachable = true;
	state.backend = StringAt(json, "BackendState");
	state.ip = StringAt(json, "TailscaleIPs");
	state.tailnet = StringAt(json, "CurrentTailnet", "Name");
	state.authUrl = StringAt(json, "AuthURL");
	// The MagicDNS name is the one the tailnet uses; HostName is what the
	// machine calls itself.
	BString dns = StringAt(json, "Self", "DNSName");
	int32 dot = dns.FindFirst('.');
	if (dot > 0)
		dns.Truncate(dot);
	state.name = dns.Length() > 0 ? dns : StringAt(json, "Self", "HostName");
	return state;
}


static bool
SetWantRunning(bool on)
{
	BString response;
	return Request("PATCH", "/localapi/v0/prefs",
		on ? "{\"WantRunning\":true,\"WantRunningSet\":true}"
			: "{\"WantRunning\":false,\"WantRunningSet\":true}",
		&response) == 200;
}


static void
AddToMessage(BMessage* message, const TailscaleState& state)
{
	message->AddBool("reachable", state.reachable);
	message->AddString("backend", state.backend);
	message->AddString("ip", state.ip);
	message->AddString("name", state.name);
	message->AddString("tailnet", state.tailnet);
	message->AddString("authUrl", state.authUrl);
}


static TailscaleState
FromMessage(const BMessage* message)
{
	TailscaleState state;
	state.reachable = message->GetBool("reachable", false);
	state.backend = message->GetString("backend", "");
	state.ip = message->GetString("ip", "");
	state.name = message->GetString("name", "");
	state.tailnet = message->GetString("tailnet", "");
	state.authUrl = message->GetString("authUrl", "");
	return state;
}


// #pragma mark - the poller


// Shared by the view and its thread. The view waits for the thread before it
// goes away, so the add-on's code is never unloaded under it.
struct Poller {
	BMessenger target;
	sem_id wake;
	volatile int32 action;
	volatile bool quit;
};


static int32
PollThread(void* data)
{
	Poller* poller = (Poller*)data;
	while (!poller->quit) {
		int32 action = atomic_and((int32*)&poller->action, 0);
		if (action == kActionConnect)
			SetWantRunning(true);
		else if (action == kActionDisconnect)
			SetWantRunning(false);
		else if (action == kActionSignIn) {
			// The daemon makes the sign-in link a moment later; the view
			// opens it once a state carries it.
			BString response;
			Request("POST", "/localapi/v0/login-interactive", NULL, &response);
		}

		TailscaleState state = FetchState();
		if (poller->quit)
			break;
		BMessage message(kMsgState);
		AddToMessage(&message, state);
		poller->target.SendMessage(&message, (BHandler*)NULL, 500000);

		status_t result = acquire_sem_etc(poller->wake, 1, B_RELATIVE_TIMEOUT,
			kPollInterval);
		if (result != B_OK && result != B_TIMED_OUT && result != B_INTERRUPTED)
			break; // the semaphore is gone: the view is going away
	}
	return 0;
}


static void
OpenUrl(const char* url)
{
	const char* arguments[] = { url };
	be_roster->Launch("application/x-vnd.Be.URL.https", 1, arguments);
}


// #pragma mark - TrayView


class TrayView : public BView {
public:
							TrayView(BRect frame);
							TrayView(BMessage* archive);
	virtual					~TrayView();

	static	BArchivable*	Instantiate(BMessage* archive);
	virtual	status_t		Archive(BMessage* archive, bool deep = true) const;

	virtual	void			AttachedToWindow();
	virtual	void			DetachedFromWindow();
	virtual	void			Draw(BRect updateRect);
	virtual	void			MouseDown(BPoint where);
	virtual	void			MessageReceived(BMessage* message);

private:
			void			_Init();
			void			_Apply(const TailscaleState& state);
			void			_Wake(int32 action);
			void			_StartService();
			void			_SignIn();

			TailscaleState	fState;
			bool			fHaveState;
			bool			fOpenAuthUrl;
			Poller*			fPoller;
			thread_id		fThread;
};


TrayView::TrayView(BRect frame)
	:
	BView(frame, REPLICANT_NAME, B_FOLLOW_NONE, B_WILL_DRAW)
{
	_Init();
}


TrayView::TrayView(BMessage* archive)
	:
	BView(archive)
{
	_Init();
}


TrayView::~TrayView()
{
}


void
TrayView::_Init()
{
	fHaveState = false;
	fOpenAuthUrl = false;
	fPoller = NULL;
	fThread = -1;
	SetViewColor(B_TRANSPARENT_COLOR);
}


BArchivable*
TrayView::Instantiate(BMessage* archive)
{
	if (!validate_instantiation(archive, REPLICANT_NAME))
		return NULL;
	return new TrayView(archive);
}


status_t
TrayView::Archive(BMessage* archive, bool deep) const
{
	status_t status = BView::Archive(archive, deep);
	if (status == B_OK)
		status = archive->AddString("add_on", TRAY_SIGNATURE);
	if (status == B_OK)
		status = archive->AddString("class", REPLICANT_NAME);
	return status;
}


void
TrayView::AttachedToWindow()
{
	BView::AttachedToWindow();
	if (Parent() != NULL)
		SetLowColor(Parent()->ViewColor());
	else
		SetLowColor(ui_color(B_MENU_BACKGROUND_COLOR));
	SetToolTip(BString("Tailscale: ").Append(T("Starting…")).String());

	fPoller = new Poller;
	fPoller->target = BMessenger(this);
	fPoller->wake = create_sem(0, "rtailscale tray wake");
	fPoller->action = kActionNone;
	fPoller->quit = false;
	fThread = spawn_thread(PollThread, "rtailscale tray", B_LOW_PRIORITY, fPoller);
	if (fThread >= 0)
		resume_thread(fThread);
}


void
TrayView::DetachedFromWindow()
{
	if (fPoller != NULL) {
		fPoller->quit = true;
		delete_sem(fPoller->wake);
		if (fThread >= 0) {
			// At most one request's timeouts: the socket calls give up by then.
			status_t result;
			wait_for_thread(fThread, &result);
		}
		delete fPoller;
		fPoller = NULL;
		fThread = -1;
	}
	BView::DetachedFromWindow();
}


void
TrayView::_Wake(int32 action)
{
	if (fPoller == NULL)
		return;
	if (action != kActionNone)
		atomic_set((int32*)&fPoller->action, action);
	release_sem(fPoller->wake);
}


void
TrayView::_Apply(const TailscaleState& state)
{
	bool changed = !fHaveState || state.Kind() != fState.Kind()
		|| state.reachable != fState.reachable || state.ip != fState.ip
		|| state.name != fState.name || state.tailnet != fState.tailnet
		|| state.backend != fState.backend;
	bool urlAppeared = state.authUrl.Length() > 0 && state.authUrl != fState.authUrl;
	fState = state;
	fHaveState = true;
	if (fOpenAuthUrl && state.authUrl.Length() > 0
		&& (urlAppeared || state.Kind() == kStateLoggedOut)) {
		fOpenAuthUrl = false;
		OpenUrl(state.authUrl.String());
	}
	if (state.Kind() == kStateConnected)
		fOpenAuthUrl = false;
	if (!changed)
		return;

	BString tip("Tailscale: ");
	tip << state.Label();
	if (state.ip.Length() > 0)
		tip << "\n" << state.ip;
	BString where = state.name;
	if (state.tailnet.Length() > 0) {
		if (where.Length() > 0)
			where << " · ";
		where << state.tailnet;
	}
	if (where.Length() > 0)
		tip << "\n" << where;
	if (state.Kind() == kStateLoggedOut)
		tip << "\n" << T("Click to sign in");
	else if (state.Kind() == kStateNoService)
		tip << "\n" << T("Click to start the service");
	SetToolTip(tip.String());
	Invalidate();
}


// #pragma mark - the icon


// How much of the pixel centred at (x, y) a disc covers, with one pixel of
// soft edge: whole-pixel grey antialiasing of our own, so the item looks the
// same however the app_server antialiases (subpixel shapes fringe in colour).
static float
DiscCoverage(float x, float y, float centerX, float centerY, float radius)
{
	float dx = x - centerX;
	float dy = y - centerY;
	float coverage = radius + 0.5f - sqrtf(dx * dx + dy * dy);
	return coverage < 0 ? 0 : coverage > 1 ? 1 : coverage;
}


static float
RoundRectCoverage(float x, float y, float size, float radius)
{
	float half = size / 2;
	float qx = fabsf(x - half) - (half - radius);
	float qy = fabsf(y - half) - (half - radius);
	float ox = qx > 0 ? qx : 0;
	float oy = qy > 0 ? qy : 0;
	float inside = qx > qy ? qx : qy;
	if (inside > 0)
		inside = 0;
	float distance = sqrtf(ox * ox + oy * oy) + inside - radius;
	float coverage = 0.5f - distance;
	return coverage < 0 ? 0 : coverage > 1 ? 1 : coverage;
}


static rgb_color
Blend(rgb_color under, rgb_color over, float coverage)
{
	rgb_color color;
	color.red = (uint8)(under.red + (over.red - under.red) * coverage + 0.5f);
	color.green = (uint8)(under.green + (over.green - under.green) * coverage + 0.5f);
	color.blue = (uint8)(under.blue + (over.blue - under.blue) * coverage + 0.5f);
	color.alpha = 255;
	return color;
}


// The item's picture, size x size pixels, on the background color: a dark
// tile with three rows of three dots, the middle row and the dot below its
// middle lit, and a badge in the bottom right corner for the state.
static BBitmap*
RenderIcon(int size, int kind, rgb_color background)
{
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGB32);
	if (bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return NULL;
	}

	bool lit = kind == kStateConnected || kind == kStateConnecting
		|| kind == kStateLoggedOut;
	rgb_color white = make_color(255, 255, 255);
	rgb_color tile = kind == kStateStopped
		? make_color(150, 152, 156) : make_color(42, 46, 54);
	rgb_color off = Blend(tile, white, kind == kStateStopped ? 0.35f : 0.27f);
	rgb_color badge = tile;
	bool hasBadge = true;
	switch (kind) {
		case kStateConnected: badge = make_color(46, 184, 92); break;
		case kStateConnecting: badge = make_color(66, 133, 244); break;
		case kStateLoggedOut: badge = make_color(245, 166, 35); break;
		case kStateNoService: badge = make_color(226, 60, 50); break;
		default: hasBadge = false; break;
	}

	// At the Deskbar's 16 px: a 15 px tile, 3 px dots 4 px apart on whole
	// pixels, a 7 px badge.
	int tileSize = size % 2 == 0 ? size - 1 : size;
	int pad = (tileSize * 2 + 7) / 15;
	int cell = (tileSize - 2 * pad + 1) / 3;
	float dot = cell - 1;
	int inset = (tileSize - (3 * cell - 1)) / 2;
	float corner = tileSize / 5.0f;
	int badgeSize = tileSize / 2;
	if (badgeSize % 2 == 0)
		badgeSize++;
	float badgeCenter = size - badgeSize / 2.0f;
	float badgeRadius = badgeSize / 2.0f;

	uint8* bits = (uint8*)bitmap->Bits();
	int32 bytesPerRow = bitmap->BytesPerRow();
	for (int py = 0; py < size; py++) {
		for (int px = 0; px < size; px++) {
			float x = px + 0.5f;
			float y = py + 0.5f;
			rgb_color color = background;
			if (px < tileSize && py < tileSize) {
				color = Blend(color, tile, RoundRectCoverage(x, y, tileSize, corner));
				for (int row = 0; row < 3; row++) {
					for (int column = 0; column < 3; column++) {
						bool on = lit && (row == 1 || (column == 1 && row == 2));
						float coverage = DiscCoverage(x, y,
							inset + cell * column + dot / 2, inset + cell * row + dot / 2,
							dot / 2);
						if (coverage > 0)
							color = Blend(color, on ? white : off, coverage);
					}
				}
			}
			if (hasBadge) {
				// A ring of the background separates the badge from the tile.
				color = Blend(color, background,
					DiscCoverage(x, y, badgeCenter, badgeCenter, badgeRadius + 1));
				color = Blend(color, badge,
					DiscCoverage(x, y, badgeCenter, badgeCenter, badgeRadius));
				// Not running: a white bar across it, "no entry".
				if (kind == kStateNoService && badgeSize >= 7
					&& py == (int)badgeCenter
					&& fabsf(x - badgeCenter) <= badgeRadius - 1.5f) {
					color = white;
				}
			}
			uint8* pixel = bits + py * bytesPerRow + px * 4;
			pixel[0] = color.blue;
			pixel[1] = color.green;
			pixel[2] = color.red;
			pixel[3] = 255;
		}
	}
	return bitmap;
}


void
TrayView::Draw(BRect updateRect)
{
	SetDrawingMode(B_OP_COPY);
	FillRect(updateRect, B_SOLID_LOW);

	// Before the first answer the item looks like a disconnected node.
	int kind = fHaveState ? fState.Kind() : kStateStopped;
	BRect bounds = Bounds();
	int size = (int)(bounds.Width() < bounds.Height()
		? bounds.Width() : bounds.Height()) + 1;
	BBitmap* icon = RenderIcon(size, kind, LowColor());
	if (icon == NULL)
		return;
	DrawBitmap(icon, BPoint(
		floorf(bounds.left + (bounds.Width() + 1 - size) / 2),
		floorf(bounds.top + (bounds.Height() + 1 - size) / 2)));
	delete icon;
}


void
TrayView::MouseDown(BPoint where)
{
	BPopUpMenu* menu = new BPopUpMenu("tailscale", false, false);
	menu->SetFont(be_plain_font);

	BMenuItem* label = new BMenuItem(BString("Tailscale: ").Append(fState.Label()).String(), NULL);
	label->SetEnabled(false);
	menu->AddItem(label);
	if (fState.ip.Length() > 0) {
		BMenuItem* ip = new BMenuItem(fState.ip.String(), NULL);
		ip->SetEnabled(false);
		menu->AddItem(ip);
	}
	menu->AddSeparatorItem();

	int kind = fState.Kind();
	if (!fState.reachable) {
		menu->AddItem(new BMenuItem(T("Start service"), new BMessage(kMsgStartService)));
	} else if (kind == kStateLoggedOut) {
		menu->AddItem(new BMenuItem(T("Sign in…"), new BMessage(kMsgSignIn)));
	} else if (kind == kStateConnected || kind == kStateConnecting) {
		menu->AddItem(new BMenuItem(T("Disconnect"), new BMessage(kMsgDisconnect)));
	} else {
		menu->AddItem(new BMenuItem(T("Connect"), new BMessage(kMsgConnect)));
	}
	BMenuItem* copy = new BMenuItem(T("Copy IP"), new BMessage(kMsgCopyIp));
	copy->SetEnabled(fState.ip.Length() > 0);
	menu->AddItem(copy);
	menu->AddItem(new BMenuItem(T("Open admin console"), new BMessage(kMsgAdmin)));
	menu->AddItem(new BMenuItem(T("Open R Tailscale…"), new BMessage(kMsgOpenApp)));
	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem(T("Remove from Deskbar"), new BMessage(kMsgRemove)));

	menu->SetTargetForItems(this);
	menu->SetAsyncAutoDestruct(true);
	ConvertToScreen(&where);
	BRect clickToOpen(where.x - 4, where.y - 4, where.x + 4, where.y + 4);
	menu->Go(where, true, true, clickToOpen, true);
}


void
TrayView::_SignIn()
{
	// A link the daemon already has is opened at once; otherwise the daemon
	// is asked for one and _Apply() opens it when it comes.
	if (fState.authUrl.Length() > 0) {
		OpenUrl(fState.authUrl.String());
		return;
	}
	fOpenAuthUrl = true;
	_Wake(kActionSignIn);
}


void
TrayView::_StartService()
{
	BString script = FindBinary("tailscaled-service");
	if (script.Length() == 0)
		return;
	// A team of its own: the service outlives Deskbar.
	const char* arguments[] = { "/bin/sh", script.String(), NULL };
	thread_id thread = load_image(2, arguments, (const char**)environ);
	if (thread >= 0)
		resume_thread(thread);
}


void
TrayView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgState:
			_Apply(FromMessage(message));
			break;
		case kMsgConnect:
			_Wake(kActionConnect);
			break;
		case kMsgDisconnect:
			_Wake(kActionDisconnect);
			break;
		case kMsgCopyIp:
			if (fState.ip.Length() > 0 && be_clipboard->Lock()) {
				be_clipboard->Clear();
				BMessage* clip = be_clipboard->Data();
				if (clip != NULL) {
					clip->AddData("text/plain", B_MIME_TYPE, fState.ip.String(),
						fState.ip.Length());
					be_clipboard->Commit();
				}
				be_clipboard->Unlock();
			}
			break;
		case kMsgAdmin:
			OpenUrl(ADMIN_URL);
			break;
		case kMsgOpenApp:
			be_roster->Launch(APP_SIGNATURE);
			break;
		case kMsgStartService:
			_StartService();
			_Wake(kActionNone);
			break;
		case kMsgSignIn:
			_SignIn();
			break;
		case kMsgRemove: {
			SetOptedOut(true);
			// Deskbar removes the item - and with it this view - after this
			// message has been handled.
			BDeskbar deskbar;
			deskbar.RemoveItem(REPLICANT_NAME);
			break;
		}
		default:
			BView::MessageReceived(message);
	}
}


// #pragma mark - Deskbar add-on entry point


extern "C" _EXPORT BView* instantiate_deskbar_item(float maxWidth, float maxHeight);


extern "C" _EXPORT BView*
instantiate_deskbar_item(float maxWidth, float maxHeight)
{
	float size = maxHeight - 1;
	if (size < 15)
		size = 15;
	if (maxWidth > 0 && size > maxWidth - 1)
		size = maxWidth - 1;
	return new TrayView(BRect(0, 0, size, size));
}


// #pragma mark - the program


class TrayApp : public BApplication {
public:
	TrayApp(int mode)
		:
		BApplication(TRAY_SIGNATURE),
		fMode(mode),
		fStatus(0)
	{
	}

	virtual void ReadyToRun()
	{
		BDeskbar deskbar;
		if (fMode == 2) { // --remove
			SetOptedOut(true);
			if (deskbar.HasItem(REPLICANT_NAME))
				deskbar.RemoveItem(REPLICANT_NAME);
			Quit();
			return;
		}
		if (fMode == 1) { // --login
			if (OptedOut()) {
				Quit();
				return;
			}
			// Deskbar starts with the desktop; give it a little time.
			for (int i = 0; i < 60 && !deskbar.IsRunning(); i++)
				snooze(500000);
			if (deskbar.HasItem(REPLICANT_NAME)) {
				Quit();
				return; // Deskbar restored it itself
			}
		} else {
			SetOptedOut(false);
			// Load the current copy of the add-on.
			if (deskbar.HasItem(REPLICANT_NAME))
				deskbar.RemoveItem(REPLICANT_NAME);
		}
		app_info info;
		if (GetAppInfo(&info) == B_OK) {
			int32 id;
			if (deskbar.AddItem(&info.ref, &id) != B_OK) {
				fprintf(stderr, "could not add the item to the Deskbar tray\n");
				fStatus = 1;
			}
		}
		Quit();
	}

	int Status() const { return fStatus; }

private:
	int fMode;
	int fStatus;
};


int
main(int argc, char** argv)
{
	int mode = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--status") == 0) {
			TailscaleState state = FetchState();
			printf("state: %s\n", state.Label());
			printf("backend: %s\n", state.backend.String());
			printf("ip: %s\n", state.ip.String());
			printf("name: %s\n", state.name.String());
			printf("tailnet: %s\n", state.tailnet.String());
			return state.reachable ? 0 : 1;
		}
		if (strcmp(argv[i], "--login") == 0)
			mode = 1;
		else if (strcmp(argv[i], "--remove") == 0)
			mode = 2;
	}
	TrayApp app(mode);
	app.Run();
	return app.Status();
}
