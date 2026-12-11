#include "Commands.hpp"

#include "TwitchBot.hpp"
#include "SongQueue.hpp"
#include "Config.hpp"
#include "OAuth.hpp"

#include "json.hpp"

#include <random>
#include <charconv>

namespace
{
	std::string FormatDuration(int64_t ms)
	{
		if (ms <= 0) { return ""; }
		int64_t totalSec = ms / 1000;
		int64_t hours = totalSec / 3600;
		int64_t mins = (totalSec % 3600) / 60;
		int64_t secs = totalSec % 60;

		char buf[32];
		if (hours > 0)
		{
			snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", hours, mins, secs);
		}
		else
		{
			snprintf(buf, sizeof(buf), "%lld:%02lld", mins, secs);
		}
		return std::string(buf);
	}
}

std::unordered_map<std::string, CommandCallback> Commands::commandRegistry;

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
	TwitchBot::SendMessage("Hababot2 is a custom Twitch chat viewer and Clone Hero song request manager, download for free here: https://github.com/hababa2/Hababot2/releases/latest");
}

void Commands::HandleSongRequest(const ChatMessage& msg, const std::vector<std::string>& args)
{
	if (!SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("The queue is currently closed!");
		return;
	}

	if (args.empty())
	{
		TwitchBot::SendMessage("Usage: !sr <Artist - Song>");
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

	std::transform(cleanQuery.begin(), cleanQuery.end(), cleanQuery.begin(), ::tolower);

	size_t cmdPos = cleanQuery.find("!sr");
	if (cmdPos != std::string::npos) { cleanQuery = cleanQuery.substr(cmdPos + 3); }
	cmdPos = cleanQuery.find("!request");
	if (cmdPos != std::string::npos) { cleanQuery = cleanQuery.substr(cmdPos + 8); }
	cmdPos = cleanQuery.find("!songrequest");
	if (cmdPos != std::string::npos) { cleanQuery = cleanQuery.substr(cmdPos + 13); }

	cleanQuery.erase(0, cleanQuery.find_first_not_of(" \t"));
	cleanQuery.erase(cleanQuery.find_last_not_of(" \t") + 1);

	if (cleanQuery.length() < 3)
	{
		TwitchBot::SendMessage("Song request is too short, " + msg.displayName);
		return;
	}

	SongQueue::AddToQueue({ cleanQuery, msg.displayName });
}

void Commands::HandleList(const ChatMessage& msg, const std::vector<std::string>& args)
{
	TwitchBot::SendMessage("Browse songs and request from here: https://songs.hababot2.com/" + OAuth::ChannelName());
}

void Commands::HandleQueue(const ChatMessage& msg, const std::vector<std::string>& args)
{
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
			TwitchBot::SendMessage("The song queue is empty! Use !sr <Artist - Song> to request a song.");
		}
		else
		{
			TwitchBot::SendMessage("The song queue is currently empty and requests are closed.");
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
		header += ", " + FormatDuration(totalMs) + (hasUnknownLen ? "+" : "");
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

	TwitchBot::SendMessage(out);
}

void Commands::HandleOpenRequests(const ChatMessage& msg, const std::vector<std::string>& args)
{
	if (!HasCommandPermission(msg, CommandPermission::Moderator)) { return; }

	if (SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("Song requests are already open!");
		return;
	}

	Config::data.queue.requestsEnabled = true;
	SongQueue::BroadcastState();
	SongQueue::SaveToConfig();
	TwitchBot::SendMessage("Song requests are now OPEN! Use !sr <Artist - Song> or https://songs.hababot2.com/" + OAuth::ChannelName());
}

void Commands::HandleCloseRequests(const ChatMessage& msg, const std::vector<std::string>& args)
{
	if (!HasCommandPermission(msg, CommandPermission::Moderator)) { return; }

	if (!SongQueue::RequestsEnabled())
	{
		TwitchBot::SendMessage("Song requests are already closed!");
		return;
	}

	Config::data.queue.requestsEnabled = false;
	SongQueue::BroadcastState();
	SongQueue::SaveToConfig();
	TwitchBot::SendMessage("Song requests are now CLOSED!");
}

void Commands::HandleCommands(const ChatMessage& msg, const std::vector<std::string>& args)
{
	std::vector<std::string> builtInEntries;
	for (const BuiltInCommand& cmd : builtInCommands)
	{
		if (cmd.aliases.empty() || cmd.description.empty()) { continue; }

		builtInEntries.push_back(
			JoinAliases(cmd.aliases) + FormatPermissionTag(cmd.permission) + " - " + cmd.description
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

	if (builtInEntries.empty() && customEntries.empty())
	{
		TwitchBot::SendMessage("No commands available.");
		return;
	}

	if (!builtInEntries.empty())
	{
		SendChunkedChat(builtInEntries, "Builtin Commands: ");
	}

	if (!customEntries.empty())
	{
		SendChunkedChat(customEntries, "Custom Commands: ");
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

void Commands::SendChunkedChat(const std::vector<std::string>& entries, const std::string& prefix)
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
			TwitchBot::SendMessage(current);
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
		TwitchBot::SendMessage(current);
	}
}

void Commands::RunCommand(ChatMessage& msg)
{
	if (msg.isFromSharedChat) { return; }

	std::istringstream iss(msg.text);
	std::string command;
	iss >> command;
	std::transform(command.begin(), command.end(), command.begin(), ::tolower);

	std::vector<std::string> args;
	std::string arg;
	while (iss >> arg) { args.push_back(arg); }

	if (commandRegistry.contains(command))
	{
		commandRegistry[command](msg, args);
	}
	else if (builtInLookup.contains(command))
	{
		builtInCommands[builtInLookup[command]].handler(msg, args);
	}
}

void Commands::RenderCommandManager()
{
	static char cmdBuf[64] = "";
	static char respBuf[512] = "";
	static std::string editingKey;
	static std::string errorMsg;

	static constexpr const char* permLabels[] = {
	"Everyone", "Subscriber", "VIP", "Moderator", "Broadcaster"
	};
	static int selectedPerm = 0;

	const float dpiScale = ImGui::GetWindowViewport()->DpiScale;

	ImGui::Text(editingKey.empty() ? "Add New Command" : "Editing: %s", editingKey.c_str());

	ImGui::SetNextItemWidth(160.0f * dpiScale);
	ImGui::InputTextWithHint("##cmdName", "!command", cmdBuf, sizeof(cmdBuf));
	ImGui::SameLine();

	ImGui::SetNextItemWidth(120.0f * dpiScale);
	ImGui::Combo("##cmdPerm", &selectedPerm, permLabels, IM_ARRAYSIZE(permLabels));
	ImGui::SameLine();

	if (ImGui::Button(editingKey.empty() ? "Add Command" : "Save Changes"))
	{
		std::string normalized = NormalizeCommandName(cmdBuf);
		if (normalized.size() < 2)
		{
			errorMsg = "Command name cannot be empty.";
		}
		else if (IsBuiltInCommand(normalized))
		{
			errorMsg = normalized + " is a built-in command and cannot be overwritten.";
		}
		else if (strlen(respBuf) == 0)
		{
			errorMsg = "Response text cannot be empty.";
		}
		else
		{
			if (!editingKey.empty() && editingKey != normalized)
			{
				RemoveCustomCommand(editingKey);
			}

			UpsertCustomCommand(normalized, respBuf, static_cast<CommandPermission>(selectedPerm));
			cmdBuf[0] = '\0';
			respBuf[0] = '\0';
			selectedPerm = 0;
			editingKey.clear();
			errorMsg.clear();
		}
	}

	if (!editingKey.empty())
	{
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			cmdBuf[0] = '\0';
			respBuf[0] = '\0';
			selectedPerm = 0;
			editingKey.clear();
			errorMsg.clear();
		}
	}

	ImGui::InputTextMultiline("##cmdResp", respBuf, sizeof(respBuf), ImVec2(-1.0f, 70.0f * dpiScale));

	if (!errorMsg.empty())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", errorMsg.c_str());
	}

	if (ImGui::CollapsingHeader("Available Keywords"))
	{
		ImGui::BulletText("{user}                - Chatter's display name");
		ImGui::BulletText("{target}            - First word after command (falls back to {user})");
		ImGui::BulletText("{args}                - Full text after the command");
		ImGui::BulletText("{channel}         - Your channel name");
		ImGui::BulletText("{x-y}                   - Random number from x to y (e.g. {1-100})");
		ImGui::BulletText("{choice:a|b|c}  - Random pick from | separated options");
		ImGui::BulletText("{queue}             - Current song queue length");
	}

	ImGui::Separator();
	ImGui::Spacing();

	std::string pendingDelete;
	if (ImGui::BeginTable("CommandsTable", 4,
		ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
	{
		ImGui::TableSetupColumn("Command", ImGuiTableColumnFlags_WidthFixed, 120.0f * dpiScale);
		ImGui::TableSetupColumn("Permission", ImGuiTableColumnFlags_WidthFixed, 95.0f * dpiScale);
		ImGui::TableSetupColumn("Response", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 115.0f * dpiScale);
		ImGui::TableHeadersRow();

		for (const auto& [cmd, customCmd] : Config::data.customCommands)
		{
			ImGui::PushID(cmd.c_str());
			ImGui::TableNextRow();

			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(cmd.c_str());

			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(permLabels[static_cast<int>(customCmd.permission)]);

			ImGui::TableSetColumnIndex(2);
			ImGui::TextWrapped("%s", customCmd.response.c_str());

			ImGui::TableSetColumnIndex(3);
			if (ImGui::SmallButton("Edit"))
			{
				editingKey = cmd;
				strncpy_s(cmdBuf, cmd.c_str(), sizeof(cmdBuf) - 1);
				strncpy_s(respBuf, customCmd.response.c_str(), sizeof(respBuf) - 1);
				selectedPerm = static_cast<int>(customCmd.permission);
				errorMsg.clear();
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("Delete"))
			{
				pendingDelete = cmd;
			}

			ImGui::PopID();
		}

		ImGui::EndTable();
	}

	if (!pendingDelete.empty())
	{
		if (editingKey == pendingDelete)
		{
			cmdBuf[0] = '\0';
			respBuf[0] = '\0';
			selectedPerm = 0;
			editingKey.clear();
		}
		RemoveCustomCommand(pendingDelete);
	}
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
	static const std::unordered_set<std::string> builtIns = {
		"!sr", "!songrequest", "!request", "!list", "!songs", "!openrequests", "!closerequests"
	};
	return builtIns.contains(cmd);
}

void Commands::BindCustomCommand(const std::string& cmd, const CustomCommand& customCmd)
{
	commandRegistry[cmd] = [customCmd](const ChatMessage& msg, const std::vector<std::string>& args) {
		if (!HasCommandPermission(msg, customCmd.permission)) { return; }
		std::string response = ExpandCommandTemplate(customCmd.response, msg, args);
		TwitchBot::SendMessage(response);
	};
}

bool Commands::UpsertCustomCommand(const std::string& rawCmd, const std::string& responseTemplate, CommandPermission perm)
{
	std::string cmd = NormalizeCommandName(rawCmd);
	if (cmd.size() < 2 || responseTemplate.empty() || IsBuiltInCommand(cmd)) { return false; }

	CustomCommand customCmd{ responseTemplate, perm };
	Config::data.customCommands[cmd] = customCmd;
	BindCustomCommand(cmd, customCmd);
	Config::Save();
	return true;
}

void Commands::RemoveCustomCommand(const std::string& cmd)
{
	if (IsBuiltInCommand(cmd)) { return; }

	Config::data.customCommands.erase(cmd);
	commandRegistry.erase(cmd);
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