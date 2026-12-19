// R Tailscale: a window onto the tailscaled service running on this machine.
//
// It talks to the daemon's LocalAPI directly over its Unix socket, so it needs
// no helper process and shows the same state "tailscale status" would.
//
// Taildrop, sending: the Send file… button (a file panel), files dropped on a
// device in the list or on the window, files given to the app (dropped on its
// icon, or Tracker's Open with), and
//
//   RTailscale --send DEVICE FILE...
//
// DEVICE is a device's name, MagicDNS name or tailnet IP. Receiving is done by
// the package's taildrop-receive job, not by this window.

#include "LocalApi.h"
#include "Strings.h"

#include <Alert.h>
#include <AppFileInfo.h>
#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <Clipboard.h>
#include <Entry.h>
#include <File.h>
#include <FilePanel.h>
#include <Font.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <ListItem.h>
#include <ListView.h>
#include <Messenger.h>
#include <Notification.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <ScrollView.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <deque>
#include <signal.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

namespace {

const char* const kSignature = "application/x-vnd.rainygirl-RTailscale";
const char* const kTerminalSignature = "application/x-vnd.Haiku-Terminal";

// Which of the two is shown depends on how the daemon reaches the system.
const char* const kProxyNote
	= "Apps reach the tailnet through SOCKS5 127.0.0.1:1055 or HTTP proxy 127.0.0.1:1056.";
const char* const kTunNote
	= "Every app reaches the tailnet directly, by address or by MagicDNS name.";

const bigtime_t kPollInterval = 2000000;

enum {
	kMsgStatus = 'stat',
	kMsgPrimary = 'prim',
	kMsgSignOut = 'sout',
	kMsgOpenLink = 'olnk',
	kMsgCopyLink = 'clnk',
	kMsgCopyIp = 'cpip',
	kMsgSsh = 'ssh_',
	kMsgSelection = 'slct',
	kMsgActionFailed = 'afal',
	kMsgSendFile = 'sndf',     // the Send button
	kMsgSendRefs = 'srfs',     // files for a device: dropped on it, or from the panel
	kMsgPendingRefs = 'pndr',  // files given to the app, the device still to choose
	kMsgCommandSend = 'csnd',  // RTailscale --send DEVICE FILE...
	kMsgSendProgress = 'sprg',
	kMsgSendDone = 'sdon',
};

// How long --send waits for the service to connect and the device to appear.
const bigtime_t kCommandWait = 45000000;

// The exit status of the program: 1 when a --send failed.
int gExitStatus = 0;

enum Action {
	kActionConnect,
	kActionDisconnect,
	kActionSignIn,
	kActionSignOut,
};

const rgb_color kGreen = { 52, 168, 83, 255 };
const rgb_color kAmber = { 230, 160, 30, 255 };
const rgb_color kGray = { 150, 150, 150, 255 };
const rgb_color kRed = { 210, 70, 60, 255 };


std::string
Format(const char* format, ...) __attribute__((format(printf, 1, 2)));

std::string
Format(const char* format, ...)
{
	char text[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	return text;
}


std::string
Leaf(const std::string& path)
{
	size_t slash = path.rfind('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}


// The files among the refs of a message (folders cannot be sent), and those
// of its "path" strings.
std::vector<std::string>
FilesOf(const BMessage* message)
{
	std::vector<std::string> paths;
	entry_ref ref;
	for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
		BEntry entry(&ref, true);
		BPath path;
		if (entry.IsFile() && entry.GetPath(&path) == B_OK)
			paths.push_back(path.Path());
	}
	const char* path;
	for (int32 i = 0; message->FindString("path", i, &path) == B_OK; i++) {
		BEntry entry(path, true);
		BPath resolved;
		if (entry.IsFile() && entry.GetPath(&resolved) == B_OK)
			paths.push_back(resolved.Path());
	}
	return paths;
}


void
Notify(notification_type type, const std::string& text)
{
	BNotification notification(type);
	notification.SetGroup("R Tailscale");
	notification.SetTitle("Taildrop");
	notification.SetContent(text.c_str());
	// The program's own icon, from its resources: a packaged file has no
	// icon attribute for the notification server to find.
	app_info info;
	if (be_app->GetAppInfo(&info) == B_OK) {
		BFile file(&info.ref, B_READ_ONLY);
		BAppFileInfo appInfo(&file);
		BBitmap icon(BRect(0, 0, 31, 31), B_RGBA32);
		if (appInfo.InitCheck() == B_OK
			&& appInfo.GetIcon(&icon, B_LARGE_ICON) == B_OK) {
			notification.SetIcon(&icon);
		}
	}
	notification.Send();
}


bool
OnlyCharacters(const std::string& text, const char* allowed)
{
	return !text.empty() && text.find_first_not_of(allowed) == std::string::npos;
}


void
CopyToClipboard(const std::string& text)
{
	if (!be_clipboard->Lock())
		return;
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL) {
		clip->AddData("text/plain", B_MIME_TYPE, text.data(), text.size());
		be_clipboard->Commit();
	}
	be_clipboard->Unlock();
}


void
OpenInBrowser(const std::string& url)
{
	// What BUrl::OpenWithPreferredApplication does, without depending on
	// which BUrl constructors this Haiku revision has.
	const char* arguments[] = { url.c_str() };
	be_roster->Launch("application/x-vnd.Be.URL.https", 1, arguments);
}


// A filled circle in the state's color.
class Dot : public BView {
public:
	Dot()
		:
		BView("dot", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
		fColor(kGray)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		float size = be_plain_font->Size();
		SetExplicitSize(BSize(size, size));
	}

	void SetColor(rgb_color color)
	{
		if (color != fColor) {
			fColor = color;
			Invalidate();
		}
	}

	void Draw(BRect) override
	{
		SetHighColor(fColor);
		FillEllipse(Bounds());
	}

private:
	rgb_color fColor;
};


class PeerItem : public BListItem {
public:
	explicit PeerItem(const Peer& peer)
		:
		fPeer(peer)
	{
	}

	const Peer& Info() const { return fPeer; }

	void Update(BView* owner, const BFont* font) override
	{
		BListItem::Update(owner, font);
		font_height height;
		font->GetHeight(&height);
		fBaseline = height.ascent;
		SetHeight((height.ascent + height.descent + height.leading) * 1.7f);
	}

	void DrawItem(BView* owner, BRect frame, bool) override
	{
		rgb_color background = ui_color(IsSelected()
			? B_LIST_SELECTED_BACKGROUND_COLOR : B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(IsSelected()
			? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR);
		rgb_color dim = mix_color(text, background, 110);

		owner->SetLowColor(background);
		owner->FillRect(frame, B_SOLID_LOW);

		float em = be_plain_font->Size();
		float radius = em * 0.3f;
		float middle = (frame.top + frame.bottom) / 2;
		owner->SetHighColor(fPeer.online ? kGreen : kGray);
		owner->FillEllipse(BPoint(frame.left + em, middle), radius, radius);

		float baseline = middle + fBaseline / 2 - 1;
		float nameLeft = frame.left + em * 2;
		float ipLeft = frame.left + frame.Width() * 0.42f;

		// Right column first: its width decides where the others truncate.
		BString right(fPeer.os.c_str());
		const char* path = !fPeer.online ? T("offline")
			: fPeer.direct ? T("direct") : T("relay");
		if (right.Length() > 0)
			right << "  ";
		right << path;
		float rightWidth = owner->StringWidth(right.String());
		float rightLeft = frame.right - em - rightWidth;
		owner->SetHighColor(dim);
		owner->DrawString(right.String(), BPoint(rightLeft, baseline));

		BString ip(fPeer.ip.c_str());
		owner->TruncateString(&ip, B_TRUNCATE_END, rightLeft - ipLeft - em);
		owner->DrawString(ip.String(), BPoint(ipLeft, baseline));

		BString name(fPeer.name.c_str());
		owner->TruncateString(&name, B_TRUNCATE_END, ipLeft - nameLeft - em);
		owner->SetHighColor(fPeer.online ? text : dim);
		owner->DrawString(name.String(), BPoint(nameLeft, baseline));
	}

private:
	Peer fPeer;
	float fBaseline = 0;
};


// The device list. Files dragged over it select the device under them, and
// dropped there they are sent to it.
class PeerListView : public BListView {
public:
	PeerListView()
		:
		BListView("peers", B_SINGLE_SELECTION_LIST)
	{
	}

	void MouseMoved(BPoint where, uint32 transit, const BMessage* drag) override
	{
		if (drag != NULL && drag->HasRef("refs") && transit != B_EXITED_VIEW
			&& transit != B_OUTSIDE_VIEW) {
			int32 index = IndexOf(where);
			if (index >= 0 && index != CurrentSelection())
				Select(index);
		}
		BListView::MouseMoved(where, transit, drag);
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->WasDropped() && message->HasRef("refs")) {
			int32 index = IndexOf(ConvertFromScreen(message->DropPoint()));
			if (index >= 0)
				Select(index);
			BMessage send(*message);
			send.what = kMsgSendRefs;
			Window()->PostMessage(&send);
			return;
		}
		BListView::MessageReceived(message);
	}
};


struct SendJob {
	std::string peerId;
	std::string peerName;
	std::vector<std::string> paths;
	bool command = false; // from --send
};


class MainWindow : public BWindow {
public:
	MainWindow(bool quitAfterCommand);
	~MainWindow() override;

	void MessageReceived(BMessage* message) override;
	bool QuitRequested() override;

private:
	static int32 _PollLoop(void* data);
	static int32 _ActionThread(void* data);

	void _Run(Action action);
	void _Apply(const Status& status);
	void _RebuildPeers(const Status& status);
	void _UpdateSelection();
	const Peer* _SelectedPeer() const;
	void _Primary();
	void _OpenSsh();

	// Taildrop
	static int32 _SendThread(void* data);
	static void _SendProgress(void* cookie, off_t sent, off_t total);
	const Peer* _FindPeer(const std::string& id) const;
	void _SendFiles(const Peer& peer, const std::vector<std::string>& paths,
		bool command = false);
	void _StartNextSend();
	void _SendDone(const BMessage* message);
	void _OpenPanel();
	void _UpdateSendButton();
	void _CheckCommand();
	void _CommandFailed(const std::string& text);
	void _ShowTransfer(const std::string& text, bool error);

	Dot* fDot;
	BStringView* fState;
	BStringView* fDetail;
	BStringView* fHealth;
	BButton* fPrimary;
	BGroupView* fLoginBox;
	BTextControl* fLink;
	BListView* fPeers;
	BStringView* fEmpty;
	BTextControl* fUser;
	BButton* fSsh;
	BButton* fCopyIp;
	BButton* fSignOut;
	BButton* fSend;
	BStringView* fTransfer;
	BFilePanel* fPanel;
	BStringView* fProxy;
	BStringView* fVersion;

	Status fStatus;
	std::string fPeerKey;   // what the list currently shows
	bool fOpenLinkWhenReady;
	// The service is started once by itself when the window first finds it
	// not running (right after installing, before the next boot); until a
	// status shows it answering, that is "starting", not "not running".
	bool fAutoStarted;
	bigtime_t fStartedServiceAt;
	sem_id fWake;           // released to make the poller run now
	thread_id fPoller;

	// Taildrop. One batch is sent at a time; the others wait.
	std::vector<std::string> fPending;  // given to the app, no device chosen yet
	std::deque<SendJob> fQueue;
	bool fSending;
	// RTailscale --send: the device and files, until the device is found.
	std::string fCommandTarget;
	std::vector<std::string> fCommandPaths;
	bigtime_t fCommandSince;
	bool fQuitAfterCommand; // the program was started for the --send

	friend class App;
};


struct SendContext {
	BMessenger target;
	SendJob job;
	size_t index;
	bigtime_t lastProgress;
};


struct PollContext {
	BMessenger target;
	sem_id wake;
};

struct ActionContext {
	Action action;
	BMessenger target;
	sem_id wake;
};


MainWindow::MainWindow(bool quitAfterCommand)
	:
	BWindow(BRect(0, 0, 10, 10), "R Tailscale", B_TITLED_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE),
	fPanel(NULL),
	fOpenLinkWhenReady(false),
	fAutoStarted(false),
	fStartedServiceAt(0),
	fSending(false),
	fCommandSince(0),
	fQuitAfterCommand(quitAfterCommand)
{
	float em = be_plain_font->Size();

	fDot = new Dot();
	fState = new BStringView("state", T("Starting…"));
	BFont bold(be_bold_font);
	bold.SetSize(em * 1.25f);
	fState->SetFont(&bold);
	fPrimary = new BButton("primary", T("Connect"), new BMessage(kMsgPrimary));
	fPrimary->SetEnabled(false);

	fDetail = new BStringView("detail", " ");
	fDetail->SetHighUIColor(B_PANEL_TEXT_COLOR, B_DARKEN_1_TINT);
	fDetail->SetTruncation(B_TRUNCATE_END);
	fDetail->SetExplicitMinSize(BSize(em * 10, B_SIZE_UNSET));
	fHealth = new BStringView("health", "");
	fHealth->SetHighColor(kRed);
	fHealth->SetTruncation(B_TRUNCATE_END);
	fHealth->SetExplicitMinSize(BSize(em * 10, B_SIZE_UNSET));
	fHealth->Hide();

	fLink = new BTextControl("link", NULL, "", NULL);
	fLink->TextView()->MakeEditable(false);
	fLoginBox = new BGroupView(B_VERTICAL, B_USE_HALF_ITEM_SPACING);
	BLayoutBuilder::Group<>(fLoginBox)
		.Add(new BStringView("linkLabel", T("Open this link on any device to sign in:")))
		.Add(fLink)
		.AddGroup(B_HORIZONTAL)
			.Add(new BButton("open", T("Open in browser"), new BMessage(kMsgOpenLink)))
			.Add(new BButton("copy", T("Copy link"), new BMessage(kMsgCopyLink)))
			.AddGlue()
		.End();
	fLoginBox->Hide();

	fPeers = new PeerListView();
	fPeers->SetSelectionMessage(new BMessage(kMsgSelection));
	fPeers->SetInvocationMessage(new BMessage(kMsgCopyIp));
	BScrollView* scroll = new BScrollView("scroll", fPeers, 0, false, true);
	scroll->SetExplicitMinSize(BSize(em * 34, em * 16));
	fEmpty = new BStringView("empty", T("No other devices in this tailnet yet."));
	fEmpty->SetHighUIColor(B_PANEL_TEXT_COLOR, B_DARKEN_1_TINT);
	fEmpty->Hide();

	const char* user = getenv("USER");
	fUser = new BTextControl("user", T("User:"), user != NULL ? user : "", NULL);
	fUser->SetExplicitMinSize(BSize(em * 12, B_SIZE_UNSET));
	fSsh = new BButton("ssh", T("SSH"), new BMessage(kMsgSsh));
	fCopyIp = new BButton("copyIp", T("Copy IP"), new BMessage(kMsgCopyIp));
	fSignOut = new BButton("signOut", T("Sign out"), new BMessage(kMsgSignOut));
	fSend = new BButton("send", T("Send file…"), new BMessage(kMsgSendFile));
	fSsh->SetEnabled(false);
	fCopyIp->SetEnabled(false);
	fSignOut->SetEnabled(false);
	fSend->SetEnabled(false);

	fTransfer = new BStringView("transfer", "");
	fTransfer->SetTruncation(B_TRUNCATE_MIDDLE);
	fTransfer->SetExplicitMinSize(BSize(em * 10, B_SIZE_UNSET));
	fTransfer->Hide();

	fProxy = new BStringView("proxy", T(kProxyNote));
	BFont small(be_plain_font);
	small.SetSize(em * 0.9f);
	fProxy->SetFont(&small);
	fProxy->SetHighUIColor(B_PANEL_TEXT_COLOR, B_DARKEN_1_TINT);
	fVersion = new BStringView("version", "");
	fVersion->SetFont(&small);
	fVersion->SetHighUIColor(B_PANEL_TEXT_COLOR, B_DARKEN_1_TINT);

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_SPACING)
		.AddGroup(B_HORIZONTAL)
			.Add(fDot)
			.Add(fState)
			.AddGlue()
			.Add(fPrimary)
		.End()
		.Add(fDetail)
		.Add(fHealth)
		.Add(fLoginBox)
		.Add(scroll, 10)
		.Add(fEmpty)
		.AddGroup(B_HORIZONTAL)
			.Add(fUser)
			.Add(fSsh)
			.Add(fCopyIp)
			.Add(fSend)
			.AddGlue()
			.Add(fSignOut)
		.End()
		.Add(fTransfer)
		.AddGroup(B_VERTICAL, 0)
			.Add(fProxy)
			.Add(fVersion)
		.End();

	CenterOnScreen();

	fWake = create_sem(0, "rtailscale wake");
	PollContext* context = new PollContext { BMessenger(this), fWake };
	fPoller = spawn_thread(_PollLoop, "status poller", B_NORMAL_PRIORITY, context);
	if (fPoller >= 0)
		resume_thread(fPoller);
	else
		delete context;
}


MainWindow::~MainWindow()
{
	// Deleting the semaphore is also what ends the poller's wait.
	delete_sem(fWake);
	delete fPanel;
}


bool
MainWindow::QuitRequested()
{
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


int32
MainWindow::_PollLoop(void* data)
{
	PollContext* context = (PollContext*)data;
	while (true) {
		Status* status = new Status(localapi::FetchStatus());
		BMessage message(kMsgStatus);
		message.AddPointer("status", status);
		if (context->target.SendMessage(&message) != B_OK) {
			delete status;
			break; // the window is gone
		}
		status_t result = acquire_sem_etc(context->wake, 1, B_RELATIVE_TIMEOUT,
			kPollInterval);
		if (result != B_OK && result != B_TIMED_OUT && result != B_INTERRUPTED)
			break; // the semaphore was deleted
	}
	delete context;
	return 0;
}


int32
MainWindow::_ActionThread(void* data)
{
	ActionContext* context = (ActionContext*)data;
	bool ok = false;
	switch (context->action) {
		case kActionConnect:
			ok = localapi::SetWantRunning(true);
			break;
		case kActionDisconnect:
			ok = localapi::SetWantRunning(false);
			break;
		case kActionSignIn:
			ok = localapi::StartLogin();
			break;
		case kActionSignOut:
			ok = localapi::Logout();
			break;
	}
	if (!ok)
		context->target.SendMessage(kMsgActionFailed);
	release_sem(context->wake); // show the new state without waiting a poll
	delete context;
	return 0;
}


// LocalAPI calls block on the socket, so they never run on the window thread.
void
MainWindow::_Run(Action action)
{
	ActionContext* context = new ActionContext { action, BMessenger(this), fWake };
	thread_id thread = spawn_thread(_ActionThread, "localapi action",
		B_NORMAL_PRIORITY, context);
	if (thread >= 0)
		resume_thread(thread);
	else
		delete context;
}


void
MainWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgStatus: {
			Status* status = NULL;
			if (message->FindPointer("status", (void**)&status) == B_OK
				&& status != NULL) {
				_Apply(*status);
				delete status;
			}
			break;
		}
		case kMsgPrimary:
			_Primary();
			break;
		case kMsgSignOut: {
			BAlert* alert = new BAlert("R Tailscale",
				T("Sign out of this tailnet? This device will have to sign in again."),
				T("Cancel"), T("Sign out"), NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			if (alert->Go() == 1)
				_Run(kActionSignOut);
			break;
		}
		case kMsgOpenLink:
			if (!fStatus.authUrl.empty())
				OpenInBrowser(fStatus.authUrl);
			break;
		case kMsgCopyLink:
			if (!fStatus.authUrl.empty())
				CopyToClipboard(fStatus.authUrl);
			break;
		case kMsgCopyIp: {
			const Peer* peer = _SelectedPeer();
			if (peer != NULL && !peer->ip.empty())
				CopyToClipboard(peer->ip);
			break;
		}
		case kMsgSsh:
			_OpenSsh();
			break;
		case kMsgSelection:
			_UpdateSelection();
			break;
		case kMsgActionFailed:
			(new BAlert("R Tailscale", T("The Tailscale service did not answer."),
				T("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go(NULL);
			break;

		case kMsgSendFile: {
			const Peer* peer = _SelectedPeer();
			if (peer == NULL || !peer->CanReceiveFiles())
				break;
			if (!fPending.empty()) {
				std::vector<std::string> paths;
				paths.swap(fPending);
				_SendFiles(*peer, paths);
				_UpdateSendButton();
			} else
				_OpenPanel();
			break;
		}
		case kMsgSendRefs: {
			// From the file panel (for the device it was opened for) or
			// dropped on a device in the list (now selected).
			std::vector<std::string> paths = FilesOf(message);
			const char* id;
			const Peer* peer = message->FindString("peer", &id) == B_OK
				? _FindPeer(id) : _SelectedPeer();
			if (paths.empty())
				break;
			if (peer != NULL && peer->CanReceiveFiles()
				&& fStatus.backend == "Running") {
				_SendFiles(*peer, paths);
			} else {
				fPending = paths;
				_UpdateSendButton();
			}
			break;
		}
		case B_SIMPLE_DATA:
			// Dropped on the window, not on a device: for the selected one.
			if (message->WasDropped() && message->HasRef("refs")) {
				message->what = kMsgSendRefs;
				PostMessage(message);
			} else
				BWindow::MessageReceived(message);
			break;
		case kMsgPendingRefs: {
			std::vector<std::string> paths = FilesOf(message);
			if (!paths.empty()) {
				fPending = paths;
				_UpdateSendButton();
				Activate();
			}
			break;
		}
		case kMsgCommandSend: {
			const char* device;
			if (message->FindString("device", &device) != B_OK)
				break;
			std::vector<std::string> paths = FilesOf(message);
			if (paths.empty()) {
				_CommandFailed("no files to send");
				break;
			}
			fCommandTarget = device;
			fCommandPaths = paths;
			fCommandSince = system_time();
			_CheckCommand();
			break;
		}
		case kMsgSendProgress: {
			const char* name = message->GetString("name", "");
			const char* peer = message->GetString("peer", "");
			off_t sent = message->GetInt64("sent", 0);
			off_t total = message->GetInt64("total", 0);
			int percent = total > 0 ? (int)(sent * 100 / total) : 100;
			_ShowTransfer(Format(T("Sending %s to %s… %d%%"), name, peer, percent),
				false);
			break;
		}
		case kMsgSendDone:
			_SendDone(message);
			break;

		default:
			BWindow::MessageReceived(message);
	}
}


void
MainWindow::_Primary()
{
	if (!fStatus.reachable) {
		if (!localapi::StartService()) {
			(new BAlert("R Tailscale",
				T("tailscaled-service was not found. Install the renkuos-rtailscale package first."),
				T("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT))->Go(NULL);
		}
		fPrimary->SetEnabled(false); // until the next status says otherwise
		fStartedServiceAt = system_time();
		return;
	}
	if (fStatus.backend == "NeedsLogin") {
		// The daemon produces the link a moment later; open it once it does.
		fOpenLinkWhenReady = true;
		_Run(kActionSignIn);
	} else if (fStatus.backend == "Running" || fStatus.backend == "Starting") {
		_Run(kActionDisconnect);
	} else {
		_Run(kActionConnect);
	}
}


void
MainWindow::_Apply(const Status& status)
{
	bool linkAppeared = fStatus.authUrl.empty() && !status.authUrl.empty();
	fStatus = status;

	// First run: start the service rather than show it stopped. The script
	// leaves at once when another copy or a daemon is already there.
	if (!status.reachable && !fAutoStarted) {
		fAutoStarted = true;
		if (localapi::StartService())
			fStartedServiceAt = system_time();
	}
	if (status.reachable)
		fStartedServiceAt = 0;
	bool serviceStarting = !status.reachable && fStartedServiceAt > 0
		&& system_time() - fStartedServiceAt < 20000000;

	const char* state = T("Starting…");
	const char* primary = T("Connect");
	rgb_color color = kGray;
	bool primaryEnabled = true;

	const char* hint = NULL;
	if (serviceStarting) {
		state = T("Starting the Tailscale service…");
		primary = T("Start service");
		primaryEnabled = false;
	} else if (!status.reachable) {
		state = T("Tailscale service is not running");
		primary = T("Start service");
		color = kRed;
	} else if (status.backend == "Running") {
		state = T("Connected");
		primary = T("Disconnect");
		color = kGreen;
	} else if (status.backend == "Starting") {
		state = T("Connecting…");
		primary = T("Disconnect");
		color = kAmber;
	} else if (status.backend == "NeedsLogin") {
		state = T("Sign-in required");
		primary = T("Sign in…");
		color = kAmber;
		hint = T("This device is not in a tailnet yet. Sign in to add it.");
	} else if (status.backend == "NeedsMachineAuth") {
		state = T("Waiting for approval");
		color = kAmber;
		primaryEnabled = false;
	} else if (status.backend == "Stopped") {
		state = T("Disconnected");
	} else {
		primaryEnabled = false; // NoState: the daemon is still loading
	}

	fDot->SetColor(color);
	fState->SetText(state);
	fPrimary->SetLabel(primary);
	fPrimary->SetEnabled(primaryEnabled);
	if (primaryEnabled && !fPrimary->IsDefault())
		fPrimary->MakeDefault(true);

	BString detail;
	for (const std::string* part : { &status.selfName, &status.selfIp, &status.tailnet }) {
		if (part->empty())
			continue;
		if (detail.Length() > 0)
			detail << "  ·  ";
		detail << part->c_str();
	}
	if (hint != NULL)
		detail = hint; // the machine's own name says little before a sign-in
	fDetail->SetText(detail.Length() > 0 ? detail.String() : " ");

	bool showHealth = !status.health.empty();
	fHealth->SetText(status.health.c_str());
	if (showHealth == fHealth->IsHidden(fHealth)) {
		if (showHealth)
			fHealth->Show();
		else
			fHealth->Hide();
	}

	bool signedIn = status.reachable && status.backend != "NeedsLogin"
		&& status.backend != "NoState" && !status.backend.empty();
	fSignOut->SetEnabled(signedIn);

	// The link is only useful until the sign-in completes.
	bool showLink = !status.authUrl.empty() && status.backend != "Running";
	if (showLink && fLink->Text() != status.authUrl)
		fLink->SetText(status.authUrl.c_str());
	if (showLink == fLoginBox->IsHidden(fLoginBox)) {
		if (showLink)
			fLoginBox->Show();
		else
			fLoginBox->Hide();
	}
	if (linkAppeared && fOpenLinkWhenReady) {
		fOpenLinkWhenReady = false;
		OpenInBrowser(status.authUrl);
	}

	fVersion->SetText(status.version.c_str());
	fProxy->SetText(T(status.tun ? kTunNote : kProxyNote));
	_RebuildPeers(status);
	_CheckCommand();
}


void
MainWindow::_RebuildPeers(const Status& status)
{
	// Rebuilding on every poll would drop the selection and flicker, so only
	// do it when something a row shows has changed.
	std::string key;
	for (const Peer& peer : status.peers) {
		key += peer.name + '\t' + peer.ip + '\t' + peer.os
			+ (peer.online ? "\t1" : "\t0") + (peer.direct ? "d\n" : "r\n");
	}
	if (key != fPeerKey) {
		fPeerKey = key;
		std::string selected;
		if (const Peer* peer = _SelectedPeer())
			selected = peer->ip;

		for (int32 i = fPeers->CountItems() - 1; i >= 0; i--)
			delete fPeers->RemoveItem(i);
		int32 select = -1;
		for (const Peer& peer : status.peers) {
			if (!selected.empty() && peer.ip == selected)
				select = fPeers->CountItems();
			fPeers->AddItem(new PeerItem(peer));
		}
		if (select >= 0)
			fPeers->Select(select);
	}

	bool showEmpty = status.backend == "Running" && status.peers.empty();
	if (showEmpty == fEmpty->IsHidden(fEmpty)) {
		if (showEmpty)
			fEmpty->Show();
		else
			fEmpty->Hide();
	}
	_UpdateSelection();
}


const Peer*
MainWindow::_SelectedPeer() const
{
	PeerItem* item = dynamic_cast<PeerItem*>(
		fPeers->ItemAt(fPeers->CurrentSelection()));
	return item != NULL ? &item->Info() : NULL;
}


void
MainWindow::_UpdateSelection()
{
	const Peer* peer = _SelectedPeer();
	fCopyIp->SetEnabled(peer != NULL && !peer->ip.empty());
	fSsh->SetEnabled(peer != NULL && peer->online && !peer->ip.empty()
		&& fStatus.backend == "Running");
	_UpdateSendButton();
}


// #pragma mark - Taildrop


const Peer*
MainWindow::_FindPeer(const std::string& id) const
{
	for (const Peer& peer : fStatus.peers) {
		if (peer.id == id)
			return &peer;
	}
	return NULL;
}


void
MainWindow::_UpdateSendButton()
{
	const Peer* peer = _SelectedPeer();
	bool running = fStatus.backend == "Running";
	fSend->SetEnabled(running && peer != NULL && peer->CanReceiveFiles());

	if (fPending.empty())
		fSend->SetLabel(T("Send file…"));
	else
		fSend->SetLabel(Format(T("Send %d file(s)"), (int)fPending.size()).c_str());

	// Why a device that is there cannot be sent files.
	const char* reason = NULL;
	if (running && peer != NULL && peer->online && !peer->CanReceiveFiles()) {
		switch (peer->taildrop) {
			case kTaildropUnknown:
				reason = T("This version of the Tailscale service cannot send files.");
				break;
			case kTaildropMissingCap:
				reason = T("Taildrop is not enabled in this tailnet.");
				break;
			case kTaildropOtherUser:
				reason = T("This device belongs to another user.");
				break;
			case kTaildropOffline:
				break;
			default:
				reason = T("This device cannot receive files.");
				break;
		}
	}
	fSend->SetToolTip(reason != NULL ? reason
		: running ? T("Drop files on a device to send them with Taildrop.") : NULL);

	if (!fSending && fCommandTarget.empty()) {
		if (!fPending.empty()) {
			_ShowTransfer(Format(T("%d file(s) to send: choose a device and press Send."),
				(int)fPending.size()), false);
		} else if (reason != NULL)
			_ShowTransfer(reason, false);
	}
}


void
MainWindow::_ShowTransfer(const std::string& text, bool error)
{
	if (error)
		fTransfer->SetHighColor(kRed);
	else
		fTransfer->SetHighUIColor(B_PANEL_TEXT_COLOR);
	fTransfer->SetText(text.c_str());
	if (fTransfer->IsHidden(fTransfer))
		fTransfer->Show();
}


void
MainWindow::_OpenPanel()
{
	const Peer* peer = _SelectedPeer();
	if (peer == NULL)
		return;
	if (fPanel == NULL) {
		BMessenger target(this);
		fPanel = new BFilePanel(B_OPEN_PANEL, &target, NULL, B_FILE_NODE, true);
		fPanel->SetButtonLabel(B_DEFAULT_BUTTON, T("Send"));
	}
	BMessage message(kMsgSendRefs);
	message.AddString("peer", peer->id.c_str());
	fPanel->SetMessage(&message);
	fPanel->Window()->SetTitle(Format(T("Send files to %s"), peer->name.c_str()).c_str());
	fPanel->Show();
}


void
MainWindow::_SendFiles(const Peer& peer, const std::vector<std::string>& paths,
	bool command)
{
	SendJob job;
	job.peerId = peer.id;
	job.peerName = peer.name;
	job.paths = paths;
	job.command = command;
	fQueue.push_back(job);
	_StartNextSend();
}


void
MainWindow::_StartNextSend()
{
	if (fSending || fQueue.empty())
		return;
	SendContext* context = new SendContext { BMessenger(this), fQueue.front(), 0, 0 };
	fQueue.pop_front();
	thread_id thread = spawn_thread(_SendThread, "taildrop send", B_NORMAL_PRIORITY,
		context);
	if (thread < 0) {
		delete context;
		return;
	}
	fSending = true;
	resume_thread(thread);
}


void
MainWindow::_SendProgress(void* cookie, off_t sent, off_t total)
{
	SendContext* context = (SendContext*)cookie;
	bigtime_t now = system_time();
	if (sent != 0 && sent != total && now - context->lastProgress < 250000)
		return;
	context->lastProgress = now;
	BMessage message(kMsgSendProgress);
	message.AddString("name", Leaf(context->job.paths[context->index]).c_str());
	message.AddString("peer", context->job.peerName.c_str());
	message.AddInt64("sent", sent);
	message.AddInt64("total", total);
	context->target.SendMessage(&message);
}


int32
MainWindow::_SendThread(void* data)
{
	SendContext* context = (SendContext*)data;
	const SendJob& job = context->job;
	int32 sent = 0;
	int32 failed = 0;
	std::string error;
	std::string failedName;
	for (context->index = 0; context->index < job.paths.size(); context->index++) {
		const std::string& path = job.paths[context->index];
		std::string why;
		if (localapi::SendFile(job.peerId, path, Leaf(path), _SendProgress,
				context, why)) {
			sent++;
		} else {
			failed++;
			if (failedName.empty()) {
				failedName = Leaf(path);
				error = why;
			}
		}
	}

	BMessage message(kMsgSendDone);
	message.AddString("peer", job.peerName.c_str());
	message.AddString("name", job.paths.size() == 1 ? Leaf(job.paths[0]).c_str() : "");
	message.AddInt32("sent", sent);
	message.AddInt32("failed", failed);
	message.AddString("failedName", failedName.c_str());
	message.AddString("error", error.c_str());
	message.AddBool("command", job.command);
	context->target.SendMessage(&message);
	delete context;
	return 0;
}


void
MainWindow::_SendDone(const BMessage* message)
{
	fSending = false;
	const char* peer = message->GetString("peer", "");
	const char* name = message->GetString("name", "");
	int32 sent = message->GetInt32("sent", 0);
	int32 failed = message->GetInt32("failed", 0);
	bool command = message->GetBool("command", false);

	std::string text;
	if (failed == 0) {
		text = sent == 1 && name[0] != '\0'
			? Format(T("Sent %s to %s"), name, peer)
			: Format(T("Sent %d files to %s"), (int)sent, peer);
	} else {
		text = Format(T("Could not send %s to %s: %s"),
			message->GetString("failedName", ""), peer,
			message->GetString("error", ""));
	}
	_ShowTransfer(text, failed > 0);

	// Someone who started a long transfer may be elsewhere by now.
	if (command || !IsActive())
		Notify(failed > 0 ? B_ERROR_NOTIFICATION : B_INFORMATION_NOTIFICATION, text);

	if (command) {
		fprintf(failed > 0 ? stderr : stdout, "%s\n", text.c_str());
		if (failed > 0)
			gExitStatus = 1;
		if (fQuitAfterCommand && fQueue.empty()) {
			be_app->PostMessage(B_QUIT_REQUESTED);
			return;
		}
	} else if (failed > 0 && IsActive()) {
		(new BAlert("R Tailscale", text.c_str(), T("OK"), NULL, NULL,
			B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go(NULL);
	}
	_StartNextSend();
}


// RTailscale --send DEVICE FILE...: once the device is there and can be sent
// files. DEVICE matches a device's name, MagicDNS name, host name or address.
void
MainWindow::_CheckCommand()
{
	if (fCommandTarget.empty())
		return;
	const std::string& want = fCommandTarget;
	if (fStatus.backend == "Running") {
		for (const Peer& peer : fStatus.peers) {
			std::string dns = peer.dnsName;
			if (!dns.empty() && dns.back() == '.')
				dns.pop_back();
			std::string name = want;
			if (!name.empty() && name.back() == '.')
				name.pop_back();
			bool match = strcasecmp(peer.name.c_str(), name.c_str()) == 0
				|| strcasecmp(peer.hostName.c_str(), name.c_str()) == 0
				|| strcasecmp(dns.c_str(), name.c_str()) == 0
				|| peer.ip == name;
			if (match && peer.CanReceiveFiles()) {
				std::vector<std::string> paths;
				paths.swap(fCommandPaths);
				fCommandTarget.clear();
				_SendFiles(peer, paths, true);
				return;
			}
		}
	}
	if (system_time() - fCommandSince > kCommandWait)
		_CommandFailed(Format(T("No device named %s can receive files."), want.c_str()));
}


void
MainWindow::_CommandFailed(const std::string& text)
{
	fCommandTarget.clear();
	fCommandPaths.clear();
	fprintf(stderr, "%s\n", text.c_str());
	gExitStatus = 1;
	_ShowTransfer(text, true);
	Notify(B_ERROR_NOTIFICATION, text);
	if (fQuitAfterCommand && !fSending && fQueue.empty())
		be_app->PostMessage(B_QUIT_REQUESTED);
}


void
MainWindow::_OpenSsh()
{
	const Peer* peer = _SelectedPeer();
	if (peer == NULL)
		return;
	// Both values end up inside a shell command line. The address comes from
	// the daemon and the user name from a text field: accept only what an
	// address or a login name can contain.
	std::string user = fUser->Text();
	if (!OnlyCharacters(peer->ip, "0123456789abcdefABCDEF.:")
		|| (!user.empty()
			&& !OnlyCharacters(user,
				"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"))) {
		return;
	}

	// Carried by "tailscale nc": in userspace-networking mode the system has
	// no route to tailnet addresses, and with a TUN interface this works just
	// the same.
	std::string target = user.empty() ? peer->ip : user + "@" + peer->ip;
	std::string command = "ssh -o ProxyCommand='" + localapi::CliPath()
		+ " nc %h %p' " + target
		+ "; echo; echo '[ssh ended - press Enter to close]'; read line";
	std::string title = "ssh " + peer->name;
	const char* arguments[] = { "-t", title.c_str(), "/bin/sh", "-c", command.c_str() };
	be_roster->Launch(kTerminalSignature, 5, arguments);
}


class App : public BApplication {
public:
	App()
		:
		BApplication(kSignature),
		fWindow(NULL),
		fCommand(false)
	{
	}

	void ReadyToRun() override
	{
		fWindow = new MainWindow(fCommand);
		fWindow->Show();
		for (BMessage* message : fEarly) {
			fWindow->PostMessage(message);
			delete message;
		}
		fEarly.clear();
	}

	// Argument paths are relative to the directory of the command that gave
	// them, which for a second launch is not this team's.
	void DispatchMessage(BMessage* message, BHandler* handler) override
	{
		if (message->what == B_ARGV_RECEIVED) {
			const char* cwd;
			fCwd = message->FindString("cwd", &cwd) == B_OK ? cwd : "";
		}
		BApplication::DispatchMessage(message, handler);
	}

	void ArgvReceived(int32 argc, char** argv) override
	{
		BMessage message(kMsgPendingRefs);
		int32 first = 1;
		if (argc > 1 && strcmp(argv[1], "--send") == 0) {
			if (argc < 4) {
				fprintf(stderr, "usage: RTailscale --send DEVICE FILE...\n");
				gExitStatus = 2;
				if (fWindow == NULL)
					PostMessage(B_QUIT_REQUESTED);
				return;
			}
			message.what = kMsgCommandSend;
			message.AddString("device", argv[2]);
			first = 3;
			if (fWindow == NULL)
				fCommand = true;
		} else if (argc > 1 && (strcmp(argv[1], "--help") == 0
				|| strcmp(argv[1], "-h") == 0)) {
			printf("usage: RTailscale [FILE...]\n"
				"       RTailscale --send DEVICE FILE...\n\n"
				"With files, R Tailscale opens with them ready to be sent to the\n"
				"device chosen in its window. --send sends them to DEVICE (a name,\n"
				"MagicDNS name or tailnet IP) with Taildrop, and quits when done if it\n"
				"was started for that; the exit status is 1 if a file was not sent.\n");
			if (fWindow == NULL)
				PostMessage(B_QUIT_REQUESTED);
			return;
		}
		for (int32 i = first; i < argc; i++) {
			std::string path = argv[i];
			if (!path.empty() && path[0] != '/') {
				std::string cwd = fCwd;
				if (cwd.empty()) {
					char buffer[B_PATH_NAME_LENGTH];
					if (getcwd(buffer, sizeof(buffer)) != NULL)
						cwd = buffer;
				}
				path = cwd + "/" + path;
			}
			message.AddString("path", path.c_str());
		}
		_Deliver(message);
	}

	void RefsReceived(BMessage* message) override
	{
		BMessage forward(*message);
		forward.what = kMsgPendingRefs;
		_Deliver(forward);
	}

private:
	void _Deliver(const BMessage& message)
	{
		if (fWindow != NULL)
			fWindow->PostMessage(const_cast<BMessage*>(&message));
		else
			fEarly.push_back(new BMessage(message));
	}

	MainWindow* fWindow;
	bool fCommand;
	std::string fCwd;
	std::vector<BMessage*> fEarly;
};

} // namespace


int
main()
{
	// A send to a daemon that has closed the connection must fail, not end
	// the program.
	signal(SIGPIPE, SIG_IGN);
	App app;
	app.Run();
	return gExitStatus;
}
