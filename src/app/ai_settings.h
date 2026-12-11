// ai_settings.h - %LOCALAPPDATA%\Pulse\ai\ai.json: whether AI clients may
// connect over MCP, how each known client was approved, the folders where a
// client may create files without asking, how long the activity log is kept,
// and the assistant's own prefs including what each model states about itself.
// Read with the strict json_value parser; a file that does not parse is
// ignored (defaults: everything off) and never overwritten silently.
#pragma once
#include "ai_providers.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pulse::app::ai {

// The broker's permission classes (ai_broker.h). Only Create may be covered
// by an always-allow rule; Change is never offered without confirmation.
enum class PermissionClass : uint8_t { Read, View, Create, Undo, Change };

enum class ClientGrant : uint8_t {
    Ask,       // not decided yet: the first connection asks
    Allowed,   // 允许
    Session,   // 只允许这次会话 (stored as Ask; kept in memory only)
    Denied,    // 拒绝
};

struct ClientRecord {
    std::wstring name;
    ClientGrant grant = ClientGrant::Ask;
};

struct AllowRule {
    std::wstring client;   // MCP client name from hello
    std::string tool;      // e.g. "pulse.create_zip"
    std::wstring folder;   // absolute; covers its subfolders
};

// 语音输入 (third batch, flow V): the speech recognition service the composer's
// microphone uploads to (OpenAI format, POST {base}/audio/transcriptions), the
// microphone and how long a pause ends a sentence. The key is in
// voice_key.bin (ai_model_key.h). Written only once it differs from the
// defaults, so an ai.json without voice input stays as it was.
struct VoicePrefs {
    std::string service;   // "siliconflow" | "openai" | "custom"; empty: no voice connection
    std::string base_url;  // https://api.siliconflow.cn/v1
    std::string model;     // FunAudioLLM/SenseVoiceSmall
    int pause = 1;         // seconds of quiet that end a sentence: 1, 2; 0 = manual
    std::string mic;       // capture endpoint id (UTF-8); empty: the system default

    bool Configured() const { return !service.empty() && !base_url.empty() && !model.empty(); }
    bool IsDefault() const { return service.empty() && base_url.empty() && model.empty() && pause == 1 && mic.empty(); }
};

// One model's own facts, as the connection's 可用功能 and 上下文 lines show
// them. A service's /models only lists ids, so a custom endpoint states these
// in ai.json assistant.models { "<id>": {...} }; an id without an entry shows
// the id alone and claims nothing.
struct ModelPrefs {
    std::wstring name;                   // "name"; empty: the id
    std::wstring detail;                 // "detail": one line under the name
    std::vector<std::wstring> capabilities;   // "capabilities": ["图片理解", ...]
    uint64_t context = 0;                // "context": tokens; 0 = not stated
    double cost = 0.0;                   // "cost": relative consumption; 0 = not stated
    // "max_output": the request's max_tokens; 0 = not sent (the service's own).
    uint64_t max_output = 0;
    // "input": ["text", "image"] — whether the model takes pictures too.
    bool images = false;
    // "thinking": {format, levels} for a model the name table does not know
    // (or knows differently); replaces ModelThinking's answer, including an
    // explicit none. thinking_set false: the name table alone decides.
    bool thinking_set = false;
    ThinkSpec thinking;
    const ThinkSpec* ThinkingOverride() const { return thinking_set ? &thinking : nullptr; }
};
struct ModelRecord {
    std::string id;                      // the id the service lists
    ModelPrefs prefs;
};

// What Pulse 助手 remembers of a model service that is not the one in use
// (设置 › AI 助手 › 其他已保存的服务), so switching back keeps its model and
// address. Its key stays in its own key file (ai_model_key.h).
struct ServicePrefs {
    std::string model;
    std::string base_url;   // empty: the service's own address
};

// 联网搜索 (web_search): composer toggle and optional dedicated search backend
// ("auto" uses zero-key DuckDuckGo -> Bing fallback; "tavily" / "bocha" /
// "serper" use search_key.bin; "searxng" uses endpoint). Written only when it
// differs from defaults so existing ai.json files stay unchanged.
struct WebSearchPrefs {
    bool enabled = true;
    std::string provider = "auto";   // "auto" | "ddg" | "bing" | "tavily" | "bocha" | "serper" | "searxng"
    std::string endpoint;            // optional custom endpoint URL
    bool native = false;             // also enable provider-native search alongside function tools

    bool IsDefault() const { return enabled && provider == "auto" && endpoint.empty() && !native; }
};

// External MCP server configured by the user in ai.json assistant.mcp_servers.
// Every tool call to an external MCP server always shows a confirmation card in Pulse.
struct ExternalMcpServer {
    std::string name;                // short identifier (alphanumeric / '_' / '-')
    std::string transport = "stdio"; // "stdio" | "http"
    std::string command;             // executable for stdio
    std::vector<std::string> args;   // arguments for stdio
    std::string url;                 // endpoint URL for http
    bool enabled = true;
};

// A service the user added (ai.json assistant.providers): the address it
// lives at, the protocol its address speaks, and what its models state.
struct ProviderPrefs {
    std::string id;
    std::wstring name;
    std::string base_url;
    std::string protocol;   // "openai" (empty too) | "anthropic"
    std::vector<ModelRecord> models;
};

// Pulse 助手 (ai_assistant.h): where its panel sits, the model service in use
// (ai_providers.h) and the model last used.
struct AssistantPrefs {
    bool floating = false;                    // "dock": "docked" | "floating"
    std::string service;                      // ai_providers.h id; empty: deepseek
    std::string model = "deepseek-flash";
    // "thinking": the level the user prefers, 0 off … 6 max (ai_providers.h
    // ThinkLevel); each model uses the nearest one it has. "effort" (0..3,
    // what older versions read) is still written alongside, and read when
    // "thinking" is missing.
    int thinking = 4;                         // high
    std::string base_url;                     // empty: the service's own address
    std::vector<std::pair<std::string, ServicePrefs>> services;   // "services": {id: {...}}, the others
    VoicePrefs voice;                         // "voice": {...}
    std::vector<ModelRecord> models;          // "models": {...}
    std::vector<ProviderPrefs> providers;     // "providers": {id: {...}}, the user's own services
    WebSearchPrefs web_search;                // "web_search": {...}
    std::vector<ExternalMcpServer> mcp_servers;   // "mcp_servers": [...]
    // The entry for `id`, or nullptr.
    const ModelPrefs* FindModel(std::string_view id) const;
    // The same entry, made when missing, for writing a change.
    ModelPrefs* FindOrAddModel(std::string_view id);    // 55 P3 历史对话: "history": false stops saving conversations;
    // "history_days" removes those not updated for that many days (pinned
    // ones stay). Written only when not the default, so older files stay.
    bool history = true;
    int history_days = 0;                     // 0: keep them all
};

// The user's own service with this id, or nullptr.
const ProviderPrefs* FindProviderPrefs(const AssistantPrefs& a, std::string_view id);
// The same record, made (with empty fields) when missing.
ProviderPrefs* FindOrAddProviderPrefs(AssistantPrefs& a, std::string_view id);
// The models stated for `provider`: assistant.models for a built-in, the
// service's own list for one the user added (empty when it has none).
const std::vector<ModelRecord>& ModelsForProvider(const AssistantPrefs& a, std::string_view provider);
const ModelPrefs* FindModelFor(const AssistantPrefs& a, std::string_view provider, std::string_view model);
ModelPrefs* FindOrAddModelFor(AssistantPrefs& a, std::string_view provider, std::string_view model);

// What AI apps (MCP) may do in Pulse (P5, 设置 › 增强包 › AI 与 MCP › AI
// 应用可以做的事): the switched-on groups of actions/action_policy.h McpGroup
// by key ("view", "organize", "create", "files", "external"). Without the
// key in ai.json: view and create, which is what the first batch's tools
// did (reveal; create_zip asking first). Written only once the user changed
// a switch, so older files stay as they are.
inline constexpr const char* kMcpDefaultAllow[] = {"view", "create"};

struct Settings {
    bool enabled = true; // Built-in assistant, independent of MCP access.
    bool mcp_enabled = false;
    int log_days = 30;     // 1..365
    std::vector<ClientRecord> clients;
    std::vector<AllowRule> allow;
    AssistantPrefs assistant;
    bool mcp_allow_set = false;          // "mcp_allow" is in the file
    std::vector<std::string> mcp_allow;  // only when mcp_allow_set
};

// True when the group (a McpGroup key) is switched on; "locked" never is.
bool McpAllows(const Settings& settings, std::string_view group);
// Switches a group on or off; the first change writes the defaults out too.
void SetMcpAllow(Settings& settings, std::string_view group, bool on);

// The spec for the thinking levels a user gave a model (ai.json
// assistant.models[id].thinking): ascending, one level means the model always
// thinks at it (Fixed), none means no thinking at all.
ThinkSpec ThinkingFromLevels(std::vector<ThinkLevel> levels, ThinkWire wire = ThinkWire::Effort);

std::wstring AiDirectory();          // %LOCALAPPDATA%\Pulse\ai, empty without LOCALAPPDATA
std::wstring SettingsPath();         // ...\ai.json
std::wstring ActivityDirectory();    // ...\activity

// Missing file: defaults. A file that exists but does not parse: defaults
// and *malformed = true.
Settings LoadSettings(bool* malformed = nullptr);
Settings ParseSettings(std::string_view utf8, bool* malformed = nullptr);
bool SaveSettings(const Settings& settings);
std::string SerializeSettings(const Settings& settings);

// True when a rule lets `client` run `tool` in `folder` without asking.
// Always false for any class but Create.
bool IsAlwaysAllowed(const Settings& settings, PermissionClass cls, std::wstring_view client,
                     std::string_view tool, std::wstring_view folder);

} // namespace pulse::app::ai
