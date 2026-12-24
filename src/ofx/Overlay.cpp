#include "puke/ofx/Overlay.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

#include "OfxInternal.h"
#include "OfxNode.h"
#include "ofxDrawSuite.h"
#include "ofxImageEffect.h"
#include "ofxInteract.h"
#include "ofxKeySyms.h"
#include "ofxOld.h"  // kOfxInteractPropViewportSize: deprecated, but older plugins read it

namespace puke::ofx {

// The interact's property set; OfxInteractHandle points at one of these.
struct InteractProps : PropertySet {
    Overlay::Impl* owner = nullptr;  // null for a descriptor
    OfxInteractHandle interactHandle() { return reinterpret_cast<OfxInteractHandle>(this); }
    static InteractProps* from(OfxInteractHandle h) { return reinterpret_cast<InteractProps*>(h); }
};

// What overlays and parameter interacts share: one interact instance.
struct Overlay::Impl {
    OfxNode* node = nullptr;
    OfxPluginEntryPoint* entry = nullptr;
    Param* param = nullptr;  // a parameter interact's parameter; null for an overlay
    bool drawSuite = false;  // drawn with the Draw suite (OverlayInteractV2), not OpenGL
    InteractProps props;
    bool redraw = false;

    // An instance of the interact at `entry`, described once per plugin and
    // `key` (a parameter's name; empty for the overlay). Null if the plugin
    // fails to describe or create it.
    static std::unique_ptr<Impl> make(OfxNode& node, void* entry, const std::string& key);
    ~Impl();

    // Runs an interact action; returns its status (failures: false to the caller).
    OfxStatus call(const char* action, PropertySet* args, const View& view, const Edit* edit);
    // Pen and key events; (x, y) in OFX coordinates (y up).
    OfxStatus pen(const char* action, const View& view, double x, double y, const Edit* edit);
    OfxStatus key(const char* action, const View& view, Key key, const std::string& text, const Edit* edit);
};

namespace {

// ---------------------------------------------------------------- interact suite

OfxStatus interactSwapBuffers(OfxInteractHandle) { return kOfxStatOK; }  // the host composites

OfxStatus interactRedraw(OfxInteractHandle h) {
    if (!h) return kOfxStatErrBadHandle;
    if (auto* owner = InteractProps::from(h)->owner) owner->redraw = true;
    return kOfxStatOK;
}

OfxStatus interactGetPropertySet(OfxInteractHandle h, OfxPropertySetHandle* out) {
    if (!h || !out) return kOfxStatErrBadHandle;
    *out = InteractProps::from(h)->handle();
    return kOfxStatOK;
}

const OfxInteractSuiteV1 kInteractSuite{interactSwapBuffers, interactRedraw, interactGetPropertySet};

// ---------------------------------------------------------------- draw suite

// What an OfxDrawContextHandle points at, during one draw action.
struct DrawContext {
    Painter* painter;
    const Overlay::View* view;
};
// The draw in progress on this thread: handles are only good during it.
thread_local DrawContext* currentDraw = nullptr;

DrawContext* drawContext(OfxDrawContextHandle h) {
    auto* dc = reinterpret_cast<DrawContext*>(h);
    return dc && dc == currentDraw ? dc : nullptr;
}

OfxStatus drawGetColour(OfxDrawContextHandle h, OfxStandardColour which, OfxRGBAColourF* colour) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    if (!colour) return kOfxStatErrValue;
    // The viewer's background, and white or yellows for the rest, as overlays
    // drawn over images usually are.
    const auto& bg = dc->view->background;
    Painter::Colour c;
    switch (which) {
        case kOfxStandardColourOverlayBackground: c = {float(bg[0]), float(bg[1]), float(bg[2]), 1}; break;
        case kOfxStandardColourOverlayActive: c = {1.0f, 1.0f, 0.4f, 1}; break;
        case kOfxStandardColourOverlaySelected: c = {1.0f, 0.75f, 0.2f, 1}; break;
        case kOfxStandardColourOverlayDeselected: c = {1, 1, 1, 1}; break;
        case kOfxStandardColourOverlayMarqueeFG: c = {1, 1, 1, 1}; break;
        case kOfxStandardColourOverlayMarqueeBG: c = {0, 0, 0, 0.5f}; break;
        case kOfxStandardColourOverlayText: c = {1, 1, 1, 1}; break;
        default: return kOfxStatErrValue;
    }
    *colour = {c[0], c[1], c[2], c[3]};
    return kOfxStatOK;
}

OfxStatus drawSetColour(OfxDrawContextHandle h, const OfxRGBAColourF* colour) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    if (!colour) return kOfxStatErrValue;
    dc->painter->setColour({colour->r, colour->g, colour->b, colour->a});
    return kOfxStatOK;
}

OfxStatus drawSetLineWidth(OfxDrawContextHandle h, float width) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    dc->painter->setLineWidth(std::max(0.0f, width));
    return kOfxStatOK;
}

OfxStatus drawSetLineStipple(OfxDrawContextHandle h, OfxDrawLineStipplePattern pattern) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    if (pattern < kOfxDrawLineStipplePatternSolid || pattern > kOfxDrawLineStipplePatternDotDash)
        return kOfxStatErrValue;
    dc->painter->setLineStipple(static_cast<Painter::Stipple>(pattern));
    return kOfxStatOK;
}

OfxStatus drawDraw(OfxDrawContextHandle h, OfxDrawPrimitive primitive, const OfxPointD* points, int count) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    if (!points || count < 0) return kOfxStatErrValue;
    bool valid = false;
    switch (primitive) {
        case kOfxDrawPrimitiveLines: valid = count >= 2 && count % 2 == 0; break;
        case kOfxDrawPrimitiveLineStrip:
        case kOfxDrawPrimitiveLineLoop: valid = count >= 2; break;
        case kOfxDrawPrimitiveRectangle:
        case kOfxDrawPrimitiveEllipse: valid = count == 2; break;
        case kOfxDrawPrimitivePolygon: valid = count >= 3; break;
        default: break;
    }
    if (!valid) return kOfxStatErrValue;
    std::vector<Painter::Point> pts(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) pts[i] = {points[i].x, points[i].y};
    dc->painter->draw(static_cast<Painter::Primitive>(primitive), pts);
    return kOfxStatOK;
}

OfxStatus drawText(OfxDrawContextHandle h, const char* text, const OfxPointD* pos, int alignment) {
    DrawContext* dc = drawContext(h);
    if (!dc) return kOfxStatFailed;
    if (!text || !pos) return kOfxStatErrValue;
    dc->painter->drawText(text, {pos->x, pos->y}, alignment);
    return kOfxStatOK;
}

const OfxDrawSuiteV1 kDrawSuite{drawGetColour, drawSetColour, drawSetLineWidth, drawSetLineStipple, drawDraw, drawText};

// Interact descriptors, described once per plugin and interact (the
// overlay, or a parameter's by its name).
std::mutex descriptorsMutex;
using DescriptorKey = std::pair<const Plugin*, std::string>;
std::map<DescriptorKey, std::unique_ptr<InteractProps>>& descriptors() {
    static std::map<DescriptorKey, std::unique_ptr<InteractProps>> d;
    return d;
}

void setInteractDefaults(PropertySet& p) {
    p.setInt(kOfxInteractPropHasAlpha, 0, 1);
    p.setInt(kOfxInteractPropBitDepth, 0, 8);
}

int keySym(Overlay::Key key, const std::string& text) {
    using K = Overlay::Key;
    switch (key) {
        case K::Return: return kOfxKey_Return;
        case K::Escape: return kOfxKey_Escape;
        case K::Delete: return kOfxKey_Delete;
        case K::Backspace: return kOfxKey_BackSpace;
        case K::Tab: return kOfxKey_Tab;
        case K::Left: return kOfxKey_Left;
        case K::Right: return kOfxKey_Right;
        case K::Up: return kOfxKey_Up;
        case K::Down: return kOfxKey_Down;
        case K::Character: break;
    }
    // Latin-1 characters are their own key symbols.
    return text.empty() ? 0 : static_cast<unsigned char>(text[0]);
}

}  // namespace

const void* interactSuite() { return &kInteractSuite; }
const void* drawSuite() { return &kDrawSuite; }

// Where values a plugin sets during an interact event go (see OfxNode).
InteractEdit*& currentInteractEdit() {
    thread_local InteractEdit* edit = nullptr;
    return edit;
}

// ---------------------------------------------------------------- overlay

std::unique_ptr<Overlay::Impl> Overlay::Impl::make(OfxNode& node, void* entry, const std::string& key) {
    auto* main = reinterpret_cast<OfxPluginEntryPoint*>(entry);
    const DescriptorKey dkey{&node.plugin_, key};
    {  // the descriptor, once
        std::lock_guard lock(descriptorsMutex);
        auto& d = descriptors()[dkey];
        if (!d) {
            d = std::make_unique<InteractProps>();
            setInteractDefaults(*d);
            const OfxStatus s = main(kOfxActionDescribe, d->interactHandle(), nullptr, nullptr);
            if (s != kOfxStatOK && s != kOfxStatReplyDefault) {
                d.reset();
                return nullptr;
            }
        }
    }

    auto impl = std::make_unique<Impl>();
    impl->node = &node;
    impl->entry = main;
    InteractProps& p = impl->props;
    {
        std::lock_guard lock(descriptorsMutex);
        p.copyFrom(*descriptors()[dkey]);
    }
    p.owner = impl.get();
    p.setPointer(kOfxPropEffectInstance, 0, node.instance_->handle());
    p.setPointer(kOfxPropInstanceData, 0, nullptr);
    p.setDoubles(kOfxInteractPropPixelScale, {1, 1});
    p.setDoubles(kOfxInteractPropBackgroundColour, {0, 0, 0});
    p.setInts(kOfxInteractPropViewportSize, {0, 0});
    p.setDoubles(kOfxInteractPropSuggestedColour, {1, 1, 1});
    p.setStrings(kOfxInteractPropSlaveToParam, {});
    if (main(kOfxActionCreateInstance, p.interactHandle(), nullptr, nullptr) == kOfxStatFailed) {
        impl->entry = nullptr;  // never created: nothing to destroy
        return nullptr;
    }
    return impl;
}

Overlay::Impl::~Impl() {
    if (entry) entry(kOfxActionDestroyInstance, props.interactHandle(), nullptr, nullptr);
}

std::unique_ptr<Overlay> Overlay::create(Node& node) {
    auto* ofxNode = dynamic_cast<OfxNode*>(&node);
    if (!ofxNode) return nullptr;
    Plugin& plugin = ofxNode->plugin_;
    // An OFX 1.5 overlay, drawn with the Draw suite, if the plugin has one;
    // otherwise an OpenGL one.
    void* entry = nullptr;
    bool drawSuite = false;
    {
        std::lock_guard lock(plugin.contextDescriptor->mutex());
        for (const char* prop : {kOfxImageEffectPluginPropOverlayInteractV2, kOfxImageEffectPluginPropOverlayInteractV1}) {
            const Property* p = plugin.contextDescriptor->find(prop);
            if (p && p->type == Property::Type::Pointer && !p->pointers.empty() && p->pointers[0]) {
                entry = p->pointers[0];
                drawSuite = prop == std::string(kOfxImageEffectPluginPropOverlayInteractV2);
                break;
            }
        }
    }
    if (!entry) return nullptr;
    auto impl = Impl::make(*ofxNode, entry, drawSuite ? "<overlay v2>" : "");
    if (!impl) return nullptr;
    impl->drawSuite = drawSuite;
    return std::unique_ptr<Overlay>(new Overlay(node, std::move(impl)));
}

Overlay::Overlay(Node& node, std::unique_ptr<Impl> impl) : node_(node), impl_(std::move(impl)) {}

Overlay::~Overlay() = default;

OfxStatus Overlay::Impl::call(const char* action, PropertySet* args, const View& view, const Edit* edit) {
    OfxNode& n = *node;
    props.setDoubles(kOfxInteractPropPixelScale, {view.pixelScale, view.pixelScale});
    props.setDoubles(kOfxInteractPropBackgroundColour, {view.background[0], view.background[1], view.background[2]});
    props.setInts(kOfxInteractPropViewportSize, {view.viewportWidth, view.viewportHeight});
    if (param) param->setDoubles(kOfxParamPropInteractSize, {double(view.viewportWidth), double(view.viewportHeight)});
    args->setPointer(kOfxPropEffectInstance, 0, n.instance_->handle());
    args->setDouble(kOfxPropTime, 0, view.time);
    args->setDoubles(kOfxImageEffectPropRenderScale, {view.renderScale, view.renderScale});
    args->setDoubles(kOfxInteractPropPixelScale, {view.pixelScale, view.pixelScale});
    args->setDoubles(kOfxInteractPropBackgroundColour, {view.background[0], view.background[1], view.background[2]});
    args->setInts(kOfxInteractPropViewportSize, {view.viewportWidth, view.viewportHeight});

    // Like the node's other non-render actions: one at a time.
    std::lock_guard lock(n.actionMutex_);
    std::unique_lock unsafe(n.plugin_.renderMutex, std::defer_lock);
    if (n.plugin_.contextDescriptor->getString(kOfxImageEffectPluginRenderThreadSafety) == kOfxImageEffectRenderUnsafe)
        unsafe.lock();

    // A context for suite calls (clip regions, the project): the last info
    // pass at this frame and scale if there was one, else just the frame.
    CallContext ctx;
    OfxNode::FrameInfo fi;
    {
        std::lock_guard infoLock(n.infoMutex_);
        auto it = n.frameInfos_.find({view.time, view.renderScale, view.format.width, view.format.height});
        if (it != n.frameInfos_.end()) fi = it->second;
        else {
            fi.scale = view.renderScale;
            fi.flipCanonical = view.flipY;
            fi.flipY = static_cast<int>(std::lround(view.flipY * view.renderScale));
            fi.connected.assign(n.inputClips_.size(), false);
            fi.inputs.assign(n.inputClips_.size(), ImageInfo{});
        }
    }
    n.fillContext(ctx, fi, view.time);
    ScopedContext scope(&ctx);

    // Values the plugin sets go to `edit`, or straight onto the node.
    const Edit direct = [this](const std::string& key, ParamValue v) { node->setParam(key, std::move(v)); };
    InteractEdit routing{&n, edit && *edit ? edit : &direct};
    InteractEdit* previous = currentInteractEdit();
    currentInteractEdit() = &routing;
    OfxStatus status = kOfxStatFailed;
    try {
        status = entry(action, props.interactHandle(), args->handle(), nullptr);
    } catch (...) {
    }
    currentInteractEdit() = previous;
    return status;
}

std::array<double, 4> Overlay::canonicalRect(const View& view, double left, double top, double right, double bottom) {
    return {left, view.flipY - bottom, right, view.flipY - top};
}

bool Overlay::usesDrawSuite() const { return impl_->drawSuite; }

void Overlay::draw(const View& view) {
    PropertySet args;
    impl_->call(kOfxInteractActionDraw, &args, view, nullptr);
}

void Overlay::draw(const View& view, Painter& painter) {
    DrawContext dc{&painter, &view};
    PropertySet args;
    args.setPointer(kOfxInteractPropDrawContext, 0, &dc);
    DrawContext* previous = currentDraw;
    currentDraw = &dc;
    impl_->call(kOfxInteractActionDraw, &args, view, nullptr);
    currentDraw = previous;
}

OfxStatus Overlay::Impl::pen(const char* action, const View& view, double x, double y, const Edit* edit) {
    PropertySet args;
    args.setDoubles(kOfxInteractPropPenPosition, {x, y});
    // Viewport positions are only known for parameter interacts, where
    // they're the same as the pen position.
    if (param) args.setInts(kOfxInteractPropPenViewportPosition, {int(std::lround(x)), int(std::lround(y))});
    else args.setInts(kOfxInteractPropPenViewportPosition, {0, 0});
    args.setDouble(kOfxInteractPropPenPressure, 0, 1.0);
    return call(action, &args, view, edit);
}

OfxStatus Overlay::Impl::key(const char* action, const View& view, Key k, const std::string& text, const Edit* edit) {
    PropertySet args;
    args.setInt(kOfxPropKeySym, 0, keySym(k, text));
    args.setString(kOfxPropKeyString, 0, text);
    return call(action, &args, view, edit);
}

// Overlays: puke's image coordinates, y down; OFX canonical, y up.
bool Overlay::penDown(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenDown, view, x, view.flipY - y, &edit) == kOfxStatOK;
}

bool Overlay::penMotion(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenMotion, view, x, view.flipY - y, &edit) == kOfxStatOK;
}

bool Overlay::penUp(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenUp, view, x, view.flipY - y, &edit) == kOfxStatOK;
}

bool Overlay::keyDown(const View& view, Key key, const std::string& text, const Edit& edit) {
    return impl_->key(kOfxInteractActionKeyDown, view, key, text, &edit) == kOfxStatOK;
}

bool Overlay::keyUp(const View& view, Key key, const std::string& text, const Edit& edit) {
    return impl_->key(kOfxInteractActionKeyUp, view, key, text, &edit) == kOfxStatOK;
}

bool Overlay::takeRedrawRequest() {
    const bool r = impl_->redraw;
    impl_->redraw = false;
    return r;
}

// ---------------------------------------------------------------- parameter interacts

namespace {

// The interact call's view for a parameter interact: its area is the
// viewport, at scale 1. Clip suite calls still see the project's frame.
Overlay::View interactView(const ParamInteract::View& v) {
    Overlay::View o;
    o.time = v.time;
    o.viewportWidth = v.width;
    o.viewportHeight = v.height;
    o.background = v.background;
    o.format = v.format;
    const Box f = v.format.box();
    o.flipY = f.y0 + f.y1;
    return o;
}

}  // namespace

std::unique_ptr<ParamInteract> ParamInteract::create(Node& node, const std::string& param) {
    auto* ofxNode = dynamic_cast<OfxNode*>(&node);
    if (!ofxNode) return nullptr;
    Param* p = ofxNode->instance_->params.find(param);
    if (!p) return nullptr;
    void* entry = nullptr;
    {
        std::lock_guard lock(p->mutex());
        if (const Property* prop = p->find(kOfxParamPropInteractV1))
            if (prop->type == Property::Type::Pointer && !prop->pointers.empty()) entry = prop->pointers[0];
    }
    if (!entry) return nullptr;
    auto impl = Overlay::Impl::make(*ofxNode, entry, param);
    if (!impl) return nullptr;
    impl->param = p;
    return std::unique_ptr<ParamInteract>(new ParamInteract(node, param, std::move(impl)));
}

ParamInteract::ParamInteract(Node& node, std::string param, std::unique_ptr<Overlay::Impl> impl)
    : node_(node), param_(std::move(param)), impl_(std::move(impl)) {}

ParamInteract::~ParamInteract() = default;

ParamInteract::Size ParamInteract::size() const {
    const Param& p = *impl_->param;
    auto pixels = [](double v) { return std::max(1, static_cast<int>(std::lround(v))); };
    Size s;
    s.minWidth = pixels(p.getDouble(kOfxParamPropInteractMinimumSize, 0, 10));
    s.minHeight = pixels(p.getDouble(kOfxParamPropInteractMinimumSize, 1, 10));
    s.width = std::max(s.minWidth, pixels(p.getDouble(kOfxParamPropInteractPreferedSize, 0, 10)));
    s.height = std::max(s.minHeight, pixels(p.getDouble(kOfxParamPropInteractPreferedSize, 1, 10)));
    s.aspect = std::max(0.0, p.getDouble(kOfxParamPropInteractSizeAspect, 0, 1));
    return s;
}

void ParamInteract::draw(const View& view) {
    PropertySet args;
    impl_->call(kOfxInteractActionDraw, &args, interactView(view), nullptr);
}

// The area's pixels, y down; OFX's, y up from its bottom.
bool ParamInteract::penDown(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenDown, interactView(view), x, view.height - y, &edit) == kOfxStatOK;
}

bool ParamInteract::penMotion(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenMotion, interactView(view), x, view.height - y, &edit) == kOfxStatOK;
}

bool ParamInteract::penUp(const View& view, double x, double y, const Edit& edit) {
    return impl_->pen(kOfxInteractActionPenUp, interactView(view), x, view.height - y, &edit) == kOfxStatOK;
}

bool ParamInteract::keyDown(const View& view, Key key, const std::string& text, const Edit& edit) {
    return impl_->key(kOfxInteractActionKeyDown, interactView(view), key, text, &edit) == kOfxStatOK;
}

bool ParamInteract::keyUp(const View& view, Key key, const std::string& text, const Edit& edit) {
    return impl_->key(kOfxInteractActionKeyUp, interactView(view), key, text, &edit) == kOfxStatOK;
}

void ParamInteract::gainFocus(const View& view) {
    PropertySet args;
    impl_->call(kOfxInteractActionGainFocus, &args, interactView(view), nullptr);
}

void ParamInteract::loseFocus(const View& view) {
    PropertySet args;
    impl_->call(kOfxInteractActionLoseFocus, &args, interactView(view), nullptr);
}

bool ParamInteract::takeRedrawRequest() {
    const bool r = impl_->redraw;
    impl_->redraw = false;
    return r;
}

}  // namespace puke::ofx
