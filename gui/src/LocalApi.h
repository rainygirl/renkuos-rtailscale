// tailscaled's LocalAPI, spoken over its Unix socket, and the service that
// provides it.
#pragma once

#include <string>
#include <vector>

#include <sys/types.h>

// ipnstate.TaildropTargetStatus: whether a peer can be sent files.
enum TaildropTarget {
	kTaildropUnknown = 0,       // also: a daemon built without Taildrop
	kTaildropAvailable = 1,
	kTaildropNoNetmap = 2,
	kTaildropNotRunning = 3,
	kTaildropMissingCap = 4,    // the tailnet does not allow file sharing
	kTaildropOffline = 5,
	kTaildropNoPeerInfo = 6,
	kTaildropUnsupportedOS = 7,
	kTaildropNoPeerAPI = 8,
	kTaildropOtherUser = 9,     // owned by another user, and not a share target
};

struct Peer {
	std::string name;
	std::string ip;
	std::string os;
	bool online = false;
	bool direct = false; // a direct path, as opposed to a DERP relay
	std::string id;      // the stable node ID, which Taildrop addresses
	std::string hostName;
	std::string dnsName; // the full MagicDNS name
	int taildrop = kTaildropUnknown;

	bool CanReceiveFiles() const { return taildrop == kTaildropAvailable; }
};

struct Status {
	bool reachable = false; // the daemon answered
	std::string backend;    // NoState, NeedsLogin, Starting, Running, Stopped...
	bool tun = false;       // a TUN interface, not userspace networking
	std::string authUrl;
	std::string version;
	std::string selfName;
	std::string selfIp;
	std::string tailnet;
	std::string health;
	std::vector<Peer> peers; // online first, then by name
};

namespace localapi {

// Default socket of the Haiku port: ~/config/settings/tailscale/tailscaled.sock
std::string SocketPath();
std::string SettingsDirectory();

// One request. Returns the HTTP status, or -1 when the daemon is unreachable.
int Request(const char* method, const char* path, const std::string& body,
	std::string& response);

Status FetchStatus();
bool SetWantRunning(bool on);
bool StartLogin();
bool Logout();

// Starts tailscaled through the tailscaled-service script. False when the
// script is not installed.
bool StartService();

// "tailscale" next to the installed daemon, for the ssh ProxyCommand.
std::string CliPath();

// Taildrop: sends the file at path to the peer with that stable ID, under
// the given name, through the daemon (PUT /localapi/v0/file-put/). Returns
// once the peer has the whole file. progress, when set, is called from the
// calling thread as the file goes out. On failure, error says why: the
// daemon's own message where it gave one.
typedef void (*SendProgress)(void* cookie, off_t sent, off_t total);
bool SendFile(const std::string& peerId, const std::string& path,
	const std::string& name, SendProgress progress, void* cookie,
	std::string& error);

// Percent-encodes everything but A-Z a-z 0-9 - . _ ~, for one URL path
// segment.
std::string EscapePathSegment(const std::string& text);

// "512 bytes", "1.5 KB", "3.2 MB", "1.1 GB".
std::string FormatSize(off_t bytes);

} // namespace localapi
