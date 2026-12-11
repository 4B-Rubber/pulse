// ai_provider_dialog.cpp - 模型服务设置… (ai_provider_dialog.h). A FormDialog
// over the extensions UI tree: the service in use, its model directory (a row
// per model; 获取可用模型 picks which to import), and an inline editor for the
// model being changed (context, output, input type, thinking levels/values).
#include "ai_provider_dialog.h"

#include "ai_assistant.h"
#include "ai_assistant_chat.h"
#include "ai_model_key.h"
#include "ai_model_list.h"
#include "ai_model_stream.h"
#include "ai_providers.h"
#include "ai_settings.h"
#include "app_internal.h"
#include "../common/json_value.h"
#include "../common/localization.h"
#include "../ui/form_dialog.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace pulse {
namespace {

using I = l10n::StringId;
namespace ex = extensions;
namespace ai = app::ai;

constexpr int kMaxRows = 32;

std::wstring Text(I id) { return l10n::Get(id); }
std::wstring Fill(std::wstring text, std::wstring_view key, const std::wstring& value) {
    if (const size_t at = text.find(key); at != std::wstring::npos) text.replace(at, key.size(), value);
    return text;
}
std::wstring SizeText(uint64_t n) {
    if (n >= 1000000 && n % 100000 == 0) return std::to_wstring(n / 1000000) + L"M";
    if (n >= 1000 && n % 1000 == 0) return std::to_wstring(n / 1000) + L"K";
    return std::to_wstring(n);
}
uint64_t ParseSize(std::wstring text) {
    size_t a = 0, b = text.size();
    while (a < b && (text[a] == L' ' || text[a] == L'\t')) ++a;
    while (b > a && (text[b - 1] == L' ' || text[b - 1] == L'\t')) --b;
    text = text.substr(a, b - a);
    if (text.empty()) return 0;
    uint64_t scale = 1;
    if (const wchar_t last = text.back(); last == L'K' || last == L'k' || last == L'M' || last == L'm') {
        scale = (last == L'K' || last == L'k') ? 1000 : 1000000;
        text.pop_back();
    }
    wchar_t* end = nullptr;
    const unsigned long long value = wcstoull(text.c_str(), &end, 10);
    if (!end || *end != 0 || value > 2000000) return 0;
    return static_cast<uint64_t>(value) * scale;
}
std::wstring Trim(std::wstring text) {
    auto space = [](wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == 0x3000; };
    size_t a = 0, b = text.size();
    while (a < b && space(text[a])) ++a;
    while (b > a && space(text[b - 1])) --b;
    return text.substr(a, b - a);
}

int ProtocolIndex(std::string_view protocol) {
    if (protocol == "responses") return 1;
    if (protocol == "anthropic") return 2;
    if (protocol == "gemini") return 3;
    return 0;
}
std::string ProtocolFromIndex(int index) {
    static constexpr const char* kProtocols[] = {"openai", "responses", "anthropic", "gemini"};
    return index >= 0 && index < 4 ? kProtocols[index] : "openai";
}

// The model being edited inline under the directory.
struct Edit {
    std::string old_id, id;
    std::wstring name;
    uint64_t context = 0, output = 0;
    bool images = false;
    bool thinking = false;
    ai::ThinkWire wire = ai::ThinkWire::Effort;
    bool on[ai::kThinkLevels]{};
    std::string value[ai::kThinkLevels];
};

struct Work {
    ai::Settings settings;
    std::string provider;   // ai.json assistant.service, "deepseek" when empty
    std::string name, url, protocol;
    std::string key;        // typed now; empty keeps the saved one
    std::wstring note;      // the picker's last failure
    std::wstring picker_error;
    bool named = false;     // a service the user added (has its own record)
    bool editable = false;  // its address is the user's (custom slot too)
    bool editing = false;   // the inline model editor is open
    Edit edit;
};

std::wstring BaseUrl(const Work& w) {
    if (!w.url.empty()) return json::Wide(w.url);
    return ai::ProviderById(w.provider).base_url;
}

std::vector<ai::ModelRecord>& ModelsOf(ai::AssistantPrefs& a, const std::string& provider) {
    static std::vector<ai::ModelRecord> kEmpty;
    for (ai::ProviderPrefs& p : a.providers)
        if (p.id == provider) return p.models;
    if (ai::KnownProvider(provider)) return a.models;
    return kEmpty;
}

const ai::ModelPrefs* PrefsOf(const Work& w, std::string_view id) {
    return ai::FindModelFor(w.settings.assistant, w.provider, id);
}

bool LoadWork(Work& w) {
    bool malformed = false;
    w.settings = ai::LoadSettings(&malformed);
    if (malformed) return false;
    w.provider = w.settings.assistant.service.empty() ? "deepseek" : w.settings.assistant.service;
    w.named = ai::CustomProviderId(w.provider);
    w.editable = w.named || w.provider == "custom";
    if (w.named) {
        if (const ai::ProviderPrefs* p = ai::FindProviderPrefs(w.settings.assistant, w.provider)) {
            w.name = json::Utf8(p->name);
            w.url = p->base_url;
            w.protocol = p->protocol;
        }
    } else if (w.provider == "custom") {
        w.name = json::Utf8(ai::ProviderName(ai::ProviderById("custom")));
        w.url = w.settings.assistant.base_url;
    }
    if (w.protocol != "openai" && w.protocol != "responses" && w.protocol != "anthropic" && w.protocol != "gemini")
        w.protocol = "openai";
    return true;
}

// ---- UI tree helpers -------------------------------------------------------

ex::UiNode Stack(std::string id, bool horizontal, int gap) {
    ex::UiNode n;
    n.type = ex::UiNodeType::Stack;
    n.id = std::move(id);
    n.orientation = horizontal ? "horizontal" : "vertical";
    n.gap = gap;
    return n;
}
ex::UiNode TextNode(std::string id, std::wstring_view text, std::string tone = "secondary") {
    ex::UiNode n;
    n.type = ex::UiNodeType::Text;
    n.id = std::move(id);
    n.text = json::Utf8(text);
    n.text_role = "body";
    n.text_tone = std::move(tone);
    return n;
}
ex::UiNode Input(std::string id, std::string state, std::wstring_view placeholder, bool password, int width) {
    ex::UiNode n;
    n.type = ex::UiNodeType::TextInput;
    n.id = std::move(id);
    n.state = std::move(state);
    n.placeholder = json::Utf8(placeholder);
    n.input_kind = password ? "password" : "text";
    n.min_width = width;
    n.max_width = width;
    return n;
}
ex::UiNode Select(std::string id, std::string state, const std::vector<std::wstring>& options, int width) {
    ex::UiNode n;
    n.type = ex::UiNodeType::Select;
    n.id = std::move(id);
    n.state = std::move(state);
    for (const std::wstring& option : options) n.options.push_back(json::Utf8(option));
    n.min_width = width;
    n.max_width = width;
    return n;
}
ex::UiNode Check(std::string id, std::string state, std::wstring_view text, int width) {
    ex::UiNode n;
    n.type = ex::UiNodeType::Checkbox;
    n.id = std::move(id);
    n.state = std::move(state);
    n.text = json::Utf8(text);
    n.min_width = width;
    n.max_width = width;
    return n;
}
ex::UiNode SwitchNode(std::string id, std::string state) {
    ex::UiNode n;
    n.type = ex::UiNodeType::Switch;
    n.id = std::move(id);
    n.state = std::move(state);
    return n;
}
ex::UiNode Row(std::string id, std::wstring_view title, std::wstring_view detail, ex::UiNode control) {
    ex::UiNode n;
    n.type = ex::UiNodeType::SettingsRow;
    n.id = std::move(id);
    n.text = json::Utf8(title);
    n.detail = json::Utf8(detail);
    n.gap = 8;
    n.children.push_back(std::move(control));
    return n;
}
ex::UiNode Row2(std::string id, std::wstring_view title, std::wstring_view detail, ex::UiNode a, ex::UiNode b) {
    ex::UiNode n = Row(std::move(id), title, detail, std::move(a));
    n.children.push_back(std::move(b));
    return n;
}
ex::UiNode Button(std::string id, std::wstring_view text, std::string command, int width) {
    ex::UiNode n;
    n.type = ex::UiNodeType::Button;
    n.id = std::move(id);
    n.text = json::Utf8(text);
    n.command = std::move(command);
    n.min_width = width;
    n.max_width = width;
    return n;
}
ex::UiNode ScrollPage(std::string id) {
    ex::UiNode scroll;
    scroll.type = ex::UiNodeType::ScrollView;
    scroll.id = std::move(id);
    scroll.children.push_back(Stack("page", false, 8));
    return scroll;
}
ex::UiNode& Page(ex::UiTree& tree) { return tree.root.children[0]; }

// ---- Model editor (inline) -------------------------------------------------

Edit LoadEdit(const Work& w, const std::string& id) {
    Edit e;
    e.old_id = id;
    e.id = id;
    const ai::ModelPrefs* p = PrefsOf(w, id);
    if (!p) return e;
    e.name = p->name;
    e.context = p->context;
    e.output = p->max_output;
    e.images = p->images;
    e.thinking = p->thinking_set;
    e.wire = p->thinking_set ? p->thinking.wire : ai::ThinkWire::Effort;
    for (int i = 0; i < p->thinking.count; ++i) {
        const int index = static_cast<int>(p->thinking.levels[i]);
        e.on[index] = true;
        e.value[index] = p->thinking.values[i];
    }
    return e;
}

void AppendEditor(ex::UiNode& page, std::vector<ex::UiStateEntry>& state, const Edit& e) {
    page.children.push_back(TextNode("edit_title", Text(I::AsstModelEditTitle) + L" · " + json::Wide(e.id), "default"));
    state.push_back({"m_id", e.id});
    state.push_back({"m_name", json::Utf8(e.name)});
    state.push_back({"m_context", json::Utf8(e.context ? SizeText(e.context) : std::wstring())});
    state.push_back({"m_output", json::Utf8(e.output ? SizeText(e.output) : std::wstring())});
    state.push_back({"m_text", "true"});
    state.push_back({"m_image", e.images ? "true" : "false"});
    state.push_back({"m_think", e.thinking ? "true" : "false"});
    page.children.push_back(
        Row("row_m_id", Text(I::AsstNewModelId), L"", Input("in_m_id", "m_id", L"model-id", false, 300)));
    page.children.push_back(
        Row("row_m_name", Text(I::AsstProviderNameTitle), L"", Input("in_m_name", "m_name", L"", false, 300)));
    page.children.push_back(Row("row_m_context", Text(I::AsstContextWindow), L"",
                                Input("in_m_context", "m_context", L"128K", false, 160)));
    page.children.push_back(Row("row_m_output", Text(I::AsstMaxOutputTokens), L"",
                                Input("in_m_output", "m_output", L"32K", false, 160)));
    ex::UiNode text_check = Check("chk_text", "m_text", Text(I::AsstInputText), 80);
    text_check.enabled = false;
    page.children.push_back(Row2("row_m_input", Text(I::AsstInputType), L"", std::move(text_check),
                                 Check("chk_image", "m_image", Text(I::AsstInputImage), 80)));
    page.children.push_back(Row("row_m_think", Text(I::AsstReasoning), L"", SwitchNode("sw_think", "m_think")));
    page.children.push_back(TextNode("levels_hint", Text(I::AsstApiValue)));
    for (int i = 0; i < ai::kThinkLevels; ++i) {
        const auto level = static_cast<ai::ThinkLevel>(i);
        const std::string key = "on_" + std::to_string(i);
        const std::string value_key = "v_" + std::to_string(i);
        const std::wstring hint = level == ai::ThinkLevel::Off ? Text(I::AsstNotSet) : ai::ThinkLevelLabel(level);
        ex::UiNode line = Row2("row_lvl_" + std::to_string(i), ai::ThinkLevelLabel(level), L"",
                               Check("chk_" + std::to_string(i), key, Text(I::AsstEnable), 80),
                               Input("in_" + std::to_string(i), value_key, hint, false, 200));
        page.children.push_back(std::move(line));
        state.push_back({key, e.on[i] ? "true" : "false"});
        state.push_back({value_key, e.value[i]});
    }
    ex::UiNode actions = Stack("edit_actions", true, 8);
    actions.children.push_back(Button("btn_save_model", Text(I::Save), "save_model", 96));
    actions.children.push_back(Button("btn_cancel_model", Text(I::Cancel), "cancel_model", 88));
    page.children.push_back(std::move(actions));
    page.children.push_back(TextNode("edit_hint", Text(I::AsstSaveModelHint)));
}

// ---- Provider page ---------------------------------------------------------

ex::UiTree BuildProviderTree(const Work& w) {
    ex::UiTree tree;
    tree.root = ScrollPage("provider_scroll");
    ex::UiNode& page = Page(tree);

    page.children.push_back(TextNode("provider_id", Text(I::AsstProviderId) + L"  " + json::Wide(w.provider)));
    if (!w.picker_error.empty()) page.children.push_back(TextNode("picker_error", w.picker_error, "danger"));
    tree.state = {
        {"name", w.name},
        {"url", w.url},
        {"protocol", std::to_string(ProtocolIndex(w.protocol))},
        {"key", w.key},
    };
    if (w.named) {
        page.children.push_back(Row("row_name", Text(I::AsstProviderNameTitle), L"",
                                    Input("in_name", "name", Text(I::AsstProviderDefaultName), false, 300)));
    }
    if (w.editable) {
        page.children.push_back(Row("row_url", Text(I::AsstUrlTitle), L"", Input("in_url", "url", L"https://", false, 300)));
    }
    if (w.named) {
        page.children.push_back(Row("row_protocol", Text(I::AsstProtocolTitle), L"",
                                    Select("sel_protocol", "protocol",
                                           {Text(I::AsstProtocolOpenAi), Text(I::AsstProtocolResponses),
                                            Text(I::AsstProtocolAnthropic), Text(I::AsstProtocolGemini)},
                                           260)));
        page.children.push_back(Row("row_key", Text(I::AsstKey), L"",
                                    Input("in_key", "key", Text(I::AsstKeyKeep), true, 300)));
    }

    page.children.push_back(Row("row_dir", Text(I::AsstModelDir), Text(I::AsstModelDirDesc),
                                Button("btn_fetch", Text(I::AsstFetchModels), "fetch", 128)));

    const auto& models = ai::ModelsForProvider(w.settings.assistant, w.provider);
    if (models.empty()) page.children.push_back(TextNode("dir_empty", Text(I::AsstDirEmpty)));
    int row = 0;
    for (const ai::ModelRecord& record : models) {
        if (row++ >= kMaxRows) break;
        ex::UiNode line = Row("row_model_" + std::to_string(row), json::Wide(record.id), record.prefs.name,
                              Button("btn_edit_" + std::to_string(row), Text(I::AsstEdit), "edit|" + record.id, 76));
        line.children.push_back(Button("btn_del_" + std::to_string(row), Text(I::Delete), "del|" + record.id, 76));
        page.children.push_back(std::move(line));
        // The editor unfolds right under the model it belongs to.
        if (w.editing && w.edit.old_id == record.id) AppendEditor(page, tree.state, w.edit);
    }
    page.children.push_back(Button("btn_add", Text(I::AsstAddModel), "add", 100));
    // A new model has no row of its own yet: the editor follows 添加.
    if (w.editing && w.edit.old_id.empty()) AppendEditor(page, tree.state, w.edit);
    return tree;
}

// ---- Model picker ----------------------------------------------------------

std::vector<std::string> AvailableModels(const Work& w) {
    std::vector<std::string> ids;
    for (const ai::ModelRecord& record : ai::ModelsForProvider(w.settings.assistant, w.provider))
        ids.push_back(record.id);
    for (const std::string& id : ai::ListedModels(BaseUrl(w)))
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    return ids;
}

ex::UiTree BuildPickerTree(const Work& w, const std::vector<std::string>& available,
                           const std::vector<std::string>& picked) {
    ex::UiTree tree;
    tree.root = ScrollPage("picker_scroll");
    ex::UiNode& page = Page(tree);
    tree.state = {};
    if (!w.note.empty()) page.children.push_back(TextNode("picker_note", w.note, "warning"));
    if (available.empty()) page.children.push_back(TextNode("picker_empty", Text(I::AsstNoModelsFetched)));
    for (size_t i = 0; i < available.size() && i < static_cast<size_t>(kMaxRows); ++i) {
        const std::string key = "pick_" + std::to_string(i);
        const bool on = std::find(picked.begin(), picked.end(), available[i]) != picked.end();
        page.children.push_back(Check("pick_" + std::to_string(i), key, json::Wide(available[i]), 420));
        tree.state.push_back({key, on ? "true" : "false"});
    }
    ex::UiNode actions = Stack("picker_actions", true, 8);
    actions.children.push_back(Button("btn_all", Text(I::AsstSelectAll), "all", 80));
    actions.children.push_back(Button("btn_none", Text(I::AsstSelectNone), "none", 80));
    actions.children.push_back(Button("btn_refresh", Text(I::AsstRefreshList), "refresh", 100));
    page.children.push_back(std::move(actions));
    return tree;
}

std::vector<std::string> CheckedModels(const std::vector<std::string>& available,
                                       const std::vector<ex::UiStateEntry>& states) {
    std::vector<std::string> checked;
    for (size_t i = 0; i < available.size() && i < static_cast<size_t>(kMaxRows); ++i) {
        const std::string key = "pick_" + std::to_string(i);
        for (const ex::UiStateEntry& entry : states) {
            if (entry.key == key && entry.value == "true") {
                checked.push_back(available[i]);
                break;
            }
        }
    }
    return checked;
}

// ---- State / save ----------------------------------------------------------

void ConsumeEdit(Edit& e, const std::vector<ex::UiStateEntry>& states) {
    for (const ex::UiStateEntry& s : states) {
        if (s.key == "m_id") e.id = s.value;
        else if (s.key == "m_name") e.name = json::Wide(s.value);
        else if (s.key == "m_context") e.context = ParseSize(json::Wide(s.value));
        else if (s.key == "m_output") e.output = ParseSize(json::Wide(s.value));
        else if (s.key == "m_image") e.images = s.value == "true";
        else if (s.key == "m_think") e.thinking = s.value == "true";
        else if (s.key.rfind("on_", 0) == 0) {
            const int i = std::atoi(s.key.c_str() + 3);
            if (i >= 0 && i < ai::kThinkLevels) e.on[i] = s.value == "true";
        } else if (s.key.rfind("v_", 0) == 0) {
            const int i = std::atoi(s.key.c_str() + 2);
            if (i >= 0 && i < ai::kThinkLevels) e.value[i] = s.value;
        }
    }
}

void ApplyStates(Work& w, const std::vector<ex::UiStateEntry>& states) {
    for (const ex::UiStateEntry& e : states) {
        if (e.key == "name") w.name = e.value;
        else if (e.key == "url") w.url = e.value;
        else if (e.key == "protocol") w.protocol = ProtocolFromIndex(std::atoi(e.value.c_str()));
        else if (e.key == "key") w.key = e.value;
    }
    if (w.editing) ConsumeEdit(w.edit, states);
}

bool ApplyEdit(Work& w) {
    const std::string id = json::Utf8(Trim(json::Wide(w.edit.id)));
    if (id.empty()) return false;
    ai::AssistantPrefs& a = w.settings.assistant;
    std::vector<ai::ModelRecord>& models = ModelsOf(a, w.provider);
    if (!w.edit.old_id.empty() && id != w.edit.old_id) {
        models.erase(std::remove_if(models.begin(), models.end(),
                                    [&](const ai::ModelRecord& r) { return r.id == w.edit.old_id; }),
                     models.end());
        if (a.model == w.edit.old_id) a.model = id;
    }
    ai::ModelPrefs* prefs = ai::FindOrAddModelFor(a, w.provider, id);
    if (!prefs) return false;
    prefs->name = Trim(w.edit.name);
    prefs->context = w.edit.context;
    prefs->max_output = w.edit.output;
    prefs->images = w.edit.images;
    std::vector<ai::ThinkLevel> levels;
    for (int i = 0; i < ai::kThinkLevels; ++i)
        if (w.edit.on[i]) levels.push_back(static_cast<ai::ThinkLevel>(i));
    prefs->thinking = ai::ThinkingFromLevels(levels, w.edit.wire);
    prefs->thinking_set = w.edit.thinking && prefs->thinking.kind != ai::ThinkKind::None;
    if (!prefs->thinking_set) prefs->thinking = {};
    for (int i = 0; i < prefs->thinking.count; ++i) {
        const int index = static_cast<int>(prefs->thinking.levels[i]);
        const std::wstring value = Trim(json::Wide(w.edit.value[index]));
        if (!value.empty()) prefs->thinking.values[i] = json::Utf8(value);
    }
    return true;
}

void SaveProvider(Work& w) {
    ai::AssistantPrefs& a = w.settings.assistant;
    if (w.named) {
        if (ai::ProviderPrefs* p = ai::FindOrAddProviderPrefs(a, w.provider)) {
            const std::wstring name = Trim(json::Wide(w.name));
            if (!name.empty()) p->name = name;
            const std::wstring url = Trim(json::Wide(w.url));
            if (!url.empty()) p->base_url = json::Utf8(url);
            p->protocol = w.protocol == "anthropic" ? "anthropic" : "openai";
        }
    } else if (w.provider == "custom") {
        const std::wstring url = Trim(json::Wide(w.url));
        if (!url.empty()) a.base_url = json::Utf8(url);
    }
    const std::wstring key = Trim(json::Wide(w.key));
    if (!key.empty()) (void)ai::SaveServiceKey(w.provider, key);
    (void)ai::SaveSettings(w.settings);
}

// ---- Picker dialog ---------------------------------------------------------

// Reads the service's /models list with the stored key (the dialog's 获取可用
// 模型 opens with this already done, so one click shows the list).
bool FetchModels(Work& w) {
    ai::ModelEndpoint endpoint;
    endpoint.base_url = BaseUrl(w);
    endpoint.wire = ai::WireFromProtocol(ai::ProviderProtocol(ai::ProviderById(w.provider)));
    std::wstring key;
    if (ai::LoadServiceKey(w.provider, key)) endpoint.key = std::move(key);
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    const ai::ModelProbe probe = ai::ProbeModelService(std::move(endpoint));
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    if (probe.http_status == 200) {
        ai::StoreListedModels(BaseUrl(w), probe.models, probe.chat_only);
        w.note.clear();
        return true;
    }
    w.note = Text(I::AsstNoModelsFetched);
    return false;
}

void ShowPicker(AppState& s, std::shared_ptr<ui::FormDialog> parent, std::shared_ptr<Work> work) {
    auto dialog = std::make_shared<ui::FormDialog>();
    ui::FormDialogSpec spec;
    spec.title = Text(I::AsstChooseModels);
    spec.message = Text(I::AsstPickMessage);
    spec.width_dip = 520;
    spec.form_height_dip = 520;
    spec.buttons = {{Text(I::AsstApply), ui::FormDialogButtonKind::Primary}, {Text(I::Cancel)}};
    spec.default_button = 0;
    spec.cancel_button = 1;
    // One click: when nothing is cached yet, read the list before showing it.
    if (ai::ListedModels(BaseUrl(*work)).empty()) (void)FetchModels(*work);
    auto available = std::make_shared<std::vector<std::string>>(AvailableModels(*work));
    auto picked = std::make_shared<std::vector<std::string>>();
    for (const ai::ModelRecord& r : ai::ModelsForProvider(work->settings.assistant, work->provider))
        picked->push_back(r.id);
    spec.form = BuildPickerTree(*work, *available, *picked);
    spec.command_enabled = [](const std::string&) { return true; };
    spec.on_states_changed = [picked, available](const std::vector<ex::UiStateEntry>& states) {
        *picked = CheckedModels(*available, states);
    };
    spec.on_command = [dialog, work, available, picked](const std::string& command) mutable {
        if (command == "all" || command == "none") {
            std::vector<ex::UiStateEntry> states;
            for (size_t i = 0; i < available->size() && i < static_cast<size_t>(kMaxRows); ++i)
                states.push_back({"pick_" + std::to_string(i), command == "all" ? "true" : "false"});
            dialog->SetStates(states);
            return;
        }
        if (command == "refresh") {
            (void)FetchModels(*work);
            *available = AvailableModels(*work);
            dialog->UpdateForm(BuildPickerTree(*work, *available, *picked));
        }
    };
    spec.on_closed = [work, parent, dialog, available, picked](int button, std::vector<ex::UiStateEntry> states) {
        if (button != 0) return;
        *picked = CheckedModels(*available, states);
        ai::AssistantPrefs& a = work->settings.assistant;
        std::vector<ai::ModelRecord>& models = ModelsOf(a, work->provider);
        std::vector<ai::ModelRecord> kept;
        for (ai::ModelRecord& record : models) {
            if (std::find(picked->begin(), picked->end(), record.id) != picked->end())
                kept.push_back(std::move(record));
        }
        for (const std::string& id : *picked) {
            if (std::none_of(kept.begin(), kept.end(), [&](const ai::ModelRecord& r) { return r.id == id; })) {
                // A freshly imported model starts with the conservative values
                // the editor then adjusts.
                ai::ModelPrefs prefs;
                prefs.name = json::Wide(id);
                prefs.context = 128000;
                prefs.max_output = 8192;
                prefs.images = true;
                kept.push_back({id, std::move(prefs)});
            }
        }
        models = std::move(kept);
        // The default model follows the directory: a leftover id from another
        // service is replaced by the first model imported here.
        if (!models.empty() &&
            std::none_of(models.begin(), models.end(), [&](const ai::ModelRecord& r) { return r.id == a.model; }))
            a.model = models.front().id;
        work->editing = false;
        parent->UpdateForm(BuildProviderTree(*work));
    };
    // A FormDialog is a valid modal owner: its guard disables it while the
    // picker runs and restores it on close.
    if (dialog->Show(parent->Hwnd(), std::move(spec), s.darkMode, s.accentColor)) {
        work->picker_error.clear();
        return;
    }
    work->picker_error = Text(I::AsstPickerFailed);
    parent->UpdateForm(BuildProviderTree(*work));
    dialog->Destroy();
}

} // namespace

void ShowAiProviderDialog(AppState& s) {
    auto work = std::make_shared<Work>();
    if (!LoadWork(*work)) return;
    const AppState* identity = &s;
    const HWND owner = s.hwnd;

    auto dialog = std::make_shared<ui::FormDialog>();
    ui::FormDialogSpec spec;
    spec.title = Text(I::AsstProviderDialogTitle);
    spec.message = Fill(Text(I::AsstProviderDialogMessage), L"{name}",
                        ai::ProviderName(ai::ProviderById(work->provider)));
    spec.width_dip = 600;
    spec.form_height_dip = 560;
    spec.buttons = {{Text(I::Save), ui::FormDialogButtonKind::Primary}, {Text(I::Cancel)}};
    spec.default_button = 0;
    spec.cancel_button = 1;
    spec.form = BuildProviderTree(*work);
    // The form's own buttons (获取可用模型, 添加, 修改…) go through this.
    spec.command_enabled = [](const std::string&) { return true; };

    spec.on_states_changed = [work](const std::vector<ex::UiStateEntry>& states) { ApplyStates(*work, states); };
    spec.on_command = [work, dialog, owner](const std::string& command) {
        AppState* live = GetAppState(owner);
        if (!live) return;
        if (command == "fetch") {
            ShowPicker(*live, dialog, work);
            return;
        }
        if (command == "add") {
            work->editing = true;
            work->edit = Edit{};
            dialog->UpdateForm(BuildProviderTree(*work));
            return;
        }
        if (command == "save_model") {
            if (ApplyEdit(*work)) {
                work->editing = false;
                dialog->UpdateForm(BuildProviderTree(*work));
            }
            return;
        }
        if (command == "cancel_model") {
            work->editing = false;
            dialog->UpdateForm(BuildProviderTree(*work));
            return;
        }
        if (command.rfind("edit|", 0) == 0) {
            work->editing = true;
            work->edit = LoadEdit(*work, command.substr(5));
            dialog->UpdateForm(BuildProviderTree(*work));
            return;
        }
        if (command.rfind("del|", 0) == 0) {
            std::vector<ai::ModelRecord>& models = ModelsOf(work->settings.assistant, work->provider);
            const std::string id = command.substr(4);
            models.erase(std::remove_if(models.begin(), models.end(),
                                        [&](const ai::ModelRecord& r) { return r.id == id; }),
                         models.end());
            if (work->settings.assistant.model == id) work->settings.assistant.model.clear();
            if (work->editing && work->edit.old_id == id) work->editing = false;
            dialog->UpdateForm(BuildProviderTree(*work));
        }
    };
    spec.on_closed = [work, owner, identity](int button, std::vector<ex::UiStateEntry> states) {
        if (button != 0 || !IsWindow(owner) || GetAppState(owner) != identity) return;
        ApplyStates(*work, states);
        if (work->editing) (void)ApplyEdit(*work);
        SaveProvider(*work);
        AiAgentKeyChanged();
        AiAssistantPrefsChanged(*GetAppState(owner));
        InvalidateRect(owner, nullptr, FALSE);
    };
    if (dialog->Show(owner, std::move(spec), s.darkMode, s.accentColor)) return;
    dialog->Destroy();
}

} // namespace pulse
