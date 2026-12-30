#include "ui/Theme.hpp"

#include "features/SongQueue.hpp"
#include "media/BackgroundPattern.hpp"
#include "ui/Window.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <string>
void Theme::RenderEditor()
{
	if (!draftLoaded) { SyncDraftFromActive(); }

	ImGui::SetNextItemWidth(210.0f);
	if (ImGui::InputText("##ThemeName", nameBuf, sizeof(nameBuf)))
	{
		draftTheme.name = nameBuf;
	}

	ImGui::SameLine();
	if (ImGui::Button("Save"))
	{
		if (draftTheme.name.empty()) { draftTheme.name = "Custom Theme"; }
		if (SaveTheme(draftTheme)) { editorStatus = "Saved \"" + draftTheme.name + "\""; }
		else { editorStatus = "Failed to save theme."; }
	}

	ImGui::SameLine();
	if (ImGui::Button("Save As Copy"))
	{
		draftTheme.isBuiltIn = false;
		draftTheme.filePath.clear();
		draftTheme.name += " Copy";
		snprintf(nameBuf, sizeof(nameBuf), "%s", draftTheme.name.c_str());
		if (SaveTheme(draftTheme)) { editorStatus = "Created \"" + draftTheme.name + "\""; }
	}

	ImGui::SameLine();
	if (ImGui::Button("Revert"))
	{
		previewActive = false;
		ApplyToImGui();
		SyncDraftFromActive();
		editorStatus = "Reverted unsaved changes.";
	}

	bool requestDelete = false;
	std::string deleteTargetName;

	const ThemeData& savedActive = themes[activeIndex];
	if (!savedActive.isBuiltIn && !savedActive.filePath.empty())
	{
		ImGui::SameLine();
		ImGui::PushStyleColor(ImGuiCol_Button, draftTheme.closeActive);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, draftTheme.closeHovered);
		if (ImGui::Button("Delete"))
		{
			requestDelete = true;
			deleteTargetName = savedActive.name;
		}
		ImGui::PopStyleColor(2);
	}

	if (requestDelete)
	{
		if (DeleteTheme(deleteTargetName))
		{
			editorStatus = "Theme deleted.";
		}
	}

	if (ImGui::Button("Export..."))
	{
		std::string stem = Slugify(draftTheme.name.empty() ? "custom_theme" : draftTheme.name);
		if (auto dst = Window::PickThemeExportFile(stem))
		{
			std::string err;
			if (ExportTheme(draftTheme, *dst, err))
			{
				editorStatus = "Exported \"" + draftTheme.name + "\"";
			}
			else
			{
				editorStatus = err;
			}
		}
	}

	ImGui::SameLine();
	if (ImGui::Button("Import..."))
	{
		if (auto src = Window::PickThemeImportFile())
		{
			std::string err;
			if (ImportTheme(*src, err))
			{
				editorStatus = "Imported \"" + themes[activeIndex].name + "\"";
			}
			else
			{
				editorStatus = err;
			}
		}
	}

	if (!editorStatus.empty())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, draftTheme.textMuted);
		ImGui::TextUnformatted(editorStatus.c_str());
		ImGui::PopStyleColor();
	}

	ImGui::Separator();

	bool changed = false;
	constexpr ImGuiColorEditFlags pickerFlags =
		ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_AlphaBar;

	auto colorRow = [&](const char* label, ImVec4& col, bool editAlpha = true) {
		ImGuiColorEditFlags f = editAlpha ? pickerFlags : (ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
		if (ImGui::ColorEdit4(label, &col.x, f)) { changed = true; }
	};

	auto cardRow = [&](const char* id, const char* sampleHeader, const char* sampleBody, CardColors& card) {
		ImGui::PushID(id);

		const float dpiScale = ImGui::GetWindowViewport()->DpiScale;
		ImDrawList* dl = ImGui::GetWindowDrawList();
		ImVec2 pMin = ImGui::GetCursorScreenPos();
		float previewW = 290.0f * dpiScale;
		float previewH = 44.0f * dpiScale;
		ImVec2 pMax(pMin.x + previewW, pMin.y + previewH);

		dl->AddRectFilled(pMin, pMax, ImGui::ColorConvertFloat4ToU32(card.background), 3.0f);
		if (card.accent.w > 0.0f)
		{
			dl->AddRectFilled(pMin, ImVec2(pMin.x + 3.0f * dpiScale, pMax.y), ImGui::ColorConvertFloat4ToU32(card.accent));
		}
		dl->AddText(ImVec2(pMin.x + 10.0f * dpiScale, pMin.y + 4.0f * dpiScale),
			ImGui::ColorConvertFloat4ToU32(card.header), sampleHeader);
		dl->AddText(ImVec2(pMin.x + 10.0f * dpiScale, pMin.y + 22.0f * dpiScale),
			ImGui::ColorConvertFloat4ToU32(draftTheme.text), sampleBody);

		ImGui::Dummy(ImVec2(previewW, previewH));

		ImGui::SameLine(0.0f, 12.0f * dpiScale);
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10.0f * dpiScale);
		if (ImGui::ColorEdit4("Header", &card.header.x, pickerFlags)) { changed = true; }
		ImGui::SameLine(0.0f, 10.0f * dpiScale);
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10.0f * dpiScale);
		if (ImGui::ColorEdit4("Bg", &card.background.x, pickerFlags)) { changed = true; }
		ImGui::SameLine(0.0f, 10.0f * dpiScale);
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10.0f * dpiScale);
		if (ImGui::ColorEdit4("Bar", &card.accent.x, pickerFlags)) { changed = true; }

		ImGui::PopID();
	};

	ImGui::BeginChild("ThemeEditorScroll", ImVec2(-1, -1), false);

	if (ImGui::CollapsingHeader("Window & Chrome", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (ImGui::BeginTable("ChromeColors", 2, ImGuiTableFlags_SizingStretchSame))
		{
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			colorRow("Window Background", draftTheme.windowBg, false);
			colorRow("Popup Background", draftTheme.popupBg);
			colorRow("Title Bar", draftTheme.titleBar);
			colorRow("Title Bar Text", draftTheme.titleBarText);

						colorRow("Primary Text", draftTheme.text);
			colorRow("Muted Text", draftTheme.textMuted);
			colorRow("Deleted Text", draftTheme.textDeleted);
			colorRow("Border", draftTheme.border);

			ImGui::TableSetColumnIndex(1);
			colorRow("Accent", draftTheme.accent);
			colorRow("Accent Hovered", draftTheme.accentHovered);
			colorRow("Accent Active", draftTheme.accentActive);
			changed |= ImGui::Checkbox("Auto Accent Text", &draftTheme.autoAccentText);
			if (!draftTheme.autoAccentText)
			{
				colorRow("Accent Text", draftTheme.accentText, false);
			}
			colorRow("Surface", draftTheme.surface);
			colorRow("Surface Hovered", draftTheme.surfaceHovered);
			colorRow("Close Hovered", draftTheme.closeHovered);
			colorRow("Close Active", draftTheme.closeActive);
			colorRow("Hype Train Bar", draftTheme.hypeTrainBar);

			ImGui::EndTable();
		}
	}

	ImGui::Spacing();

	if (ImGui::CollapsingHeader("Chat & Event Cards", ImGuiTreeNodeFlags_DefaultOpen))
	{
		cardRow("mention", "Mention / Reply", "Hey streamer, great run!", draftTheme.mention);
		cardRow("highlighted", "Highlighted Message", "Check out this highlight!", draftTheme.highlighted);
		cardRow("firstChat", "First Time Chatter", "Hi everyone, love the drums!", draftTheme.firstChat);
		cardRow("raider", "Raider From Channel", "Raid hype!", draftTheme.raider);
		cardRow("returning", "Returning Chatter", "Good to be back!", draftTheme.returning);
		cardRow("follow", "New Follow", "Viewer followed the channel!", draftTheme.follow);
		cardRow("sub", "New Sub / Resub", "Subscribed with Tier 1!", draftTheme.sub);
		cardRow("gift", "Gift Sub", "Gifted 5 Tier 1 subs!", draftTheme.gift);
		cardRow("bits", "Bits Cheer", "Cheered 500 bits!", draftTheme.bits);
		cardRow("raid", "Incoming Raid", "Raiding with a party of 42!", draftTheme.raid);
		cardRow("redemption", "Channel Points", "Redeemed: Hydrate", draftTheme.redemption);
		cardRow("shoutout", "Shoutout", "Shoutout to Friend!", draftTheme.shoutout);
		cardRow("hypeTrain", "Hype Train", "A hype train has just started!", draftTheme.hypeTrain);
		cardRow("earlyBird1st", "EARLY BIRD (1st)", "1st early bird to the stream!", draftTheme.earlyBird1st);
		cardRow("earlyBird2nd", "EARLY BIRD (2nd)", "2nd early bird to the stream!", draftTheme.earlyBird2nd);
		cardRow("earlyBird3rd", "EARLY BIRD (3rd)", "3rd early bird to the stream!", draftTheme.earlyBird3rd);
	}

	ImGui::Spacing();

	if (ImGui::CollapsingHeader("Background Pattern", ImGuiTreeNodeFlags_DefaultOpen))
	{
		BackgroundPatternConfig& bp = draftTheme.bgPattern;

		if (ID3D11ShaderResourceView* preview = BackgroundPattern::GetPreviewSrv(bp.imageFile))
		{
			ImGui::Image((void*)preview, ImVec2(48.0f, 48.0f));
			ImGui::SameLine();
		}

		ImGui::BeginGroup();
		if (ImGui::Button("Choose Pattern Image..."))
		{
			if (auto picked = Window::PickImageFile())
			{
				std::string imported = BackgroundPattern::ImportImage(*picked, draftTheme.name);
				if (!imported.empty())
				{
					bp.imageFile = std::move(imported);
					bp.enabled = true;
					changed = true;
				}
			}
		}

		if (!bp.imageFile.empty())
		{
			ImGui::SameLine();
			if (ImGui::Button("Clear Image"))
			{
				bp.imageFile.clear();
				bp.enabled = false;
				changed = true;
			}
		}
		ImGui::EndGroup();

		if (!bp.imageFile.empty())
		{
			changed |= ImGui::Checkbox("Enable Background Pattern", &bp.enabled);

			if (bp.enabled)
			{
				ImGui::SetNextItemWidth(220.0f);
				changed |= ImGui::SliderFloat("Icon Size", &bp.iconSize, 16.0f, 160.0f, "%.0f px");

				ImGui::SetNextItemWidth(220.0f);
				changed |= ImGui::SliderFloat("Spacing", &bp.spacing, 0.0f, 200.0f, "%.0f px");

				float opacityPct = bp.opacity * 100.0f;
				ImGui::SetNextItemWidth(220.0f);
				if (ImGui::SliderFloat("Pattern Opacity", &opacityPct, 0.0f, 100.0f, "%.0f%%"))
				{
					bp.opacity = std::clamp(opacityPct / 100.0f, 0.0f, 1.0f);
					changed = true;
				}

				changed |= ImGui::Checkbox("Random Rotation", &bp.randomRotation);
				if (!bp.randomRotation)
				{
					ImGui::SetNextItemWidth(220.0f);
					changed |= ImGui::SliderFloat("Rotation", &bp.rotationDeg, -180.0f, 180.0f, "%.0f deg");
				}

				changed |= ImGui::Checkbox("Random Placement", &bp.randomPlacement);
				if (bp.randomPlacement)
				{
					ImGui::SetNextItemWidth(220.0f);
					changed |= ImGui::SliderFloat("Scatter Amount", &bp.jitter, 0.0f, 1.0f, "%.2f");
				}
				else
				{
					changed |= ImGui::Checkbox("Stagger Rows", &bp.staggerRows);
				}

				if (bp.randomPlacement || bp.randomRotation)
				{
					if (ImGui::Button("Reroll Random Layout"))
					{
						bp.seed = static_cast<uint32_t>(ImGui::GetFrameCount()) ^ (bp.seed * 1664525u + 1013904223u);
						changed = true;
					}
				}
			}
		}
	}

	ImGui::EndChild();

	if (changed)
	{
		previewActive = true;
		ApplyToImGui();
	}
}

