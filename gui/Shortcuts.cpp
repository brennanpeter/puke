#include "Shortcuts.h"

#include <QAction>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

namespace pukegui {

namespace {

// Where they're kept: puke's settings, per user (QSettings(kOrg, kApp)).
constexpr const char* kOrg = "puke";
constexpr const char* kApp = "puke";

QString plain(QString text) { return text.remove('&'); }

QString keysText(const KeyList& keys) {
    QStringList parts;
    for (const QKeySequence& k : keys) parts << k.toString(QKeySequence::NativeText);
    return parts.join(", ");
}

// The widgets an action's shortcut works in; none for the whole window.
std::vector<QWidget*> places(const QAction* a) {
    std::vector<QWidget*> out;
    if (a->shortcutContext() != Qt::WidgetWithChildrenShortcut && a->shortcutContext() != Qt::WidgetShortcut)
        return out;
    for (QObject* o : a->associatedObjects())
        if (auto* w = qobject_cast<QWidget*>(o); w && !qobject_cast<QMenu*>(w)) out.push_back(w);
    return out;
}

// Whether two actions' shortcuts can be pressed in the same place.
bool overlap(const QAction* a, const QAction* b) {
    const auto pa = places(a), pb = places(b);
    if (pa.empty() || pb.empty()) return true;
    for (QWidget* x : pa)
        for (QWidget* y : pb)
            if (x == y || x->isAncestorOf(y) || y->isAncestorOf(x)) return true;
    return false;
}

}  // namespace

Shortcuts::Shortcuts(const QMenuBar& bar) {
    for (QAction* top : bar.actions()) {
        QMenu* menu = top->menu();
        if (!menu) continue;
        for (QAction* a : menu->actions()) {
            if (a->isSeparator() || a->menu()) continue;
            entries_.push_back({a, plain(menu->title()) + " > " + plain(a->text()), a->shortcuts()});
        }
    }
}

QString Shortcuts::settingsFile() {
    QSettings s(kOrg, kApp);
    return s.fileName();
}

void Shortcuts::load() {
    QSettings s(kOrg, kApp);
    s.beginGroup("shortcuts");
    for (const Entry& e : entries_) {
        if (!s.contains(e.id)) continue;
        const QStringList saved = s.value(e.id).toStringList();
        KeyList keys;
        if (saved != QStringList{"none"})
            for (const QString& k : saved)
                if (QKeySequence seq(k, QKeySequence::PortableText); !seq.isEmpty()) keys << seq;
        e.action->setShortcuts(keys);
    }
}

void Shortcuts::apply(const std::vector<KeyList>& keys) {
    QSettings s(kOrg, kApp);
    s.beginGroup("shortcuts");
    for (std::size_t i = 0; i < entries_.size() && i < keys.size(); ++i) {
        const Entry& e = entries_[i];
        e.action->setShortcuts(keys[i]);
        if (keys[i] == e.defaults) {
            s.remove(e.id);
            continue;
        }
        QStringList saved;
        for (const QKeySequence& k : keys[i]) saved << k.toString(QKeySequence::PortableText);
        s.setValue(e.id, saved.isEmpty() ? QStringList{"none"} : saved);
    }
}

std::vector<int> Shortcuts::clashes(int index, const QKeySequence& key, const std::vector<KeyList>& keys) const {
    std::vector<int> out;
    if (key.isEmpty()) return out;
    for (int j = 0; j < int(entries_.size()); ++j)
        if (j != index && keys[j].contains(key) && overlap(entries_[index].action, entries_[j].action))
            out.push_back(j);
    return out;
}

// --- the dialog

ShortcutsDialog::ShortcutsDialog(Shortcuts& shortcuts, QWidget* parent) : QDialog(parent), shortcuts_(shortcuts) {
    setObjectName("shortcutsDialog");
    setWindowTitle("Keyboard Shortcuts");
    resize(560, 620);
    for (const auto& e : shortcuts_.entries()) keys_.push_back(e.action->shortcuts());

    search_ = new QLineEdit;
    search_->setObjectName("shortcutsSearch");
    search_->setPlaceholderText("Search actions or keys");
    search_->setClearButtonEnabled(true);
    table_ = new QTableWidget(0, 2);
    table_->setObjectName("shortcutsTable");
    table_->setHorizontalHeaderLabels({"Action", "Shortcut"});
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->verticalHeader()->hide();
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);

    edit_ = new QKeySequenceEdit;
    edit_->setObjectName("shortcutEdit");
    edit_->setToolTip("Click, then press the new key");
    clear_ = new QPushButton("Clear");
    clear_->setObjectName("shortcutClear");
    reset_ = new QPushButton("Default");
    reset_->setObjectName("shortcutDefault");
    clash_ = new QLabel;
    clash_->setObjectName("shortcutClash");
    clash_->setWordWrap(true);
    clash_->setStyleSheet("color: #f08060");

    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel("Shortcut:"));
    row->addWidget(edit_, 1);
    row->addWidget(clear_);
    row->addWidget(reset_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    QPushButton* resetAll = buttons->addButton("Reset All", QDialogButtonBox::ResetRole);
    resetAll->setObjectName("shortcutsResetAll");
    resetAll->setToolTip("Every action back to its default keys");

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(search_);
    layout->addWidget(table_, 1);
    layout->addLayout(row);
    layout->addWidget(clash_);
    layout->addWidget(buttons);

    connect(search_, &QLineEdit::textChanged, this, &ShortcutsDialog::filter);
    connect(table_, &QTableWidget::itemSelectionChanged, this, &ShortcutsDialog::selected);
    connect(edit_, &QKeySequenceEdit::keySequenceChanged, this, [this](const QKeySequence& k) {
        setKeys(k.isEmpty() ? KeyList{} : KeyList{k});
    });
    connect(clear_, &QPushButton::clicked, this, [this] {
        setKeys({});
        selected();
    });
    connect(reset_, &QPushButton::clicked, this, [this] {
        if (const int i = table_->currentRow(); i >= 0) setKeys(shortcuts_.entries()[i].defaults);
        selected();
    });
    connect(resetAll, &QPushButton::clicked, this, [this] {
        for (std::size_t i = 0; i < keys_.size(); ++i) keys_[i] = shortcuts_.entries()[i].defaults;
        fill();
        selected();
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &ShortcutsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &ShortcutsDialog::reject);

    table_->setRowCount(int(keys_.size()));
    fill();
    selected();
}

void ShortcutsDialog::fill() {
    const auto& entries = shortcuts_.entries();
    for (int i = 0; i < int(entries.size()); ++i) {
        if (!table_->item(i, 0)) {
            table_->setItem(i, 0, new QTableWidgetItem(entries[i].id));
            table_->setItem(i, 1, new QTableWidgetItem);
        }
        QTableWidgetItem* keys = table_->item(i, 1);
        keys->setText(keysText(keys_[i]));
        bool clashing = false;
        for (const QKeySequence& k : keys_[i]) clashing = clashing || !shortcuts_.clashes(i, k, keys_).empty();
        keys->setForeground(clashing ? QColor(0xf0, 0x80, 0x60) : table_->palette().text().color());
        keys->setToolTip(clashing ? "Another action uses this key in the same place: pressing it does neither"
                                  : QString());
        // Changed from its default: in bold.
        QFont font = keys->font();
        font.setBold(keys_[i] != entries[i].defaults);
        keys->setFont(font);
    }
    filter();
}

void ShortcutsDialog::filter() {
    const QString text = search_->text().trimmed();
    for (int i = 0; i < table_->rowCount(); ++i)
        table_->setRowHidden(i, !text.isEmpty() && !table_->item(i, 0)->text().contains(text, Qt::CaseInsensitive) &&
                                    !table_->item(i, 1)->text().contains(text, Qt::CaseInsensitive));
}

void ShortcutsDialog::selected() {
    const int i = table_->currentRow();
    const bool any = i >= 0 && !table_->selectedItems().isEmpty();
    edit_->setEnabled(any);
    clear_->setEnabled(any && !keys_[i].isEmpty());
    reset_->setEnabled(any && keys_[i] != shortcuts_.entries()[i].defaults);
    {
        QSignalBlocker block(edit_);
        edit_->setKeySequence(any && !keys_[i].isEmpty() ? keys_[i].front() : QKeySequence());
    }
    showClashes();
}

void ShortcutsDialog::setKeys(KeyList keys) {
    const int i = table_->currentRow();
    if (i < 0 || table_->selectedItems().isEmpty()) return;
    keys_[i] = std::move(keys);
    fill();
    clear_->setEnabled(!keys_[i].isEmpty());
    reset_->setEnabled(keys_[i] != shortcuts_.entries()[i].defaults);
    showClashes();
}

void ShortcutsDialog::showClashes() {
    const int i = table_->currentRow();
    QStringList lines;
    if (i >= 0 && !table_->selectedItems().isEmpty())
        for (const QKeySequence& k : keys_[i])
            for (int j : shortcuts_.clashes(i, k, keys_))
                lines << QString("%1 is also %2's: pressing it will do neither until one of them is changed.")
                             .arg(k.toString(QKeySequence::NativeText), shortcuts_.entries()[j].id);
    clash_->setText(lines.join("\n"));
    clash_->setVisible(!lines.isEmpty());
}

void ShortcutsDialog::accept() {
    shortcuts_.apply(keys_);
    QDialog::accept();
}

}  // namespace pukegui
