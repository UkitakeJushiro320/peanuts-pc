#include "desktop_launcher.h"
#include "win32_compat.h"
#include <SDL.h>
#include <imgui.h>
#include <shellapi.h>
namespace pc {
void boot_progress(int stage, const std::string &game) {
  constexpr const char *steps[] = {"Inspecting game and importing ExeFS",
                                   "Mounting RomFS",
                                   "Decompressing and patching NSOs",
                                   "Linking and relocating",
                                   "Preparing shader library",
                                   "Starting guest CPU",
                                   "Waiting for the first guest frame"};
  ImGui::Spacing();
  ImGui::TextColored({.44f, .91f, .8f, 1}, "BOOT   /   %02d", stage + 1);
  ImGui::TextWrapped("%s", game.c_str());
  ImGui::Separator();
  for (int i = 0; i < 7; ++i) {
    ImGui::TextColored(i == stage  ? ImVec4(1, .78f, .51f, 1)
                       : i < stage ? ImVec4(.43f, .84f, .74f, 1)
                                   : ImVec4(.53f, .59f, .69f, 1),
                       "%s    %s",
                       i < stage    ? "OK"
                       : i == stage ? ">>"
                                    : "  ",
                       steps[i]);
  }
  ImGui::ProgressBar(-float(ImGui::GetTime()), {-1, 6}, "");
  if (stage >= 5)
    ImGui::TextDisabled(
        "Esc returns to the library. Shaders compile on demand.");
}
bool blocker_card(const std::string &message, const std::string &report,
                  const std::filesystem::path &log) {
  ImGui::TextColored({1, .61f, .5f, 1}, "BOOT STOPPED");
  ImGui::TextWrapped("%s", message.c_str());
  ImGui::BeginChild("report", {0, 185}, ImGuiChildFlags_Borders);
  ImGui::TextWrapped("%s", report.c_str());
  ImGui::EndChild();
  if (ImGui::Button("Copy Blocker Report"))
    SDL_SetClipboardText(report.c_str());
  ImGui::SameLine();
  ImGui::BeginDisabled(log.empty() || !std::filesystem::exists(log));
  if (ImGui::Button("Open Trace Log"))
    ShellExecuteW(nullptr, L"open", L"notepad.exe",
                  (L"\"" + log.wstring() + L"\"").c_str(), nullptr, SW_SHOW);
  ImGui::EndDisabled();
  return ImGui::Button("Back to library");
}
} // namespace pc
