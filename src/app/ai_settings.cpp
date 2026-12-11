#include "ai_settings.h"
#include "../common/json_value.h"
#include "../common/utf8_file.h"
#include <windows.h>

#include <algorithm>
#include <vector>

namespace pulse::app::ai {
namespace {

// assistant.thinking (ai_providers.h ThinkLevel, kept apart so this file
// needs nothing above it).
constexpr const char* kThinkingNames[] = {"off", "minimal", "low", "medium", "high", "xhigh", "max"};
int ClampThinking(int level) { return level < 0 ? 0 : level > 6 ? 6 : level; }
int ThinkingFromName(const std::string& name) {
    for (int i = 0; i < 7; ++i)
        if (name == kThinkingNames[i]) return i;
    return -1;
}
// "effort" meant what the service sent: DeepSeek's 0..3 were off, low, high
// and max; the others' off, low, medium and high.
bool DeepSeekService(const std::string& service) { return service.empty() || service == "deepseek"; }
int ThinkingFromEffort(int effort, const std::string& service) {
    static constexpr int kDeepSeek[] = {0, 2, 4, 6}, kOthers[] = {0, 2, 3, 4};
    effort = effort < 0 ? 0 : effort > 3 ? 3 : effort;
    return DeepSeekService(service) ? kDeepSeek[effort] : kOthers[effort];
}
int EffortFromThinking(int level, const std::string& service) {
    static constexpr int kDeepSeek[] = {0, 1, 1, 2, 2, 3, 3}, kOthers[] = {0, 1, 1, 2, 3, 3, 3};
    level = ClampThinking(level);
    return DeepSeekService(service) ? kDeepSeek[level] : kOthers[level];
}


constexpr size_t kMaxClients = 64, kMaxRules = 256, kMaxName = 128;
constexpr size_t kMaxModels = 64, kMaxCapabilities = 8;
constexpr size_t kMaxServices = 32;
constexpr size_t kMaxProviders = 16;

// An address ai.json may carry: http(s), at most 512 bytes.
bool UsableUrl(std::string_view url) {
    return url.size() <= 512 && (url.starts_with("https://") || url.starts_with("http://"));
}

// A model service id (ai_providers.h): lower-case letters, digits, '-' and '_'.
bool UsableServiceId(std::string_view id) {
    if (id.empty() || id.size() > 32) return false;
    for (const char ch : id)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return false;
    return true;
}

std::wstring LocalAppData() {
    wchar_t root[32768];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, static_cast<DWORD>(std::size(root)));
    return n && n < std::size(root) ? std::wstring(root, n) : std::wstring{};
}

const char* GrantName(ClientGrant grant) {
    switch (grant) {
    case ClientGrant::Allowed: return "allowed";
    case ClientGrant::Denied: return "denied";
    default: return "ask";   // Session approvals are not remembered
    }
}

ClientGrant GrantFrom(const std::string& name) {
    if (name == "allowed") return ClientGrant::Allowed;
    if (name == "denied") return ClientGrant::Denied;
    return ClientGrant::Ask;
}

// Absolute, "." and ".." resolved lexically, no trailing separator (except a
// drive root). Empty for relative or unusable paths.
std::wstring NormalizeFolder(std::wstring_view folder) {
    if (folder.size() < 3 || folder.size() > 32000) return {};
    std::wstring in(folder);
    for (auto& c : in) if (c == L'/') c = L'\\';
    const bool drive = in.size() >= 3 && in[1] == L':' && in[2] == L'\\';
    const bool unc = in.rfind(L"\\\\", 0) == 0 && in.rfind(L"\\\\?\\", 0) != 0 && in.rfind(L"\\\\.\\", 0) != 0;
    if (!drive && !unc) return {};
    std::wstring out(32768, L'\0');
    const DWORD n = GetFullPathNameW(in.c_str(), static_cast<DWORD>(out.size()), out.data(), nullptr);
    if (!n || n >= out.size()) return {};
    out.resize(n);
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    return out;
}

bool SameText(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// assistant.models ["<id>"]: what the connection's model card may say about
// one model. Every field is optional; what is missing stays unstated rather
// than being guessed.
const char* WireName(ThinkWire wire) {
    switch (wire) {
        case ThinkWire::ThinkingType: return "deepseek";
        case ThinkWire::EnableThinking: return "enable_thinking";
        case ThinkWire::Reasoning: return "reasoning";
        default: return "openai";
    }
}

bool WireFromName(std::string_view name, ThinkWire& out) {
    if (name.empty() || name == "openai" || name == "effort") out = ThinkWire::Effort;
    else if (name == "deepseek" || name == "thinking") out = ThinkWire::ThinkingType;
    else if (name == "enable_thinking" || name == "qwen") out = ThinkWire::EnableThinking;
    else if (name == "reasoning" || name == "openrouter") out = ThinkWire::Reasoning;
    else return false;
    return true;
}

// "thinking": {"format": "openai|deepseek|enable_thinking|reasoning|none",
// "levels": ["low", "high", ...]}. A model with one level always thinks at it
// (Fixed: nothing is sent); no level, or "format": "none", means no thinking.
ThinkSpec ParseThinking(const json::Value& e) {
    ThinkSpec t;
    if (e.is_bool()) return t;   // false (true with no levels claims nothing)
    if (!e.is_object()) return t;
    const std::string format = e.get_string("format");
    if (format == "none") return t;
    ThinkWire wire = ThinkWire::Effort;
    if (!format.empty() && !WireFromName(format, wire)) return t;
    std::vector<ThinkLevel> levels;
    if (const json::Value* list = e.find("levels"); list && list->is_array()) {
        for (const json::Value& item : list->items()) {
            ThinkLevel level{};
            if (!item.is_string() || !ParseThinkLevel(item.as_string(), level)) continue;
            if (std::find(levels.begin(), levels.end(), level) != levels.end()) continue;
            levels.push_back(level);
        }
    }
    std::sort(levels.begin(), levels.end(), [](ThinkLevel a, ThinkLevel b) {
        return static_cast<int>(a) < static_cast<int>(b);
    });
    ThinkSpec spec = ThinkingFromLevels(std::move(levels), wire);
    if (const json::Value* values = e.find("values"); values && values->is_object()) {
        for (int i = 0; i < spec.count; ++i) {
            const std::string value = values->get_string(ThinkLevelName(spec.levels[i]));
            if (!value.empty() && value.size() <= 64) spec.values[i] = value;
        }
    }
    return spec;
}

ModelPrefs ParseModelPrefs(const json::Value& e) {
    ModelPrefs p;
    const std::wstring name = json::Wide(e.get_string("name"));
    if (!name.empty() && name.size() <= kMaxName) p.name = name;
    const std::wstring detail = json::Wide(e.get_string("detail"));
    if (!detail.empty() && detail.size() <= 256) p.detail = detail;
    if (const auto* caps = e.find("capabilities"); caps && caps->is_array()) {
        for (const auto& c : caps->items()) {
            if (!c.is_string() || p.capabilities.size() >= kMaxCapabilities) continue;
            const std::wstring text = json::Wide(c.as_string());
            if (!text.empty() && text.size() <= 64) p.capabilities.push_back(text);
        }
    }
    if (const auto* context = e.find("context")) {
        int64_t n = 0;
        if (context->get_int(n, 1, 100000000)) p.context = static_cast<uint64_t>(n);
    }
    if (const auto* cost = e.find("cost"); cost && cost->is_number()) p.cost = cost->as_number(0.0);
    if (const auto* output = e.find("max_output")) {
        int64_t n = 0;
        if (output->get_int(n, 1, 2000000)) p.max_output = static_cast<uint64_t>(n);
    }
    if (const auto* input = e.find("input"); input && input->is_array()) {
        for (const json::Value& item : input->items())
            if (item.is_string() && item.as_string() == "image") p.images = true;
    }
    if (const auto* thinking = e.find("thinking")) {
        p.thinking_set = true;
        p.thinking = ParseThinking(*thinking);
    }
    return p;
}

} // namespace

std::wstring AiDirectory() {
    const std::wstring root = LocalAppData();
    return root.empty() ? std::wstring{} : root + L"\\Pulse\\ai";
}

std::wstring SettingsPath() {
    const std::wstring dir = AiDirectory();
    return dir.empty() ? std::wstring{} : dir + L"\\ai.json";
}

std::wstring ActivityDirectory() {
    const std::wstring dir = AiDirectory();
    return dir.empty() ? std::wstring{} : dir + L"\\activity";
}

const ModelPrefs* AssistantPrefs::FindModel(std::string_view id) const {
    for (const ModelRecord& r : models)
        if (r.id == id) return &r.prefs;
    return nullptr;
}

ModelPrefs* AssistantPrefs::FindOrAddModel(std::string_view id) {
    for (ModelRecord& r : models)
        if (r.id == id) return &r.prefs;
    if (id.empty() || models.size() >= kMaxModels) return nullptr;
    models.push_back({std::string(id), ModelPrefs{}});
    return &models.back().prefs;
}

ThinkSpec ThinkingFromLevels(std::vector<ThinkLevel> levels, ThinkWire wire) {
    ThinkSpec t;
    std::sort(levels.begin(), levels.end(), [](ThinkLevel a, ThinkLevel b) {
        return static_cast<int>(a) < static_cast<int>(b);
    });
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    if (levels.empty() || (levels.size() == 1 && levels[0] == ThinkLevel::Off)) return t;
    const int count = (std::min)(static_cast<int>(levels.size()), kThinkLevels);
    t.wire = wire;
    t.count = static_cast<uint8_t>(count);
    for (int i = 0; i < count; ++i) t.levels[i] = levels[static_cast<size_t>(i)];
    t.fallback = t.levels[count - 1];
    t.kind = count == 1 ? ThinkKind::Fixed : ThinkKind::Levels;
    // 关闭 sends nothing at all for the reasoning_effort dialects: a gateway
    // that never heard of "none" would refuse the request (dsh's off: "").
    t.off_value = "";
    return t;
}

const ProviderPrefs* FindProviderPrefs(const AssistantPrefs& a, std::string_view id) {
    for (const ProviderPrefs& p : a.providers)
        if (p.id == id) return &p;
    return nullptr;
}

ProviderPrefs* FindOrAddProviderPrefs(AssistantPrefs& a, std::string_view id) {
    for (ProviderPrefs& p : a.providers)
        if (p.id == id) return &p;
    if (id.empty() || a.providers.size() >= kMaxProviders) return nullptr;
    a.providers.push_back(ProviderPrefs{std::string(id), std::wstring{}, std::string{}, "openai",
                                        std::vector<ModelRecord>{}});
    return &a.providers.back();
}

const std::vector<ModelRecord>& ModelsForProvider(const AssistantPrefs& a, std::string_view provider) {
    static const std::vector<ModelRecord> kEmpty;
    if (const ProviderPrefs* p = FindProviderPrefs(a, provider)) return p->models;
    if (KnownProvider(provider)) return a.models;
    return kEmpty;
}

const ModelPrefs* FindModelFor(const AssistantPrefs& a, std::string_view provider, std::string_view model) {
    for (const ModelRecord& r : ModelsForProvider(a, provider))
        if (r.id == model) return &r.prefs;
    return nullptr;
}

ModelPrefs* FindOrAddModelFor(AssistantPrefs& a, std::string_view provider, std::string_view model) {
    ProviderPrefs* found = nullptr;
    for (ProviderPrefs& candidate : a.providers)
        if (candidate.id == provider) {
            found = &candidate;
            break;
        }
    if (found) {
        if (model.empty()) return nullptr;
        for (ModelRecord& r : found->models)
            if (r.id == model) return &r.prefs;
        if (found->models.size() >= kMaxModels) return nullptr;
        found->models.push_back({std::string(model), ModelPrefs{}});
        return &found->models.back().prefs;
    }
    if (KnownProvider(provider)) return a.FindOrAddModel(model);
    ProviderPrefs* p = FindOrAddProviderPrefs(a, provider);
    if (!p || model.empty()) return nullptr;
    for (ModelRecord& r : p->models)
        if (r.id == model) return &r.prefs;
    if (p->models.size() >= kMaxModels) return nullptr;
    p->models.push_back({std::string(model), ModelPrefs{}});
    return &p->models.back().prefs;
}

Settings ParseSettings(std::string_view utf8, bool* malformed) {
    Settings s;
    json::Value root;
    if (!json::Parse(utf8, root) || !root.is_object()) {
        if (malformed) *malformed = true;
        return s;
    }
    if (malformed) *malformed = false;
    s.enabled = root.get_bool("enabled", true);
    s.mcp_enabled = root.get_bool("mcp_enabled", false);
    if (const auto* days = root.find("log_days")) {
        int64_t n = 0;
        if (days->get_int(n, 1, 365)) s.log_days = static_cast<int>(n);
    }
    if (const auto* clients = root.find("clients"); clients && clients->is_array()) {
        for (const auto& c : clients->items()) {
            if (s.clients.size() >= kMaxClients) break;
            const std::wstring name = json::Wide(c.get_string("name"));
            if (name.empty() || name.size() > kMaxName) continue;
            // An older file's "last_call" (never filled in) is dropped on the next save.
            s.clients.push_back({name, GrantFrom(c.get_string("grant"))});
        }
    }
    if (const auto* allow = root.find("allow"); allow && allow->is_array()) {
        for (const auto& a : allow->items()) {
            if (s.allow.size() >= kMaxRules) break;
            AllowRule rule{json::Wide(a.get_string("client")), a.get_string("tool"),
                           NormalizeFolder(json::Wide(a.get_string("folder")))};
            if (rule.client.empty() || rule.client.size() > kMaxName || rule.tool.empty() || rule.tool.size() > kMaxName ||
                rule.folder.empty())
                continue;
            s.allow.push_back(std::move(rule));
        }
    }
    if (const auto* groups = root.find("mcp_allow"); groups && groups->is_array()) {
        s.mcp_allow_set = true;
        for (const auto& g : groups->items()) {
            if (!g.is_string()) continue;
            const std::string& key = g.as_string();
            if (key.empty() || key.size() > 32 || key == "locked" || s.mcp_allow.size() >= 16) continue;
            bool seen = false;
            for (const auto& have : s.mcp_allow) seen |= have == key;
            if (!seen) s.mcp_allow.push_back(key);
        }
    }
    if (const auto* a = root.find("assistant"); a && a->is_object()) {
        s.assistant.floating = a->get_string("dock") == "floating";
        const std::string model = a->get_string("model");
        if (!model.empty() && model.size() <= kMaxName) s.assistant.model = model;
        int64_t effort = -1;
        if (const auto* e = a->find("effort"); !e || !e->get_int(effort, 0, 3)) effort = -1;
        const int thinking = ThinkingFromName(a->get_string("thinking"));
        const std::string base_url = a->get_string("base_url");
        if (UsableUrl(base_url)) s.assistant.base_url = base_url;
        if (const std::string service = a->get_string("service"); UsableServiceId(service)) s.assistant.service = service;
        s.assistant.history = a->get_bool("history", true);
        if (int64_t days = 0; a->find("history_days") && a->find("history_days")->get_int(days, 0, 3650))
            s.assistant.history_days = static_cast<int>(days);
        if (thinking >= 0) s.assistant.thinking = thinking;
        else if (effort >= 0) s.assistant.thinking = ThinkingFromEffort(static_cast<int>(effort), s.assistant.service);
        if (const auto* list = a->find("services"); list && list->is_object()) {
            for (size_t i = 0; i < list->size() && s.assistant.services.size() < kMaxServices; ++i) {
                const std::string& id = list->keys()[i];
                const json::Value& item = list->at(i);
                if (!UsableServiceId(id) || !item.is_object()) continue;
                ServicePrefs sp;
                if (const std::string m = item.get_string("model"); m.size() <= kMaxName) sp.model = m;
                if (const std::string u = item.get_string("base_url"); UsableUrl(u)) sp.base_url = u;
                bool seen = false;
                for (const auto& have : s.assistant.services) seen |= have.first == id;
                if (!seen) s.assistant.services.emplace_back(id, std::move(sp));
            }
        }
        if (const auto* v = a->find("voice"); v && v->is_object()) {
            VoicePrefs& voice = s.assistant.voice;
            const std::string service = v->get_string("service");
            if (service == "siliconflow" || service == "openai" || service == "custom") voice.service = service;
            const std::string url = v->get_string("base_url");
            if (url.size() <= 512 && (url.starts_with("https://") || url.starts_with("http://"))) voice.base_url = url;
            const std::string voice_model = v->get_string("model");
            if (voice_model.size() <= kMaxName) voice.model = voice_model;
            if (const auto* pause = v->find("pause")) {
                int64_t n = 0;
                if (pause->get_int(n, 0, 2)) voice.pause = static_cast<int>(n);
            }
            const std::string mic = v->get_string("mic");
            if (mic.size() <= 512) voice.mic = mic;
        }
        if (const auto* models = a->find("models"); models && models->is_object()) {
            for (const std::string& id : models->keys()) {
                if (s.assistant.models.size() >= kMaxModels) break;
                const json::Value* e = models->find(id);
                if (!id.empty() && id.size() <= kMaxName && e && e->is_object())
                    s.assistant.models.push_back({id, ParseModelPrefs(*e)});
            }
        }
        // assistant.providers: services the user added, each with its address,
        // protocol and own model list.
        if (const auto* list = a->find("providers"); list && list->is_object()) {
            for (const std::string& id : list->keys()) {
                if (s.assistant.providers.size() >= kMaxProviders) break;
                const json::Value* e = list->find(id);
                if (!UsableServiceId(id) || !e || !e->is_object()) continue;
                ProviderPrefs pp;
                pp.id = id;
                pp.name = json::Wide(e->get_string("name"));
                if (pp.name.size() > kMaxName) pp.name.resize(kMaxName);
                const std::string url = e->get_string("base_url");
                if (UsableUrl(url)) pp.base_url = url;
                const std::string protocol = e->get_string("protocol");
                pp.protocol = protocol == "anthropic" || protocol == "responses" || protocol == "gemini"
                                  ? protocol
                                  : "openai";
                if (const auto* models = e->find("models"); models && models->is_object()) {
                    for (const std::string& mid : models->keys()) {
                        if (pp.models.size() >= kMaxModels) break;
                        const json::Value* me = models->find(mid);
                        if (!mid.empty() && mid.size() <= kMaxName && me && me->is_object())
                            pp.models.push_back({mid, ParseModelPrefs(*me)});
                    }
                }
                s.assistant.providers.push_back(std::move(pp));
            }
        }
        // The built-in 自定义 slot becomes a service of the user's own once it
        // has an address or models, so it gets the full provider form too.
        if (s.assistant.service == "custom" && !FindProviderPrefs(s.assistant, "custom") &&
            (!s.assistant.base_url.empty() || !s.assistant.models.empty())) {
            ProviderPrefs pp;
            pp.id = "custom";
            if (UsableUrl(s.assistant.base_url)) pp.base_url = s.assistant.base_url;
            pp.protocol = "openai";
            pp.models = s.assistant.models;
            s.assistant.models.clear();
            s.assistant.base_url.clear();
            s.assistant.providers.push_back(std::move(pp));
        }
        // A service id that is neither built in nor listed (the one custom
        // address older versions kept) becomes a provider of its own.
        if (!s.assistant.service.empty() && !KnownProvider(s.assistant.service) &&
            !FindProviderPrefs(s.assistant, s.assistant.service) &&
            (!s.assistant.base_url.empty() || !s.assistant.models.empty())) {
            ProviderPrefs pp;
            pp.id = s.assistant.service;
            pp.name = json::Wide(pp.id);
            if (UsableUrl(s.assistant.base_url)) pp.base_url = s.assistant.base_url;
            pp.protocol = "openai";
            pp.models = s.assistant.models;
            s.assistant.models.clear();
            s.assistant.base_url.clear();   // the address lives in the provider now
            s.assistant.providers.push_back(std::move(pp));
        }
        if (const auto* ws = a->find("web_search")) {
            WebSearchPrefs& web = s.assistant.web_search;
            if (ws->is_bool()) {
                web.enabled = ws->as_bool();
            } else if (ws->is_object()) {
                web.enabled = ws->get_bool("enabled", true);
                const std::string prov = ws->get_string("provider");
                if (prov == "auto" || prov == "ddg" || prov == "bing" || prov == "tavily" ||
                    prov == "bocha" || prov == "serper" || prov == "searxng")
                    web.provider = prov;
                const std::string ep = ws->get_string("endpoint");
                if (UsableUrl(ep)) web.endpoint = ep;
                web.native = ws->get_bool("native", false);
            }
        }
        if (const auto* ms = a->find("mcp_servers"); ms && ms->is_array()) {
            for (const json::Value& item : ms->items()) {
                if (!item.is_object() || s.assistant.mcp_servers.size() >= 16) continue;
                ExternalMcpServer srv;
                srv.name = item.get_string("name");
                srv.transport = item.get_string("transport", "stdio");
                if (srv.transport != "stdio" && srv.transport != "http") continue;
                srv.command = item.get_string("command");
                if (const auto* av = item.find("args"); av && av->is_array()) {
                    for (const json::Value& arg : av->items()) {
                        if (arg.is_string() && srv.args.size() < 32) srv.args.push_back(arg.as_string());
                    }
                }
                const std::string u = item.get_string("url");
                if (UsableUrl(u)) srv.url = u;
                srv.enabled = item.get_bool("enabled", true);
                if (srv.name.empty() || srv.name.size() > 48) continue;
                if (srv.transport == "stdio" && srv.command.empty()) continue;
                if (srv.transport == "http" && srv.url.empty()) continue;
                s.assistant.mcp_servers.push_back(std::move(srv));
            }
        }
    }
    return s;
}

Settings LoadSettings(bool* malformed) {
    if (malformed) *malformed = false;
    const std::wstring path = SettingsPath();
    if (path.empty()) return {};
    const DWORD attributes = GetFileAttributesW(path.c_str());
    const DWORD attribute_error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    const bool missing = attributes == INVALID_FILE_ATTRIBUTES &&
        (attribute_error == ERROR_FILE_NOT_FOUND || attribute_error == ERROR_PATH_NOT_FOUND);
    if (missing) {
        Settings defaults;
        wchar_t executable[32768]{};
        const DWORD count = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
        if (count && count < std::size(executable)) {
            std::wstring ini(executable, count);
            const size_t slash = ini.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                ini.resize(slash + 1);
                ini += L"setup-defaults.ini";
                defaults.enabled = GetPrivateProfileIntW(L"features", L"ai_assistant", 1, ini.c_str()) != 0;
            }
        }
        return defaults;
    }
    std::wstring text;
    if (!ReadUtf8File(path, text)) {
        if (malformed) *malformed = true;
        return {};
    }
    return ParseSettings(json::Utf8(text), malformed);
}

std::string SerializeSettings(const Settings& s) {
    json::Value root = json::Value::Object();
    if (!s.enabled) root.set("enabled", false);
    root.set("mcp_enabled", s.mcp_enabled);
    root.set("log_days", s.log_days);
    json::Value clients = json::Value::Array();
    for (const auto& c : s.clients) {
        json::Value v = json::Value::Object();
        v.set("name", json::Utf8(c.name));
        v.set("grant", GrantName(c.grant));
        clients.push(std::move(v));
    }
    root.set("clients", std::move(clients));
    json::Value allow = json::Value::Array();
    for (const auto& a : s.allow) {
        json::Value v = json::Value::Object();
        v.set("client", json::Utf8(a.client));
        v.set("tool", a.tool);
        v.set("folder", json::Utf8(a.folder));
        allow.push(std::move(v));
    }
    root.set("allow", std::move(allow));
    if (s.mcp_allow_set) {
        json::Value groups = json::Value::Array();
        for (const auto& g : s.mcp_allow) groups.push(g);
        root.set("mcp_allow", std::move(groups));
    }
    json::Value assistant = json::Value::Object();
    assistant.set("dock", s.assistant.floating ? "floating" : "docked");
    // Only once another service was chosen, so older files stay as they are.
    if (!s.assistant.service.empty()) assistant.set("service", s.assistant.service);
    assistant.set("model", s.assistant.model);
    assistant.set("thinking", kThinkingNames[ClampThinking(s.assistant.thinking)]);
    assistant.set("effort", EffortFromThinking(s.assistant.thinking, s.assistant.service));
    if (!s.assistant.base_url.empty()) assistant.set("base_url", s.assistant.base_url);
    if (!s.assistant.services.empty()) {
        json::Value list = json::Value::Object();
        for (const auto& [id, sp] : s.assistant.services) {
            json::Value item = json::Value::Object();
            if (!sp.model.empty()) item.set("model", sp.model);
            if (!sp.base_url.empty()) item.set("base_url", sp.base_url);
            list.set(id, std::move(item));
        }
        assistant.set("services", std::move(list));
    }
    if (const VoicePrefs& vp = s.assistant.voice; !vp.IsDefault()) {
        json::Value voice = json::Value::Object();
        if (!vp.service.empty()) voice.set("service", vp.service);
        if (!vp.base_url.empty()) voice.set("base_url", vp.base_url);
        if (!vp.model.empty()) voice.set("model", vp.model);
        voice.set("pause", vp.pause);
        if (!vp.mic.empty()) voice.set("mic", vp.mic);
        assistant.set("voice", std::move(voice));
    }
    const auto write_models = [](const std::vector<ModelRecord>& list) {
        json::Value models = json::Value::Object();
        for (const ModelRecord& r : list) {
            // A row the user emptied (不设置 on every menu) is not written.
            const ModelPrefs& p = r.prefs;
            if (p.name.empty() && p.detail.empty() && p.capabilities.empty() && !p.context && p.cost <= 0.0 &&
                !p.max_output && !p.thinking_set)
                continue;
            json::Value e = json::Value::Object();
            if (!r.prefs.name.empty()) e.set("name", json::Utf8(r.prefs.name));
            if (!r.prefs.detail.empty()) e.set("detail", json::Utf8(r.prefs.detail));
            if (!r.prefs.capabilities.empty()) {
                json::Value caps = json::Value::Array();
                for (const std::wstring& c : r.prefs.capabilities) caps.push(json::Utf8(c));
                e.set("capabilities", std::move(caps));
            }
            if (r.prefs.context) e.set("context", static_cast<uint64_t>(r.prefs.context));
            if (r.prefs.cost > 0.0) e.set("cost", r.prefs.cost);
            if (r.prefs.max_output) e.set("max_output", static_cast<uint64_t>(r.prefs.max_output));
            if (r.prefs.images) {
                json::Value input = json::Value::Array();
                input.push(std::string("text"));
                input.push(std::string("image"));
                e.set("input", std::move(input));
            }
            if (r.prefs.thinking_set) {
                json::Value thinking = json::Value::Object();
                if (r.prefs.thinking.kind == ThinkKind::None) {
                    thinking.set("format", "none");
                } else {
                    thinking.set("format", WireName(r.prefs.thinking.wire));
                    json::Value levels = json::Value::Array();
                    for (int i = 0; i < r.prefs.thinking.count; ++i)
                        levels.push(std::string(ThinkLevelName(r.prefs.thinking.levels[i])));
                    thinking.set("levels", std::move(levels));
                    json::Value values = json::Value::Object();
                    bool any = false;
                    for (int i = 0; i < r.prefs.thinking.count; ++i) {
                        const char* name = ThinkLevelName(r.prefs.thinking.levels[i]);
                        if (!r.prefs.thinking.values[i].empty() && r.prefs.thinking.values[i] != name) {
                            values.set(name, r.prefs.thinking.values[i]);
                            any = true;
                        }
                    }
                    if (any) thinking.set("values", std::move(values));
                }
                e.set("thinking", std::move(thinking));
            }
            models.set(r.id, std::move(e));
        }
        return models;
    };
    if (!s.assistant.models.empty()) assistant.set("models", write_models(s.assistant.models));
    if (!s.assistant.providers.empty()) {
        json::Value providers = json::Value::Object();
        for (const ProviderPrefs& p : s.assistant.providers) {
            json::Value e = json::Value::Object();
            if (!p.name.empty()) e.set("name", json::Utf8(p.name));
            if (!p.base_url.empty()) e.set("base_url", p.base_url);
            if (p.protocol != "openai" && !p.protocol.empty()) e.set("protocol", p.protocol);
            if (!p.models.empty()) e.set("models", write_models(p.models));
            providers.set(p.id, std::move(e));
        }
        assistant.set("providers", std::move(providers));
    }
    if (const WebSearchPrefs& ws = s.assistant.web_search; !ws.IsDefault()) {
        json::Value web = json::Value::Object();
        web.set("enabled", ws.enabled);
        if (!ws.provider.empty() && ws.provider != "auto") web.set("provider", ws.provider);
        if (!ws.endpoint.empty()) web.set("endpoint", ws.endpoint);
        if (ws.native) web.set("native", true);
        assistant.set("web_search", std::move(web));
    }
    if (!s.assistant.mcp_servers.empty()) {
        json::Value arr = json::Value::Array();
        for (const ExternalMcpServer& srv : s.assistant.mcp_servers) {
            json::Value item = json::Value::Object();
            item.set("name", srv.name);
            item.set("transport", srv.transport);
            if (!srv.command.empty()) item.set("command", srv.command);
            if (!srv.args.empty()) {
                json::Value av = json::Value::Array();
                for (const std::string& arg : srv.args) av.push(arg);
                item.set("args", std::move(av));
            }
            if (!srv.url.empty()) item.set("url", srv.url);
            if (!srv.enabled) item.set("enabled", false);
            arr.push(std::move(item));
        }
        assistant.set("mcp_servers", std::move(arr));
    }
    if (!s.assistant.history) assistant.set("history", false);
    if (s.assistant.history_days > 0) assistant.set("history_days", s.assistant.history_days);
    root.set("assistant", std::move(assistant));
    return json::Serialize(root) + "\n";
}

bool SaveSettings(const Settings& settings) {
    const std::wstring dir = AiDirectory();
    if (dir.empty()) { SetLastError(ERROR_PATH_NOT_FOUND); return false; }
    const std::wstring pulse_dir = dir.substr(0, dir.find_last_of(L'\\'));
    CreateDirectoryW(pulse_dir.c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    return WriteUtf8FileAtomic(SettingsPath(), json::Wide(SerializeSettings(settings)));
}

bool McpAllows(const Settings& settings, std::string_view group) {
    if (group.empty() || group == "locked") return false;
    if (!settings.mcp_allow_set) {
        for (const char* key : kMcpDefaultAllow)
            if (group == key) return true;
        return false;
    }
    for (const auto& have : settings.mcp_allow)
        if (have == group) return true;
    return false;
}

void SetMcpAllow(Settings& settings, std::string_view group, bool on) {
    if (group.empty() || group == "locked") return;
    if (!settings.mcp_allow_set) {
        settings.mcp_allow_set = true;
        settings.mcp_allow.clear();
        for (const char* key : kMcpDefaultAllow) settings.mcp_allow.emplace_back(key);
    }
    std::erase_if(settings.mcp_allow, [&](const std::string& have) { return have == group; });
    if (on) settings.mcp_allow.emplace_back(group);
}

bool IsAlwaysAllowed(const Settings& settings, PermissionClass cls, std::wstring_view client, std::string_view tool,
                     std::wstring_view folder) {
    if (cls != PermissionClass::Create || client.empty() || tool.empty()) return false;
    const std::wstring target = NormalizeFolder(folder);
    if (target.empty()) return false;
    for (const auto& rule : settings.allow) {
        if (rule.tool != tool || !SameText(rule.client, client)) continue;
        if (SameText(rule.folder, target)) return true;
        const bool root = rule.folder.size() == 3;   // "C:\" already ends with the separator
        const size_t prefix = rule.folder.size() + (root ? 0 : 1);
        if (target.size() > prefix && SameText(std::wstring_view(target).substr(0, rule.folder.size()), rule.folder) &&
            (root || target[rule.folder.size()] == L'\\'))
            return true;
    }
    return false;
}

} // namespace pulse::app::ai
