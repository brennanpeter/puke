#pragma once

#include <QScrollArea>

class QFormLayout;

#include <functional>
#include <memory>
#include <vector>

namespace puke {
class Node;
class ReadNode;
}

namespace pukegui {

class Document;
class OverlayRenderer;

// Edits the selected node's parameters. The controls come from the node
// type's ParamSpecs: a bold label means the value is set (rather than the
// default), and its reset button clears it. An OFX parameter with a custom
// interface (a parameter interact) shows that instead of the usual control.
class PropertiesPanel : public QScrollArea {
    Q_OBJECT
public:
    PropertiesPanel(Document& doc, QWidget* parent = nullptr);
    ~PropertiesPanel() override;

private:
    void rebuild();
    void addAutoColorSpace(QFormLayout* form, puke::ReadNode& read);
    void refresh();  // re-read values into the existing controls
    OverlayRenderer& renderer();  // for parameter interacts, made on first use

    Document& doc_;
    puke::Node* node_ = nullptr;
    std::vector<std::function<void()>> refreshers_;
    std::unique_ptr<OverlayRenderer> renderer_;
};

}  // namespace pukegui
