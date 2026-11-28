#include "ui/settings_rows.h"

#include <string>

#include "common/log.h"

namespace fve {
namespace {

nui::Component* Make(const RowStyle& s, const char* def) {
    nui::Component* c = s.frontEnd ? nui::CreateFrontEndComponent(def) : nui::CreateComponent(def);
    // Components created after their screen was built never get Initialise, which copies each
    // component's state-0 data (position, zoom, colour) into its live values: without it the
    // label, arrows and values stay at zoom 0 / alpha 0.
    if (c && s.initialise) nui::Initialise(c);
    return c;
}

int ItemOf(const SettingsRows::Row& r, int value) {
    for (int i = 0; i < (int)r.valueOfItem.size(); ++i)
        if (r.valueOfItem[i] == value) return i;
    return 0;
}

}  // namespace

bool SettingsRows::Create(const RowStyle& style, const char* tag) {
    m_tag = tag;
    auto& s = Settings::Get();
    for (int i = 0; i < (int)SettingId::Count; ++i) {
        const SettingId id = (SettingId)i;
        const SettingDef& d = s.Def(id);
        nui::Component* row = Make(style, style.rowDef);
        if (!row) {
            FVE_LOG("%s: row definition %s not available", tag, style.rowDef);
            return false;
        }
        Row r;
        r.id = id;
        r.row = nui::MakeCounted(row);
        nui::SetText(nui::FindChild(row, style.labelName), d.label);
        r.slider = nui::FindChild(row, style.sliderName);
        if (!r.slider || !nui::IsTextSlider(r.slider)) {
            FVE_LOG("%s: row definition %s has no text slider %s", tag, style.rowDef, style.sliderName);
            nui::Release(r.row);
            return false;
        }
        // Values: the row's own value texts first, then more from the game's value template.
        for (int v = 0; v < (int)d.values.size(); ++v) {
            std::wstring text = d.values[v].label;
            if (!s.IsAvailable(id, v)) text += L" (unavailable)";
            else if (d.apply == Apply::NextLaunch && v != s.ActiveIndex(id)) text += L" (restart)";
            const int item = (int)r.valueOfItem.size();
            nui::Component* t = item < nui::ChildCount(r.slider) ? nui::Child(r.slider, item) : nullptr;
            if (!t) {
                t = Make(style, style.itemDef);
                if (!t) break;
                nui::CountedPtr tp = nui::MakeCounted(t);
                nui::AddChild(r.slider, tp);
                nui::Release(tp);
            }
            nui::SetText(t, text.c_str());
            r.valueOfItem.push_back(v);
        }
        auto* b = static_cast<uint8_t*>(r.slider);
        // The borrowed slider's on-change actions (CTextSlider +0x16C) belong to the game setting
        // the row was made for; with them emptied a change runs nothing of the game's.
        *reinterpret_cast<uint32_t*>(b + 0x170) = *reinterpret_cast<uint32_t*>(b + 0x16C);
        // CTextSlider::Update re-reads its value every frame from the profile field named by the
        // definition's action type (+0x188); 0 = none, the slider keeps its own selection.
        *reinterpret_cast<uint32_t*>(b + 0x188) = 0;
        // Highest item; the arrow handlers stop or wrap there.
        *reinterpret_cast<int*>(b + 0x19C) = (int)r.valueOfItem.size() - 1;
        m_rows.push_back(r);
    }
    ShowCurrentValues();
    return true;
}

void SettingsRows::AddTo(nui::Component* list) {
    for (auto& r : m_rows) {
        nui::CountedPtr add = nui::Copy(r.row);
        nui::AddScrollingChild(list, add);
        nui::Release(add);
    }
}

void SettingsRows::ShowCurrentValues() {
    for (auto& r : m_rows) {
        r.shown = ItemOf(r, Settings::Get().Index(r.id));
        nui::PresetSliderIndex(r.slider, r.shown);
    }
}

void SettingsRows::TakeBaseline() {
    int differ = 0;
    for (auto& r : m_rows) {
        const int item = nui::SliderIndex(r.slider);
        if (item != ItemOf(r, Settings::Get().Index(r.id))) ++differ;
        r.shown = item;
    }
    if (differ) FVE_LOG("%s: %d row(s) opened on a value other than the setting's", m_tag, differ);
}

int SettingsRows::SaveChanges() {
    auto& s = Settings::Get();
    int saved = 0;
    for (auto& r : m_rows) {
        const int item = nui::SliderIndex(r.slider);
        if (item == r.shown || item < 0 || item >= (int)r.valueOfItem.size()) continue;
        if (s.Set(r.id, r.valueOfItem[item])) {
            r.shown = item;
            ++saved;
        } else {   // refused (unavailable here): back to the real value
            r.shown = ItemOf(r, s.Index(r.id));
            nui::ChangeSliderIndex(r.slider, r.shown);
        }
    }
    return saved;
}

void SettingsRows::Refresh() {
    for (auto& r : m_rows) {
        r.shown = ItemOf(r, Settings::Get().Index(r.id));
        nui::ChangeSliderIndex(r.slider, r.shown);
    }
}

bool SettingsRows::InUse() const {
    return !m_rows.empty() && m_rows[0].row.rb && *m_rows[0].row.rb > 1;
}

void SettingsRows::Disown() {
    for (auto& r : m_rows) {
        nui::Component* keep = r.row.ptr;   // still used to recognise the row
        nui::Release(r.row);
        r.row.ptr = keep;
    }
}

void SettingsRows::Retire() {
    static std::vector<nui::CountedPtr> retired;
    for (auto& r : m_rows)
        if (r.row.rb) retired.push_back(r.row);
    m_rows.clear();
}

}  // namespace fve
