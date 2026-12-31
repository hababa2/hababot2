#include "features/Commands.hpp"

#include "core/Config.hpp"
#include "core/Formatting.hpp"
#include "core/TaskPool.hpp"
#include "features/SongQueue.hpp"
#include "net/OAuth.hpp"
#include "twitch/TwitchBot.hpp"

#include <algorithm>
#include <charconv>
#include <random>
#include <sstream>

std::mutex Commands::registryMtx;
std::unordered_map<std::string, CommandCallback> Commands::commandRegistry;
std::unordered_map<std::string, std::chrono::steady_clock::time_point> Commands::userCooldowns;

std::vector<BuiltInCommand> Commands::builtInCommands;
std::unordered_map<std::string, size_t> Commands::builtInLookup;

void Commands::RegisterCommands()
{
	RegisterBuiltIn({ "!hababot2" }, "Display basic info about Hababot2", CommandPermission::Everyone, HandleHababot2);
	RegisterBuiltIn({ "!sr", "!songrequest", "!request"}, "Request a song", CommandPermission::Everyone, HandleSongRequest);
	RegisterBuiltIn({ "!list", "!songs" }, "View song list and request website", CommandPermission::Everyone, HandleList);
	RegisterBuiltIn({ "!queue", "!q" }, "View the current song queue", CommandPermission::Everyone, HandleQueue);
	RegisterBuiltIn({ "!openrequests", "!or"}, "Open the queue for requests", CommandPermission::Moderator, HandleOpenRequests);
	RegisterBuiltIn({ "!closerequests", "!cr"}, "Close the queue for requests", CommandPermission::Moderator, HandleCloseRequests);
	RegisterBuiltIn({ "!commands", "!help" }, "List all available commands", CommandPermission::Everyone, HandleCommands);

	for (const auto& [cmd, responseTemplate] : Config::data.customCommands)
	{
		std::string normalized = NormalizeCommandName(cmd);
		if (!normalized.empty() && !IsBuiltInCommand(normalized))
		{
			BindCustomCommand(normalized, responseTemplate);
		}
	}
}

void Commands::RegisterBuiltIn(
	std::vector<std::string> aliases,
	std::string description,
	CommandPermission permission,
	CommandCallback&& handler)
{
	size_t idx = builtInCommands.size();
	for (const std::string& alias : aliases)
	{
		std::string key = alias;
		std::transform(key.begin(), key.end(), key.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		builtInLookup[key] = idx;
	}

	builtInCommands.push_back(BuiltInCommand{
		std::move(aliases),
		std::move(description),
		permission,
		std::move(handler)
		});
}

void Commands::HandleHababot2(const ChatMessage& msg, const std::vector<std::string>& args)
{
	TwitchBot::SendMessage("Hababot2 is a custom Twitch chat viewer and Clone Hero song request manager, download for free here: https://github.com/hababa2/Hababot2/releases/latest",
		IsBuiltInAction("!hababot2"));
}

void Commands::HandleSongRequest(const ChatMessage& msg, const std::vector<std::string>& args)
{
	const bool srAction = IsBuiltInAction("!sr");

	if (!SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("The queue is currently closed!", srAction);
		return;
	}

	const RequestPermission reqPerm = SongQueue::GetRequestPermission();
	bool needsFollowerCheck = false;
	bool hasPerm = true;
	switch (reqPerm)
	{
	case RequestPermission::Everyone:    hasPerm = true; break;
	case RequestPermission::Follower:
		if (!(msg.broadcaster || msg.mod || msg.vip || msg.subscriber))
		{
			needsFollowerCheck = true;
		}
		break;
	case RequestPermission::Subscriber:  hasPerm = (msg.broadcaster || msg.mod || msg.vip || msg.subscriber); break;
	case RequestPermission::VIP:         hasPerm = (msg.broadcaster || msg.mod || msg.vip); break;
	case RequestPermission::Moderator:   hasPerm = (msg.broadcaster || msg.mod); break;
	case RequestPermission::Broadcaster: hasPerm = msg.broadcaster; break;
	}

	if (!hasPerm)
	{
		TwitchBot::SendMessage("@" + msg.displayName + ", song requests are currently restricted to " +
			std::string(RequestPermissionLabel(reqPerm)) + " only!", srAction);
		return;
	}

	if (args.empty())
	{
		TwitchBot::SendMessage("Usage: !sr <Artist - Song>", srAction);
		return;
	}

	std::string cleanQuery;
	for (const ChatSegment& seg : msg.segments)
	{
		std::visit([&](auto&& arg) {
			using T = std::decay_t<decltype(arg)>;
			if constexpr (std::is_same_v<T, TextSegment>) { cleanQuery += arg.text; }
		}, seg);
	}

	auto firstNonWs = cleanQuery.find_first_not_of(" \t");
	if (firstNonWs == std::string::npos)
	{
		TwitchBot::SendMessage("Usage: !sr <Artist - Song>", srAction);
		return;
	}
	cleanQuery.erase(0, firstNonWs);

	size_t spaceAfterCmd = cleanQuery.find_first_of(" \t");
	if (spaceAfterCmd == std::string::npos)
	{
		TwitchBot::SendMessage("Usage: !sr <Artist - Song>", srAction);
		return;
	}
	std::string leadingCmd = cleanQuery.substr(0, spaceAfterCmd);
	std::transform(leadingCmd.begin(), leadingCmd.end(), leadingCmd.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (leadingCmd == "!sr" || leadingCmd == "!request" || leadingCmd == "!songrequest")
	{
		cleanQuery.erase(0, spaceAfterCmd);
	}

	firstNonWs = cleanQuery.find_first_not_of(" \t");
	if (firstNonWs == std::string::npos)
	{
		TwitchBot::SendMessage("Usage: !sr <Artist - Song>", srAction);
		return;
	}
	cleanQuery.erase(0, firstNonWs);
	size_t lastNonWs = cleanQuery.find_last_not_of(" \t");
	if (lastNonWs != std::string::npos)
	{
		cleanQuery.erase(lastNonWs + 1);
	}

	if (cleanQuery.length() < 3)
	{
		TwitchBot::SendMessage("Song request is too short, " + msg.displayName, srAction);
		return;
	}

	if (needsFollowerCheck)
	{
		std::string uid = msg.userId;
		std::string displayName = msg.displayName;
		TaskPool::Post([uid = std::move(uid), displayName = std::move(displayName), cleanQuery = std::move(cleanQuery), srAction]() mutable {
			if (TaskPool::IsShuttingDown()) { return; }
			if (!SongQueue::IsUserFollower(uid))
			{
				TwitchBot::SendMessage("@" + displayName + ", song requests are currently restricted to Followers only!", srAction);
				return;
			}
			SongQueue::AddToQueue({ std::move(cleanQuery), std::move(displayName) });
		});
		return;
	}

	SongQueue::AddToQueue({ cleanQuery, msg.displayName });
}

void Commands::HandleList(const ChatMessage& msg, const std::vector<std::string>& args)
{
	TwitchBot::SendMessage("Browse songs and request from here: https://songs.hababot2.com/" + OAuth::ChannelName(),
		IsBuiltInAction("!list"));
}

void Commands::HandleQueue(const ChatMessage& msg, const std::vector<std::string>& args)
{
	const bool qAction = IsBuiltInAction("!queue");
	bool requestsEnabled = true;
	std::vector<PersistedSongRequest> items;

	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		requestsEnabled = Config::data.queue.requestsEnabled;
		items = Config::data.queue.items;
	}

	if (items.empty())
	{
		if (requestsEnabled)
		{
			TwitchBot::SendMessage("The song queue is empty! Use !sr <Artist - Song> to request a song.", qAction);
		}
		else
		{
			TwitchBot::SendMessage("The song queue is currently empty and requests are closed.", qAction);
		}
		return;
	}

	int64_t totalMs = 0;
	bool hasUnknownLen = false;
	for (const auto& item : items)
	{
		if (item.lengthMs > 0) { totalMs += item.lengthMs; }
		else { hasUnknownLen = true; }
	}

	std::string header = "Song Queue (" + std::to_string(items.size());
	if (totalMs > 0)
	{
		header += ", " + Formatting::FormatDuration(totalMs) + (hasUnknownLen ? "+" : "");
	}
	header += "): ";

	std::string channel = OAuth::ChannelName();
	std::transform(channel.begin(), channel.end(), channel.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	std::string linkSuffix = channel.empty() ? "" : (" | Full queue: https://songs.hababot2.com/" + channel);

	constexpr size_t MaxTwitchLen = 460;
	constexpr size_t MaxPreviewItems = 5;

	std::string out = header;
	size_t shown = 0;

	for (size_t i = 0; i < items.size() && i < MaxPreviewItems; ++i)
	{
		std::string entry = std::to_string(i + 1) + ". " + items[i].request;
		if (!items[i].requester.empty())
		{
			entry += " (" + items[i].requester + ")";
		}

		std::string sep = (shown == 0) ? "" : " | ";
		size_t remainingAfter = items.size() - (i + 1);
		std::string moreReserve = (remainingAfter > 0) ? (" ... (+" + std::to_string(remainingAfter) + " more)") : "";

		if (shown > 0 && out.size() + sep.size() + entry.size() + moreReserve.size() + linkSuffix.size() > MaxTwitchLen)
		{
			break;
		}

		out += sep + entry;
		++shown;
	}

	if (shown < items.size())
	{
		out += " ... (+" + std::to_string(items.size() - shown) + " more)";
	}

	if (!linkSuffix.empty() && out.size() + linkSuffix.size() <= MaxTwitchLen)
	{
		out += linkSuffix;
	}

	TwitchBot::SendMessage(out, qAction);
}

void Commands::HandleOpenRequests(const ChatMessage& msg, const std::vector<std::string>& args)
{
	if (!HasCommandPermission(msg, CommandPermission::Moderator)) { return; }

	const bool openAction = IsBuiltInAction("!openrequests");
	if (SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("Song requests are already open!", openAction);
		return;
	}

	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		Config::data.queue.requestsEnabled = true;
	}
	SongQueue::BroadcastState();
	TwitchBot::SendMessage("Song requests are now OPEN! Use !sr <Artist - Song> or https://songs.hababot2.com/" + OAuth::ChannelName(), openAction);
}

void Commands::HandleCloseRequests(const ChatMessage& msg, const std::vector<std::string>& args)
{
	if (!HasCommandPermission(msg, CommandPermission::Moderator)) { return; }

	const bool closeAction = IsBuiltInAction("!closerequests");
	if (!SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("Song requests are already closed!", closeAction);
		return;
	}

	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		Config::data.queue.requestsEnabled = false;
	}
	SongQueue::BroadcastState();
	TwitchBot::SendMessage("Song requests are now CLOSED!", closeAction);
}

void Commands::HandleCommands(const ChatMessage& msg, const std::vector<std::string>& args)
{
	const RequestPermission reqPerm = SongQueue::GetRequestPermission();
	std::vector<std::string> builtInEntries;
	for (const BuiltInCommand& cmd : builtInCommands)
	{
		if (cmd.aliases.empty() || cmd.description.empty()) { continue; }

		std::string permTag = FormatPermissionTag(cmd.permission);
		if (cmd.aliases[0] == "!sr" && reqPerm != RequestPermission::Everyone)
		{
			permTag = " [" + std::string(RequestPermissionLabel(reqPerm)) + "]";
		}

		builtInEntries.push_back(
			JoinAliases(cmd.aliases) + permTag + " - " + cmd.description
		);
	}

	struct CustomGroup
	{
		CommandPermission permission;
		std::vector<std::string> aliases;
	};

	std::unordered_map<std::string, size_t> groupLookup;
	std::vector<CustomGroup> customGroups;

	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		for (const auto& [cmdName, customCmd] : Config::data.customCommands)
		{
			if (customCmd.response.empty()) { continue; }

			std::string key = std::to_string(static_cast<int>(customCmd.permission)) + '\0' + customCmd.response;
			auto [it, inserted] = groupLookup.try_emplace(key, customGroups.size());
			if (inserted)
			{
				customGroups.push_back(CustomGroup{ customCmd.permission,{} });
			}
			customGroups[it->second].aliases.push_back(cmdName);
		}
	}

	std::vector<std::string> customEntries;
	customEntries.reserve(customGroups.size());
	for (auto& group : customGroups)
	{
		customEntries.push_back(
			JoinAliases(std::move(group.aliases)) + FormatPermissionTag(group.permission)
		);
	}
	std::sort(customEntries.begin(), customEntries.end());

	const bool cmdAction = IsBuiltInAction("!commands");
	if (builtInEntries.empty() && customEntries.empty())
	{
		TwitchBot::SendMessage("No commands available.", cmdAction);
		return;
	}

	if (!builtInEntries.empty())
	{
		SendChunkedChat(builtInEntries, "Builtin Commands: ", cmdAction);
	}

	if (!customEntries.empty())
	{
		SendChunkedChat(customEntries, "Custom Commands: ", cmdAction);
	}
}

std::string Commands::EnsureBang(const std::string& cmd)
{
	return cmd.starts_with('!') ? cmd : ("!" + cmd);
}

std::string Commands::JoinAliases(std::vector<std::string> aliases)
{
	for (std::string& a : aliases) { a = EnsureBang(a); }

	std::sort(aliases.begin(), aliases.end(), [](const std::string& a, const std::string& b) {
		if (a.size() != b.size()) { return a.size() > b.size(); }
		return a < b;
	});

	std::string out;
	for (size_t i = 0; i < aliases.size(); ++i)
	{
		if (i > 0) { out += ", "; }
		out += aliases[i];
	}
	return out;
}

std::string Commands::FormatPermissionTag(CommandPermission perm)
{
	if (perm == CommandPermission::Everyone) { return ""; }

	std::string label(Commands::PermissionToString(perm));
	if (label.empty()) { return ""; }

	std::string lower = label;
	std::transform(lower.begin(), lower.end(), lower.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	if (lower == "vip")
	{
		label = "VIP";
	}
	else
	{
		label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
	}

	return " [" + label + "]";
}

void Commands::SendChunkedChat(const std::vector<std::string>& entries, const std::string& prefix, bool isAction)
{
	constexpr size_t MaxTwitchLen = 450;
	const std::string sep = " | ";

	std::string current = prefix;
	bool firstInChunk = true;

	for (const std::string& entry : entries)
	{
		size_t needed = entry.size() + (firstInChunk ? 0 : sep.size());

		if (!firstInChunk && current.size() + needed > MaxTwitchLen)
		{
			TwitchBot::SendMessage(current, isAction);
			current = entry;
			firstInChunk = false;
		}
		else
		{
			if (!firstInChunk) { current += sep; }
			current += entry;
			firstInChunk = false;
		}
	}

	if (!firstInChunk)
	{
		TwitchBot::SendMessage(current, isAction);
	}
}

void Commands::RunCommand(ChatMessage& msg)
{
	if (msg.isFromSharedChat) { return; }

	std::istringstream iss(msg.text);
	std::string command;
	iss >> command;
	if (command.empty() || command[0] != '!') { return; }

	std::transform(command.begin(), command.end(), command.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	std::vector<std::string> args;
	std::string arg;
	while (iss >> arg) { args.push_back(arg); }

	CommandCallback callback;
	{
		std::lock_guard<std::mutex> lock(registryMtx);
		auto builtInIt = builtInLookup.find(command);
		if (builtInIt != builtInLookup.end())
		{
			const BuiltInCommand& builtIn = builtInCommands[builtInIt->second];
			if (!HasCommandPermission(msg, builtIn.permission)) { return; }
			callback = builtIn.handler;
		}
		else
		{
			auto customIt = commandRegistry.find(command);
			if (customIt != commandRegistry.end())
			{
				callback = customIt->second;
			}
		}

		if (!callback) { return; }

		if (!msg.broadcaster && !msg.mod)
		{
			const auto now = std::chrono::steady_clock::now();
			const std::string key = (!msg.userId.empty() ? msg.userId : msg.username) + '\x1F' + command;
			auto cdIt = userCooldowns.find(key);
			if (cdIt != userCooldowns.end() && now - cdIt->second < std::chrono::seconds(3))
			{
				return;
			}
			userCooldowns[key] = now;
			if (userCooldowns.size() > 512)
			{
				for (auto it = userCooldowns.begin(); it != userCooldowns.end(); )
				{
					if (now - it->second > std::chrono::minutes(1)) { it = userCooldowns.erase(it); }
					else { ++it; }
				}
			}
		}
	}

	callback(msg, args);
}


std::string Commands::ExpandCommandTemplate(const std::string& tmpl, const ChatMessage& msg, const std::vector<std::string>& args)
{
	static thread_local std::mt19937 rng{ std::random_device{}() };

	std::string out;
	out.reserve(tmpl.size() + 32);

	size_t i = 0;
	while (i < tmpl.size())
	{
		if (tmpl[i] == '{')
		{
			size_t close = tmpl.find('}', i + 1);
			if (close != std::string::npos)
			{
				std::string_view token(tmpl.data() + i + 1, close - i - 1);
				bool matched = true;

				if (token == "user")
				{
					out += msg.displayName;
				}
				else if (token == "channel")
				{
					out += OAuth::ChannelName();
				}
				else if (token == "queue")
				{
					out += std::to_string(SongQueue::QueueSize());
				}
				else if (token == "target")
				{
					if (!args.empty())
					{
						std::string target = args[0];
						if (!target.empty() && target[0] == '@') { target.erase(0, 1); }
						out += target.empty() ? msg.displayName : target;
					}
					else
					{
						out += msg.displayName;
					}
				}
				else if (token == "args")
				{
					for (size_t a = 0; a < args.size(); ++a)
					{
						if (a > 0) { out += ' '; }
						out += args[a];
					}
				}
				else if (token.starts_with("choice:"))
				{
					std::string_view list = token.substr(7);
					std::vector<std::string_view> options;
					size_t start = 0;
					while (start <= list.size())
					{
						size_t bar = list.find('|', start);
						if (bar == std::string_view::npos)
						{
							options.push_back(list.substr(start));
							break;
						}
						options.push_back(list.substr(start, bar - start));
						start = bar + 1;
					}

					if (!options.empty())
					{
						std::uniform_int_distribution<size_t> dist(0, options.size() - 1);
						out += options[dist(rng)];
					}
				}
				else
				{
					size_t dash = token.find('-', 1);
					int low = 0, high = 0;
					if (dash != std::string_view::npos)
					{
						auto left = token.substr(0, dash);
						auto right = token.substr(dash + 1);
						auto [p1, ec1] = std::from_chars(left.data(), left.data() + left.size(), low);
						auto [p2, ec2] = std::from_chars(right.data(), right.data() + right.size(), high);

						if (ec1 == std::errc{} && p1 == left.data() + left.size() &&
							ec2 == std::errc{} && p2 == right.data() + right.size())
						{
							if (low > high) { std::swap(low, high); }
							std::uniform_int_distribution<int> dist(low, high);
							out += std::to_string(dist(rng));
						}
						else
						{
							matched = false;
						}
					}
					else
					{
						matched = false;
					}
				}

				if (matched)
				{
					i = close + 1;
					continue;
				}
			}
		}

		out.push_back(tmpl[i++]);
	}

	return out;
}

std::string Commands::NormalizeCommandName(std::string cmd)
{
	cmd.erase(std::remove_if(cmd.begin(), cmd.end(),
		[](unsigned char c) { return std::isspace(c); }), cmd.end());

	if (cmd.empty()) { return ""; }
	if (cmd[0] != '!') { cmd.insert(cmd.begin(), '!'); }

	std::transform(cmd.begin(), cmd.end(), cmd.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return cmd;
}

bool Commands::IsBuiltInCommand(const std::string& cmd)
{
	std::lock_guard<std::mutex> lock(registryMtx);
	return builtInLookup.contains(cmd);
}

void Commands::BindCustomCommand(const std::string& cmd, const CustomCommand& customCmd)
{
	std::lock_guard<std::mutex> lock(registryMtx);
	commandRegistry[cmd] = [customCmd](const ChatMessage& msg, const std::vector<std::string>& args) {
		if (!HasCommandPermission(msg, customCmd.permission)) { return; }
		std::string response = ExpandCommandTemplate(customCmd.response, msg, args);
		TwitchBot::SendMessage(response, customCmd.isAction);
	};
}

bool Commands::UpsertCustomCommand(const std::string& rawCmd, const std::string& responseTemplate, CommandPermission perm, bool isAction)
{
	std::string cmd = NormalizeCommandName(rawCmd);
	if (cmd.size() < 2 || responseTemplate.empty() || IsBuiltInCommand(cmd)) { return false; }

	CustomCommand customCmd{ responseTemplate, perm, isAction };
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		Config::data.customCommands[cmd] = customCmd;
	}
	BindCustomCommand(cmd, customCmd);
	Config::Save();
	return true;
}

bool Commands::IsBuiltInAction(const std::string& primaryCmd)
{
	std::string norm = NormalizeCommandName(primaryCmd);
	std::lock_guard<std::mutex> lock(Config::mtx);
	return Config::data.builtInActionCommands.contains(norm);
}

void Commands::SetBuiltInAction(const std::string& primaryCmd, bool isAction)
{
	std::string norm = NormalizeCommandName(primaryCmd);
	if (norm.empty()) { return; }
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		if (isAction) { Config::data.builtInActionCommands.insert(norm); }
		else { Config::data.builtInActionCommands.erase(norm); }
	}
	Config::Save();
}

void Commands::RemoveCustomCommand(const std::string& cmd)
{
	if (IsBuiltInCommand(cmd)) { return; }

	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		Config::data.customCommands.erase(cmd);
	}
	{
		std::lock_guard<std::mutex> lock(registryMtx);
		commandRegistry.erase(cmd);
	}
	Config::Save();
}

bool Commands::HasCommandPermission(const ChatMessage& msg, CommandPermission required)
{
	switch (required)
	{
	case CommandPermission::Everyone:    return true;
	case CommandPermission::Subscriber:  return msg.broadcaster || msg.mod || msg.vip || msg.subscriber;
	case CommandPermission::VIP:         return msg.broadcaster || msg.mod || msg.vip;
	case CommandPermission::Moderator:   return msg.broadcaster || msg.mod;
	case CommandPermission::Broadcaster: return msg.broadcaster;
	}
	return false;
}

const char* Commands::PermissionToString(CommandPermission perm)
{
	switch (perm)
	{
	case CommandPermission::Subscriber:  return "subscriber";
	case CommandPermission::VIP:         return "vip";
	case CommandPermission::Moderator:   return "moderator";
	case CommandPermission::Broadcaster: return "broadcaster";
	default:                             return "everyone";
	}
}

CommandPermission Commands::StringToPermission(std::string_view str)
{
	if (str == "subscriber") { return CommandPermission::Subscriber; }
	if (str == "vip") { return CommandPermission::VIP; }
	if (str == "moderator") { return CommandPermission::Moderator; }
	if (str == "broadcaster") { return CommandPermission::Broadcaster; }
	return CommandPermission::Everyone;
}
