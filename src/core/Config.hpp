#pragma once

#include "features/Commands.hpp"

#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct WindowConfig
{
	int left = 100;
	int top = 100;
	int right = 1100;
	int bottom = 800;
	int showCmd = 1;
	bool alwaysOnTop = true;
	bool hasSavedPlacement = false;

	float queuePanelWidth = 340.0f;
	float backgroundOpacity = 0.80f;
	bool detachQueueWindow = false;

	int queueWinX = 100;
	int queueWinY = 100;
	int queueWinW = 380;
	int queueWinH = 600;
	bool queueAlwaysOnTop = true;
	bool hasSavedQueueBounds = false;

	bool showChatterList = false;
	int chatterWinX = 100;
	int chatterWinY = 100;
	int chatterWinW = 300;
	int chatterWinH = 520;
	bool chatterAlwaysOnTop = true;
	bool hasSavedChatterBounds = false;
};

struct EarlyBirdStats
{
	int first = 0;
	int second = 0;
	int third = 0;
};

struct PersistedSongRequest
{
	std::string request;
	std::string requester;
	int64_t lengthMs = 0;
};

enum class RequestPermission : int
{
	Everyone = 0,
	Follower,
	Subscriber,
	VIP,
	Moderator,
	Broadcaster
};

const char* RequestPermissionToString(RequestPermission perm);
RequestPermission StringToRequestPermission(std::string_view str);
const char* RequestPermissionLabel(RequestPermission perm);

struct QueueConfig
{
	bool requestsEnabled = true;
	bool queueVisible = true;
	RequestPermission requestPermission = RequestPermission::Everyone;
	int maxRequestsPerUser = 2;
	int maxSongLengthSec = 0;
	std::vector<PersistedSongRequest> items;
};

struct CustomCommand
{
	std::string response;
	CommandPermission permission = CommandPermission::Everyone;
	bool isAction = false;
};

struct ConfigSettings
{
	bool setupComplete = false;
	std::string lastSeenVersion;
	std::string currentSongPath;
	std::vector<std::string> songFolders;
	std::unordered_map<std::string, CustomCommand> customCommands;
	std::unordered_set<std::string> builtInActionCommands = { "!sr", "!openrequests", "!closerequests" };

	WindowConfig window;
	std::string oauthAccessToken;
	std::unordered_map<std::string, EarlyBirdStats> earlyBirds;
	QueueConfig queue;

	std::string themeName = "Wisteria";
	bool showChatGifs = true;
	bool showEarlyBirdBar = false;
	bool hasSavedEarlyBirdBar = false;
};

class Config
{
public:
	static bool Load();
	static void Save();
	static void SetDefaults();

	static ConfigSettings data;
	static std::mutex mtx;

private:
	static void RenderPathEditor();
	static void RenderOnboarding();
	static void RenderSettingsWindow();
	static void RenderCopyUrlRow(const char* id, const char* label, const std::string& url, const char* hint);

	static bool showSettings;

	friend class TwitchBot;
	friend class Commands;
	friend class SongQueue;
	friend class OAuth;
};