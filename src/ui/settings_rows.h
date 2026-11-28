// The mod's settings as rows of one of the game's own option lists.
//
// One implementation serves every place the settings appear: the main menu's Video Options and
// the in-game (PC Options) Video Options.
// Each place supplies the game definition its rows are built from (an On/Off row the game ships
// but does not use there), so the rows look, sound and navigate exactly like the retail rows.
//
// A row shows the current value when its page opens and saves a change as soon as it is made,
// the same in both places, so nothing depends on how the page is left.
#pragma once
#include <vector>

#include "settings/settings.h"
#include "ui/nui.h"

namespace fve {

struct RowStyle {
    const char* rowDef;      // the row (a table holding a label and a text slider)
    const char* labelName;   // the label inside it
    const char* sliderName;  // the text slider inside it
    const char* itemDef;     // a value text, for settings with more values than the row has
    bool frontEnd;           // definitions from frontend.bin instead of game.bin
    bool initialise;         // the row is created after its screen was built (run Initialise)
};

class SettingsRows {
public:
    struct Row {
        SettingId id;
        nui::CountedPtr row;               // our reference keeps the component alive
        nui::Component* slider = nullptr;
        std::vector<int> valueOfItem;      // slider item -> setting value index
        int shown = -1;                    // the item the row showed when last checked
    };

    // Creates one row per setting (not yet in any list). False if the definitions are missing.
    bool Create(const RowStyle& style, const char* tag);
    // Adds the rows to `list` as selectable entries, below the game's own.
    void AddTo(nui::Component* list);
    // Before the page activates: every row shows its setting's current value.
    void ShowCurrentValues();
    // The page is up: the values the rows show now are the baseline for changes.
    void TakeBaseline();
    // Saves every row whose value moved off its baseline. Returns the number saved.
    int SaveChanges();
    // Puts every row back on its setting's value (Restore Defaults, refused values).
    void Refresh();
    // The rows are still held by a live list (our reference plus at least one more).
    bool InUse() const;
    // Drops our references, leaving the rows to the list that holds them (the game then deletes
    // them with the list). After this only the slider pointers are kept; the caller must know
    // the list is alive before using them.
    void Disown();
    // Forgets the rows. Their last reference is never dropped by us: the game deletes UI
    // components in a deferred pass and may still point at them, so they are kept (a few KB).
    void Retire();

    std::vector<Row>& rows() { return m_rows; }
    bool empty() const { return m_rows.empty(); }

private:
    std::vector<Row> m_rows;
    const char* m_tag = "";
};

}  // namespace fve
