#include "core/Config.hpp"

#include "core/Paths.hpp"

#include "json.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>

namespace
{
	std::string SafeStr(const nlohmann::json& j, const char* key, const std::string& fallback = "")
	{
		auto it = j.find(key);
		if (it != j.end() && it->is_string()) { return it->get<std::string>(); }
		return fallback;
	}

	int SafeInt(const nlohmann::json& j, const char* key, int fallback = 0)
	{
		auto it = j.find(key);
		if (it != j.end() && it->is_number_integer()) { return it->get<int>(); }
		return fallback;
	}

	int64_t SafeInt64(const nlohmann::json& j, const char* key, int64_t fallback = 0)
	{
		auto it = j.find(key);
		if (it != j.end() && it->is_number_integer()) { return it->get<int64_t>(); }
		return fallback;
	}

	float SafeFloat(const nlohmann::json& j, const char* key, float fallback = 0.0f)
	{
		auto it = j.find(key);
		if (it != j.end() && it->is_number()) { return it->get<float>(); }
		return fallback;
	}

	bool SafeBool(const nlohmann::json& j, const char* key, bool fallback = false)
	{
		auto it = j.find(key);
		if (it != j.end() && it->is_boolean()) { return it->get<bool>(); }
		return fallback;
	}

	std::string RepairLegacyBackslashes(const std::string& raw)
	{
		std::string out;
		out.reserve(raw.size());
		bool inString = false;
		for (size_t i = 0; i < raw.size(); ++i)
		{
			char c = raw[i];
			if (!inString)
			{
				if (c == '"') { inString = true; }
				out.push_back(c);
				continue;
			}
			if (c == '"')
			{
				inString = false;
				out.push_back(c);
				continue;
			}
			if (c == '\\' && i + 1 < raw.size())
			{
				char next = raw[i + 1];
				if (next == '"' || next == '\\' || next == '/' || next == 'b' ||
					next == 'f' || next == 'n' || next == 'r' || next == 't' || next == 'u')
				{
					out.push_back(c);
					out.push_back(next);
					++i;
				}
				else
				{
					out.push_back('/');
				}
				continue;
			}
			out.push_back(c);
		}
		return out;
	}
}

const char* RequestPermissionToString(RequestPermission perm)
{
	switch (perm)
	{
	case RequestPermission::Follower:    return "follower";
	case RequestPermission::Subscriber:  return "subscriber";
	case RequestPermission::VIP:         return "vip";
	case RequestPermission::Moderator:   return "moderator";
	case RequestPermission::Broadcaster: return "broadcaster";
	default:                             return "everyone";
	}
}

RequestPermission StringToRequestPermission(std::string_view str)
{
	if (str == "follower")    { return RequestPermission::Follower; }
	if (str == "subscriber")  { return RequestPermission::Subscriber; }
	if (str == "vip")         { return RequestPermission::VIP; }
	if (str == "moderator")   { return RequestPermission::Moderator; }
	if (str == "broadcaster") { return RequestPermission::Broadcaster; }
	return RequestPermission::Everyone;
}

const char* RequestPermissionLabel(RequestPermission perm)
{
	switch (perm)
	{
	case RequestPermission::Follower:    return "Followers";
	case RequestPermission::Subscriber:  return "Subscribers";
	case RequestPermission::VIP:         return "VIPs";
	case RequestPermission::Moderator:   return "Moderators";
	case RequestPermission::Broadcaster: return "Broadcaster";
	default:                             return "Everyone";
	}
}

ConfigSettings Config::data{};

bool Config::showSettings = false;
std::mutex Config::mtx;

bool Config::Load()
{
	const std::filesystem::path filepath = Paths::ConfigFile();

	bool fileExisted = false;

	{
		std::lock_guard<std::mutex> lock(mtx);
		SetDefaults();

		std::ifstream file(filepath);
		if (file.is_open())
		{
			fileExisted = true;
			std::stringstream buffer;
			buffer << file.rdbuf();
			std::string rawJson = buffer.str();

			try
			{
				nlohmann::json j;
				try
				{
					j = nlohmann::json::parse(rawJson);
				}
				catch (const nlohmann::json::parse_error&)
				{
					j = nlohmann::json::parse(RepairLegacyBackslashes(rawJson));
				}

				if (!j.is_object())
				{
					throw std::runtime_error("Root config value is not a JSON object");
				}

				data.setupComplete = SafeBool(j, "setup_complete", true);
				data.lastSeenVersion = SafeStr(j, "lastSeenVersion", "");
				data.currentSongPath = SafeStr(j, "currentSongPath", data.currentSongPath);

				if (j.contains("songs") && j["songs"].is_object() &&
					j["songs"].contains("folders") && j["songs"]["folders"].is_array())
				{
					data.songFolders.clear();
					for (const auto& entry : j["songs"]["folders"])
					{
						if (entry.is_string())
						{
							data.songFolders.push_back(entry.get<std::string>());
						}
					}
				}

				if (j.contains("custom_commands") && j["custom_commands"].is_object())
				{
					data.customCommands.clear();
					for (const auto& [cmd, val] : j["custom_commands"].items())
					{
						if (val.is_string())
						{
							data.customCommands[cmd] = { val.get<std::string>(), CommandPermission::Everyone };
						}
						else if (val.is_object())
						{
							data.customCommands[cmd] = {
								SafeStr(val, "response", ""),
								Commands::StringToPermission(SafeStr(val, "permission", "everyone")),
								SafeBool(val, "isAction", false)
							};
						}
					}
				}

				if (j.contains("builtin_action_commands") && j["builtin_action_commands"].is_array())
				{
					data.builtInActionCommands.clear();
					for (const auto& entry : j["builtin_action_commands"])
					{
						if (entry.is_string())
						{
							std::string norm = Commands::NormalizeCommandName(entry.get<std::string>());
							if (!norm.empty()) { data.builtInActionCommands.insert(std::move(norm)); }
						}
					}
				}

				if (j.contains("window") && j["window"].is_object())
				{
					const auto& w = j["window"];
					data.window.left = SafeInt(w, "left", data.window.left);
					data.window.top = SafeInt(w, "top", data.window.top);
					data.window.right = SafeInt(w, "right", data.window.right);
					data.window.bottom = SafeInt(w, "bottom", data.window.bottom);
					data.window.showCmd = SafeInt(w, "showCmd", data.window.showCmd);
					data.window.alwaysOnTop = SafeBool(w, "alwaysOnTop", data.window.alwaysOnTop);
					data.window.hasSavedPlacement = true;

					data.window.queuePanelWidth = SafeFloat(w, "queuePanelWidth", data.window.queuePanelWidth);
					data.window.backgroundOpacity = std::clamp(SafeFloat(w, "backgroundOpacity", 0.80f), 0.0f, 1.0f);
					data.window.detachQueueWindow = SafeBool(w, "detachQueueWindow", data.window.detachQueueWindow);

					if (w.contains("queueWinX") && w.contains("queueWinY") &&
						w.contains("queueWinW") && w.contains("queueWinH"))
					{
						data.window.queueWinX = SafeInt(w, "queueWinX", data.window.queueWinX);
						data.window.queueWinY = SafeInt(w, "queueWinY", data.window.queueWinY);
						data.window.queueWinW = std::max(220, SafeInt(w, "queueWinW", data.window.queueWinW));
						data.window.queueWinH = std::max(200, SafeInt(w, "queueWinH", data.window.queueWinH));
						data.window.queueAlwaysOnTop = SafeBool(w, "queueAlwaysOnTop", data.window.alwaysOnTop);
						data.window.hasSavedQueueBounds = true;
					}

					data.window.showChatterList = SafeBool(w, "showChatterList", false);
					data.window.chatterAlwaysOnTop = SafeBool(w, "chatterAlwaysOnTop", data.window.alwaysOnTop);
					if (w.contains("chatterWinX") && w.contains("chatterWinY") &&
						w.contains("chatterWinW") && w.contains("chatterWinH"))
					{
						data.window.chatterWinX = SafeInt(w, "chatterWinX", data.window.chatterWinX);
						data.window.chatterWinY = SafeInt(w, "chatterWinY", data.window.chatterWinY);
						data.window.chatterWinW = std::max(220, SafeInt(w, "chatterWinW", data.window.chatterWinW));
						data.window.chatterWinH = std::max(200, SafeInt(w, "chatterWinH", data.window.chatterWinH));
						data.window.hasSavedChatterBounds = true;
					}
				}

				if (j.contains("oauth") && j["oauth"].is_object())
				{
					data.oauthAccessToken = SafeStr(j["oauth"], "access_token", "");
				}

				if (j.contains("early_birds") && j["early_birds"].is_object())
				{
					data.earlyBirds.clear();
					for (const auto& [user, stats] : j["early_birds"].items())
					{
						if (!stats.is_object()) { continue; }
						data.earlyBirds[user] = {
							SafeInt(stats, "first", 0),
							SafeInt(stats, "second", 0),
							SafeInt(stats, "third", 0)
						};
					}
				}

				if (j.contains("queue") && j["queue"].is_object())
				{
					const auto& q = j["queue"];
					data.queue.requestsEnabled = SafeBool(q, "requests_enabled", true);
					data.queue.queueVisible = SafeBool(q, "queue_visible", true);
					data.queue.requestPermission = StringToRequestPermission(SafeStr(q, "requestPermission", "everyone"));
					data.queue.maxRequestsPerUser = std::max(0, SafeInt(q, "maxRequestsPerUser", 2));
					data.queue.maxSongLengthSec = std::max(0, SafeInt(q, "maxSongLengthSec", 0));
					data.queue.items.clear();

					if (q.contains("items") && q["items"].is_array())
					{
						for (const auto& item : q["items"])
						{
							if (!item.is_object()) { continue; }
							std::string req = SafeStr(item, "request", "");
							std::string user = SafeStr(item, "requester", "Anonymous");
							int64_t len = SafeInt64(item, "length", 0);
							if (!req.empty())
							{
								data.queue.items.push_back({ std::move(req), std::move(user), len });
							}
						}
					}
				}

				data.themeName = SafeStr(j, "theme", "Wisteria");
				data.showChatGifs = SafeBool(j, "showChatGifs", true);
				if (j.contains("showEarlyBirdBar") && j["showEarlyBirdBar"].is_boolean())
				{
					data.showEarlyBirdBar = j["showEarlyBirdBar"].get<bool>();
					data.hasSavedEarlyBirdBar = true;
				}
			}
			catch (const std::exception& e)
			{
				std::cerr << "[Config] Failed to parse config: " << e.what() << "\n";
			}
		}
	}

	return fileExisted && data.setupComplete;
}

void Config::Save()
{
	const std::filesystem::path filepath = Paths::ConfigFile();

	std::lock_guard<std::mutex> lock(mtx);

	nlohmann::json j;
	j["setup_complete"] = data.setupComplete;
	j["lastSeenVersion"] = data.lastSeenVersion;
	j["currentSongPath"] = data.currentSongPath;
	j["songs"]["folders"] = data.songFolders;
	j["custom_commands"] = nlohmann::json::object();

	for (const auto& [cmd, customCmd] : data.customCommands)
	{
		j["custom_commands"][cmd] = {
			{ "response", customCmd.response },
			{ "permission", Commands::PermissionToString(customCmd.permission) },
			{ "isAction", customCmd.isAction }
		};
	}

	nlohmann::json builtInActions = nlohmann::json::array();
	for (const std::string& cmd : data.builtInActionCommands)
	{
		builtInActions.push_back(cmd);
	}
	j["builtin_action_commands"] = std::move(builtInActions);

	if (data.window.hasSavedPlacement)
	{
		j["window"] = {
			{ "left", data.window.left },
			{ "top", data.window.top },
			{ "right", data.window.right },
			{ "bottom", data.window.bottom },
			{ "showCmd", data.window.showCmd },
			{ "alwaysOnTop", data.window.alwaysOnTop },
			{ "queuePanelWidth", data.window.queuePanelWidth },
			{ "detachQueueWindow", data.window.detachQueueWindow },
			{ "backgroundOpacity", data.window.backgroundOpacity }
		};

		if (data.window.hasSavedQueueBounds)
		{
			j["window"]["queueWinX"] = data.window.queueWinX;
			j["window"]["queueWinY"] = data.window.queueWinY;
			j["window"]["queueWinW"] = data.window.queueWinW;
			j["window"]["queueWinH"] = data.window.queueWinH;
			j["window"]["queueAlwaysOnTop"] = data.window.queueAlwaysOnTop;
		}

		j["window"]["showChatterList"] = data.window.showChatterList;
		j["window"]["chatterAlwaysOnTop"] = data.window.chatterAlwaysOnTop;
		if (data.window.hasSavedChatterBounds)
		{
			j["window"]["chatterWinX"] = data.window.chatterWinX;
			j["window"]["chatterWinY"] = data.window.chatterWinY;
			j["window"]["chatterWinW"] = data.window.chatterWinW;
			j["window"]["chatterWinH"] = data.window.chatterWinH;
		}
	}

	if (!data.oauthAccessToken.empty())
	{
		j["oauth"] = {
			{ "access_token", data.oauthAccessToken }
		};
	}

	j["early_birds"] = nlohmann::json::object();
	for (const auto& [user, stats] : data.earlyBirds)
	{
		j["early_birds"][user] = {
			{ "first", stats.first },
			{ "second", stats.second },
			{ "third", stats.third }
		};
	}

	nlohmann::json queueItems = nlohmann::json::array();
	for (const auto& item : data.queue.items)
	{
		queueItems.push_back({
			{ "request", item.request },
			{ "requester", item.requester },
			{ "length", item.lengthMs }
			});
	}

	j["queue"] = {
		{ "requests_enabled", data.queue.requestsEnabled },
		{ "queue_visible", data.queue.queueVisible },
		{ "requestPermission", RequestPermissionToString(data.queue.requestPermission) },
		{ "maxRequestsPerUser", data.queue.maxRequestsPerUser },
		{ "maxSongLengthSec", data.queue.maxSongLengthSec },
		{ "items", std::move(queueItems) }
	};

	j["theme"] = data.themeName;
	j["showChatGifs"] = data.showChatGifs;
	if (data.hasSavedEarlyBirdBar)
	{
		j["showEarlyBirdBar"] = data.showEarlyBirdBar;
	}

	std::filesystem::path targetPath(filepath);
	std::filesystem::path tmpPath = targetPath;
	tmpPath += ".tmp";

	std::ofstream file(tmpPath, std::ios::binary | std::ios::trunc);
	if (file.is_open())
	{
		file << j.dump(4, ' ', false, nlohmann::json::error_handler_t::replace);
		file.flush();
		const bool writeOk = file.good();
		file.close();

		if (writeOk)
		{
			if (!Paths::AtomicReplaceFile(tmpPath, targetPath))
			{
				std::cerr << "[Config] Failed to replace config file atomically.\n";
			}
		}
		else
		{
			std::error_code ec;
			std::filesystem::remove(tmpPath, ec);
			std::cerr << "[Config] Failed to write temporary config file.\n";
		}
	}
}

void Config::SetDefaults()
{
	data = ConfigSettings{};
	data.currentSongPath = "Documents/Clone Hero/currentsong.txt";
	std::string defaultSongsPath = "Documents/Clone Hero/Songs";

	wchar_t* userProfile = nullptr;
	size_t len = 0;
	if (_wdupenv_s(&userProfile, &len, L"USERPROFILE") == 0 && userProfile)
	{
		std::string profileUtf8 = Paths::ToUtf8(std::filesystem::path(userProfile));
		free(userProfile);

		data.currentSongPath = profileUtf8 + "/Documents/Clone Hero/currentsong.txt";
		defaultSongsPath = profileUtf8 + "/Documents/Clone Hero/Songs";

		std::replace(data.currentSongPath.begin(), data.currentSongPath.end(), '\\', '/');
		std::replace(defaultSongsPath.begin(), defaultSongsPath.end(), '\\', '/');
	}

	data.songFolders.push_back(defaultSongsPath);
}

