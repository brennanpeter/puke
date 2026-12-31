#pragma once

#include <QDialog>
#include <QKeySequence>
#include <QList>
#include <QString>

#include <vector>

class QAction;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QMenuBar;
class QPushButton;
class QTableWidget;

namespace pukegui {

using KeyList = QList<QKeySequence>;

// The keyboard shortcuts of puke_gui's menu actions: what they are by
// default, the user's own (kept per user in puke's settings, not in
// projects), and which share a key.
//
// Actions in the menus' submenus (OFX plugins) aren't included. Keys that
// widgets handle themselves (the viewer's F and Home, Delete in its tools
// and the curve editor) aren't actions, so they can't be changed yet.
class Shortcuts {
public:
    struct Entry {
        QAction* action;
        QString id;     // what it's saved under: "File > Save As..."
        KeyList defaults;
    };

    // Every action straight in the menu bar's menus, with the shortcuts it
    // has now as its defaults.
    explicit Shortcuts(const QMenuBar& bar);

    const std::vector<Entry>& entries() const { return entries_; }

    // The user's shortcuts, from the settings, on the actions.
    void load();
    // Sets each action's shortcuts (in the order of entries()) and saves
    // the ones that aren't their defaults.
    void apply(const std::vector<KeyList>& keys);
    // The entries, other than `index`, that `key` would also trigger in the
    // same place (so it would do neither), given each entry's `keys`.
    std::vector<int> clashes(int index, const QKeySequence& key, const std::vector<KeyList>& keys) const;

    // Where they're saved: "shortcuts/<id>" in this file.
    static QString settingsFile();

private:
    std::vector<Entry> entries_;
};

// Edit > Keyboard Shortcuts: every action and its keys, to search, record a
// new key for, clear or set back to its default. Shows which other action
// a key is already used by. Changes apply on OK.
class ShortcutsDialog : public QDialog {
    Q_OBJECT
public:
    ShortcutsDialog(Shortcuts& shortcuts, QWidget* parent = nullptr);

    void accept() override;

private:
    void fill();            // the table, from keys_
    void filter();          // show the rows matching the search
    void selected();        // the row picked: show its key in the editor
    void setKeys(KeyList keys);  // for the selected row
    void showClashes();

    Shortcuts& shortcuts_;
    std::vector<KeyList> keys_;  // being edited, per entry
    QLineEdit* search_;
    QTableWidget* table_;
    QKeySequenceEdit* edit_;
    QPushButton* clear_;
    QPushButton* reset_;
    QLabel* clash_;
};

}  // namespace pukegui
