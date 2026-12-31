#include "features/Commands.hpp"

#include "core/Config.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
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
	static bool selectedIsAction = false;

	const float dpiScale = ImGui::GetWindowViewport()->DpiScale;

	ImGui::Text(editingKey.empty() ? "Add New Command" : "Editing: %s", editingKey.c_str());

	ImGui::SetNextItemWidth(150.0f * dpiScale);
	ImGui::InputTextWithHint("##cmdName", "!command", cmdBuf, sizeof(cmdBuf));
	ImGui::SameLine();

	ImGui::SetNextItemWidth(115.0f * dpiScale);
	ImGui::Combo("##cmdPerm", &selectedPerm, permLabels, IM_ARRAYSIZE(permLabels));
	ImGui::SameLine();

	ImGui::Checkbox("Action (/me)", &selectedIsAction);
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

			UpsertCustomCommand(normalized, respBuf, static_cast<CommandPermission>(selectedPerm), selectedIsAction);
			cmdBuf[0] = '\0';
			respBuf[0] = '\0';
			selectedPerm = 0;
			selectedIsAction = false;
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
			selectedIsAction = false;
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

	if (ImGui::CollapsingHeader("Built-in Commands"))
	{
		if (ImGui::BeginTable("BuiltInCommandsTable", 3,
			ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
		{
			ImGui::TableSetupColumn("Command", ImGuiTableColumnFlags_WidthFixed, 140.0f * dpiScale);
			ImGui::TableSetupColumn("Description", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Action (/me)", ImGuiTableColumnFlags_WidthFixed, 95.0f * dpiScale);
			ImGui::TableHeadersRow();

			for (const BuiltInCommand& cmd : builtInCommands)
			{
				if (cmd.aliases.empty()) { continue; }
				const std::string& primary = cmd.aliases[0];
				ImGui::PushID(primary.c_str());
				ImGui::TableNextRow();

				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(primary.c_str());

				ImGui::TableSetColumnIndex(1);
				ImGui::TextWrapped("%s", cmd.description.c_str());

				ImGui::TableSetColumnIndex(2);
				bool act = IsBuiltInAction(primary);
				if (ImGui::Checkbox("##builtinAct", &act))
				{
					SetBuiltInAction(primary, act);
				}

				ImGui::PopID();
			}

			ImGui::EndTable();
		}
		ImGui::Spacing();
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

		std::vector<std::pair<std::string, CustomCommand>> sortedCmds;
		{
			std::lock_guard<std::mutex> lock(Config::mtx);
			sortedCmds.reserve(Config::data.customCommands.size());
			for (const auto& kv : Config::data.customCommands)
			{
				sortedCmds.emplace_back(kv.first, kv.second);
			}
		}
		std::sort(sortedCmds.begin(), sortedCmds.end(),
			[](const auto& a, const auto& b) { return a.first < b.first; });

		for (const auto& [cmd, customCmd] : sortedCmds)
		{
			ImGui::PushID(cmd.c_str());
			ImGui::TableNextRow();

			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(cmd.c_str());

			int permIdx = std::clamp(static_cast<int>(customCmd.permission), 0, static_cast<int>(IM_ARRAYSIZE(permLabels)) - 1);
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(permLabels[permIdx]);

			ImGui::TableSetColumnIndex(2);
			if (customCmd.isAction)
			{
				ImGui::TextWrapped("/me %s", customCmd.response.c_str());
			}
			else
			{
				ImGui::TextWrapped("%s", customCmd.response.c_str());
			}

			ImGui::TableSetColumnIndex(3);
			if (ImGui::SmallButton("Edit"))
			{
				editingKey = cmd;
				strncpy_s(cmdBuf, cmd.c_str(), sizeof(cmdBuf) - 1);
				strncpy_s(respBuf, customCmd.response.c_str(), sizeof(respBuf) - 1);
				selectedPerm = permIdx;
				selectedIsAction = customCmd.isAction;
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
			selectedIsAction = false;
			editingKey.clear();
		}
		RemoveCustomCommand(pendingDelete);
	}
}

