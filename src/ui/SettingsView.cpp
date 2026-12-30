#include "core/Config.hpp"

#include "core/Paths.hpp"
#include "features/Commands.hpp"
#include "features/SongLibrary.hpp"
#include "features/SongQueue.hpp"
#include "media/BackgroundPattern.hpp"
#include "net/OAuth.hpp"
#include "net/Updater.hpp"
#include "twitch/TwitchBot.hpp"
#include "ui/PatchNotes.hpp"
#include "ui/Theme.hpp"
#include "ui/Window.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

void Config::RenderPathEditor()
{
	const float dpiScale = ImGui::GetWindowViewport()->DpiScale;

	std::string currentPathCopy;
	std::vector<std::string> foldersCopy;
	{
		std::lock_guard<std::mutex> lock(mtx);
		currentPathCopy = data.currentSongPath;
		foldersCopy = data.songFolders;
	}

	char songPathBuf[512];
	strncpy_s(songPathBuf, currentPathCopy.c_str(), sizeof(songPathBuf) - 1);

	ImGui::TextUnformatted("Current Song File (currentsong.txt)");
	ImGui::SetNextItemWidth(-95.0f * dpiScale);
	if (ImGui::InputText("##currentSongPath", songPathBuf, sizeof(songPathBuf)))
	{
		std::lock_guard<std::mutex> lock(mtx);
		data.currentSongPath = songPathBuf;
	}
	ImGui::SameLine();
	if (ImGui::Button("Browse...##songfile", ImVec2(85.0f * dpiScale, 0)))
	{
		std::string picked = Window::OpenFileBrowser();
		if (!picked.empty())
		{
			std::lock_guard<std::mutex> lock(mtx);
			data.currentSongPath = picked;
		}
	}

	ImGui::Spacing();
	ImGui::TextUnformatted("Song Folders");

	int removeIndex = -1;
	int editIndex = -1;
	std::string editedValue;

	for (int i = 0; i < static_cast<int>(foldersCopy.size()); ++i)
	{
		ImGui::PushID(i);
		char folderBuf[512];
		strncpy_s(folderBuf, foldersCopy[i].c_str(), sizeof(folderBuf) - 1);

		ImGui::SetNextItemWidth(-175.0f * dpiScale);
		if (ImGui::InputText("##folder", folderBuf, sizeof(folderBuf)))
		{
			editIndex = i;
			editedValue = folderBuf;
		}
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(85.0f * dpiScale, 0)))
		{
			std::string picked = Window::OpenFolderBrowser();
			if (!picked.empty())
			{
				editIndex = i;
				editedValue = picked;
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Remove", ImVec2(75.0f * dpiScale, 0)))
		{
			removeIndex = i;
		}
		ImGui::PopID();
	}

	if (editIndex != -1)
	{
		std::lock_guard<std::mutex> lock(mtx);
		if (editIndex < static_cast<int>(data.songFolders.size()))
		{
			data.songFolders[editIndex] = std::move(editedValue);
		}
	}

	if (removeIndex != -1)
	{
		std::lock_guard<std::mutex> lock(mtx);
		if (removeIndex < static_cast<int>(data.songFolders.size()))
		{
			data.songFolders.erase(data.songFolders.begin() + removeIndex);
		}
	}

	if (ImGui::Button("+ Add Song Folder"))
	{
		std::string picked = Window::OpenFolderBrowser();
		if (!picked.empty())
		{
			std::lock_guard<std::mutex> lock(mtx);
			data.songFolders.push_back(std::move(picked));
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

				const UpdateState updState = Updater::State();
				if (updState == UpdateState::Available)
				{
					ImGui::PushStyleColor(ImGuiCol_Button, Theme::Current().accent);
					ImGui::PushStyleColor(ImGuiCol_Text, Theme::AccentText());
					std::string label = "Update to " + Updater::AvailableVersion();
					if (ImGui::Button(label.c_str()))
					{
						Updater::DownloadAndApplyAsync();
					}
					ImGui::PopStyleColor(2);
				}
				else if (updState == UpdateState::Downloading)
				{
					ImGui::Text("Updating... %d%%", Updater::DownloadProgress());
				}
				else
				{
					const bool isChecking = (updState == UpdateState::Checking);
					ImGui::BeginDisabled(isChecking);
					if (ImGui::Button(isChecking ? "Checking..." : "Check for Updates"))
					{
						Updater::CheckAsync();
					}
					ImGui::EndDisabled();
				}

				ImGui::SameLine();
				if (ImGui::Button("Patch Notes"))
				{
					PatchNotes::OpenAll();
				}

				if (updState == UpdateState::UpToDate || updState == UpdateState::Error)
				{
					std::string updMsg = Updater::StatusMessage();
					if (!updMsg.empty())
					{
						ImVec4 msgCol = (updState == UpdateState::Error)
							? ImVec4(1.0f, 0.45f, 0.45f, 1.0f)
							: ImVec4(0.35f, 0.85f, 0.50f, 1.0f);
						ImGui::PushFont(TwitchBot::headerFont);
						ImGui::PushStyleColor(ImGuiCol_Text, msgCol);
						ImGui::TextWrapped("%s", updMsg.c_str());
						ImGui::PopStyleColor();
						ImGui::PopFont();
					}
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

				if (ImGui::Checkbox("Show Chat GIFs", &data.showChatGifs))
				{
					Save();
				}

				if (ImGui::Checkbox("Show Early Bird Bar", &data.showEarlyBirdBar))
				{
					data.hasSavedEarlyBirdBar = true;
					Save();
				}

				if (ImGui::Checkbox("Show Chatter List", &data.window.showChatterList))
				{
					Save();
					if (data.window.showChatterList)
					{
						TwitchBot::FetchChattersAsync(true);
					}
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

				static constexpr const char* reqPermLabels[] = {
					"Everyone", "Followers", "Subscribers", "VIPs", "Moderators", "Broadcaster Only"
				};
				int reqPermIdx = static_cast<int>(data.queue.requestPermission);
				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::Combo("Who Can Request", &reqPermIdx, reqPermLabels, IM_ARRAYSIZE(reqPermLabels)))
				{
					data.queue.requestPermission = static_cast<RequestPermission>(reqPermIdx);
					SongQueue::BroadcastState();
				}

				ImGui::SetNextItemWidth(220.0f);
				ImGui::SliderInt("Max Requests Per User", &data.queue.maxRequestsPerUser, 0, 10);
				if (ImGui::IsItemDeactivatedAfterEdit())
				{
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
				snprintf(labelBuf, sizeof(labelBuf), "%02d:%02d", minutes, seconds);

				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::SliderInt("Max Song Length", &interval, 0, 120, labelBuf))
				{
					data.queue.maxSongLengthSec = interval * 15;
				}
				if (ImGui::IsItemDeactivatedAfterEdit())
				{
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
					RenderCopyUrlRow("obs_eb", "Early Bird Overlay", base + "/early-bird", "(Recommended: 520x48)");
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

				ImGui::SameLine();
				if (ImGui::Button("Reset Early Birds"))
				{
					TwitchBot::ResetEarlyBirdSlots();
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
					{
						std::lock_guard<std::mutex> lock(mtx);
						auto& folders = data.songFolders;
						folders.erase(std::remove_if(folders.begin(), folders.end(),
							[](const std::string& s) { return s.empty(); }), folders.end());
					}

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

	static std::string lastCopiedId;
	static double copiedFeedbackUntil = 0.0;

	ImGui::SameLine();
	bool isCopied = (lastCopiedId == id && ImGui::GetTime() < copiedFeedbackUntil);
	if (isCopied)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.55f, 0.34f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.55f, 0.34f, 1.0f));
	}

	if (ImGui::Button(isCopied ? "Copied!" : "Copy", ImVec2(buttonWidth, 0.0f)))
	{
		ImGui::SetClipboardText(url.c_str());
		lastCopiedId = id;
		copiedFeedbackUntil = ImGui::GetTime() + 2.0;
	}

	if (isCopied)
	{
		ImGui::PopStyleColor(2);
	}

	ImGui::PopID();
}
