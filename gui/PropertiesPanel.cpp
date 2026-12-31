#include "PropertiesPanel.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

#include "Document.h"
#include "OverlayRenderer.h"
#include "ParamInteractWidget.h"
#include "puke/color/ColorConfig.h"
#include "puke/core/FramePattern.h"
#include "puke/nodes/ReadNode.h"
#include "puke/ofx/Overlay.h"

namespace pukegui {

namespace {

using Kind = puke::ParamSpec::Kind;

// Reading a stored value leniently, the way the nodes themselves do: an int
// where a double is expected, one number for every component, and so on.
double asNumber(const puke::ParamValue& v) {
    if (auto* d = std::get_if<double>(&v)) return *d;
    if (auto* i = std::get_if<int>(&v)) return *i;
    if (auto* b = std::get_if<bool>(&v)) return *b;
    return 0;
}
std::array<double, 4> asComponents(const puke::ParamValue& v) {
    if (auto* c = std::get_if<puke::Color>(&v)) return *c;
    if (auto* p = std::get_if<puke::Vec2>(&v)) return {(*p)[0], (*p)[1], 0, 0};
    const double n = asNumber(v);
    return {n, n, n, n};
}
QString asText(const puke::ParamValue& v) {
    return std::visit(
        [](const auto& x) -> QString {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, std::string>) return QString::fromStdString(x);
            else if constexpr (std::is_same_v<T, bool>) return x ? "true" : "false";
            else if constexpr (std::is_same_v<T, puke::Vec2> || std::is_same_v<T, puke::Color>) {
                QStringList parts;
                for (double d : x) parts << QString::number(d);
                return parts.join(", ");
            } else {
                return QString::number(x);
            }
        },
        v);
}

// Dragging up or down on a number box changes its value: one step of its
// arrows every 4 pixels, ten times finer with Shift, ten times coarser with
// Ctrl. A click, or a drag sideways, still places the cursor or selects
// text for typing. (Each value goes to the document as it changes; a run of
// them is one undo step.)
class DragToChange : public QObject {
public:
    explicit DragToChange(QAbstractSpinBox* box) : QObject(box), box_(box), edit_(box->findChild<QLineEdit*>()) {
        if (edit_) edit_->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject*, QEvent* e) override {
        switch (e->type()) {
            case QEvent::MouseButtonPress:
                if (static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {
                    pressed_ = true, dragging_ = false;
                    restart(static_cast<QMouseEvent*>(e));
                }
                return false;
            case QEvent::MouseMove: {
                auto* m = static_cast<QMouseEvent*>(e);
                if (!pressed_ || !(m->buttons() & Qt::LeftButton)) return false;
                const QPointF moved = m->position() - from_;
                if (!dragging_) {
                    // Only once it's clearly moving up or down.
                    if (std::abs(moved.y()) < kStart || std::abs(moved.y()) <= std::abs(moved.x())) return false;
                    dragging_ = true;
                    edit_->deselect();
                    edit_->setCursor(Qt::SizeVerCursor);
                    restart(m);
                    return true;
                }
                if (m->modifiers() != modifiers_) restart(m);  // a new speed from here
                double steps = -(m->position().y() - from_.y()) / kPixelsPerStep;
                if (modifiers_ & Qt::ShiftModifier) steps *= 0.1;
                else if (modifiers_ & Qt::ControlModifier) steps *= 10;
                setValue(start_ + steps * step());
                return true;
            }
            case QEvent::MouseButtonRelease:
                if (dragging_) edit_->unsetCursor();
                pressed_ = dragging_ = false;
                return false;
            default:
                return false;
        }
    }

private:
    static constexpr double kStart = 3;          // pixels before a press becomes a drag
    static constexpr double kPixelsPerStep = 4;  // pixels for each step of the arrows

    void restart(const QMouseEvent* m) {
        from_ = m->position();
        modifiers_ = m->modifiers();
        start_ = value();
    }
    double value() const {
        if (auto* d = qobject_cast<QDoubleSpinBox*>(box_)) return d->value();
        auto* i = qobject_cast<QSpinBox*>(box_);
        // An optional one shown "(unset)" (at its minimum) starts from 0.
        if (i->value() == i->minimum() && !i->specialValueText().isEmpty()) return 0;
        return i->value();
    }
    double step() const {
        if (auto* d = qobject_cast<QDoubleSpinBox*>(box_)) return d->singleStep();
        return qobject_cast<QSpinBox*>(box_)->singleStep();
    }
    void setValue(double v) {
        if (auto* d = qobject_cast<QDoubleSpinBox*>(box_)) d->setValue(v);
        else qobject_cast<QSpinBox*>(box_)->setValue(int(std::lround(v)));
    }

    QAbstractSpinBox* box_;
    QLineEdit* edit_;
    bool pressed_ = false, dragging_ = false;
    QPointF from_;
    Qt::KeyboardModifiers modifiers_;
    double start_ = 0;
};

QDoubleSpinBox* numberBox(double min, double max, bool compact = false) {
    auto* box = new QDoubleSpinBox;
    box->setRange(-1e9, 1e9);
    box->setDecimals(compact ? 3 : 4);
    box->setSingleStep(std::max(0.001, (max - min) / 100));
    box->setKeyboardTracking(false);  // one edit per Enter, not per keystroke
    new DragToChange(box);
    if (compact) {  // several in a row (Vec2, Color): no arrows, drag or type instead
        box->setButtonSymbols(QAbstractSpinBox::NoButtons);
        box->setMinimumWidth(48);
        box->setMaximumWidth(64);
    } else {
        box->setMinimumWidth(70);
    }
    return box;
}

}  // namespace

PropertiesPanel::PropertiesPanel(Document& doc, QWidget* parent) : QScrollArea(parent), doc_(doc) {
    setObjectName("properties");
    setWidgetResizable(true);
    setMinimumWidth(360);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(&doc_, &Document::selectionChanged, this, &PropertiesPanel::rebuild);
    connect(&doc_, &Document::structureChanged, this, &PropertiesPanel::rebuild);
    connect(&doc_, &Document::paramChanged, this, [this](puke::Node* n) {
        if (n == node_) refresh();
    });
    connect(&doc_, &Document::frameChanged, this, &PropertiesPanel::refresh);  // animated values
    connect(&doc_, &Document::settingsChanged, this, &PropertiesPanel::refresh);  // Read's auto color space
    rebuild();
}

PropertiesPanel::~PropertiesPanel() {
    delete takeWidget();  // the parameter interacts, while their renderer is still here
}

OverlayRenderer& PropertiesPanel::renderer() {
    if (!renderer_) renderer_ = std::make_unique<OverlayRenderer>();
    return *renderer_;
}

void PropertiesPanel::refresh() {
    for (auto& f : refreshers_) f();
}

// Under a Read's colorspace: what "auto" chose for the file and why, since
// that decides how the footage looks. It opens the file, so only when
// something it depends on changes, not on every frame.
void PropertiesPanel::addAutoColorSpace(QFormLayout* form, puke::ReadNode& read) {
    auto* note = new QLabel;
    note->setObjectName("autoColorSpace");
    note->setWordWrap(true);
    note->setStyleSheet("color: #999;");
    form->addRow("", note);
    auto last = std::make_shared<std::string>("\n");  // nothing shown yet
    refreshers_.push_back([this, note, &read, last] {
        const puke::RenderContext ctx = doc_.settings().context(doc_.frame());
        std::string path;
        try {
            path = read.resolvePath(ctx);
        } catch (const puke::Error&) {
        }
        const std::string state = path + '\n' + read.param<std::string>("colorspace", "auto") + '\n' +
                                  ctx.floatColorSpace;
        if (state == *last) return;
        *last = state;
        QString text;
        try {
            if (const auto chosen = read.autoColorSpace(ctx)) {
                std::string name = chosen->colorspace;
                try {
                    name = puke::ColorConfig::current()->resolve(name);  // a role: the space it names
                } catch (const puke::Error&) {
                }
                text = QString("auto chose %1: %2").arg(QString::fromStdString(name), QString::fromStdString(chosen->reason));
            }
        } catch (const puke::Error&) {
        }  // no file yet, or it can't be opened: the viewer says so
        note->setText(text);
        note->setVisible(!text.isEmpty());
    });
}

void PropertiesPanel::rebuild() {
    refreshers_.clear();
    node_ = doc_.selected();
    auto* page = new QWidget;
    auto* outer = new QVBoxLayout(page);

    if (!node_) {
        auto* hint = new QLabel("Select a node to edit its parameters.\n\n"
                                "Tab in the node graph creates a node.");
        hint->setAlignment(Qt::AlignCenter);
        hint->setStyleSheet("color: #888;");
        outer->addWidget(hint);
        outer->addStretch();
        setWidget(page);
        return;
    }

    // The node's name, editable (Enter renames), and its type.
    auto* titleRow = new QHBoxLayout;
    auto* nameEdit = new QLineEdit(QString::fromStdString(node_->name()));
    nameEdit->setObjectName("nodeName");
    QFont bold = nameEdit->font();
    bold.setBold(true);
    nameEdit->setFont(bold);
    auto* typeLabel = new QLabel(QString::fromStdString(node_->typeName()));
    typeLabel->setStyleSheet("color: #999;");
    titleRow->addWidget(nameEdit, 1);
    titleRow->addWidget(typeLabel);
    outer->addLayout(titleRow);
    connect(nameEdit, &QLineEdit::editingFinished, this, [this, nameEdit] {
        puke::Node* node = node_;
        const std::string name = nameEdit->text().trimmed().toStdString();
        if (!node || name == node->name()) return;
        // Renaming rebuilds this panel, deleting the field whose signal
        // we're in: do it once the signal is over.
        QMetaObject::invokeMethod(this, [this, node, name, nameEdit] {
            if (node_ != node) return;
            try {
                doc_.renameNode(*node, name);
            } catch (const puke::Error& e) {
                nameEdit->setText(QString::fromStdString(node->name()));
                QMessageBox::warning(this, "Rename", QString::fromStdString(e.what()));
            }
        }, Qt::QueuedConnection);
    });

    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    outer->addLayout(form);
    puke::Node& node = *node_;

    std::vector<std::string> described;
    std::vector<puke::ParamSpec> specs;
    try {
        specs = node.paramSpecs();
    } catch (const puke::Error&) {
    }

    for (const puke::ParamSpec& spec : specs) {
        described.push_back(spec.name);
        const std::string key = spec.name;
        auto* label = new QLabel(QString::fromStdString(spec.label.empty() ? spec.name : spec.label));
        label->setToolTip(QString::fromStdString(spec.hint));
        auto* reset = new QToolButton;
        reset->setObjectName(QString::fromStdString("reset_" + key));
        reset->setText(QString::fromUtf8("↺"));
        reset->setToolTip("Reset to default");
        reset->setAutoRaise(true);
        connect(reset, &QToolButton::clicked, this, [this, &node, key] { doc_.clearParam(node, key); });

        auto* row = new QWidget;
        row->setObjectName(QString::fromStdString("param_" + key));
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);

        // The value shown: the node's at the current frame, or the default.
        auto current = [this, &node, key, def = spec.defaultValue]() -> puke::ParamValue {
            return node.valueAt(key, doc_.frame()).value_or(def);
        };

        // The key button: hollow when not animated, hollow and coloured when
        // animated between keys, filled on a key. Click sets or removes a key
        // at the current frame; right-click for interpolation and more.
        auto* keyButton = new QToolButton;
        keyButton->setObjectName(QString::fromStdString("key_" + key));
        keyButton->setAutoRaise(true);
        keyButton->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(keyButton, &QToolButton::clicked, this, [this, &node, key, current] {
            const puke::Curve* c = node.curve(key);
            if (c && c->keyAt(doc_.frame())) doc_.removeKey(node, key);
            else doc_.setKey(node, key, current());
        });
        connect(keyButton, &QToolButton::customContextMenuRequested, this, [this, &node, key, current, keyButton](QPoint at) {
            const puke::Curve* c = node.curve(key);
            const puke::Curve::Key* k = c ? c->keyAt(doc_.frame()) : nullptr;
            QMenu menu;
            menu.addAction("Set key", [this, &node, key, current] { doc_.setKey(node, key, current()); });
            menu.addAction("Delete key", [this, &node, key] { doc_.removeKey(node, key); })->setEnabled(k != nullptr);
            menu.addAction("Remove animation", [this, &node, key] { doc_.removeAnimation(node, key); })->setEnabled(c != nullptr);
            menu.addSeparator();
            using I = puke::Curve::Interp;
            for (auto [interp, name] : {std::pair{I::Smooth, "Smooth"}, {I::Linear, "Linear"}, {I::Constant, "Constant"}}) {
                QAction* a = menu.addAction(name, [this, &node, key, interp] { doc_.setInterp(node, key, interp); });
                a->setCheckable(true);
                a->setChecked(k && k->interp == interp);
                a->setEnabled(k != nullptr);
            }
            menu.exec(keyButton->mapToGlobal(at));
        });
        std::function<void()> refreshValue;

        // A plugin's own interface for the parameter replaces the usual control.
        std::unique_ptr<puke::ofx::ParamInteract> interact;
        try {
            interact = puke::ofx::ParamInteract::create(node, key);
        } catch (const std::exception&) {
        }
        if (interact) {
            auto* area = new ParamInteractWidget(doc_, renderer(), std::move(interact));
            area->setObjectName(QString::fromStdString("interact_" + key));
            h->addWidget(area, 1);
            refreshValue = [area] { area->update(); };
        } else switch (spec.kind) {
            case Kind::Bool: {
                auto* box = new QCheckBox;
                h->addWidget(box);
                h->addStretch();
                connect(box, &QCheckBox::toggled, this, [this, &node, key](bool on) { doc_.setParam(node, key, on); });
                refreshValue = [box, current] {
                    QSignalBlocker b(box);
                    box->setChecked(asNumber(current()) != 0);
                };
                break;
            }
            case Kind::Int: {
                auto* box = new QSpinBox;
                box->setRange(-1000000, 1000000);
                box->setKeyboardTracking(false);
                new DragToChange(box);
                if (spec.optional) {
                    box->setMinimum(-1000001);
                    box->setSpecialValueText("(unset)");
                }
                h->addWidget(box);
                h->addStretch();
                connect(box, &QSpinBox::valueChanged, this, [this, &node, key, box](int v) {
                    if (v == box->minimum() && !box->specialValueText().isEmpty()) doc_.clearParam(node, key);
                    else doc_.setParam(node, key, v);
                });
                const bool optional = spec.optional;
                refreshValue = [this, box, current, &node, key, optional] {
                    QSignalBlocker b(box);
                    if (optional && !node.valueAt(key, doc_.frame())) box->setValue(box->minimum());
                    else box->setValue(static_cast<int>(asNumber(current())));
                };
                break;
            }
            case Kind::Double: {
                auto* box = numberBox(spec.min, spec.max);
                auto* slider = new QSlider(Qt::Horizontal);
                slider->setRange(0, 1000);
                h->addWidget(box);
                h->addWidget(slider, 1);
                const double lo = spec.min, hi = spec.max > spec.min ? spec.max : spec.min + 1;
                connect(box, &QDoubleSpinBox::valueChanged, this, [this, &node, key](double v) { doc_.setParam(node, key, v); });
                connect(slider, &QSlider::valueChanged, this, [box, lo, hi](int s) { box->setValue(lo + (hi - lo) * s / 1000.0); });
                refreshValue = [box, slider, current, lo, hi] {
                    QSignalBlocker b1(box), b2(slider);
                    const double v = asNumber(current());
                    box->setValue(v);
                    slider->setValue(static_cast<int>(std::lround(std::clamp((v - lo) / (hi - lo), 0.0, 1.0) * 1000)));
                };
                break;
            }
            case Kind::Vec2:
            case Kind::Color: {
                const int n = spec.kind == Kind::Vec2 ? 2 : 4;
                std::vector<QDoubleSpinBox*> boxes;
                for (int i = 0; i < n; ++i) {
                    auto* box = numberBox(spec.min, spec.max, true);
                    box->setToolTip(spec.kind == Kind::Vec2 ? (i ? "y" : "x") : QString("rgba"[i]));
                    h->addWidget(box);
                    boxes.push_back(box);
                }
                QLabel* swatch = nullptr;
                if (spec.kind == Kind::Color) {
                    swatch = new QLabel;
                    swatch->setFixedSize(16, 16);
                    h->addWidget(swatch);
                    // Picking from the viewer (see Document::colorPick).
                    auto* pick = new QToolButton;
                    pick->setObjectName(QString::fromStdString("pick_" + key));
                    pick->setText("Pick");
                    pick->setCheckable(true);
                    pick->setAutoRaise(true);
                    pick->setToolTip("Pick from the viewer: click a pixel, or drag a box for its average. "
                                     "View the plate rather than this node. Escape or click again to stop.");
                    connect(pick, &QToolButton::toggled, this, [this, key](bool on) {
                        if (on) doc_.setColorPick(key);
                        else if (doc_.colorPick() == key) doc_.setColorPick({});
                    });
                    auto showPicking = [this, pick, key] {
                        QSignalBlocker b(pick);
                        pick->setChecked(doc_.colorPick() == key);
                    };
                    showPicking();
                    connect(&doc_, &Document::colorPickChanged, pick, showPicking);
                    h->addWidget(pick);
                }
                const bool isColor = spec.kind == Kind::Color;
                for (auto* box : boxes)
                    connect(box, &QDoubleSpinBox::valueChanged, this, [this, &node, key, boxes, isColor](double) {
                        if (isColor)
                            doc_.setParam(node, key, puke::Color{boxes[0]->value(), boxes[1]->value(), boxes[2]->value(), boxes[3]->value()});
                        else
                            doc_.setParam(node, key, puke::Vec2{boxes[0]->value(), boxes[1]->value()});
                    });
                refreshValue = [boxes, swatch, current] {
                    const auto c = asComponents(current());
                    for (std::size_t i = 0; i < boxes.size(); ++i) {
                        QSignalBlocker b(boxes[i]);
                        boxes[i]->setValue(c[i]);
                    }
                    if (swatch) {  // a rough preview: clamped, with a 2.2 gamma
                        auto ch = [](double v) { return int(std::pow(std::clamp(v, 0.0, 1.0), 1 / 2.2) * 255); };
                        swatch->setStyleSheet(QString("background: rgb(%1,%2,%3); border: 1px solid #222;")
                                                  .arg(ch(c[0])).arg(ch(c[1])).arg(ch(c[2])));
                    }
                };
                break;
            }
            case Kind::Choice: {
                auto* box = new QComboBox;
                box->setEditable(spec.openChoice);
                for (const auto& o : spec.options) box->addItem(QString::fromStdString(o));
                h->addWidget(box, 1);
                auto apply = [this, &node, key](const QString& text) {
                    doc_.setParam(node, key, text.toStdString());
                };
                connect(box, &QComboBox::activated, this, [box, apply](int) { apply(box->currentText()); });
                if (spec.openChoice && box->lineEdit())
                    connect(box->lineEdit(), &QLineEdit::editingFinished, this, [box, apply] { apply(box->currentText()); });
                // (A choice stored as an index, e.g. from a script, shows by index.)
                refreshValue = [box, current] {
                    QSignalBlocker b(box);
                    const puke::ParamValue v = current();
                    if (auto* i = std::get_if<int>(&v)) {
                        box->setCurrentIndex(*i);
                        return;
                    }
                    const QString text = asText(v);
                    const int i = box->findText(text);
                    if (i >= 0) box->setCurrentIndex(i);
                    else if (box->isEditable()) box->setEditText(text);
                };
                break;
            }
            case Kind::String:
            case Kind::Path:  // edited by drawing in the viewer; the text is there to read or paste
            case Kind::File: {
                auto* edit = new QLineEdit;
                h->addWidget(edit, 1);
                // A Read's file also sets its frame range, from the files on disk.
                const bool readFile = spec.kind == Kind::File && std::string(node.typeName()) == "Read";
                connect(edit, &QLineEdit::editingFinished, this, [this, &node, key, edit, readFile] {
                    if (readFile) doc_.setReadFile(node, edit->text().toStdString(), false);
                    else doc_.setParam(node, key, edit->text().toStdString());
                });
                if (spec.kind == Kind::File) {
                    auto* browse = new QToolButton;
                    browse->setText("...");
                    h->addWidget(browse);
                    const bool saving = std::string(node.typeName()) == "Write";
                    browse->setObjectName(QString::fromStdString("browse_" + key));
                    connect(browse, &QToolButton::clicked, this, [this, &node, key, edit, saving, readFile] {
                        // The dialog opens where the current file is (a pattern's folder too).
                        const QString start = QString::fromStdString(doc_.settings().context(doc_.frame()).filePath(
                            puke::expandFramePattern(edit->text().toStdString(), static_cast<int>(node.numberParam("first", 1)))));
                        const QString f = saving ? QFileDialog::getSaveFileName(this, "Output file", start)
                                                 : QFileDialog::getOpenFileName(this, "File", start);
                        if (f.isEmpty()) return;
                        // One frame of a sequence picks the whole sequence.
                        if (readFile) doc_.setReadFile(node, f.toStdString(), true);
                        else doc_.setParam(node, key, f.toStdString());
                    });
                }
                if (readFile) {
                    auto* reload = new QToolButton;
                    reload->setText("Reload");
                    reload->setObjectName(QString::fromStdString("reload_" + key));
                    reload->setToolTip("Read the files from disk again (they're shown again by themselves when "
                                       "they change, but a network drive may not say so)");
                    h->addWidget(reload);
                    connect(reload, &QToolButton::clicked, this, [this, &node] { doc_.reloadReads({&node}); });
                }
                refreshValue = [edit, current] {
                    QSignalBlocker b(edit);
                    edit->setText(asText(current()));
                };
                break;
            }
        }
        h->addWidget(keyButton);
        h->addWidget(reset);
        form->addRow(label, row);
        if (key == "colorspace")
            if (auto* read = dynamic_cast<puke::ReadNode*>(&node)) addAutoColorSpace(form, *read);

        refreshers_.push_back([this, refreshValue, label, reset, keyButton, &node, key] {
            refreshValue();
            const puke::Curve* c = node.curve(key);
            const bool set = c || node.hasParam(key);
            QFont f = label->font();
            f.setBold(set);
            label->setFont(f);
            reset->setEnabled(set);
            const bool onKey = c && c->keyAt(doc_.frame());
            keyButton->setText(onKey ? QString::fromUtf8("◆") : QString::fromUtf8("◇"));
            keyButton->setStyleSheet(c ? "color: #f0a040;" : "color: #777;");
            keyButton->setToolTip(!c ? "Animate: set a key at this frame"
                                     : onKey ? "Delete the key at this frame (right-click for more)"
                                             : "Set a key at this frame (right-click for more)");
        });
    }

    // Parameters the node type doesn't describe (set by a script, say):
    // shown so nothing is hidden, but not editable here.
    QStringList extra;
    for (const auto& [key, value] : node.params())
        if (std::find(described.begin(), described.end(), key) == described.end())
            extra << QString("%1 = %2").arg(QString::fromStdString(key), asText(value));
    if (!extra.isEmpty()) {
        auto* other = new QLabel("Other parameters:\n" + extra.join("\n"));
        other->setStyleSheet("color: #999;");
        outer->addWidget(other);
    }

    outer->addStretch();
    setWidget(page);
    refresh();
}

}  // namespace pukegui
