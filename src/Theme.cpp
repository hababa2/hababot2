#include "Theme.hpp"

#include "Config.hpp"
#include "Paths.hpp"
#include "SongQueue.hpp"
#include "BackgroundPattern.hpp"
#include "Window.hpp"

#include <filesystem>
#include <fstream>
#include <charconv>

std::vector<ThemeData> Theme::themes;
size_t Theme::activeIndex = 0;

bool Theme::previewActive = false;
bool Theme::draftLoaded = false;
ThemeData Theme::draftTheme{};
char Theme::nameBuf[64]{};
std::string Theme::editorStatus;

namespace
{
	std::string Base64Encode(const std::vector<uint8_t>& data)
	{
		static constexpr char Table[] =
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

		std::string out;
		out.reserve(((data.size() + 2) / 3) * 4);

		size_t i = 0;
		while (i + 2 < data.size())
		{
			uint32_t v = (static_cast<uint32_t>(data[i]) << 16)
				| (static_cast<uint32_t>(data[i + 1]) << 8)
				| static_cast<uint32_t>(data[i + 2]);
			out.push_back(Table[(v >> 18) & 0x3F]);
			out.push_back(Table[(v >> 12) & 0x3F]);
			out.push_back(Table[(v >> 6) & 0x3F]);
			out.push_back(Table[v & 0x3F]);
			i += 3;
		}

		if (i < data.size())
		{
			uint32_t v = static_cast<uint32_t>(data[i]) << 16;
			if (i + 1 < data.size()) { v |= static_cast<uint32_t>(data[i + 1]) << 8; }
			out.push_back(Table[(v >> 18) & 0x3F]);
			out.push_back(Table[(v >> 12) & 0x3F]);
			out.push_back((i + 1 < data.size()) ? Table[(v >> 6) & 0x3F] : '=');
			out.push_back('=');
		}
		return out;
	}

	bool Base64Decode(std::string_view input, std::vector<uint8_t>& out)
	{
		static constexpr int8_t Dec[256] = {
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
			52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
			-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
			15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
			-1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
			41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
		};

		out.clear();
		out.reserve((input.size() / 4) * 3);

		int val = 0;
		int valb = -8;
		for (unsigned char c : input)
		{
			if (c == '=' || std::isspace(c)) { continue; }
			int8_t d = Dec[c];
			if (d == -1) { return false; }
			val = (val << 6) + d;
			valb += 6;
			if (valb >= 0)
			{
				out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
				valb -= 8;
			}
		}
		return !out.empty();
	}

	std::string SanitizeImageExt(std::string_view rawExt)
	{
		std::string ext;
		for (unsigned char c : rawExt)
		{
			if (std::isalnum(c)) { ext.push_back(static_cast<char>(std::tolower(c))); }
		}
		if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "bmp" || ext == "gif" || ext == "img")
		{
			return "." + ext;
		}
		return ".png";
	}
}

void Theme::Initialize(const std::string& activeThemeName)
{
	ReloadThemes();
	if (!SetActive(activeThemeName))
	{
		activeIndex = 0;
		ApplyToImGui();
	}
}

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

void Theme::ReloadThemes()
{
	std::string prevName = themes.empty() ? "" : themes[activeIndex].name;
	themes.clear();
	RegisterBuiltInThemes();
	LoadCustomThemesFromDisk();

	if (!prevName.empty() && SetActive(prevName)) { return; }
	activeIndex = 0;
	ApplyToImGui();
}

void Theme::RegisterBuiltInThemes()
{
	ThemeData wisteria{};
	wisteria.isBuiltIn = true;
	themes.push_back(std::move(wisteria));

	ThemeData slate{};
	slate.name = "Midnight Slate";
	slate.isBuiltIn = true;
	slate.windowBg = { 0.07f, 0.08f, 0.10f, 0.85f };
	slate.popupBg = { 0.09f, 0.10f, 0.13f, 0.96f };
	slate.titleBar = { 0.16f, 0.20f, 0.27f, 1.00f };
	slate.titleBarText = { 0.92f, 0.95f, 1.00f, 1.00f };
	slate.accent = { 0.22f, 0.74f, 0.97f, 1.00f };
	slate.accentHovered = { 0.35f, 0.82f, 1.00f, 1.00f };
	slate.accentActive = { 0.14f, 0.60f, 0.85f, 1.00f };
	themes.push_back(std::move(slate));

	ThemeData crimson{};
	crimson.name = "Crimson Dark";
	crimson.isBuiltIn = true;
	crimson.windowBg = { 0.08f, 0.07f, 0.08f, 0.85f };
	crimson.popupBg = { 0.11f, 0.09f, 0.10f, 0.96f };
	crimson.titleBar = { 0.55f, 0.14f, 0.18f, 1.00f };
	crimson.titleBarText = { 0.98f, 0.94f, 0.94f, 1.00f };
	crimson.accent = { 0.82f, 0.22f, 0.28f, 1.00f };
	crimson.accentHovered = { 0.92f, 0.32f, 0.38f, 1.00f };
	crimson.accentActive = { 0.68f, 0.16f, 0.22f, 1.00f };
	themes.push_back(std::move(crimson));
}

void Theme::LoadCustomThemesFromDisk()
{
	static const std::filesystem::path themesDir = Paths::ThemesDir();

	std::error_code ec;
	if (!std::filesystem::exists(themesDir, ec)) { return; }

	for (const auto& entry : std::filesystem::directory_iterator(themesDir, ec))
	{
		if (!entry.is_regular_file() || entry.path().extension() != ".json") { continue; }

		std::ifstream in(entry.path());
		if (!in.is_open()) { continue; }

		json j = json::parse(in, nullptr, false);
		if (j.is_discarded() || !j.is_object()) { continue; }

		ThemeData t{};
		DeserializeTheme(j, entry.path(), t);

		auto it = std::find_if(themes.begin(), themes.end(),
			[&](const ThemeData& existing) { return existing.name == t.name; });
		if (it != themes.end()) { *it = std::move(t); }
		else { themes.push_back(std::move(t)); }
	}
}

bool Theme::SetActive(const std::string& themeName)
{
	for (size_t i = 0; i < themes.size(); ++i)
	{
		if (themes[i].name == themeName)
		{
			activeIndex = i;
			previewActive = false;
			draftLoaded = false;
			ApplyToImGui();
			return true;
		}
	}
	return false;
}

void Theme::ApplyToImGui()
{
	if (themes.empty() || ImGui::GetCurrentContext() == nullptr) { return; }

	const ThemeData& t = Current();
	ImGuiStyle& style = ImGui::GetStyle();
	ImVec4* colors = style.Colors;

	style.WindowRounding = 0.0f;
	style.FrameRounding = 4.0f;
	style.PopupRounding = 6.0f;
	style.GrabRounding = 4.0f;
	style.TabRounding = 4.0f;

	const ImVec4 readableAccent = EnsureReadableBg(t.accent, t.surface, t.text);
	const ImVec4 readableHovered = EnsureReadableBg(t.accentHovered, t.surface, t.text);
	const ImVec4 readableActive = EnsureReadableBg(t.accentActive, t.surface, t.text);

	colors[ImGuiCol_Text] = t.text;
	colors[ImGuiCol_TextDisabled] = t.textMuted;
	colors[ImGuiCol_WindowBg] = t.windowBg;
	colors[ImGuiCol_WindowBg].w = std::clamp(Config::data.window.backgroundOpacity, 0.0f, 1.0f);
	colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
	colors[ImGuiCol_PopupBg] = t.popupBg;
	colors[ImGuiCol_Border] = t.border;
	colors[ImGuiCol_TitleBg] = t.titleBar;
	colors[ImGuiCol_TitleBgActive] = t.titleBar;
	colors[ImGuiCol_TitleBgCollapsed] = t.titleBar;
	colors[ImGuiCol_FrameBg] = t.surface;
	colors[ImGuiCol_FrameBgHovered] = t.surfaceHovered;
	colors[ImGuiCol_FrameBgActive] = readableActive;
	colors[ImGuiCol_Button] = t.surface;
	colors[ImGuiCol_ButtonHovered] = readableHovered;
	colors[ImGuiCol_ButtonActive] = readableActive;
	colors[ImGuiCol_CheckMark] = t.accent;
	colors[ImGuiCol_SliderGrab] = t.accent;
	colors[ImGuiCol_SliderGrabActive] = t.accentHovered;
	colors[ImGuiCol_Header] = t.surface;
	colors[ImGuiCol_HeaderHovered] = readableHovered;
	colors[ImGuiCol_HeaderActive] = readableActive;
	colors[ImGuiCol_Separator] = t.border;
	colors[ImGuiCol_SeparatorHovered] = t.accentHovered;
	colors[ImGuiCol_SeparatorActive] = t.accent;
	colors[ImGuiCol_Tab] = t.surface;
	colors[ImGuiCol_TabHovered] = readableHovered;
	colors[ImGuiCol_TabSelected] = readableAccent;
	colors[ImGuiCol_PlotHistogram] = t.hypeTrainBar;
	colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
	colors[ImGuiCol_ScrollbarGrab] = t.surface;
	colors[ImGuiCol_ScrollbarGrabHovered] = t.surfaceHovered;
	colors[ImGuiCol_ScrollbarGrabActive] = t.accent;
	colors[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
	colors[ImGuiCol_ResizeGripHovered] = ImVec4(0, 0, 0, 0);
	colors[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
}

void Theme::EndPreview()
{
	if (previewActive)
	{
		previewActive = false;
		ApplyToImGui();
	}

	draftLoaded = false;
	editorStatus.clear();
}

bool Theme::SaveTheme(const ThemeData& t)
{
	std::filesystem::path dir = Paths::ThemesDir();
	std::error_code ec;
	std::filesystem::create_directories(dir, ec);

	std::filesystem::path targetPath = (!t.isBuiltIn && !t.filePath.empty())
		? t.filePath
		: (dir / (Slugify(t.name) + ".json"));

	json j = SerializeTheme(t);

	std::ofstream out(targetPath, std::ios::trunc);
	if (!out.is_open()) { return false; }
	out << j.dump(2);
	out.close();

	previewActive = false;
	ReloadThemes();
	SetActive(t.name);
	Config::data.themeName = t.name;
	Config::Save();
	SyncDraftFromActive();
	SongQueue::BroadcastTheme();
	return true;
}

bool Theme::DeleteTheme(const std::string& themeName)
{
	auto it = std::find_if(themes.begin(), themes.end(),
		[&](const ThemeData& t) { return t.name == themeName; });
	if (it == themes.end() || it->isBuiltIn || it->filePath.empty()) { return false; }

	std::error_code ec;
	std::filesystem::remove(it->filePath, ec);
	if (ec) { return false; }

	previewActive = false;
	ReloadThemes();
	if (!SetActive(Config::data.themeName))
	{
		activeIndex = 0;
		ApplyToImGui();
	}
	Config::data.themeName = themes[activeIndex].name;
	Config::Save();
	SyncDraftFromActive();
	SongQueue::BroadcastTheme();
	return true;
}

json Theme::SerializeTheme(const ThemeData& t)
{
	json j;
	j["name"] = t.name;
	j["ui"] = {
		{ "windowBg",       ToHexColor(t.windowBg) },
		{ "popupBg",        ToHexColor(t.popupBg) },
		{ "titleBar",       ToHexColor(t.titleBar) },
		{ "titleBarText",   ToHexColor(t.titleBarText) },
		{ "text",           ToHexColor(t.text) },
		{ "textMuted",      ToHexColor(t.textMuted) },
		{ "textDeleted",    ToHexColor(t.textDeleted) },
		{ "accent",         ToHexColor(t.accent) },
		{ "accentHovered",  ToHexColor(t.accentHovered) },
		{ "accentActive",   ToHexColor(t.accentActive) },
		{ "autoAccentText", t.autoAccentText },
		{ "accentText",     ToHexColor(t.accentText) },
		{ "surface",        ToHexColor(t.surface) },
		{ "surfaceHovered", ToHexColor(t.surfaceHovered) },
		{ "border",         ToHexColor(t.border) },
		{ "closeHovered",   ToHexColor(t.closeHovered) },
		{ "closeActive",    ToHexColor(t.closeActive) },
		{ "hypeTrainBar",   ToHexColor(t.hypeTrainBar) }
	};

	j["cards"] = {
		{ "mention",      CardToJson(t.mention) },
		{ "highlighted",  CardToJson(t.highlighted) },
		{ "firstChat",    CardToJson(t.firstChat) },
		{ "raider",       CardToJson(t.raider) },
		{ "returning",    CardToJson(t.returning) },
		{ "follow",       CardToJson(t.follow) },
		{ "sub",          CardToJson(t.sub) },
		{ "gift",         CardToJson(t.gift) },
		{ "bits",         CardToJson(t.bits) },
		{ "raid",         CardToJson(t.raid) },
		{ "redemption",   CardToJson(t.redemption) },
		{ "shoutout",     CardToJson(t.shoutout) },
		{ "hypeTrain",    CardToJson(t.hypeTrain) },
		{ "earlyBird1st", CardToJson(t.earlyBird1st) },
		{ "earlyBird2nd", CardToJson(t.earlyBird2nd) },
		{ "earlyBird3rd", CardToJson(t.earlyBird3rd) }
	};

	j["background_pattern"] = {
		{ "enabled",         t.bgPattern.enabled },
		{ "imageFile",       t.bgPattern.imageFile },
		{ "iconSize",        t.bgPattern.iconSize },
		{ "spacing",         t.bgPattern.spacing },
		{ "opacity",         t.bgPattern.opacity },
		{ "rotationDeg",     t.bgPattern.rotationDeg },
		{ "staggerRows",     t.bgPattern.staggerRows },
		{ "randomRotation",  t.bgPattern.randomRotation },
		{ "randomPlacement", t.bgPattern.randomPlacement },
		{ "jitter",          t.bgPattern.jitter },
		{ "seed",            t.bgPattern.seed }
	};

	return std::move(j);
}

void Theme::DeserializeTheme(const json& j, const std::filesystem::path& path, ThemeData& out)
{
	out.name = j.value("name", path.stem().string());
	out.isBuiltIn = false;
	out.filePath = path;

	if (j.contains("ui") && j["ui"].is_object())
	{
		const json& ui = j["ui"];
		ReadColor(ui, "windowBg", out.windowBg);
		ReadColor(ui, "popupBg", out.popupBg);
		ReadColor(ui, "titleBar", out.titleBar);
		ReadColor(ui, "titleBarText", out.titleBarText);
		ReadColor(ui, "text", out.text);
		ReadColor(ui, "textMuted", out.textMuted);
		ReadColor(ui, "textDeleted", out.textDeleted);
		ReadColor(ui, "accent", out.accent);
		ReadColor(ui, "accentHovered", out.accentHovered);
		ReadColor(ui, "accentActive", out.accentActive);
		out.autoAccentText = ui.value("autoAccentText", true);
		ReadColor(ui, "accentText", out.accentText);
		ReadColor(ui, "surface", out.surface);
		ReadColor(ui, "surfaceHovered", out.surfaceHovered);
		ReadColor(ui, "border", out.border);
		ReadColor(ui, "closeHovered", out.closeHovered);
		ReadColor(ui, "closeActive", out.closeActive);
		ReadColor(ui, "hypeTrainBar", out.hypeTrainBar);
	}

	if (j.contains("cards") && j["cards"].is_object())
	{
		const json& c = j["cards"];
		ReadCard(c, "mention", out.mention);
		ReadCard(c, "highlighted", out.highlighted);
		ReadCard(c, "firstChat", out.firstChat);
		ReadCard(c, "raider", out.raider);
		ReadCard(c, "returning", out.returning);
		ReadCard(c, "follow", out.follow);
		ReadCard(c, "sub", out.sub);
		ReadCard(c, "gift", out.gift);
		ReadCard(c, "bits", out.bits);
		ReadCard(c, "raid", out.raid);
		ReadCard(c, "redemption", out.redemption);
		ReadCard(c, "shoutout", out.shoutout);
		ReadCard(c, "hypeTrain", out.hypeTrain);
		ReadCard(c, "earlyBird1st", out.earlyBird1st);
		ReadCard(c, "earlyBird2nd", out.earlyBird2nd);
		ReadCard(c, "earlyBird3rd", out.earlyBird3rd);
	}

	if (j.contains("background_pattern") && j["background_pattern"].is_object())
	{
		const auto& bp = j["background_pattern"];
		out.bgPattern.enabled = bp.value("enabled", false);
		out.bgPattern.imageFile = bp.value("imageFile", "");
		out.bgPattern.iconSize = std::clamp(bp.value("iconSize", 48.0f), 16.0f, 256.0f);
		out.bgPattern.spacing = std::clamp(bp.value("spacing", 44.0f), 0.0f, 300.0f);
		out.bgPattern.opacity = std::clamp(bp.value("opacity", 0.12f), 0.0f, 1.0f);
		out.bgPattern.rotationDeg = std::clamp(bp.value("rotationDeg", 0.0f), -180.0f, 180.0f);
		out.bgPattern.staggerRows = bp.value("staggerRows", true);
		out.bgPattern.randomRotation = bp.value("randomRotation", false);
		out.bgPattern.randomPlacement = bp.value("randomPlacement", false);
		out.bgPattern.jitter = std::clamp(bp.value("jitter", 0.65f), 0.0f, 1.0f);
		out.bgPattern.seed = bp.value("seed", 1337u);
	}
}

bool Theme::ExportTheme(const ThemeData& t, const std::filesystem::path& outPath, std::string& outError)
{
	json j = SerializeTheme(t);

	if (!t.bgPattern.imageFile.empty())
	{
		std::filesystem::path imgPath = BackgroundPattern::PatternsDir() / t.bgPattern.imageFile;
		std::error_code ec;
		if (std::filesystem::exists(imgPath, ec))
		{
			std::ifstream imgIn(imgPath, std::ios::binary | std::ios::ate);
			if (imgIn.is_open())
			{
				std::streamsize size = imgIn.tellg();
				constexpr std::streamsize MaxPatternBytes = 8 * 1024 * 1024;
				if (size > 0 && size <= MaxPatternBytes)
				{
					std::vector<uint8_t> bytes(static_cast<size_t>(size));
					imgIn.seekg(0, std::ios::beg);
					if (imgIn.read(reinterpret_cast<char*>(bytes.data()), size))
					{
						j["background_pattern"]["imageData"] = Base64Encode(bytes);
						j["background_pattern"]["imageExt"] = SanitizeImageExt(imgPath.extension().string());
					}
				}
			}
		}
	}

	std::ofstream out(outPath, std::ios::trunc);
	if (!out.is_open())
	{
		outError = "Could not write to export file.";
		return false;
	}

	out << j.dump(2);
	return out.good();
}

bool Theme::ImportTheme(const std::filesystem::path& inPath, std::string& outError)
{
	std::ifstream in(inPath);
	if (!in.is_open())
	{
		outError = "Could not open theme file.";
		return false;
	}

	json j = json::parse(in, nullptr, false);
	if (j.is_discarded() || !j.is_object() || (!j.contains("ui") && !j.contains("cards")))
	{
		outError = "File is not a valid Hababot2 theme.";
		return false;
	}

	ThemeData imported{};
	DeserializeTheme(j, inPath, imported);

	if (imported.name.empty()) { imported.name = "Imported Theme"; }
	imported.isBuiltIn = false;
	imported.filePath.clear();

	for (const ThemeData& existing : themes)
	{
		if (existing.isBuiltIn && existing.name == imported.name)
		{
			imported.name += " (Imported)";
			break;
		}
	}

	if (j.contains("background_pattern") && j["background_pattern"].is_object())
	{
		const json& bp = j["background_pattern"];
		if (bp.contains("imageData") && bp["imageData"].is_string())
		{
			const std::string& b64 = bp["imageData"].get_ref<const std::string&>();
			std::vector<uint8_t> bytes;
			if (!b64.empty() && Base64Decode(b64, bytes))
			{
				std::string rawExt = bp.value("imageExt",
					std::filesystem::path(imported.bgPattern.imageFile).extension().string());
				std::string ext = SanitizeImageExt(rawExt);

				std::string filename = Slugify(imported.name) + "_" + std::to_string(GetTickCount64()) + ext;
				std::filesystem::path dst = BackgroundPattern::PatternsDir() / filename;

				std::ofstream imgOut(dst, std::ios::binary | std::ios::trunc);
				if (imgOut.is_open() && imgOut.write(reinterpret_cast<const char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size())))
				{
					imported.bgPattern.imageFile = std::move(filename);
				}
				else
				{
					imported.bgPattern.imageFile.clear();
					imported.bgPattern.enabled = false;
				}
			}
		}
		else if (!imported.bgPattern.imageFile.empty())
		{
			imported.bgPattern.imageFile =
				std::filesystem::path(imported.bgPattern.imageFile).filename().string();
		}
	}

	if (!SaveTheme(imported))
	{
		outError = "Failed to save imported theme.";
		return false;
	}

	return true;
}

const ThemeData& Theme::Current()
{
	return previewActive ? draftTheme : themes[activeIndex];
}

const CardColors* Theme::GetCardColors(ChatCardType type)
{
	const ThemeData& t = Current();
	switch (type)
	{
	case ChatCardType::Mention:      return &t.mention;
	case ChatCardType::Highlighted:  return &t.highlighted;
	case ChatCardType::FirstChat:    return &t.firstChat;
	case ChatCardType::Raider:       return &t.raider;
	case ChatCardType::Returning:    return &t.returning;
	case ChatCardType::Follow:       return &t.follow;
	case ChatCardType::Sub:          return &t.sub;
	case ChatCardType::Gift:         return &t.gift;
	case ChatCardType::Bits:         return &t.bits;
	case ChatCardType::Raid:         return &t.raid;
	case ChatCardType::Redemption:   return &t.redemption;
	case ChatCardType::Shoutout:     return &t.shoutout;
	case ChatCardType::HypeTrain:    return &t.hypeTrain;
	case ChatCardType::EarlyBird1st: return &t.earlyBird1st;
	case ChatCardType::EarlyBird2nd: return &t.earlyBird2nd;
	case ChatCardType::EarlyBird3rd: return &t.earlyBird3rd;
	default:                         return nullptr;
	}
}

const std::vector<ThemeData>& Theme::GetAll()
{
	return themes;
}

float Theme::RelativeLuminance(const ImVec4& c)
{
	auto linearize = [](float v) {
		v = std::clamp(v, 0.0f, 1.0f);
		return (v <= 0.03928f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
	};
	return 0.2126f * linearize(c.x) + 0.7152f * linearize(c.y) + 0.0722f * linearize(c.z);
}

float Theme::ContrastRatio(const ImVec4& a, const ImVec4& b)
{
	float l1 = RelativeLuminance(a);
	float l2 = RelativeLuminance(b);
	if (l1 < l2) { std::swap(l1, l2); }
	return (l1 + 0.05f) / (l2 + 0.05f);
}

ImVec4 Theme::ContrastText(const ImVec4& bg)
{
	const ThemeData& t = Current();

	ImVec4 darkCandidate(t.windowBg.x * 0.65f, t.windowBg.y * 0.65f, t.windowBg.z * 0.65f, 1.0f);
	ImVec4 lightCandidate = (RelativeLuminance(t.text) > 0.5f) ? t.text : ImVec4(0.96f, 0.96f, 0.96f, 1.0f);

	return (ContrastRatio(bg, darkCandidate) >= ContrastRatio(bg, lightCandidate))
		? darkCandidate
		: lightCandidate;
}

ImVec4 Theme::AccentText()
{
	const ThemeData& t = Current();
	return t.autoAccentText ? ContrastText(t.accent) : t.accentText;
}

std::string Theme::Slugify(std::string_view name)
{
	std::string slug;
	slug.reserve(name.size());
	bool lastUnderscore = false;

	for (unsigned char c : name)
	{
		if (std::isalnum(c))
		{
			slug.push_back(static_cast<char>(std::tolower(c)));
			lastUnderscore = false;
		}
		else if (!slug.empty() && !lastUnderscore)
		{
			slug.push_back('_');
			lastUnderscore = true;
		}
	}

	while (!slug.empty() && slug.back() == '_') { slug.pop_back(); }
	return slug.empty() ? "custom_theme" : slug;
}

void Theme::SyncDraftFromActive()
{
	draftTheme = Theme::Current();
	snprintf(nameBuf, sizeof(nameBuf), "%s", draftTheme.name.c_str());
	draftLoaded = true;
	previewActive = false;
}

json Theme::CardToJson(const CardColors& c)
{
	return {
		{ "header", ToHexColor(c.header) },
		{ "background", ToHexColor(c.background) },
		{ "accent", ToHexColor(c.accent) }
	};
}

ImVec4 Theme::EnsureReadableBg(const ImVec4& desiredBg, const ImVec4& safeBase, const ImVec4& textCol, float minRatio)
{
	if (ContrastRatio(desiredBg, textCol) >= minRatio)
	{
		return desiredBg;
	}

	for (float k = 0.85f; k >= 0.15f; k -= 0.10f)
	{
		ImVec4 candidate(
			safeBase.x + (desiredBg.x - safeBase.x) * k,
			safeBase.y + (desiredBg.y - safeBase.y) * k,
			safeBase.z + (desiredBg.z - safeBase.z) * k,
			desiredBg.w
		);

		if (ContrastRatio(candidate, textCol) >= minRatio)
		{
			return candidate;
		}
	}

	return safeBase;
}

ImVec4 Theme::ParseHexColor(std::string_view hex, const ImVec4& fallback)
{
	if (hex.empty() || hex[0] != '#') { return fallback; }
	hex.remove_prefix(1);
	if (hex.size() != 6 && hex.size() != 8) { return fallback; }

	auto parseByte = [&](size_t offset) -> float {
		unsigned int val = 0;
		std::from_chars(hex.data() + offset, hex.data() + offset + 2, val, 16);
		return static_cast<float>(val) / 255.0f;
	};

	float r = parseByte(0);
	float g = parseByte(2);
	float b = parseByte(4);
	float a = (hex.size() == 8) ? parseByte(6) : 1.0f;
	return ImVec4(r, g, b, a);
}

std::string Theme::ToHexColor(const ImVec4& c)
{
	auto byte = [](float v) { return static_cast<unsigned int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
	char buf[16];
	snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", byte(c.x), byte(c.y), byte(c.z), byte(c.w));
	return std::string(buf);
}

void Theme::ReadColor(const json& j, const char* key, ImVec4& dst)
{
	if (j.contains(key) && j[key].is_string())
	{
		dst = ParseHexColor(j[key].get<std::string>(), dst);
	}
}

void Theme::ReadCard(const json& j, const char* key, CardColors& dst)
{
	if (!j.contains(key) || !j[key].is_object()) { return; }
	const json& obj = j[key];
	ReadColor(obj, "header", dst.header);
	ReadColor(obj, "background", dst.background);
	ReadColor(obj, "accent", dst.accent);
}