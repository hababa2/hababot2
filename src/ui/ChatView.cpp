#include "twitch/TwitchBot.hpp"

#include "core/Config.hpp"
#include "core/Paths.hpp"
#include "features/Commands.hpp"
#include "features/SongLibrary.hpp"
#include "features/SongQueue.hpp"
#include "media/BackgroundPattern.hpp"
#include "media/Badges.hpp"
#include "media/Emotes.hpp"
#include "net/OAuth.hpp"
#include "net/Updater.hpp"
#include "ui/Debug.hpp"
#include "ui/PatchNotes.hpp"
#include "ui/Theme.hpp"
#include "ui/Window.hpp"

#include "imgui.h"

#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
void TwitchBot::LoadFonts()
{
	ImGuiIO& io = ImGui::GetIO();

	font = LoadFontWithFallbacks(io, IDR_FONT_REGULAR, 22.0f);
	boldFont = LoadFontWithFallbacks(io, IDR_FONT_BOLD, 22.0f);
	italicFont = LoadFontWithFallbacks(io, IDR_FONT_ITALIC, 22.0f);
	headerFont = LoadFontWithFallbacks(io, IDR_FONT_BOLD, 18.0f);

	if (font)
	{
		io.FontDefault = font;
	}

	ImGuiStyle& style = ImGui::GetStyle();
	style.ItemSpacing = ImVec2(2.0f, 5.0f);
}

ImFont* TwitchBot::LoadFontWithFallbacks(ImGuiIO& io, int resourceId, float sizePx)
{
	EmbeddedResource res = Paths::LoadEmbeddedResource(resourceId);
	if (!res.data || res.size == 0) { return nullptr; }

	ImFontConfig fontConfig;
	fontConfig.OversampleH = 3;
	fontConfig.OversampleV = 1;
	fontConfig.FontDataOwnedByAtlas = false;

	ImFont* loaded = io.Fonts->AddFontFromMemoryTTF(
		const_cast<void*>(res.data), static_cast<int>(res.size), sizePx, &fontConfig);
	if (!loaded) { return nullptr; }

	auto mergeIfExists = [&](const char* fallbackPath, float scale = 1.0f) {
		std::error_code ec;
		if (!std::filesystem::exists(fallbackPath, ec)) { return; }

		ImFontConfig cfg;
		cfg.MergeMode = true;
		cfg.PixelSnapH = true;
		cfg.OversampleH = 1;
		cfg.OversampleV = 1;
		io.Fonts->AddFontFromFileTTF(fallbackPath, sizePx * scale, &cfg);
	};

	mergeIfExists("C:/Windows/Fonts/seguisym.ttf");

	std::error_code fontEc;
	if (std::filesystem::exists("C:/Windows/Fonts/YuGothM.ttc", fontEc))
	{
		mergeIfExists("C:/Windows/Fonts/YuGothM.ttc");
	}
	else
	{
		mergeIfExists("C:/Windows/Fonts/msgothic.ttc");
	}

	mergeIfExists("C:/Windows/Fonts/malgun.ttf");

	return loaded;
}


void TwitchBot::Render()
{
	const bool needsOnboarding = (OAuth::authState.load() != AuthState::Connected) || !Config::data.setupComplete;

	while (std::optional<ChatMessage> msgOpt = chatQueue.TryPop())
	{
		ChatMessage msg = std::move(msgOpt.value());

		if (msg.action == ChatQueueAction::AddMessage)
		{
			if (msg.text.starts_with('!')) { Commands::RunCommand(msg); }
			RecordChatterRoleHint(msg);

			chatHistory.push_back(std::move(msg));

			if (chatHistory.size() > MaxChatHistory)
			{
				chatHistory.pop_front();
			}
		}
		else if (msg.action == ChatQueueAction::DeleteMessage)
		{
			for (auto it = chatHistory.rbegin(); it != chatHistory.rend(); ++it)
			{
				if (it->id == msg.targetMsgId)
				{
					it->isDeleted = true;
					break;
				}
			}
		}
		else if (msg.action == ChatQueueAction::DeleteUser)
		{
			for (auto& m : chatHistory)
			{
				if (m.userId == msg.targetUserId)
				{
					m.isDeleted = true;
				}
			}
		}
		else if (msg.action == ChatQueueAction::ClearAll)
		{
			chatHistory.clear();
		}
	}

	SongQueue::UpdateCurrentSong();

	ImGui::NewFrame();

	ImGuiViewport* viewport = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(viewport->Pos);
	ImGui::SetNextWindowSize(viewport->Size);
	ImGui::SetNextWindowViewport(viewport->ID);

	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBringToFrontOnFocus;

	ImGui::PushFont(boldFont);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

	ImGui::Begin("Hababot2", nullptr, windowFlags);

	const float dpiScale = viewport->DpiScale;
	const float titleBarHeight = 32.0f * dpiScale;
	const float btnWidth = 40.0f * dpiScale;

	ImVec2 winPos = ImGui::GetWindowPos();
	float winWidth = ImGui::GetWindowWidth();

	ImDrawList* drawList = ImGui::GetWindowDrawList();
	drawList->AddRectFilled(
		winPos,
		ImVec2(winPos.x + winWidth, winPos.y + titleBarHeight),
		ImGui::GetColorU32(ImGuiCol_TitleBgActive)
	);

	ImVec2 winSize = ImGui::GetWindowSize();
	BackgroundPattern::Render(
		drawList,
		ImVec2(winPos.x, winPos.y + titleBarHeight),
		ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
		dpiScale
	);

	const ThemeData& t = Theme::Current();
	ImGui::PushStyleColor(ImGuiCol_Text, t.titleBarText);

	float textY = (titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f;
	ImGui::SetCursorPos(ImVec2(12.0f, textY));
	ImGui::TextUnformatted("Hababot2");

	ImGui::PushFont(nullptr, 24.0f);
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.12f));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 1.0f, 1.0f, 0.20f));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

	if (!needsOnboarding)
	{
		const float iconButtonsWidth = btnWidth * 4.0f;
		const float pillHeight = 22.0f * dpiScale;
		const float pillGap = 8.0f;
		const float padX = 10.0f;
		const float pillY = (titleBarHeight - pillHeight) * 0.5f;
		float rightX = iconButtonsWidth;
		const UpdateState updateState = Updater::State();
		const bool showUpdatePill = (updateState == UpdateState::Available || updateState == UpdateState::Downloading);

		ImGui::PushFont(headerFont);

		if (showUpdatePill)
		{
			std::string pillLabel = (updateState == UpdateState::Downloading)
				? ("Updating " + std::to_string(Updater::DownloadProgress()) + "%")
				: "Update in Settings";

			const float pillWidth = (ImGui::CalcTextSize(pillLabel.c_str()).x + padX * 2.0f);

			rightX += pillGap + pillWidth;
			const float titleRightEdge = 12.0f + ImGui::CalcTextSize("Hababot2").x + 12.0f;

			if ((winWidth - (rightX + pillGap)) > titleRightEdge)
			{
				ImGui::SetCursorPos(ImVec2(winWidth - rightX, pillY));

				ImVec4 pillBg = t.accent;
				pillBg.w = (updateState == UpdateState::Downloading) ? 0.65f : 0.90f;
				ImVec4 pillHover(
					std::min(1.0f, t.accent.x + 0.08f),
					std::min(1.0f, t.accent.y + 0.08f),
					std::min(1.0f, t.accent.z + 0.08f),
					1.0f
				);
				ImVec4 pillActive(
					std::max(0.0f, t.accent.x - 0.08f),
					std::max(0.0f, t.accent.y - 0.08f),
					std::max(0.0f, t.accent.z - 0.08f),
					1.0f
				);

				ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, pillHeight * 0.5f);
				ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, 0.0f));
				ImGui::PushStyleColor(ImGuiCol_Button, pillBg);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pillHover);
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, pillActive);
				ImGui::PushStyleColor(ImGuiCol_Text, Theme::ContrastText(pillBg));

				if (ImGui::Button((pillLabel + "##UpdatePill").c_str(), ImVec2(pillWidth, pillHeight)))
				{
					Config::showSettings = true;
					ImGui::OpenPopup("Settings");
				}

				ImGui::PopStyleColor(4);
				ImGui::PopStyleVar(2);

				if (ImGui::IsItemHovered())
				{
					ImGui::PushStyleColor(ImGuiCol_Text, t.text);
					if (updateState == UpdateState::Available)
					{
						ImGui::SetTooltip("Hababot2 %s is available — click to open Settings and update",
							Updater::AvailableVersion().c_str());
					}
					else
					{
						ImGui::SetTooltip("Downloading Hababot2 %s (%d%%)",
							Updater::AvailableVersion().c_str(), Updater::DownloadProgress());
					}
					ImGui::PopStyleColor();
				}
			}
		}

		if (OAuth::authState.load() == AuthState::Connected && OAuth::needsReauth.load())
		{
			const char* label = "Reconnect Twitch";
			const float padX = 10.0f;

			ImGui::PushFont(headerFont);
			const float pillWidth = (ImGui::CalcTextSize(label).x + padX * 2.0f);

			rightX += pillWidth + pillGap;

			ImVec4 pillBg = t.accent;
			ImVec4 pillHover(
				std::min(1.0f, t.accent.x + 0.08f),
				std::min(1.0f, t.accent.y + 0.08f),
				std::min(1.0f, t.accent.z + 0.08f),
				1.0f
			);
			ImVec4 pillActive(
				std::max(0.0f, t.accent.x - 0.08f),
				std::max(0.0f, t.accent.y - 0.08f),
				std::max(0.0f, t.accent.z - 0.08f),
				1.0f
			);

			ImGui::PushStyleColor(ImGuiCol_Button, pillBg);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pillHover);
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, pillActive);
			ImGui::PushStyleColor(ImGuiCol_Text, Theme::ContrastText(pillBg));
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, pillHeight * 0.5f);
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, 0.0f));

			ImGui::SetCursorPos(ImVec2(winWidth - rightX, pillY));
			if (ImGui::Button("Reconnect Twitch##ReauthPill", ImVec2(pillWidth, pillHeight)))
			{
				OAuth::Reconnect();
			}

			if (ImGui::IsItemHovered())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, t.text);
				ImGui::SetTooltip("Twitch permissions are outdated.\nClick to reconnect and enable new features.");
				ImGui::PopStyleColor();
			}

			ImGui::PopStyleVar(2);
			ImGui::PopStyleColor(4);
			ImGui::PopFont();
		}

		ImGui::PopFont();

		Window::SetTitleBarExtraWidth(static_cast<int>(rightX));

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 4.0f, 0.0f));
		if (ImGui::Button("\xE2\x9A\x99##Settings", ImVec2(btnWidth, titleBarHeight)))
		{
			Config::showSettings = true;
			ImGui::SetWindowFocus("Settings");
		}

		if (ImGui::IsItemHovered())
		{
			ImGui::PushFont(TwitchBot::headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.text);
			ImGui::SetTooltip("Settings");
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}
	}

	bool pinned = Config::data.window.alwaysOnTop;

	ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 3.0f, 0.0f));
	if (pinned)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(t.titleBarText.x, t.titleBarText.y, t.titleBarText.z, 0.14f));
	}

	if (ImGui::Button("##PinTop", ImVec2(btnWidth, titleBarHeight)))
	{
		Config::data.window.alwaysOnTop = !Config::data.window.alwaysOnTop;
		Window::SetAlwaysOnTop(Config::data.window.alwaysOnTop);
		Config::Save();
	}

	if (pinned)
	{
		ImGui::PopStyleColor();
	}

	DrawPinIcon(drawList, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), pinned, t.titleBarText);

	if (ImGui::IsItemHovered())
	{
		ImGui::PushFont(TwitchBot::headerFont);
		ImGui::PushStyleColor(ImGuiCol_Text, t.text);
		ImGui::SetTooltip(pinned ? "Unpin (Always on Top: On)" : "Pin on Top (Always on Top: Off)");
		ImGui::PopStyleColor();
		ImGui::PopFont();
	}

	ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 2.0f, 0.0f));
	if (ImGui::Button("\xE2\x88\x92##Minimize", ImVec2(btnWidth, titleBarHeight)))
	{
		Window::Minimize();
	}

	ImGui::SetCursorPos(ImVec2(winWidth - btnWidth, 0.0f));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.closeHovered);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.closeActive);

	if (ImGui::Button("\xC3\x97##Close", ImVec2(btnWidth, titleBarHeight)))
	{
		isRunning.store(false);
	}

	if (!isRunning.load()) { Window::Close(); }

	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(4);
	ImGui::PopFont();

	ImGui::SetCursorPos(ImVec2(ImGui::GetStyle().WindowPadding.x, titleBarHeight + ImGui::GetStyle().WindowPadding.y));

	ImGui::PopStyleVar(2);
	ImGui::PopFont();

	if (needsOnboarding)
	{
		ImGui::PushFont(font);
		Config::RenderOnboarding();
		ImGui::PopFont();
	}
	else
	{
		TwitchBot::Start();

		Debug::RenderDebugTools();

		HypeTrainState ht = GetHypeTrainSnapshot();
		if (ht.isActive)
		{
			float fraction = (ht.goal > 0)
				? static_cast<float>(ht.progress) / static_cast<float>(ht.goal)
				: 0.0f;

			std::string overlayText = "Hype Train Level " + std::to_string(ht.level) + "!";
			ImGui::PushStyleColor(ImGuiCol_Text, Theme::ContrastText(Theme::Current().hypeTrainBar));
			ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlayText.c_str());
			ImGui::PopStyleColor();
			ImGui::Separator();
		}

		if (Config::data.showEarlyBirdBar)
		{
			RenderEarlyBirdBar();
		}

		if (Config::data.queue.queueVisible && !Config::data.window.detachQueueWindow)
		{
			constexpr float splitterWidth = 6.0f;
			constexpr float minChatWidth = 240.0f;
			constexpr float minQueueWidth = 220.0f;

			float availWidth = ImGui::GetContentRegionAvail().x;
			float availHeight = ImGui::GetContentRegionAvail().y;

			float maxQueueWidth = std::max(minQueueWidth, availWidth - minChatWidth - splitterWidth);
			float& queueW = Config::data.window.queuePanelWidth;
			queueW = std::clamp(queueW, minQueueWidth, maxQueueWidth);

			float chatW = availWidth - queueW - splitterWidth;

			ImGui::BeginChild("ChatPane", ImVec2(chatW, availHeight), false, ImGuiChildFlags_AlwaysUseWindowPadding);
			RenderChat();
			ImGui::EndChild();

			ImGui::SameLine(0.0f, 0.0f);
			ImGui::InvisibleButton("##QueueSplitter", ImVec2(splitterWidth, availHeight));

			bool hovered = ImGui::IsItemHovered();
			bool active = ImGui::IsItemActive();

			if (hovered || active)
			{
				ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			}
			if (active)
			{
				queueW = std::clamp(queueW - ImGui::GetIO().MouseDelta.x, minQueueWidth, maxQueueWidth);
			}
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				Config::Save();
			}

			ImVec2 pMin = ImGui::GetItemRectMin();
			ImVec2 pMax = ImGui::GetItemRectMax();
			float lineX = (pMin.x + pMax.x) * 0.5f;
			ImU32 lineCol = active ? ImGui::GetColorU32(ImGuiCol_SeparatorActive)
				: hovered ? ImGui::GetColorU32(ImGuiCol_SeparatorHovered)
				: ImGui::GetColorU32(ImGuiCol_Separator);
			ImGui::GetWindowDrawList()->AddLine(ImVec2(lineX, pMin.y), ImVec2(lineX, pMax.y), lineCol, active ? 2.0f : 1.0f);

			ImGui::SameLine(0.0f, 0.0f);
			ImGui::BeginChild("QueuePane", ImVec2(queueW, availHeight), false);
			SongQueue::RenderSongQueue();
			ImGui::EndChild();
		}
		else
		{
			ImGui::BeginChild("ChatPane", ImGui::GetContentRegionAvail(), false, ImGuiChildFlags_AlwaysUseWindowPadding);
			RenderChat();
			ImGui::EndChild();
		}
	}

	ImGui::End();

	if (!needsOnboarding)
	{
		Config::RenderSettingsWindow();
		PatchNotes::Render();
		if (Config::data.window.detachQueueWindow && Config::data.queue.queueVisible)
		{
			RenderQueueWindow();
		}
		if (Config::data.window.showChatterList)
		{
			RenderChatterListWindow();
		}
	}

	ImGui::Render();
}

void TwitchBot::RenderEarlyBirdBar()
{
	const ThemeData& t = Theme::Current();
	const float dpi = ImGui::GetMainViewport()->DpiScale;
	const std::array<EarlyBirdSlot, 3> slots = GetEarlyBirdSlots();

	int remaining = 0;
	int nextOpenIdx = -1;
	for (int i = 0; i < 3; ++i)
	{
		if (!slots[static_cast<size_t>(i)].claimed)
		{
			++remaining;
			if (nextOpenIdx == -1) { nextOpenIdx = i; }
		}
	}

	const float rowH = 26.0f * dpi;
	const float gap = 5.0f * dpi;
	const float radius = 4.0f * dpi;
	const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.2f);
	ImDrawList* dl = ImGui::GetWindowDrawList();

	ImGui::PushFont(headerFont);
	const ImVec2 labelSize = ImGui::CalcTextSize("Early Birds");
	const float dotR = 3.0f * dpi;
	const float dotPad = (remaining > 0) ? (dotR * 2.0f + 5.0f * dpi) : 0.0f;
	const float headerW = dotPad + labelSize.x;

	const ImVec2 rowStart = ImGui::GetCursorScreenPos();
	if (remaining > 0)
	{
		ImVec4 dotCol = t.earlyBird1st.accent;
		dotCol.w = 0.5f + 0.5f * pulse;
		dl->AddCircleFilled(ImVec2(rowStart.x + dotR, rowStart.y + rowH * 0.5f), dotR, ImGui::ColorConvertFloat4ToU32(dotCol));
	}

	dl->AddText(
		ImVec2(rowStart.x + dotPad, rowStart.y + (rowH - labelSize.y) * 0.5f),
		ImGui::ColorConvertFloat4ToU32(remaining > 0 ? t.accent : t.textMuted),
		"Early Birds"
	);
	ImGui::Dummy(ImVec2(headerW, rowH));
	if (ImGui::IsItemHovered())
	{
		if (remaining > 0)
		{
			ImGui::SetTooltip("%d Early Bird%s left to claim!", remaining, remaining == 1 ? "" : "s");
		}
		else
		{
			ImGui::SetTooltip("All 3 Early Birds claimed this stream");
		}
	}
	ImGui::PopFont();

	ImGui::SameLine(0.0f, 8.0f * dpi);

	const float slotsAvailW = ImGui::GetContentRegionAvail().x;
	const float cardW = std::max(54.0f * dpi, (slotsAvailW - gap * 2.0f) / 3.0f);

	static constexpr const char* placeLabels[3] = { "1st", "2nd", "3rd" };
	const CardColors* medalColors[3] = { &t.earlyBird1st, &t.earlyBird2nd, &t.earlyBird3rd };

	for (int i = 0; i < 3; ++i)
	{
		if (i > 0) { ImGui::SameLine(0.0f, gap); }

		const EarlyBirdSlot& slot = slots[static_cast<size_t>(i)];
		const CardColors& medal = *medalColors[i];

		ImVec2 pMin = ImGui::GetCursorScreenPos();
		ImVec2 pMax(pMin.x + cardW, pMin.y + rowH);

		if (slot.claimed)
		{
			dl->AddRectFilled(pMin, pMax, ImGui::ColorConvertFloat4ToU32(medal.background), radius);
			ImVec4 borderCol = medal.accent;
			borderCol.w = 0.75f;
			dl->AddRect(pMin, pMax, ImGui::ColorConvertFloat4ToU32(borderCol), radius, 0, 1.0f);
			dl->AddRectFilled(
				ImVec2(pMin.x + 1.0f, pMin.y + 3.0f * dpi),
				ImVec2(pMin.x + 3.5f * dpi, pMax.y - 3.0f * dpi),
				ImGui::ColorConvertFloat4ToU32(medal.accent),
				1.0f * dpi
			);
		}
		else
		{
			ImVec4 bgCol = t.surface;
			bgCol.w = 0.50f;
			dl->AddRectFilled(pMin, pMax, ImGui::ColorConvertFloat4ToU32(bgCol), radius);
			ImVec4 borderCol = medal.accent;
			borderCol.w = (i == nextOpenIdx) ? (0.45f + 0.45f * pulse) : 0.28f;
			dl->AddRect(pMin, pMax, ImGui::ColorConvertFloat4ToU32(borderCol), radius, 0, (i == nextOpenIdx) ? 1.5f : 1.0f);
		}

		ImGui::PushClipRect(pMin, pMax, true);

		const float padX = (slot.claimed ? 7.0f : 6.0f) * dpi;
		ImGui::PushFont(headerFont);
		ImVec2 placeSize = ImGui::CalcTextSize(placeLabels[i]);
		const float placeY = pMin.y + (rowH - placeSize.y) * 0.5f;
		ImVec4 placeCol = medal.header;
		if (!slot.claimed) { placeCol.w = (i == nextOpenIdx) ? 0.95f : 0.60f; }
		dl->AddText(ImVec2(pMin.x + padX, placeY), ImGui::ColorConvertFloat4ToU32(placeCol), placeLabels[i]);

		const float textX = pMin.x + padX + placeSize.x + 5.0f * dpi;
		const std::string& labelStr = slot.claimed ? slot.displayName : std::string("Open");
		ImVec2 textSize = ImGui::CalcTextSize(labelStr.c_str());
		const float labelY = pMin.y + (rowH - textSize.y) * 0.5f;
		ImVec4 labelCol = slot.claimed ? t.text : t.textMuted;
		if (!slot.claimed) { labelCol.w = (i == nextOpenIdx) ? 0.90f : 0.60f; }
		dl->AddText(ImVec2(textX, labelY), ImGui::ColorConvertFloat4ToU32(labelCol), labelStr.c_str());
		ImGui::PopFont();

		ImGui::PopClipRect();

		ImGui::Dummy(ImVec2(cardW, rowH));
		if (slot.claimed && ImGui::IsItemHovered())
		{
			ImGui::PushFont(headerFont);
			if (slot.timesCount > 0)
			{
				ImGui::SetTooltip("%s — %s Early Bird (%d time%s)",
					slot.displayName.c_str(), placeLabels[i], slot.timesCount, slot.timesCount == 1 ? "" : "s");
			}
			else
			{
				ImGui::SetTooltip("%s — %s Early Bird", slot.displayName.c_str(), placeLabels[i]);
			}
			ImGui::PopFont();
		}
	}

	ImGui::Separator();
}

void TwitchBot::RenderChat()
{
	ImDrawList* drawList = ImGui::GetWindowDrawList();
	float maxWrapX = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;

	for (const ChatMessage& msg : chatHistory)
	{
		bool isOnlyJumbo = false;
		if (msg.isGigantified)
		{
			int contentCount = 0;
			for (const auto& seg : msg.segments)
			{
				std::visit([&](auto&& arg) {
					using T = std::decay_t<decltype(arg)>;
					if constexpr (std::is_same_v<T, EmoteSegment> || std::is_same_v<T, CheerSegment> || std::is_same_v<T, LinkSegment> || std::is_same_v<T, GifSegment>) { ++contentCount; }
					else if constexpr (std::is_same_v<T, TextSegment>)
					{
						if (arg.text.find_first_not_of(" \t\r\n") != std::string::npos) { ++contentCount; }
					}
				}, seg);
			}
			isOnlyJumbo = (contentCount <= 1);
		}

		ImVec2 posMin = ImGui::GetCursorScreenPos();
		posMin.x -= 4.0f;
		posMin.y -= 2.0f;

		drawList->ChannelsSplit(2);
		drawList->ChannelsSetCurrent(1);

		const CardColors* card = Theme::GetCardColors(msg.cardType);

		if (!msg.headerText.empty())
		{
			ImVec4 hdrCol = card ? card->header : Theme::Current().textMuted;
			ImGui::PushFont(headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, hdrCol);
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 2.0f));
			ImGui::TextUnformatted(msg.headerText.c_str());
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		if (msg.isGigantified && isOnlyJumbo)
		{
			ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFontSize() * 2.5f);
		}

		if (!msg.isAlert) { DrawUsername(msg); }
		DrawMessage(msg);

		float adjustedY = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y + 2.0f;
		ImVec2 posMax = ImVec2(maxWrapX, adjustedY);

		drawList->ChannelsSetCurrent(0);

		if (card)
		{
			drawList->AddRectFilled(posMin, posMax, ImGui::ColorConvertFloat4ToU32(card->background));
			if (card->accent.w > 0.0f)
			{
				const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
				if (!msg.messageEffect.empty())
				{
					DrawEffectAccentBar(drawList, posMin, posMax, msg.messageEffect, card->accent, dpiScale);
				}
				else
				{
					drawList->AddRectFilled(
						posMin,
						ImVec2(posMin.x + 3.0f * dpiScale, posMax.y),
						ImGui::ColorConvertFloat4ToU32(card->accent)
					);
				}
			}
		}

		drawList->ChannelsMerge();
	}

	if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
	{
		ImGui::SetScrollHereY(1.0f);
	}
}

void TwitchBot::RenderQueueWindow()
{
	ImGuiWindowClass queueClass;
	queueClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
	queueClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoTaskBarIcon;

	if (Config::data.window.queueAlwaysOnTop) { queueClass.ViewportFlagsOverrideSet |= ImGuiViewportFlags_TopMost; }
	else { queueClass.ViewportFlagsOverrideClear |= ImGuiViewportFlags_TopMost; }

	ImGui::SetNextWindowClass(&queueClass);

	if (Config::data.window.hasSavedQueueBounds)
	{
		ImGui::SetNextWindowPos(
			ImVec2(static_cast<float>(Config::data.window.queueWinX),
				static_cast<float>(Config::data.window.queueWinY)),
			ImGuiCond_Appearing
		);
		ImGui::SetNextWindowSize(
			ImVec2(static_cast<float>(Config::data.window.queueWinW),
				static_cast<float>(Config::data.window.queueWinH)),
			ImGuiCond_Appearing
		);
	}
	else
	{
		ImGuiViewport* mainVp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(ImVec2(mainVp->Pos.x + mainVp->Size.x + 12.0f, mainVp->Pos.y), ImGuiCond_Appearing);
		ImGui::SetNextWindowSize(ImVec2(380.0f, mainVp->Size.y), ImGuiCond_Appearing);
	}

	ImGui::PushFont(boldFont);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));

	ImGuiWindowFlags queueWinFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove;

	if (ImGui::Begin("Song Queue", nullptr, queueWinFlags))
	{
		const ThemeData& t = Theme::Current();
		Window::EnableNativeTitleBarDrag(ImGui::GetWindowViewport()->PlatformHandle);

		const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
		const float titleBarHeight = 32.0f * dpiScale;
		const float btnWidth = 40.0f * dpiScale;

		ImVec2 winPos = ImGui::GetWindowPos();
		ImVec2 winSize = ImGui::GetWindowSize();
		float winWidth = winSize.x;

		ImDrawList* drawList = ImGui::GetWindowDrawList();

		drawList->AddRectFilled(
			ImVec2(winPos.x, winPos.y + titleBarHeight),
			ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
			ImGui::GetColorU32(ImGuiCol_WindowBg)
		);

		BackgroundPattern::Render(
			drawList,
			ImVec2(winPos.x, winPos.y + titleBarHeight),
			ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
			dpiScale
		);

		drawList->AddRectFilled(
			winPos,
			ImVec2(winPos.x + winWidth, winPos.y + titleBarHeight),
			ImGui::GetColorU32(ImGuiCol_TitleBgActive)
		);

		ImGui::PushStyleColor(ImGuiCol_Text, t.titleBarText);

		float textY = (titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f;
		ImGui::SetCursorPos(ImVec2(12.0f, textY));
		ImGui::TextUnformatted("Song Queue");

		ImGui::PushFont(nullptr, 22.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.12f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 1.0f, 1.0f, 0.20f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

		bool queuePinned = Config::data.window.queueAlwaysOnTop;

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 3.0f, 0.0f));
		if (queuePinned)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(t.titleBarText.x, t.titleBarText.y, t.titleBarText.z, 0.14f));
		}

		if (ImGui::Button("##PinQueueTop", ImVec2(btnWidth, titleBarHeight)))
		{
			Config::data.window.queueAlwaysOnTop = !Config::data.window.queueAlwaysOnTop;
			Config::Save();
		}

		if (queuePinned)
		{
			ImGui::PopStyleColor();
		}

		DrawPinIcon(drawList, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), queuePinned, t.titleBarText);

		if (ImGui::IsItemHovered())
		{
			ImGui::PushFont(TwitchBot::headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.text);
			ImGui::SetTooltip(queuePinned ? "Unpin Queue (Always on Top: On)" : "Pin Queue on Top (Always on Top: Off)");
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 2.0f, 0.0f));
		if (ImGui::Button("\xE2\x88\x92##MinimizeQueue", ImVec2(btnWidth, titleBarHeight)))
		{
			Window::MinimizeWindow(ImGui::GetWindowViewport()->PlatformHandle);
		}

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth, 0.0f));
		if (ImGui::Button("\xE2\x86\xA9##DockQueue", ImVec2(btnWidth, titleBarHeight)))
		{
			ImVec2 pos = ImGui::GetWindowPos();
			ImVec2 size = ImGui::GetWindowSize();
			Config::data.window.queueWinX = static_cast<int>(pos.x);
			Config::data.window.queueWinY = static_cast<int>(pos.y);
			Config::data.window.queueWinW = static_cast<int>(size.x);
			Config::data.window.queueWinH = static_cast<int>(size.y);
			Config::data.window.hasSavedQueueBounds = true;

			Config::data.window.detachQueueWindow = false;
			Config::Save();
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::PushFont(TwitchBot::headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.text);
			ImGui::SetTooltip("Dock back into main window");
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		ImGui::PopStyleVar(3);
		ImGui::PopStyleColor(4);
		ImGui::PopFont();
		ImGui::PopFont();

		SongQueue::RenderSongQueue();
	}
	else
	{
		ImGui::PopStyleVar();
		ImGui::PopFont();
	}
	ImGui::End();
}

void TwitchBot::RenderChatterListWindow()
{
	FetchChattersAsync(false);

	ImGuiWindowClass chatterClass;
	chatterClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
	chatterClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoTaskBarIcon;

	if (Config::data.window.chatterAlwaysOnTop) { chatterClass.ViewportFlagsOverrideSet |= ImGuiViewportFlags_TopMost; }
	else { chatterClass.ViewportFlagsOverrideClear |= ImGuiViewportFlags_TopMost; }

	ImGui::SetNextWindowClass(&chatterClass);

	if (Config::data.window.hasSavedChatterBounds)
	{
		ImGui::SetNextWindowPos(
			ImVec2(static_cast<float>(Config::data.window.chatterWinX),
				static_cast<float>(Config::data.window.chatterWinY)),
			ImGuiCond_Appearing
		);
		ImGui::SetNextWindowSize(
			ImVec2(static_cast<float>(Config::data.window.chatterWinW),
				static_cast<float>(Config::data.window.chatterWinH)),
			ImGuiCond_Appearing
		);
	}
	else
	{
		ImGuiViewport* mainVp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(ImVec2(mainVp->Pos.x - 312.0f, mainVp->Pos.y), ImGuiCond_Appearing);
		ImGui::SetNextWindowSize(ImVec2(300.0f, mainVp->Size.y), ImGuiCond_Appearing);
	}

	ImGui::PushFont(boldFont);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));

	ImGuiWindowFlags winFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove;

	if (ImGui::Begin("Chatter List", nullptr, winFlags))
	{
		const ThemeData& t = Theme::Current();
		Window::EnableNativeTitleBarDrag(ImGui::GetWindowViewport()->PlatformHandle, 120, false, true, true);

		const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
		const float titleBarHeight = 32.0f * dpiScale;
		const float btnWidth = 40.0f * dpiScale;

		ImVec2 winPos = ImGui::GetWindowPos();
		ImVec2 winSize = ImGui::GetWindowSize();
		float winWidth = winSize.x;

		ImDrawList* drawList = ImGui::GetWindowDrawList();

		drawList->AddRectFilled(
			ImVec2(winPos.x, winPos.y + titleBarHeight),
			ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
			ImGui::GetColorU32(ImGuiCol_WindowBg)
		);

		BackgroundPattern::Render(
			drawList,
			ImVec2(winPos.x, winPos.y + titleBarHeight),
			ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
			dpiScale
		);

		drawList->AddRectFilled(
			winPos,
			ImVec2(winPos.x + winWidth, winPos.y + titleBarHeight),
			ImGui::GetColorU32(ImGuiCol_TitleBgActive)
		);

		const ChatterListSnapshot snap = GetChatterListSnapshot();
		std::string titleText = (snap.total > 0)
			? ("Chatters (" + std::to_string(snap.total) + ")")
			: "Chatters";

		ImGui::PushStyleColor(ImGuiCol_Text, t.titleBarText);

		float textY = (titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f;
		ImGui::SetCursorPos(ImVec2(12.0f * dpiScale, textY));
		ImGui::TextUnformatted(titleText.c_str());

		ImGui::PushFont(nullptr, 22.0f);
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.12f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 1.0f, 1.0f, 0.20f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

		bool pinned = Config::data.window.chatterAlwaysOnTop;
		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 3.0f, 0.0f));
		if (pinned)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(t.titleBarText.x, t.titleBarText.y, t.titleBarText.z, 0.14f));
		}
		if (ImGui::Button("##PinChatterTop", ImVec2(btnWidth, titleBarHeight)))
		{
			Config::data.window.chatterAlwaysOnTop = !Config::data.window.chatterAlwaysOnTop;
			Config::Save();
		}
		if (pinned) { ImGui::PopStyleColor(); }

		DrawPinIcon(drawList, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), pinned, t.titleBarText);
		if (ImGui::IsItemHovered())
		{
			ImGui::PushFont(headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.text);
			ImGui::SetTooltip(pinned ? "Unpin Chatters (Always on Top: On)" : "Pin Chatters on Top (Always on Top: Off)");
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth * 2.0f, 0.0f));
		if (ImGui::Button("\xE2\x88\x92##MinimizeChatters", ImVec2(btnWidth, titleBarHeight)))
		{
			Window::MinimizeWindow(ImGui::GetWindowViewport()->PlatformHandle);
		}

		ImGui::SetCursorPos(ImVec2(winWidth - btnWidth, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.closeHovered);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.closeActive);
		if (ImGui::Button("\xC3\x97##CloseChatters", ImVec2(btnWidth, titleBarHeight)))
		{
			Config::data.window.chatterWinX = static_cast<int>(winPos.x);
			Config::data.window.chatterWinY = static_cast<int>(winPos.y);
			Config::data.window.chatterWinW = static_cast<int>(winSize.x);
			Config::data.window.chatterWinH = static_cast<int>(winSize.y);
			Config::data.window.hasSavedChatterBounds = true;
			Config::data.window.showChatterList = false;
			Config::Save();
		}
		ImGui::PopStyleColor(2);

		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(4);
		ImGui::PopFont();

		const float pad = 8.0f * dpiScale;
		ImGui::SetCursorPos(ImVec2(pad, titleBarHeight + pad));

		ImGui::PopStyleVar();
		ImGui::PopFont();

		ImGui::PushFont(font);

		static char filterBuf[128] = "";
		const float refreshBtnW = 78.0f * dpiScale;
		const float availW = winSize.x - pad * 2.0f;

		ImGui::SetNextItemWidth(std::max(80.0f * dpiScale, availW - refreshBtnW - 6.0f * dpiScale));
		ImGui::InputTextWithHint("##ChatterFilter", "Filter chatters...", filterBuf, sizeof(filterBuf));
		ImGui::SameLine(0.0f, 6.0f * dpiScale);

		ImGui::BeginDisabled(snap.isLoading);
		if (ImGui::Button(snap.isLoading ? "..." : "Refresh", ImVec2(refreshBtnW, 0.0f)))
		{
			FetchChattersAsync(true);
		}
		ImGui::EndDisabled();

		ImGui::Spacing();
		ImGui::Separator();

		const float listHeight = std::max(40.0f, winPos.y + winSize.y - ImGui::GetCursorScreenPos().y - pad);
		ImGui::BeginChild("ChatterListScroll", ImVec2(availW, listHeight), false);

		if (snap.needsReauth)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
			ImGui::TextWrapped("%s", snap.errorMsg.c_str());
			ImGui::PopStyleColor();
			ImGui::Spacing();
			if (ImGui::Button("Reconnect Twitch##ChatterReauth"))
			{
				OAuth::Reconnect();
			}
		}
		else if (!snap.errorMsg.empty() && snap.chatters.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
			ImGui::TextWrapped("%s", snap.errorMsg.c_str());
			ImGui::PopStyleColor();
		}
		else if (snap.chatters.empty())
		{
			ImGui::PushFont(headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
			ImGui::TextUnformatted(snap.isLoading ? "Loading chatters..." : "No chatters in channel.");
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}
		else
		{
			std::string filterLower(filterBuf);
			std::transform(filterLower.begin(), filterLower.end(), filterLower.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

			const std::string broadcasterId = OAuth::BroadcasterId();

			std::vector<const ChatterEntry*> broadcasters;
			std::vector<const ChatterEntry*> moderators;
			std::vector<const ChatterEntry*> vips;
			std::vector<const ChatterEntry*> viewers;

			for (const ChatterEntry& c : snap.chatters)
			{
				if (!filterLower.empty())
				{
					std::string nameLower = c.displayName;
					std::transform(nameLower.begin(), nameLower.end(), nameLower.begin(),
						[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
					if (nameLower.find(filterLower) == std::string::npos &&
						c.login.find(filterLower) == std::string::npos)
					{
						continue;
					}
				}

				bool isBroadcaster = (!broadcasterId.empty() && c.userId == broadcasterId);
				auto hintIt = snap.roleHints.find(c.userId);
				if (isBroadcaster || (hintIt != snap.roleHints.end() && hintIt->second.broadcaster))
				{
					broadcasters.push_back(&c);
				}
				else if (hintIt != snap.roleHints.end() && hintIt->second.mod)
				{
					moderators.push_back(&c);
				}
				else if (hintIt != snap.roleHints.end() && hintIt->second.vip)
				{
					vips.push_back(&c);
				}
				else
				{
					viewers.push_back(&c);
				}
			}

			auto renderSection = [&](const char* sectionName, const std::vector<const ChatterEntry*>& entries) {
				if (entries.empty()) { return; }

				ImGui::PushFont(headerFont);
				ImGui::PushStyleColor(ImGuiCol_Text, t.accent);
				ImGui::Text("%s (%zu)", sectionName, entries.size());
				ImGui::PopStyleColor();
				ImGui::PopFont();

				for (const ChatterEntry* c : entries)
				{
					ImVec4 nameCol = t.text;
					auto hintIt = snap.roleHints.find(c->userId);
					if (hintIt != snap.roleHints.end() && !hintIt->second.colorHex.empty())
					{
						nameCol = HexToImvec4(hintIt->second.colorHex);
					}

					ImGui::PushID(c->userId.empty() ? c->login.c_str() : c->userId.c_str());
					ImGui::PushStyleColor(ImGuiCol_Text, nameCol);
					if (ImGui::Selectable(c->displayName.c_str(), false))
					{
						if (!c->login.empty())
						{
							Window::OpenUrl("https://twitch.tv/" + c->login);
						}
					}
					ImGui::PopStyleColor();

					if (ImGui::BeginPopupContextItem("ChatterContext"))
					{
						if (ImGui::MenuItem("Copy Username"))
						{
							ImGui::SetClipboardText(c->displayName.c_str());
						}
						if (!c->login.empty() && ImGui::MenuItem("Open Twitch Profile"))
						{
							Window::OpenUrl("https://twitch.tv/" + c->login);
						}
						ImGui::EndPopup();
					}
					ImGui::PopID();
				}

				ImGui::Spacing();
			};

			renderSection("Broadcaster", broadcasters);
			renderSection("Moderators", moderators);
			renderSection("VIPs", vips);
			renderSection("Viewers", viewers);

			if (broadcasters.empty() && moderators.empty() && vips.empty() && viewers.empty())
			{
				ImGui::PushFont(headerFont);
				ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
				ImGui::TextUnformatted("No matching chatters.");
				ImGui::PopStyleColor();
				ImGui::PopFont();
			}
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
}

void TwitchBot::DrawUsername(const ChatMessage& msg)
{
	ImGuiViewport* viewport = ImGui::GetMainViewport();
	const float dpiScale = viewport->DpiScale;
	float currentFontHeight = ImGui::GetFontSize();

	ImVec2 badgeSize(currentFontHeight, currentFontHeight);
	float baselineOffset = ImGui::GetCursorPosY() + (currentFontHeight * 0.15f);

	if (msg.isFromSharedChat)
	{
		SharedChannelInfo info = GetSharedChannelInfo(msg.sourceRoomId);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ThemeData& theme = Theme::Current();

		ImGui::SetCursorPosY(baselineOffset);
		ImVec2 pMin = ImGui::GetCursorScreenPos();
		ImVec2 pMax(pMin.x + badgeSize.x, pMin.y + badgeSize.y);
		float radius = badgeSize.x * 0.5f;

		if (ID3D11ShaderResourceView* srv = !info.avatarUrl.empty() ? Emotes::GetEmote(info.avatarUrl) : nullptr)
		{
			dl->AddImageRounded((ImTextureID)srv, pMin, pMax, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, radius);
		}
		else
		{
			dl->AddCircleFilled(ImVec2(pMin.x + radius, pMin.y + radius), radius,
				ImGui::ColorConvertFloat4ToU32(theme.surfaceHovered));
		}

		dl->AddCircle(ImVec2(pMin.x + radius, pMin.y + radius), radius,
			ImGui::ColorConvertFloat4ToU32(theme.border), 0, 1.0f * dpiScale);

		ImGui::Dummy(badgeSize);
		if (ImGui::IsItemHovered())
		{
			std::string tip = info.displayName.empty()
				? "Shared chat message"
				: ("From " + info.displayName + "'s chat");
			ImGui::PushFont(headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, theme.text);
			ImGui::SetTooltip("%s", tip.c_str());
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		ImGui::SameLine(0.0f, 4.0f * dpiScale);
	}

	size_t start = 0;
	std::string badges = msg.rawBadgesTag;

	while (start < badges.length())
	{
		size_t comma = badges.find(',', start);
		std::string badgeKey = badges.substr(start, comma - start);

		if (ID3D11ShaderResourceView* srv = Badges::GetBadge(badgeKey))
		{
			ImGui::SetCursorPosY(baselineOffset);
			ImGui::Image((void*)srv, badgeSize);
			ImGui::SameLine();
		}

		if (comma == std::string::npos) { break; }
		start = comma + 1;
	}

	ImGui::SetCursorPosY(baselineOffset);
	ImVec4 userColor = HexToImvec4(msg.colorHex);
	ImGui::PushStyleColor(ImGuiCol_Text, userColor);
	ImGui::PushFont(boldFont);
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3));
	ImGui::Text("%s", msg.displayName.c_str());
	ImGui::PopFont();
	ImGui::PopStyleColor();

	ImGui::SameLine();
	ImGui::SetCursorPosY(baselineOffset);

	ImGui::Text(msg.isAction ? " " : ": ");
	ImGui::PopStyleVar();
	ImGui::SameLine();
}

void TwitchBot::DrawMessage(const ChatMessage& msg)
{
	ImGui::PushFont(msg.isAction ? italicFont : font);
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3));

	float maxWrapX = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
	const float padX = ImGui::GetStyle().WindowPadding.x;
	const float lineStartX = ImGui::GetWindowPos().x + padX;
	const float fullLineWidth = std::max(32.0f, maxWrapX - lineStartX);
	float currentFontHeight = ImGui::GetFontSize();
	ImVec2 emoteSize(currentFontHeight * 1.5f, currentFontHeight * 1.5f);
	float originalY = ImGui::GetCursorPosY();
	float spaceWidth = ImGui::CalcTextSize(" ").x;
	float offset = 0.0f;

	int lastEmoteIdx = -1;
	int contentCount = 0;
	if (msg.isGigantified)
	{
		for (size_t i = 0; i < msg.segments.size(); ++i)
		{
			std::visit([&](auto&& arg) {
				using T = std::decay_t<decltype(arg)>;
				if constexpr (std::is_same_v<T, EmoteSegment>)
				{
					lastEmoteIdx = static_cast<int>(i);
					++contentCount;
				}
				else if constexpr (std::is_same_v<T, CheerSegment> || std::is_same_v<T, LinkSegment> || std::is_same_v<T, GifSegment>) { ++contentCount; }
				else if constexpr (std::is_same_v<T, TextSegment>)
				{
					if (arg.text.find_first_not_of(" \t\r\n") != std::string::npos) { ++contentCount; }
				}
			}, msg.segments[i]);
		}
	}
	bool isOnlyJumbo = (contentCount <= 1);

	if (msg.isDeleted)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().textDeleted);
		ImGui::TextWrapped("<message deleted>");
		ImGui::PopStyleColor();
		ImGui::SameLine();
	}
	else
	{
		int currentSegIdx = 0;
		for (const ChatSegment& segment : msg.segments)
		{
			offset = 0.0f;
			std::visit([&](auto&& arg) {
				using T = std::decay_t<decltype(arg)>;

				if constexpr (std::is_same_v<T, TextSegment>)
				{
					std::string_view text = arg.text;
					size_t start = 0;

					while (start < text.length())
					{
						size_t nextSpace = text.find(' ', start);
						size_t wordEnd = (nextSpace == std::string_view::npos) ? text.length() : nextSpace + 1;

						std::string_view word = text.substr(start, wordEnd - start);
						float wordWidth = ImGui::CalcTextSize(word.data(), word.data() + word.size()).x;
						float availX = maxWrapX - ImGui::GetCursorScreenPos().x;

						if (wordWidth <= availX)
						{
							ImGui::SetCursorPosY(originalY);
							ImGui::TextUnformatted(word.data(), word.data() + word.size());
							ImGui::SameLine();
						}
						else if (wordWidth <= fullLineWidth)
						{
							if (ImGui::GetCursorPosX() > padX)
							{
								ImGui::NewLine();
								originalY = ImGui::GetCursorPosY();
							}
							ImGui::SetCursorPosY(originalY);
							ImGui::TextUnformatted(word.data(), word.data() + word.size());
							ImGui::SameLine();
						}
						else
						{
							if (availX < 24.0f && ImGui::GetCursorPosX() > padX)
							{
								ImGui::NewLine();
								originalY = ImGui::GetCursorPosY();
							}

							size_t offsetInWord = 0;
							while (offsetInWord < word.size())
							{
								float chunkAvail = std::max(16.0f, maxWrapX - ImGui::GetCursorScreenPos().x);
								size_t chunkLen = NextFittingChunk(word.substr(offsetInWord), chunkAvail);
								std::string_view chunk = word.substr(offsetInWord, chunkLen);

								ImGui::SetCursorPosY(originalY);
								ImGui::TextUnformatted(chunk.data(), chunk.data() + chunk.size());

								offsetInWord += chunkLen;
								if (offsetInWord < word.size()) { originalY = ImGui::GetCursorPosY(); }
								else { ImGui::SameLine(); }
							}
						}

						start = wordEnd;
					}
				}
				else if constexpr (std::is_same_v<T, EmoteSegment>)
				{
					bool isJumbo = (msg.isGigantified && currentSegIdx == lastEmoteIdx);

					if (isJumbo && !isOnlyJumbo)
					{
						ImGui::NewLine();
						ImGui::SetCursorPosY(ImGui::GetCursorPosY() + currentFontHeight * 2.5f);
						originalY = ImGui::GetCursorPosY();
					}

					ImVec2 currentEmoteSize = isJumbo ? ImVec2(emoteSize.x * 4.0f, emoteSize.y * 4.0f) : emoteSize;
					float currentTotalEmoteWidth = currentEmoteSize.x + spaceWidth;

					if (ImGui::GetCursorScreenPos().x + currentTotalEmoteWidth > maxWrapX &&
						ImGui::GetCursorPosX() > ImGui::GetStyle().WindowPadding.x)
					{
						ImGui::NewLine();
						originalY = ImGui::GetCursorPosY();
					}

					if (ID3D11ShaderResourceView* srv = Emotes::GetEmote(arg.emoteId, isJumbo))
					{
						float yOffset = isJumbo ? (currentFontHeight * 2.5f) : (currentFontHeight * 0.15f);
						ImGui::SetCursorPosY(originalY - yOffset);
						ImGui::Image((void*)srv, currentEmoteSize);

						if (isJumbo)
						{
							originalY = originalY + currentFontHeight * 3.5f;
							ImGui::SetCursorPosY(originalY);
						}
						else
						{
							ImGui::SetCursorPosY(originalY);
						}
					}
					else
					{
						ImGui::SetCursorPosY(originalY);
						offset = ImGui::GetCursorPosX() + currentEmoteSize.x;
					}

					ImGui::SameLine(offset);
				}
				else if constexpr (std::is_same_v<T, CheerSegment>)
				{
					float spaceWidth = ImGui::CalcTextSize(" ").x;

					ImGui::PushFont(boldFont);
					float amountWidth = ImGui::CalcTextSize(arg.amountText.c_str()).x;
					ImGui::PopFont();

					float totalCheerWidth = emoteSize.x + amountWidth + spaceWidth;

					if (ImGui::GetCursorScreenPos().x + totalCheerWidth > maxWrapX &&
						ImGui::GetCursorPosX() > ImGui::GetStyle().WindowPadding.x)
					{
						ImGui::NewLine();
						originalY = ImGui::GetCursorPosY();
					}

					if (ID3D11ShaderResourceView* srv = Emotes::GetEmote(arg.url))
					{
						ImGui::SetCursorPosY(originalY - (currentFontHeight * 0.15f));
						ImGui::Image((void*)srv, emoteSize);
						ImGui::SetCursorPosY(originalY);
					}
					else
					{
						ImGui::SetCursorPosY(originalY);
						offset = ImGui::GetCursorPosX() + emoteSize.x;
					}

					ImGui::SameLine(offset);

					ImGui::PushFont(boldFont);
					ImGui::PushStyleColor(ImGuiCol_Text, arg.color);
					ImGui::Text("%s", arg.amountText.c_str());
					ImGui::PopStyleColor();
					ImGui::PopFont();

					ImGui::SameLine();
				}
				else if constexpr (std::is_same_v<T, LinkSegment>)
				{
					std::string_view display = arg.displayText;
					float linkWidth = ImGui::CalcTextSize(display.data(), display.data() + display.size()).x;
					float availX = maxWrapX - ImGui::GetCursorScreenPos().x;

					if (linkWidth > availX && ImGui::GetCursorPosX() > padX)
					{
						if (linkWidth <= fullLineWidth || availX < 24.0f)
						{
							ImGui::NewLine();
							originalY = ImGui::GetCursorPosY();
						}
					}

					ImVec4 linkCol = Theme::Current().accent;
					size_t offsetInLink = 0;

					while (offsetInLink < display.size())
					{
						float chunkAvail = std::max(16.0f, maxWrapX - ImGui::GetCursorScreenPos().x);
						size_t chunkLen = NextFittingChunk(display.substr(offsetInLink), chunkAvail);
						std::string_view chunk = display.substr(offsetInLink, chunkLen);

						ImGui::SetCursorPosY(originalY);
						ImGui::PushStyleColor(ImGuiCol_Text, linkCol);
						ImGui::TextUnformatted(chunk.data(), chunk.data() + chunk.size());
						ImGui::PopStyleColor();

						bool hovered = ImGui::IsItemHovered();
						ImVec2 rMin = ImGui::GetItemRectMin();
						ImVec2 rMax = ImGui::GetItemRectMax();

						ImVec4 lineCol = linkCol;
						lineCol.w = hovered ? 1.0f : 0.45f;
						ImGui::GetWindowDrawList()->AddLine(
							ImVec2(rMin.x, rMax.y - 1.0f),
							ImVec2(rMax.x, rMax.y - 1.0f),
							ImGui::ColorConvertFloat4ToU32(lineCol),
							1.0f
						);

						if (hovered)
						{
							ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
							ImGui::PushFont(headerFont);
							ImGui::PushStyleColor(ImGuiCol_Text, Theme::Current().text);
							ImGui::SetTooltip("Open %s", arg.url.c_str());
							ImGui::PopStyleColor();
							ImGui::PopFont();
						}

						if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
						{
							Window::OpenUrl(arg.url);
						}

						offsetInLink += chunkLen;
						if (offsetInLink < display.size())
						{
							originalY = ImGui::GetCursorPosY();
						}
						else
						{
							ImGui::SameLine();
						}
					}
				}
				else if constexpr (std::is_same_v<T, GifSegment>)
				{
					const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
					const ThemeData& theme = Theme::Current();

					if (!Config::data.showChatGifs)
					{
						const std::string& label = arg.altText.empty() ? "[GIF]" : arg.altText;
						ImGui::SetCursorPosY(originalY);
						ImGui::PushStyleColor(ImGuiCol_Text, theme.textMuted);
						ImGui::TextUnformatted(label.c_str());
						ImGui::PopStyleColor();
						ImGui::SameLine();
					}
					else
					{
						if (ImGui::GetCursorPosX() > padX)
						{
							ImGui::NewLine();
						}

						GifFrame gif = Emotes::GetGif(arg.url);
						const float maxW = std::min(240.0f * dpiScale, fullLineWidth);
						const float maxH = 140.0f * dpiScale;
						const float rounding = 6.0f * dpiScale;

						if (gif.srv && gif.width > 0.0f && gif.height > 0.0f)
						{
							float scale = std::min(maxW / gif.width, maxH / gif.height);
							scale = std::min(scale, 1.5f * dpiScale);
							float drawW = std::max(24.0f * dpiScale, gif.width * scale);
							float drawH = std::max(24.0f * dpiScale, gif.height * scale);

							ImVec2 pMin = ImGui::GetCursorScreenPos();
							ImVec2 pMax(pMin.x + drawW, pMin.y + drawH);
							ImGui::GetWindowDrawList()->AddImageRounded(
								reinterpret_cast<ImTextureID>(gif.srv),
								pMin, pMax,
								ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
								IM_COL32_WHITE,
								rounding
							);
							ImGui::Dummy(ImVec2(drawW, drawH));

							if (ImGui::IsItemHovered())
							{
								ImGui::PushFont(headerFont);
								ImGui::PushStyleColor(ImGuiCol_Text, theme.text);
								if (!arg.altText.empty())
								{
									ImGui::SetTooltip("%s\nPowered by GIPHY", arg.altText.c_str());
								}
								else
								{
									ImGui::SetTooltip("GIF · Powered by GIPHY");
								}
								ImGui::PopStyleColor();
								ImGui::PopFont();
							}
						}
						else if (gif.loading)
						{
							ImVec2 phSize(std::min(160.0f * dpiScale, fullLineWidth), 90.0f * dpiScale);
							ImVec2 pMin = ImGui::GetCursorScreenPos();
							ImVec2 pMax(pMin.x + phSize.x, pMin.y + phSize.y);
							ImDrawList* dl = ImGui::GetWindowDrawList();
							dl->AddRectFilled(pMin, pMax, ImGui::ColorConvertFloat4ToU32(theme.surface), rounding);
							dl->AddRect(pMin, pMax, ImGui::ColorConvertFloat4ToU32(theme.border), rounding);

							const char* loadingLabel = "Loading GIF...";
							ImVec2 textSz = ImGui::CalcTextSize(loadingLabel);
							dl->AddText(
								ImVec2(pMin.x + (phSize.x - textSz.x) * 0.5f, pMin.y + (phSize.y - textSz.y) * 0.5f),
								ImGui::ColorConvertFloat4ToU32(theme.textMuted),
								loadingLabel
							);
							ImGui::Dummy(phSize);
						}
						else
						{
							const std::string& fallback = arg.altText.empty() ? "[GIF failed to load]" : arg.altText;
							ImGui::PushStyleColor(ImGuiCol_Text, theme.textMuted);
							ImGui::TextUnformatted(fallback.c_str());
							ImGui::PopStyleColor();
						}

						originalY = ImGui::GetCursorPosY();
					}
				}
			}, segment);

			++currentSegIdx;
		}
	}

	ImGui::PopFont();
	ImGui::PopStyleVar();
	ImGui::NewLine();
}

void TwitchBot::DrawPinIcon(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax, bool pinned, ImVec4 baseCol)
{
	float cx = (pMin.x + pMax.x) * 0.5f;
	float cy = (pMin.y + pMax.y) * 0.5f;

	float c = pinned ? 1.0f : 0.70710678f;
	float s = pinned ? 0.0f : 0.70710678f;
	auto rot = [&](float x, float y) -> ImVec2 {
		return ImVec2(cx + x * c - y * s, cy + x * s + y * c);
	};

	if (!pinned) { baseCol.w *= 0.55f; }
	ImU32 iconCol = ImGui::ColorConvertFloat4ToU32(baseCol);

	drawList->AddLine(rot(-3.5f, -6.0f), rot(3.5f, -6.0f), iconCol, 1.8f);
	drawList->AddQuadFilled(rot(-2.2f, -6.0f), rot(2.2f, -6.0f), rot(3.2f, 0.5f), rot(-3.2f, 0.5f), iconCol);
	drawList->AddLine(rot(-5.0f, 0.5f), rot(5.0f, 0.5f), iconCol, 2.0f);
	drawList->AddLine(rot(0.0f, 0.5f), rot(0.0f, 6.5f), iconCol, 1.6f);
}


size_t TwitchBot::Utf8CharLen(unsigned char c)
{
	if ((c & 0x80) == 0) { return 1; }
	if ((c & 0xE0) == 0xC0) { return 2; }
	if ((c & 0xF0) == 0xE0) { return 3; }
	if ((c & 0xF8) == 0xF0) { return 4; }
	return 1;
}

size_t TwitchBot::NextFittingChunk(std::string_view sv, float maxWidth)
{
	if (sv.empty()) { return 0; }

	size_t pos = 0;
	size_t lastGood = 0;

	while (pos < sv.size())
	{
		size_t step = Utf8CharLen(static_cast<unsigned char>(sv[pos]));
		size_t nextPos = std::min(sv.size(), pos + step);

		float w = ImGui::CalcTextSize(sv.data(), sv.data() + nextPos).x;
		if (w > maxWidth && lastGood > 0)
		{
			return lastGood;
		}

		lastGood = nextPos;
		pos = nextPos;
	}

	return lastGood;
}

void TwitchBot::DrawEffectAccentBar(ImDrawList* drawList, ImVec2 posMin, ImVec2 posMax, std::string_view effectId, const ImVec4& baseAccent, float dpiScale)
{
	const float t = static_cast<float>(ImGui::GetTime());
	const float wave = 0.5f + 0.5f * std::sin(t * 2.2f);
	const float waveB = 0.5f + 0.5f * std::sin(t * 2.2f + 1.8f);
	const float alpha = baseAccent.w;

	ImVec4 topCol = baseAccent;
	ImVec4 botCol = baseAccent;

	if (effectId.find("rainbow") != std::string_view::npos)
	{
		float hTop = t * 0.18f;
		float hBot = hTop + 0.22f;
		topCol = HsvToRgba(hTop, 0.72f, 0.95f, alpha);
		botCol = HsvToRgba(hBot, 0.72f, 0.95f, alpha);
	}
	else if (effectId == "simmer")
	{
		const ImVec4 ember(0.95f, 0.30f, 0.16f, alpha);
		const ImVec4 gold(1.00f, 0.72f, 0.22f, alpha);
		topCol = LerpColor(ember, gold, wave);
		botCol = LerpColor(ember, gold, waveB);
	}
	else if (effectId == "cosmic-abyss")
	{
		const ImVec4 violet(0.58f, 0.32f, 0.96f, alpha);
		const ImVec4 cyan(0.24f, 0.80f, 0.95f, alpha);
		topCol = LerpColor(violet, cyan, wave);
		botCol = LerpColor(violet, cyan, waveB);
	}
	else
	{
		float h = 0.0f, s = 0.0f, v = 0.0f;
		ImGui::ColorConvertRGBtoHSV(baseAccent.x, baseAccent.y, baseAccent.z, h, s, v);
		topCol = HsvToRgba(h + 0.04f * (wave - 0.5f), s, std::clamp(v + 0.12f * wave, 0.0f, 1.0f), alpha);
		botCol = HsvToRgba(h - 0.04f * (waveB - 0.5f), s, std::clamp(v - 0.12f * (1.0f - waveB), 0.0f, 1.0f), alpha);
	}

	const ImU32 colTop = ImGui::ColorConvertFloat4ToU32(ImVec4(topCol.x, topCol.y, topCol.z, 1.0f));
	const ImU32 colBot = ImGui::ColorConvertFloat4ToU32(ImVec4(botCol.x, botCol.y, botCol.z, 1.0f));

	const float barWidth = 4.0f * dpiScale;
	const float cardLeft = posMin.x + barWidth;

	ImVec4 leftTop(topCol.x, topCol.y, topCol.z, 0.30f);
	ImVec4 leftBot(botCol.x, botCol.y, botCol.z, 0.30f);
	ImVec4 rightTop(topCol.x, topCol.y, topCol.z, 0.06f);
	ImVec4 rightBot(botCol.x, botCol.y, botCol.z, 0.06f);

	drawList->AddRectFilledMultiColor(
		ImVec2(cardLeft, posMin.y),
		posMax,
		ImGui::ColorConvertFloat4ToU32(leftTop),
		ImGui::ColorConvertFloat4ToU32(rightTop),
		ImGui::ColorConvertFloat4ToU32(rightBot),
		ImGui::ColorConvertFloat4ToU32(leftBot)
	);

	drawList->AddRectFilledMultiColor(
		posMin,
		ImVec2(cardLeft, posMax.y),
		colTop, colTop, colBot, colBot
	);
}

ImVec4 TwitchBot::HexToImvec4(const std::string& hex)
{
	if (hex.empty() || hex[0] != '#' || hex.length() != 7)
	{
		return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
	}

	try
	{
		int rgb = std::stoi(hex.substr(1), nullptr, 16);

		float r = ((rgb >> 16) & 0xFF) / 255.0f;
		float g = ((rgb >> 8) & 0xFF) / 255.0f;
		float b = (rgb & 0xFF) / 255.0f;

		float h, s, v;
		ImGui::ColorConvertRGBtoHSV(r, g, b, h, s, v);
		if (v < 0.5f)
		{
			v = 0.5f;
			ImGui::ColorConvertHSVtoRGB(h, s, v, r, g, b);
		}

		return ImVec4(r, g, b, 1.0f);
	}
	catch (...)
	{
		return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
	}
}

ImVec4 TwitchBot::LerpColor(const ImVec4& a, const ImVec4& b, float t)
{
	return ImVec4(
		a.x + (b.x - a.x) * t,
		a.y + (b.y - a.y) * t,
		a.z + (b.z - a.z) * t,
		a.w + (b.w - a.w) * t
	);
}

ImVec4 TwitchBot::HsvToRgba(float h, float s, float v, float a)
{
	h = h - std::floor(h);
	float r = 0.0f, g = 0.0f, b = 0.0f;
	ImGui::ColorConvertHSVtoRGB(h, s, v, r, g, b);
	return ImVec4(r, g, b, a);
}
