#include "features/SongQueue.hpp"

#include "core/Config.hpp"
#include "core/Formatting.hpp"
#include "twitch/TwitchBot.hpp"
#include "ui/Theme.hpp"

#include "imgui.h"

#include <d3d11.h>

#include <string>
#include <vector>
void SongQueue::RenderSongQueue()
{
	const ThemeData& t = Theme::Current();
	ImGuiViewport* viewport = ImGui::GetMainViewport();
	const float dpiScale = viewport->DpiScale;

	ImGui::BeginChild("SongQueue", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

	ImGui::PushFont(TwitchBot::boldFont);
	ImGui::PushStyleColor(ImGuiCol_Text, t.accent);
	ImGui::TextUnformatted("Now Playing");
	ImGui::PopStyleColor();
	ImGui::PopFont();

	constexpr ImVec2 artSize(64.0f, 64.0f);
	ID3D11ShaderResourceView* activeArt = currentAlbumArt ? currentAlbumArt : defaultAlbumArt;

	if (activeArt)
	{
		ImGui::Image((void*)activeArt, artSize);
	}
	else
	{
		ImVec2 p = ImGui::GetCursorScreenPos();
		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->AddRectFilled(p, ImVec2(p.x + artSize.x, p.y + artSize.y), ImGui::ColorConvertFloat4ToU32(t.surface), 6.0f);
		dl->AddRect(p, ImVec2(p.x + artSize.x, p.y + artSize.y), ImGui::ColorConvertFloat4ToU32(t.border), 6.0f);
		ImGui::Dummy(artSize);
	}

	ImGui::SameLine(0.0f, 10.0f);

	std::string nowDisplay;
	std::string nowRequester;
	int64_t nowLengthMs = 0;
	std::vector<SongRequest> queueSnapshot;
	{
		std::lock_guard<std::mutex> lock(mtx);
		nowDisplay = currentSongDisplay;
		nowRequester = currentSongRequester;
		nowLengthMs = currentSongLengthMs;
		queueSnapshot.assign(songQueue.begin(), songQueue.end());
	}

	ImGui::BeginGroup();
	if (!nowDisplay.empty())
	{
		ImGui::PushFont(TwitchBot::font);
		ImGui::TextWrapped("%s", nowDisplay.c_str());
		ImGui::PopFont();

		std::string lenStr = Formatting::FormatDuration(nowLengthMs);

		if (!nowRequester.empty() || !lenStr.empty())
		{
			ImGui::PushFont(TwitchBot::headerFont);
			ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);

			if (!nowRequester.empty() && !lenStr.empty())
			{
				ImGui::TextWrapped("Requested by %s  •  %s", nowRequester.c_str(), lenStr.c_str());
			}
			else if (!nowRequester.empty())
			{
				ImGui::TextWrapped("Requested by %s", nowRequester.c_str());
			}
			else
			{
				ImGui::TextUnformatted(lenStr.c_str());
			}

			ImGui::PopStyleColor();
			ImGui::PopFont();
		}
	}
	else
	{
		ImGui::PushFont(TwitchBot::headerFont);
		ImGui::TextDisabled("In Menus / Idle");
		ImGui::PopFont();
	}
	ImGui::EndGroup();

	ImGui::Spacing();

	float footerHeight = 36.0f * dpiScale;
	ImGui::BeginChild("QueueListScroll", ImVec2(0, -footerHeight), false);
	if (Config::data.queue.queueVisible)
	{
		int64_t totalMs = 0;
		int unknownCount = 0;
		for (const auto& song : queueSnapshot)
		{
			if (song.lengthMs > 0) { totalMs += song.lengthMs; }
			else { unknownCount++; }
		}

		ImGui::PushFont(TwitchBot::boldFont);
		ImGui::Text("Song Queue (%zu)", queueSnapshot.size());
		ImGui::PopFont();

		std::string totalText = (totalMs > 0)
			? ("Total: " + Formatting::FormatDuration(totalMs) + (unknownCount > 0 ? "+" : ""))
			: "";

		float rightOffsetPx = 0.0f;
		constexpr float popBtnSize = 24.0f;
		const float scaledPopBtn = popBtnSize * dpiScale;
		if (!Config::data.window.detachQueueWindow)
		{
			rightOffsetPx += scaledPopBtn;
		}
		if (!totalText.empty())
		{
			rightOffsetPx += ImGui::CalcTextSize(totalText.c_str()).x + (rightOffsetPx > 0.0f ? 8.0f * dpiScale : 0.0f);
		}

		if (rightOffsetPx > 0.0f)
		{
			ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - rightOffsetPx);

			if (!totalText.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
				ImGui::TextUnformatted(totalText.c_str());
				ImGui::PopStyleColor();
			}

			if (!Config::data.window.detachQueueWindow)
			{
				if (!totalText.empty()) { ImGui::SameLine(0.0f, 8.0f * dpiScale); }

				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.14f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1.0f, 1.0f, 1.0f, 0.22f));
				ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));

				if (ImGui::Button("\xE2\x86\x97##PopOutQueue", ImVec2(scaledPopBtn, scaledPopBtn)))
				{
					Config::data.window.detachQueueWindow = true;
					Config::Save();
				}
				if (ImGui::IsItemHovered())
				{
					ImGui::PushFont(TwitchBot::headerFont);
					ImGui::SetTooltip("Pop out Song Queue");
					ImGui::PopFont();
				}

				ImGui::PopStyleVar();
				ImGui::PopStyleColor(3);
			}
		}

		ImGui::Separator();

		ImGui::PushFont(TwitchBot::headerFont);
		if (queueSnapshot.empty())
		{
			ImGui::TextDisabled("Queue is empty.\nType !sr <Artist - Song> in chat!");
		}
		else
		{
			int eraseIndex = -1;
			for (size_t i = 0; i < queueSnapshot.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				if (ImGui::SmallButton("X"))
				{
					eraseIndex = static_cast<int>(i);
				}

				ImGui::SameLine();

				const SongRequest& song = queueSnapshot[i];
				std::string lenStr = Formatting::FormatDuration(song.lengthMs);

				ImGui::PushFont(TwitchBot::font);
				if (!lenStr.empty())
				{
					ImGui::TextWrapped("%zu. %s  [%s]", i + 1, song.request.c_str(), lenStr.c_str());
				}
				else
				{
					ImGui::TextWrapped("%zu. %s", i + 1, song.request.c_str());
				}
				ImGui::PopFont();

				ImGui::PushFont(TwitchBot::headerFont);
				ImGui::PushStyleColor(ImGuiCol_Text, t.textMuted);
				ImGui::Text("   Requested by %s", song.requester.c_str());
				ImGui::PopStyleColor();
				ImGui::PopFont();

				ImGui::PopID();
			}

			if (eraseIndex >= 0)
			{
				bool erased = false;
				{
					std::lock_guard<std::mutex> lock(mtx);
					if (static_cast<size_t>(eraseIndex) < songQueue.size())
					{
						songQueue.erase(songQueue.begin() + eraseIndex);
						erased = true;
					}
				}
				if (erased)
				{
					BroadcastQueue();
					SaveToConfig();
				}
			}
		}
		ImGui::PopFont();
	}

	ImGui::EndChild();

	ImGui::PushFont(TwitchBot::font);
	ImGui::PushStyleColor(ImGuiCol_Button, t.closeActive);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.closeHovered);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.closeActive);
	if (ImGui::Button("Clear Queue", ImVec2(-1, 30 * dpiScale)))
	{
		{
			std::lock_guard<std::mutex> lock(mtx);
			songQueue.clear();
		}

		BroadcastQueue();
		SaveToConfig();
	}

	ImGui::PopStyleColor(3);
	ImGui::PopFont();

	ImGui::EndChild();
}

