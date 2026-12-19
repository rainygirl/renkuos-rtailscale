#include "LocalApi.h"

#include "Json.h"

#include <FindDirectory.h>
#include <OS.h>
#include <Path.h>
#include <image.h>

#include <algorithm>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

extern char** environ;

namespace localapi {

namespace {

// The Go server answers a status request in milliseconds; this only bounds a
// daemon that has stopped responding.
const int kTimeoutSeconds = 6;

// A file being sent goes on to the peer as the daemon reads it, so a write
// can wait for as long as the path to the peer is stalled; the answer comes
// once the peer has the whole file.
const int kSendTimeoutSeconds = 60;
const int kSendAnswerSeconds = 120;

#ifdef MSG_NOSIGNAL
const int kSendFlags = MSG_NOSIGNAL;
#else
const int kSendFlags = 0;
#endif

// Where "pkgman install", a user-level package and a manual install put
// binaries, in the order they should win.
const char* const kBinDirectories[] = {
	"/boot/home/config/non-packaged/bin",
	"/boot/home/config/bin",
	"/boot/system/non-packaged/bin",
	"/boot/system/bin",
};

std::string
FindBinary(const char* name)
{
	for (const char* directory : kBinDirectories) {
		std::string path = std::string(directory) + "/" + name;
		if (access(path.c_str(), X_OK) == 0)
			return path;
	}
	return "";
}

bool
WriteAll(int fd, const char* data, size_t size)
{
	size_t done = 0;
	while (done < size) {
		ssize_t n = send(fd, data + done, size - done, kSendFlags);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		done += n;
	}
	return true;
}


bool
WriteAll(int fd, const std::string& data)
{
	return WriteAll(fd, data.data(), data.size());
}


// A connection to the daemon's socket with these timeouts, or -1.
int
Connect(int sendSeconds, int receiveSeconds)
{
	std::string socketPath = SocketPath();
	sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (socketPath.size() >= sizeof(address.sun_path))
		return -1;
	strcpy(address.sun_path, socketPath.c_str());

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	timeval sendTimeout = { sendSeconds, 0 };
	timeval receiveTimeout = { receiveSeconds, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receiveTimeout, sizeof(receiveTimeout));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof(sendTimeout));
	if (connect(fd, (sockaddr*)&address, sizeof(address)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


// Reads an HTTP/1.0 response: its status (-1 if there is none) and body.
// The body ends where its Content-Length says, or else at end of file. Not
// waiting for the end of file when the length is known matters: a daemon
// whose sockets block (seen on x86_64) closes the connection only once its
// own pending read of it returns, that is when this side closes it.
int
ReadResponse(int fd, std::string& response)
{
	std::string raw;
	char buffer[16384];
	size_t expected = std::string::npos;
	while (expected == std::string::npos || raw.size() < expected) {
		ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		raw.append(buffer, n);
		if (expected != std::string::npos)
			continue;
		size_t end = raw.find("\r\n\r\n");
		if (end == std::string::npos)
			continue;
		std::string head = raw.substr(0, end + 2);
		for (size_t i = 0; i < head.size(); i++)
			head[i] = tolower((unsigned char)head[i]);
		size_t at = head.find("\r\ncontent-length:");
		if (at != std::string::npos)
			expected = end + 4 + strtoul(head.c_str() + at + 17, NULL, 10);
	}

	// "HTTP/1.0 200 OK"
	int status = -1;
	if (sscanf(raw.c_str(), "HTTP/%*d.%*d %d", &status) != 1)
		return -1;
	size_t bodyStart = raw.find("\r\n\r\n");
	if (bodyStart != std::string::npos)
		response = raw.substr(bodyStart + 4);
	return status;
}

} // namespace


std::string
SettingsDirectory()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return "/boot/home/config/settings/tailscale";
	path.Append("tailscale");
	return path.Path();
}


std::string
SocketPath()
{
	return SettingsDirectory() + "/tailscaled.sock";
}


int
Request(const char* method, const char* path, const std::string& body,
	std::string& response)
{
	response.clear();
	int fd = Connect(kTimeoutSeconds, kTimeoutSeconds);
	if (fd < 0)
		return -1;

	// HTTP/1.0 makes the server close the connection after the response, so
	// the body is simply everything up to end of file. The Host value is the
	// one tailscaled accepts for its Unix socket.
	char header[512];
	snprintf(header, sizeof(header),
		"%s %s HTTP/1.0\r\n"
		"Host: local-tailscaled.sock\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: %zu\r\n\r\n",
		method, path, body.size());
	if (!WriteAll(fd, std::string(header) + body)) {
		close(fd);
		return -1;
	}

	int status = ReadResponse(fd, response);
	close(fd);
	return status;
}


Status
FetchStatus()
{
	Status status;
	std::string text;
	if (Request("GET", "/localapi/v0/status", "", text) != 200)
		return status;
	Json root;
	if (!Json::Parse(text, root))
		return status;

	status.reachable = true;
	status.backend = root["BackendState"].Str();
	status.tun = root["TUN"].IsTrue();
	status.authUrl = root["AuthURL"].Str();
	status.version = root["Version"].Str();
	status.tailnet = root["CurrentTailnet"]["Name"].Str();

	const Json& self = root["Self"];
	status.selfName = self["HostName"].Str();
	const Json& selfIps = root["TailscaleIPs"];
	if (!selfIps.items.empty())
		status.selfIp = selfIps.items[0].Str();

	for (const Json& line : root["Health"].items) {
		if (!status.health.empty())
			status.health += "  ";
		status.health += line.Str();
	}

	for (const auto& member : root["Peer"].members) {
		const Json& node = member.second;
		Peer peer;
		peer.name = node["HostName"].Str();
		// The MagicDNS name is the one the tailnet actually uses; HostName
		// is only what the machine calls itself and can repeat.
		const std::string& dnsName = node["DNSName"].Str();
		size_t dot = dnsName.find('.');
		if (dot != std::string::npos && dot > 0)
			peer.name = dnsName.substr(0, dot);
		const Json& ips = node["TailscaleIPs"];
		if (!ips.items.empty())
			peer.ip = ips.items[0].Str();
		peer.os = node["OS"].Str();
		if (peer.os == "haiku")
			peer.os = "RenkuOS";
		peer.online = node["Online"].IsTrue();
		peer.direct = !node["CurAddr"].Str().empty();
		peer.id = node["ID"].Str();
		peer.hostName = node["HostName"].Str();
		peer.dnsName = dnsName;
		peer.taildrop = (int)node["TaildropTarget"].number;
		status.peers.push_back(peer);
	}
	std::sort(status.peers.begin(), status.peers.end(),
		[](const Peer& a, const Peer& b) {
			if (a.online != b.online)
				return a.online;
			return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
		});
	return status;
}


bool
SetWantRunning(bool on)
{
	std::string response;
	std::string body = on
		? "{\"WantRunning\":true,\"WantRunningSet\":true}"
		: "{\"WantRunning\":false,\"WantRunningSet\":true}";
	return Request("PATCH", "/localapi/v0/prefs", body, response) == 200;
}


bool
StartLogin()
{
	std::string response;
	int status = Request("POST", "/localapi/v0/login-interactive", "", response);
	return status == 200 || status == 204;
}


bool
Logout()
{
	std::string response;
	int status = Request("POST", "/localapi/v0/logout", "", response);
	return status == 200 || status == 204;
}


bool
StartService()
{
	std::string script = FindBinary("tailscaled-service");
	if (script.empty())
		return false;
	// A team of its own: the daemon must outlive this window.
	const char* arguments[] = { "/bin/sh", script.c_str(), NULL };
	thread_id thread = load_image(2, arguments, (const char**)environ);
	if (thread < 0)
		return false;
	return resume_thread(thread) == B_OK;
}


std::string
CliPath()
{
	std::string path = FindBinary("tailscale");
	return path.empty() ? "tailscale" : path;
}

std::string
EscapePathSegment(const std::string& text)
{
	static const char* const kHex = "0123456789ABCDEF";
	std::string escaped;
	for (unsigned char c : text) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'
			|| c == '~') {
			escaped += (char)c;
		} else {
			escaped += '%';
			escaped += kHex[c >> 4];
			escaped += kHex[c & 15];
		}
	}
	return escaped;
}


std::string
FormatSize(off_t bytes)
{
	char text[64];
	if (bytes < 1024) {
		snprintf(text, sizeof(text), "%lld bytes", (long long)bytes);
		return text;
	}
	const char* const units[] = { "KB", "MB", "GB", "TB" };
	double value = bytes / 1024.0;
	int unit = 0;
	while (value >= 1024 && unit < 3) {
		value /= 1024;
		unit++;
	}
	snprintf(text, sizeof(text), "%.1f %s", value, units[unit]);
	return text;
}


bool
SendFile(const std::string& peerId, const std::string& path,
	const std::string& name, SendProgress progress, void* cookie,
	std::string& error)
{
	error.clear();
	int file = open(path.c_str(), O_RDONLY);
	if (file < 0) {
		error = strerror(errno);
		return false;
	}
	struct stat info;
	if (fstat(file, &info) != 0 || !S_ISREG(info.st_mode)) {
		close(file);
		error = "not a file";
		return false;
	}
	off_t total = info.st_size;

	int fd = Connect(kSendTimeoutSeconds, kSendAnswerSeconds);
	if (fd < 0) {
		close(file);
		error = "the Tailscale service did not answer";
		return false;
	}

	std::string header = "PUT /localapi/v0/file-put/" + EscapePathSegment(peerId)
		+ "/" + EscapePathSegment(name) + " HTTP/1.0\r\n"
		"Host: local-tailscaled.sock\r\n"
		"Content-Type: application/octet-stream\r\n"
		"Content-Length: " + std::to_string((long long)total) + "\r\n\r\n";
	bool ok = WriteAll(fd, header);

	off_t sent = 0;
	if (progress != NULL)
		progress(cookie, 0, total);
	char buffer[65536];
	while (ok && sent < total) {
		ssize_t n = read(file, buffer, sizeof(buffer));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			// The file got shorter while it was being sent.
			error = n < 0 ? strerror(errno) : "the file changed while it was sent";
			ok = false;
			break;
		}
		if (!WriteAll(fd, buffer, n)) {
			ok = false;
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)
				error = "the transfer stalled: the device stopped taking the file";
			break;
		}
		sent += n;
		if (progress != NULL)
			progress(cookie, sent, total);
	}
	close(file);

	// The daemon may have answered early with an error (no such peer, the
	// peer refused the file): that answer is the better explanation, so it
	// is read even when writing failed - but not waited for long then.
	if (!ok) {
		timeval brief = { 5, 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &brief, sizeof(brief));
	}
	std::string response;
	int status = ReadResponse(fd, response);
	close(fd);
	if (status == 200 && ok)
		return true;

	while (!response.empty() && (response.back() == '\n' || response.back() == '\r'))
		response.pop_back();
	if (status > 0 && !response.empty())
		error = response;
	else if (error.empty() && status > 0)
		error = "HTTP " + std::to_string(status);
	else if (error.empty())
		error = "the Tailscale service did not answer";
	return false;
}

} // namespace localapi
