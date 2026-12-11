#include "Config.hpp"

#include "TwitchBot.hpp"
#include "Window.hpp"
#include "SongLibrary.hpp"
#include "BackgroundPattern.hpp"
#include "PatchNotes.hpp"
#include "SongQueue.hpp"
#include "Updater.hpp"
#include "Theme.hpp"
#include "OAuth.hpp"
#include "Paths.hpp"

#include "json.hpp"

#include "imgui.h"

#include <fstream>
#include <iostream>

ConfigSettings Config::data{};

bool Config::showSettings = false;
std::mutex Config::mtx;

bool Config::Load()
{
	static const std::filesystem::path filepath = Paths::ConfigFile();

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

			for (size_t i = 0; i < rawJson.length(); ++i)
			{
				if (rawJson[i] == '\\' && i + 1 < rawJson.length() && rawJson[i + 1] != '"')
				{
					rawJson[i] = '/';
				}
			}

			try
			{
				nlohmann::json j = nlohmann::json::parse(rawJson);

				data.setupComplete = j.value("setup_complete", true);
				data.lastSeenVersion = j.value("lastSeenVersion", "");

				if (j.contains("currentSongPath")) { data.currentSongPath = j["currentSongPath"]; }

				if (j.contains("songs") && j["songs"].contains("folders"))
				{
					data.songFolders = j["songs"]["folders"].get<std::vector<std::string>>();
				}

				if (j.contains("custom_commands") && j["custom_commands"].is_object())
				{
					data.customCommands.clear();
					for (auto& [cmd, val] : j["custom_commands"].items())
					{
						if (val.is_string())
						{
							data.customCommands[cmd] = { val.get<std::string>(), CommandPermission::Everyone };
						}
						else if (val.is_object())
						{
							data.customCommands[cmd] = {
								val.value("response", ""),
								Commands::StringToPermission(val.value("permission", "everyone"))
							};
						}
					}
				}

				if (j.contains("window") && j["window"].is_object())
				{
					const auto& w = j["window"];
					data.window.left = w.value("left", data.window.left);
					data.window.top = w.value("top", data.window.top);
					data.window.right = w.value("right", data.window.right);
					data.window.bottom = w.value("bottom", data.window.bottom);
					data.window.showCmd = w.value("showCmd", data.window.showCmd);
					data.window.alwaysOnTop = w.value("alwaysOnTop", data.window.alwaysOnTop);
					data.window.hasSavedPlacement = true;

					data.window.queuePanelWidth = w.value("queuePanelWidth", data.window.queuePanelWidth);
					data.window.backgroundOpacity = std::clamp(w.value("backgroundOpacity", 0.80f), 0.0f, 1.0f);
					data.window.detachQueueWindow = w.value("detachQueueWindow", data.window.detachQueueWindow);

					if (w.contains("queueWinX") && w.contains("queueWinY") &&
						w.contains("queueWinW") && w.contains("queueWinH"))
					{
						data.window.queueWinX = w.value("queueWinX", data.window.queueWinX);
						data.window.queueWinY = w.value("queueWinY", data.window.queueWinY);
						data.window.queueWinW = std::max(220, w.value("queueWinW", data.window.queueWinW));
						data.window.queueWinH = std::max(200, w.value("queueWinH", data.window.queueWinH));
						data.window.queueAlwaysOnTop = w.value("queueAlwaysOnTop", data.window.alwaysOnTop);
						data.window.hasSavedQueueBounds = true;
					}
				}

				if (j.contains("oauth") && j["oauth"].is_object())
				{
					data.oauthAccessToken = j["oauth"].value("access_token", "");
				}

				if (j.contains("early_birds") && j["early_birds"].is_object())
				{
					data.earlyBirds.clear();
					for (auto& [user, stats] : j["early_birds"].items())
					{
						data.earlyBirds[user] = {
							stats.value("first", 0),
							stats.value("second", 0),
							stats.value("third", 0)
						};
					}
				}

				if (j.contains("queue") && j["queue"].is_object())
				{
					const auto& q = j["queue"];
					data.queue.requestsEnabled = q.value("requests_enabled", true);
					data.queue.queueVisible = q.value("queue_visible", true);
					data.queue.maxRequestsPerUser = std::max(0, q.value("maxRequestsPerUser", 2));
					data.queue.maxSongLengthSec = std::max(0, q.value("maxSongLengthSec", 0));
					data.queue.items.clear();

					if (q.contains("items") && q["items"].is_array())
					{
						for (const auto& item : q["items"])
						{
							std::string req = item.value("request", "");
							std::string user = item.value("requester", "Anonymous");
							int64_t len = item.value("length", int64_t{ 0 });
							if (!req.empty())
							{
								data.queue.items.push_back({ std::move(req), std::move(user), len });
							}
						}
					}
				}

				data.themeName = j.value("theme", "wisteria");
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
	static const std::filesystem::path filepath = Paths::ConfigFile();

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
			{ "permission", Commands::PermissionToString(customCmd.permission) }
		};
	}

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
		{ "maxRequestsPerUser", data.queue.maxRequestsPerUser },
		{ "maxSongLengthSec", data.queue.maxSongLengthSec },
		{ "items", std::move(queueItems) }
	};

	j["theme"] = data.themeName;

	std::filesystem::path targetPath(filepath);
	std::filesystem::path tmpPath = targetPath;
	tmpPath += ".tmp";

	std::ofstream file(tmpPath);
	if (file.is_open())
	{
		file << j.dump(4, ' ', false, nlohmann::json::error_handler_t::replace);
		file.close();

		std::error_code ec;
		std::filesystem::rename(tmpPath, targetPath, ec);
	}
}

void Config::SetDefaults()
{
	data = ConfigSettings{};
	data.currentSongPath = "Documents/Clone Hero/currentsong.txt";
	std::string defaultSongsPath = "Documents/Clone Hero/Songs";

	char* userProfile = nullptr;
	size_t len = 0;
	_dupenv_s(&userProfile, &len, "USERPROFILE");

	if (userProfile)
	{
		data.currentSongPath = std::string(userProfile) + "/Documents/Clone Hero/currentsong.txt";
		defaultSongsPath = std::string(userProfile) + "/Documents/Clone Hero/Songs";

		std::replace(data.currentSongPath.begin(), data.currentSongPath.end(), '\\', '/');
		std::replace(defaultSongsPath.begin(), defaultSongsPath.end(), '\\', '/');
		free(userProfile);
	}

	data.songFolders.push_back(defaultSongsPath);
}

void Config::RenderPathEditor()
{
	const float dpiScale = ImGui::GetWindowViewport()->DpiScale;

	char songPathBuf[512];
	strncpy_s(songPathBuf, data.currentSongPath.c_str(), sizeof(songPathBuf) - 1);

	ImGui::TextUnformatted("Current Song File (currentsong.txt)");
	ImGui::SetNextItemWidth(-95.0f * dpiScale);
	if (ImGui::InputText("##currentSongPath", songPathBuf, sizeof(songPathBuf)))
	{
		data.currentSongPath = songPathBuf;
	}
	ImGui::SameLine();
	if (ImGui::Button("Browse...##songfile", ImVec2(85.0f * dpiScale, 0)))
	{
		std::string picked = Window::OpenFileBrowser();
		if (!picked.empty()) { data.currentSongPath = picked; }
	}

	ImGui::Spacing();
	ImGui::TextUnformatted("Song Folders");

	int removeIndex = -1;
	for (int i = 0; i < static_cast<int>(data.songFolders.size()); ++i)
	{
		ImGui::PushID(i);
		char folderBuf[512];
		strncpy_s(folderBuf, data.songFolders[i].c_str(), sizeof(folderBuf) - 1);

		ImGui::SetNextItemWidth(-175.0f * dpiScale);
		if (ImGui::InputText("##folder", folderBuf, sizeof(folderBuf)))
		{
			data.songFolders[i] = folderBuf;
		}
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(85.0f * dpiScale, 0)))
		{
			std::string picked = Window::OpenFolderBrowser();
			if (!picked.empty()) { data.songFolders[i] = picked; }
		}
		ImGui::SameLine();
		if (ImGui::Button("Remove", ImVec2(75.0f * dpiScale, 0)))
		{
			removeIndex = i;
		}
		ImGui::PopID();
	}

	if (removeIndex != -1)
	{
		data.songFolders.erase(data.songFolders.begin() + removeIndex);
	}

	if (ImGui::Button("+ Add Song Folder"))
	{
		std::string picked = Window::OpenFolderBrowser();
		if (!picked.empty())
		{
			data.songFolders.push_back(picked);
		}
	}
}

void Config::RenderOnboarding()
{
	static double linkCopiedUntil = 0.0;

	const float dpi = ImGui::GetWindowViewport()->DpiScale;
	const float cardWidth = std::min(520.0f * dpi, ImGui::GetContentRegionAvail().x - 32.0f * dpi);

	ImGui::SetCursorPosX((ImGui::GetWindowWidth() - cardWidth) * 0.5f);
	ImGui::SetCursorPosY(std::max(40.0f * dpi, ImGui::GetWindowHeight() * 0.14f));

	ImGui::BeginChild("##onboarding_card", ImVec2(cardWidth, 0.0f),
		ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

	const AuthState state = OAuth::authState.load();

	if (state != AuthState::Connected)
	{
		ImGui::PushFont(nullptr, 22.0f);
		ImGui::TextUnformatted("Welcome to Hababot2");
		ImGui::PopFont();

		ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
		ImGui::TextWrapped("Connect your Twitch account so Hababot2 can read !sr commands, reply in chat, and sync your song list.");
		ImGui::PopStyleColor();

		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();

		if (state == AuthState::NotConnected || state == AuthState::Failed)
		{
			std::string err = OAuth::GetAuthError();
			if (state == AuthState::Failed && !err.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
				ImGui::TextWrapped("%s", err.c_str());
				ImGui::PopStyleColor();
				ImGui::Spacing();
			}

			ImGui::TextWrapped("Clicking below will open your web browser to authorize with Twitch.");
			ImGui::Spacing();

			ImGui::PushStyleColor(ImGuiCol_Button, Theme::Current().accent);
			ImGui::PushStyleColor(ImGuiCol_Text, Theme::AccentText());
			if (ImGui::Button("Connect with Twitch", ImVec2(-FLT_MIN, 38.0f * dpi)))
			{
				OAuth::StartOAuthFlow();
			}
			ImGui::PopStyleColor(2);
		}
		else if (state == AuthState::WaitingForBrowser)
		{
			int dots = static_cast<int>(ImGui::GetTime() * 2.0) % 4;
			std::string waitText = "Waiting for Twitch authorization in your browser" + std::string(dots, '.');

			ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().accent);
			ImGui::TextWrapped("%s", waitText.c_str());
			ImGui::PopStyleColor();

			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
			ImGui::TextWrapped("Check your web browser for a new Twitch permissions tab. If you use a different browser for Twitch, copy the link below and paste it there.");
			ImGui::PopStyleColor();

			ImGui::Spacing();

			if (ImGui::Button("Reopen Browser"))
			{
				OAuth::OpenAuthUrlInBrowser();
			}
			ImGui::SameLine();

			bool copied = (ImGui::GetTime() < linkCopiedUntil);
			if (ImGui::Button(copied ? "Link Copied!" : "Copy Login Link"))
			{
				ImGui::SetClipboardText(OAuth::GetOAuthUrl().c_str());
				linkCopiedUntil = ImGui::GetTime() + 2.0;
			}
			ImGui::SameLine();

			if (ImGui::Button("Cancel"))
			{
				OAuth::CancelOAuthFlow();
			}
		}
	}
	else if (!data.setupComplete)
	{
		ImGui::PushFont(nullptr, 22.0f);
		ImGui::TextUnformatted("Clone Hero Setup");
		ImGui::PopFont();

		ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
		ImGui::TextWrapped("Connected as %s. Confirm your Clone Hero song paths below so !sr and Now Playing work automatically.", OAuth::ChannelName().c_str());
		ImGui::PopStyleColor();

		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();

		RenderPathEditor();

		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();

		ImGui::PushStyleColor(ImGuiCol_Button, Theme::Current().accent);
		if (ImGui::Button("Finish Setup", ImVec2(-FLT_MIN, 38.0f * dpi)))
		{
			data.setupComplete = true;
			Save();
			SongLibrary::Initialize();
		}
		ImGui::PopStyleColor();
	}

	ImGui::EndChild();
}

void Config::RenderSettingsWindow()
{
	if (!showSettings)
	{
		Theme::EndPreview();
		return;
	}

	ImGuiViewport* mainVp = ImGui::GetMainViewport();

	ImGuiWindowClass settingsClass;
	settingsClass.ParentViewportId = mainVp->ID;
	settingsClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoTaskBarIcon;

	if (data.window.alwaysOnTop) { settingsClass.ViewportFlagsOverrideSet |= ImGuiViewportFlags_TopMost; }
	else { settingsClass.ViewportFlagsOverrideClear |= ImGuiViewportFlags_TopMost; }

	ImGui::SetNextWindowClass(&settingsClass);

	const float mainDpi = mainVp->DpiScale;
	ImGui::SetNextWindowPos(mainVp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(660.0f * mainDpi, 540.0f * mainDpi), ImGuiCond_FirstUseEver);

	ImGui::PushFont(TwitchBot::boldFont);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * mainDpi, 8.0f * mainDpi));

	ImGuiWindowFlags settingsWinFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove;

	if (ImGui::Begin("Settings", &showSettings, settingsWinFlags))
	{
		const ThemeData& t = Theme::Current();
		Window::EnableNativeTitleBarDrag(ImGui::GetWindowViewport()->PlatformHandle, 40, false);

		const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
		const float titleBarHeight = 32.0f * dpiScale;
		const float btnWidth = 40.0f * dpiScale;

		ImVec2 winPos = ImGui::GetWindowPos();
		ImVec2 winSize = ImGui::GetWindowSize();
		float winWidth = winSize.x;

		ImDrawList* drawList = ImGui::GetWindowDrawList();

		ImVec4 bodyBg = t.windowBg;
		bodyBg.w = std::max(bodyBg.w, 0.96f);
		drawList->AddRectFilled(
			ImVec2(winPos.x, winPos.y + titleBarHeight),
			ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
			ImGui::ColorConvertFloat4ToU32(bodyBg)
		);

		drawList->AddRectFilled(
			winPos,
			ImVec2(winPos.x + winWidth, winPos.y + titleBarHeight),
			ImGui::GetColorU32(ImGuiCol_TitleBgActive)
		);

		ImGui::PushStyleColor(ImGuiCol_Text, t.titleBarText);
		float textY = (titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f;
		ImGui::SetCursorPos(ImVec2(12.0f * dpiScale, textY));
		ImGui::TextUnformatted("Settings");

		ImGui::PushFont(nullptr, 24.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.closeHovered);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.closeActive);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth, 0.0f));
		if (ImGui::Button("\xC3\x97##CloseSettings", ImVec2(btnWidth, titleBarHeight)))
		{
			showSettings = false;
		}

		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(4);
		ImGui::PopFont();

		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			showSettings = false;
		}

		const float pad = 8.0f * dpiScale;
		ImGui::SetCursorPos(ImVec2(pad, titleBarHeight + pad));

		ImGui::PopStyleVar();
		ImGui::PopFont();

		ImGui::PushFont(TwitchBot::font);
		ImGui::BeginChild("##SettingsBody", ImVec2(winSize.x - pad * 2.0f, winSize.y - titleBarHeight - pad * 2.0f), false);

		if (ImGui::BeginTabBar("SettingsTabs"))
		{
			if (ImGui::BeginTabItem("Queue & General"))
			{
				ImGui::AlignTextToFramePadding();
				ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
				ImGui::TextUnformatted(Updater::CurrentVersion().c_str());
				ImGui::PopStyleColor();
				ImGui::SameLine();

				if (Updater::State() == UpdateState::Available)
				{
					std::string label = "Update to " + Updater::AvailableVersion();
					if (ImGui::Button(label.c_str()))
					{
						Updater::DownloadAndApplyAsync();
					}
				}
				else if (Updater::State() == UpdateState::Downloading)
				{
					ImGui::Text("Updating... %d%%", Updater::DownloadProgress());
				}

				ImGui::SameLine();
				if (ImGui::Button("Patch Notes"))
				{
					PatchNotes::OpenAll();
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("Twitch Account");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				const bool outdatedAuth = OAuth::needsReauth.load();
				std::string channel = OAuth::ChannelName();

				if (!channel.empty())
				{
					ImGui::AlignTextToFramePadding();
					ImGui::Text("Connected as %s", OAuth::ChannelName().c_str());
					ImGui::SameLine();
				}

				if (outdatedAuth)
				{
					ImGui::PushStyleColor(ImGuiCol_Button, Theme::Current().accent);
					ImGui::PushStyleColor(ImGuiCol_Text, Theme::AccentText());
					if (ImGui::Button("Reconnect Twitch (Permissions Outdated)"))
					{
						OAuth::Reconnect();
					}
					ImGui::PopStyleColor(2);

					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
					ImGui::TextWrapped("New features require updated Twitch permissions. Reconnect to grant access.");
					ImGui::PopStyleColor();
				}
				else
				{
					if (ImGui::Button("Reconnect Twitch"))
					{
						OAuth::Reconnect();
					}
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("General");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				if (ImGui::Checkbox("Always on Top", &data.window.alwaysOnTop))
				{
					Window::SetAlwaysOnTop(data.window.alwaysOnTop);
					Save();
				}

				if (ImGui::Checkbox("Queue Always on Top", &data.window.queueAlwaysOnTop))
				{
					Save();
				}

				float opacityPct = data.window.backgroundOpacity * 100.0f;
				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::SliderFloat("Background Opacity", &opacityPct, 0.0f, 100.0f, "%.0f%%"))
				{
					data.window.backgroundOpacity = std::clamp(opacityPct / 100.0f, 0.0f, 1.0f);
					ImGui::GetStyle().Colors[ImGuiCol_WindowBg].w = data.window.backgroundOpacity;
				}
				if (ImGui::IsItemDeactivatedAfterEdit())
				{
					SongQueue::BroadcastTheme();
					Save();
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("Song Queue");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				if (ImGui::Checkbox("Enable Requests", &Config::data.queue.requestsEnabled))
				{
					SongQueue::BroadcastState();
				}

				if (ImGui::Checkbox("Show Queue", &Config::data.queue.queueVisible))
				{
					SongQueue::BroadcastState();
				}

				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::SliderInt("Max Requests Per User", &data.queue.maxRequestsPerUser, 0, 10))
				{
					Save();
					SongQueue::BroadcastState();
				}

				ImGui::SameLine();
				ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
				ImGui::TextUnformatted("(0 = Unlimited)");
				ImGui::PopStyleColor();

				int interval = data.queue.maxSongLengthSec / 15;
				int minutes = data.queue.maxSongLengthSec / 60;
				int seconds = data.queue.maxSongLengthSec % 60;

				char labelBuf[32];
				snprintf(labelBuf, 32, "%02d:%02d%%", minutes, seconds);

				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::SliderInt("Max Song Length", &interval, 0, 120, labelBuf))
				{
					data.queue.maxSongLengthSec = interval * 15;
					Save();
					SongQueue::BroadcastState();
				}

				ImGui::SameLine();
				ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
				ImGui::TextUnformatted("(0 = Unlimited)");
				ImGui::PopStyleColor();

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("OBS Browser Sources");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				std::transform(channel.begin(), channel.end(), channel.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

				if (channel.empty())
				{
					ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
					ImGui::TextWrapped("Connect your Twitch account to generate your personal OBS overlay URLs.");
					ImGui::PopStyleColor();
				}
				else
				{
					const std::string base = "https://songs.hababot2.com/" + channel;
					RenderCopyUrlRow("obs_np", "Now Playing Overlay", base + "/now-playing", "(Recommended: 500x140)");
					RenderCopyUrlRow("obs_queue", "Song Queue Overlay", base + "/queue", "(Recommended: 400x450)");
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("Early Bird Redeem");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
				ImGui::TextWrapped(
					"Automatically tracks 1st, 2nd, and 3rd redemptions of a Twitch Channel Points "
					"reward named \"Early Bird\" each stream (3 per stream, 1 per user)."
				);
				ImGui::PopStyleColor();
				ImGui::Spacing();

				static int earlyBirdCost = 1;
				const RewardCreateState createState = OAuth::earlyBirdCreateState.load();
				const bool isCreating = (createState == RewardCreateState::Creating);

				ImGui::SetNextItemWidth(100.0f * dpiScale);
				if (ImGui::InputInt("Point Cost##EarlyBirdCost", &earlyBirdCost, 10, 100))
				{
					earlyBirdCost = std::clamp(earlyBirdCost, 1, 1000000);
				}

				ImGui::BeginDisabled(isCreating || channel.empty());
				if (ImGui::Button(isCreating ? "Creating..." : "Create \"Early Bird\" Reward"))
				{
					OAuth::CreateEarlyBirdRewardAsync(earlyBirdCost);
				}
				ImGui::EndDisabled();

				if (!channel.empty())
				{
					ImGui::SameLine();
					if (ImGui::Button("Open Twitch Rewards"))
					{
						std::string url = "https://dashboard.twitch.tv/u/" + channel + "/viewer-rewards/channel-points/rewards";
						Window::OpenUrl(url);
					}
				}

				std::string createStatus = OAuth::GetEarlyBirdCreateStatus();
				if (!createStatus.empty())
				{
					ImVec4 statusCol = Theme::Current().textMuted;
					if (createState == RewardCreateState::Success) { statusCol = ImVec4(0.35f, 0.85f, 0.50f, 1.0f); }
					else if (createState == RewardCreateState::Error) { statusCol = ImVec4(1.0f, 0.45f, 0.45f, 1.0f); }

					ImGui::PushStyleColor(ImGuiCol_Text, statusCol);
					ImGui::TextWrapped("%s", createStatus.c_str());
					ImGui::PopStyleColor();
				}

				if (createState == RewardCreateState::Error && OAuth::needsReauth.load())
				{
					ImGui::PushStyleColor(ImGuiCol_Button, Theme::Current().accent);
					ImGui::PushStyleColor(ImGuiCol_Text, Theme::AccentText());
					if (ImGui::Button("Reconnect Twitch Now##EarlyBirdReauth"))
					{
						OAuth::Reconnect();
					}
					ImGui::PopStyleColor(2);
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("Appearance");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				const auto& allThemes = Theme::GetAll();
				const std::string& currentName = Theme::Current().name;

				ImGui::SetNextItemWidth(220.0f * dpiScale);
				if (ImGui::BeginCombo("Theme", currentName.c_str()))
				{
					for (const ThemeData& t : allThemes)
					{
						bool selected = (t.name == currentName);
						if (ImGui::Selectable(t.name.c_str(), selected))
						{
							Theme::SetActive(t.name);
							data.themeName = t.name;
							SongQueue::BroadcastTheme();
							Save();
						}
						if (selected) { ImGui::SetItemDefaultFocus(); }
					}
					ImGui::EndCombo();
				}

				ImGui::SameLine();
				if (ImGui::Button("Reload Themes"))
				{
					Theme::ReloadThemes();
					SongQueue::BroadcastTheme();
				}

				ImGui::Spacing();
				ImGui::PushFont(TwitchBot::boldFont);
				ImGui::TextUnformatted("Default Album Art");
				ImGui::PopFont();
				ImGui::Separator();
				ImGui::Spacing();

				if (SongQueue::defaultAlbumArt)
				{
					ImGui::Image((void*)SongQueue::defaultAlbumArt, ImVec2(48.0f, 48.0f));
					ImGui::SameLine();
				}

				ImGui::BeginGroup();
				if (ImGui::Button("Choose Image..."))
				{
					if (auto picked = Window::PickImageFile())
					{
						std::error_code ec;
						std::filesystem::path dst = Paths::DataDir() / L"custom_default_album.img";
						std::filesystem::copy_file(*picked, dst, std::filesystem::copy_options::overwrite_existing, ec);
						if (!ec)
						{
							SongQueue::LoadDefaultAlbumArt();
						}
					}
				}

				std::error_code ec;
				bool hasCustomArt = std::filesystem::exists(Paths::DataDir() / L"custom_default_album.img", ec);
				if (hasCustomArt)
				{
					ImGui::SameLine();
					if (ImGui::Button("Reset Default"))
					{
						std::filesystem::remove(Paths::DataDir() / L"custom_default_album.img", ec);
						SongQueue::LoadDefaultAlbumArt();
					}
				}
				ImGui::EndGroup();

				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Song Folders"))
			{
				ImGui::Spacing();
				RenderPathEditor();

				ImGui::Spacing();
				ImGui::Separator();
				ImGui::Spacing();

				if (ImGui::Button("Save & Rescan Songs", ImVec2(180.0f * dpiScale, 32.0f * dpiScale)))
				{
					auto& folders = data.songFolders;
					folders.erase(std::remove_if(folders.begin(), folders.end(),
						[](const std::string& s) { return s.empty(); }), folders.end());

					Save();
					SongLibrary::Initialize();
				}

				ImGui::SameLine();

				if (ImGui::Button("Revert Changes", ImVec2(130.0f * dpiScale, 32.0f * dpiScale)))
				{
					Load();
				}

				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Customize Commands"))
			{
				ImGui::Spacing();
				Commands::RenderCommandManager();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Theme Editor"))
			{
				ImGui::Spacing();
				Theme::RenderEditor();
				ImGui::EndTabItem();
			}

			ImGui::EndTabBar();
		}

		ImGui::EndChild();
		ImGui::PopFont();
	}
	else
	{
		ImGui::PopStyleVar();
		ImGui::PopFont();
	}

	ImGui::End();

	if (!showSettings)
	{
		Theme::EndPreview();
	}
}

void Config::RenderCopyUrlRow(const char* id, const char* label, const std::string& url, const char* hint)
{
	ImGui::PushID(id);

	ImGui::TextUnformatted(label);
	if (hint)
	{
		ImGui::SameLine();
		ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textMuted);
		ImGui::TextUnformatted(hint);
		ImGui::PopStyleColor();
	}

	const float buttonWidth = 85.0f * ImGui::GetWindowViewport()->DpiScale;
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - buttonWidth - spacing));

	std::string display = url;
	ImGui::InputText("##url", display.data(), display.size() + 1, ImGuiInputTextFlags_ReadOnly);

	ImGui::SameLine();
	bool isCopied = (TwitchBot::lastCopiedId == id && ImGui::GetTime() < TwitchBot::copiedFeedbackUntil);
	if (isCopied)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.55f, 0.34f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.55f, 0.34f, 1.0f));
	}

	if (ImGui::Button(isCopied ? "Copied!" : "Copy", ImVec2(buttonWidth, 0.0f)))
	{
		ImGui::SetClipboardText(url.c_str());
		TwitchBot::lastCopiedId = id;
		TwitchBot::copiedFeedbackUntil = ImGui::GetTime() + 2.0;
	}

	if (isCopied)
	{
		ImGui::PopStyleColor(2);
	}

	ImGui::PopID();
}