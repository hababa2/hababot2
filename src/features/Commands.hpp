#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct CustomCommand;
struct ChatMessage;
using CommandCallback = std::function<void(const ChatMessage&, const std::vector<std::string>&)>;

enum class CommandPermission : int
{
	Everyone = 0,
	Subscriber,
	VIP,
	Moderator,
	Broadcaster
};

struct BuiltInCommand
{
	std::vector<std::string> aliases;
	std::string description;
	CommandPermission permission = CommandPermission::Everyone;
	CommandCallback handler;
};

class Commands
{
public:
	static void RegisterCommands();
	static void RenderCommandManager();

	static void RunCommand(ChatMessage& msg);

	static std::string ExpandCommandTemplate(const std::string& tmpl, const ChatMessage& msg, const std::vector<std::string>& args);
	static std::string NormalizeCommandName(std::string cmd);
	static bool IsBuiltInCommand(const std::string& cmd);
	static void BindCustomCommand(const std::string& cmd, const CustomCommand& customCmd);
	static bool UpsertCustomCommand(const std::string& rawCmd, const std::string& responseTemplate, CommandPermission perm, bool isAction = false);
	static void RemoveCustomCommand(const std::string& cmd);

	static bool IsBuiltInAction(const std::string& primaryCmd);
	static void SetBuiltInAction(const std::string& primaryCmd, bool isAction);

	static bool HasCommandPermission(const ChatMessage& msg, CommandPermission required);
	static const char* PermissionToString(CommandPermission perm);
	static CommandPermission StringToPermission(std::string_view str);

private:
	static void RegisterBuiltIn(std::vector<std::string> aliases, std::string description, CommandPermission permission, CommandCallback&& handler);

	static void HandleHababot2(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleSongRequest(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleList(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleQueue(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleCommands(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleOpenRequests(const ChatMessage& msg, const std::vector<std::string>& args);
	static void HandleCloseRequests(const ChatMessage& msg, const std::vector<std::string>& args);

	static std::string EnsureBang(const std::string& cmd);
	static std::string JoinAliases(std::vector<std::string> aliases);
	static std::string FormatPermissionTag(CommandPermission perm);
	static void SendChunkedChat(const std::vector<std::string>& entries, const std::string& prefix, bool isAction = false);

	static std::mutex registryMtx;
	static std::unordered_map<std::string, CommandCallback> commandRegistry;
	static std::unordered_map<std::string, std::chrono::steady_clock::time_point> userCooldowns;

	static std::vector<BuiltInCommand> builtInCommands;
	static std::unordered_map<std::string, size_t> builtInLookup;

	friend class TwitchBot;
};