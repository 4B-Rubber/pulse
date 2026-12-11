// ai_provider_dialog.h - Settings > AI 助手 > 模型设置…: a modal that edits the
// service in use (its name, address, protocol and key) and that service's own
// model directory, with thinking levels, context and max output per model
// (ai.json assistant.providers[id].models / assistant.models for a built-in).
#pragma once

namespace pulse {
struct AppState;

void ShowAiProviderDialog(AppState& s);
} // namespace pulse
