// OFX plugins for testing puke's host, written against the plain C API like
// any third-party plugin. Built into tests' ofx/pukeTestPlugins.ofx.bundle.
//
//   org.puke.test.Gain          Filter. Every parameter type; posts an error
//                               when asked to fail. Fully thread safe, tiles.
//   org.puke.test.Shift         Filter. Moves the image by whole pixels (OFX
//                               coordinates, y up): region of definition and
//                               regions of interest. Instance safe.
//   org.puke.test.MaskMultiply  General. Source times an optional alpha-only
//                               Mask. Declares itself thread unsafe, no tiles,
//                               and fails if two renders ever overlap.
//   org.puke.test.Coords        Filter. Writes each pixel's OFX coordinates
//                               and the project offset, pinning down how
//                               puke maps its y-down pixels onto OFX's y-up.
//   org.puke.test.Point         Filter, passes its input through. An overlay
//                               (a point dragged in the viewer) and a
//                               parameter interact (a "level" bar).
//   org.puke.test.Marker        Filter, passes its input through. An OFX 1.5
//                               overlay drawn with the Draw suite (and an
//                               OpenGL one, which a 1.5 host shouldn't use):
//                               shapes around its point, then text saying
//                               whether the suite's checks passed.
//   org.puke.test.Stall         Filter, passes its input through. From frame 2
//                               on, its render waits until the host's abort()
//                               says stop (giving up after 10 seconds), then
//                               fails: a slow plugin, for testing cancelling.
//   org.puke.test.Echo          Filter with temporal clip access. Averages
//                               its Source over frames t - spread to
//                               t + spread (kept inside the clip's frame
//                               range), times its scale as it was a frame
//                               earlier (paramGetValueAtTime); fails if a
//                               frame it didn't ask for can be fetched.
//   org.puke.test.Generator     General with no inputs: puke should refuse it.
//   org.puke.test.ByteOnly      8-bit only: puke should refuse it.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>

#include "ofxCore.h"
#include "ofxDrawSuite.h"
#include "ofxImageEffect.h"
#include "ofxInteract.h"
#include "ofxKeySyms.h"
#include "ofxMessage.h"
#include "ofxParam.h"
#include "ofxProperty.h"

#ifdef PUKE_TEST_GL
#include <GL/gl.h>
#endif

#if defined(_WIN32)
#define EXPORT extern "C" __declspec(dllexport)
#else
#define EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

OfxHost* gHost = nullptr;
const OfxPropertySuiteV1* gProp = nullptr;
const OfxImageEffectSuiteV1* gEffect = nullptr;
const OfxParameterSuiteV1* gParam = nullptr;
const OfxMessageSuiteV1* gMessage = nullptr;
const OfxInteractSuiteV1* gInteract = nullptr;
const OfxDrawSuiteV1* gDraw = nullptr;  // null on hosts before OFX 1.5

void setHost(OfxHost* host) {
    gHost = host;
    gProp = static_cast<const OfxPropertySuiteV1*>(host->fetchSuite(host->host, kOfxPropertySuite, 1));
    gEffect = static_cast<const OfxImageEffectSuiteV1*>(host->fetchSuite(host->host, kOfxImageEffectSuite, 1));
    gParam = static_cast<const OfxParameterSuiteV1*>(host->fetchSuite(host->host, kOfxParameterSuite, 1));
    gMessage = static_cast<const OfxMessageSuiteV1*>(host->fetchSuite(host->host, kOfxMessageSuite, 1));
    gInteract = static_cast<const OfxInteractSuiteV1*>(host->fetchSuite(host->host, kOfxInteractSuite, 1));
    gDraw = static_cast<const OfxDrawSuiteV1*>(host->fetchSuite(host->host, kOfxDrawSuite, 1));
}

OfxStatus fail(OfxImageEffectHandle effect, const std::string& msg) {
    gMessage->message(effect, kOfxMessageError, "", "%s", msg.c_str());
    return kOfxStatFailed;
}

// ---------------------------------------------------------------- helpers

OfxPropertySetHandle effectProps(OfxImageEffectHandle e) {
    OfxPropertySetHandle p;
    gEffect->getPropertySet(e, &p);
    return p;
}

OfxParamSetHandle paramSet(OfxImageEffectHandle e) {
    OfxParamSetHandle ps;
    gEffect->getParamSet(e, &ps);
    return ps;
}

OfxParamHandle param(OfxImageEffectHandle e, const char* name) {
    OfxParamHandle p = nullptr;
    gParam->paramGetHandle(paramSet(e), name, &p, nullptr);
    return p;
}

void describeCommon(OfxImageEffectHandle e, const char* label, const char* context, const char* depth,
                    const char* safety, int tiles) {
    OfxPropertySetHandle p = effectProps(e);
    gProp->propSetString(p, kOfxPropLabel, 0, label);
    gProp->propSetString(p, kOfxImageEffectPropSupportedContexts, 0, context);
    gProp->propSetString(p, kOfxImageEffectPropSupportedPixelDepths, 0, depth);
    gProp->propSetString(p, kOfxImageEffectPluginRenderThreadSafety, 0, safety);
    gProp->propSetInt(p, kOfxImageEffectPropSupportsTiles, 0, tiles);
}

OfxPropertySetHandle defineClip(OfxImageEffectHandle e, const char* name, const char* components) {
    OfxPropertySetHandle p;
    gEffect->clipDefine(e, name, &p);
    gProp->propSetString(p, kOfxImageEffectPropSupportedComponents, 0, components);
    return p;
}

OfxPropertySetHandle defineParam(OfxImageEffectHandle e, const char* type, const char* name) {
    OfxPropertySetHandle p;
    gParam->paramDefine(paramSet(e), type, name, &p);
    return p;
}

// An image fetched from a clip, with a pixel accessor in OFX coordinates.
struct Img {
    OfxPropertySetHandle handle = nullptr;
    char* data = nullptr;
    OfxRectI bounds{0, 0, 0, 0};
    int rowBytes = 0;
    int nch = 4;

    bool fetch(OfxImageEffectHandle e, const char* clip, OfxTime t) {
        OfxImageClipHandle c;
        if (gEffect->clipGetHandle(e, clip, &c, nullptr) != kOfxStatOK) return false;
        if (gEffect->clipGetImage(c, t, nullptr, &handle) != kOfxStatOK) return false;
        void* d;
        gProp->propGetPointer(handle, kOfxImagePropData, 0, &d);
        data = static_cast<char*>(d);
        gProp->propGetIntN(handle, kOfxImagePropBounds, 4, &bounds.x1);
        gProp->propGetInt(handle, kOfxImagePropRowBytes, 0, &rowBytes);
        char* comps;
        gProp->propGetString(handle, kOfxImageEffectPropComponents, 0, &comps);
        nch = std::strcmp(comps, kOfxImageComponentAlpha) == 0 ? 1 : 4;
        return true;
    }
    ~Img() {
        if (handle) gEffect->clipReleaseImage(handle);
    }
    bool inside(int x, int y) const { return x >= bounds.x1 && x < bounds.x2 && y >= bounds.y1 && y < bounds.y2; }
    float* at(int x, int y) const {
        return reinterpret_cast<float*>(data + static_cast<long>(y - bounds.y1) * rowBytes) + (x - bounds.x1) * nch;
    }
};

bool isConnected(OfxImageEffectHandle e, const char* clip) {
    OfxImageClipHandle c;
    OfxPropertySetHandle props;
    if (gEffect->clipGetHandle(e, clip, &c, &props) != kOfxStatOK) return false;
    int connected = 0;
    gProp->propGetInt(props, kOfxImageClipPropConnected, 0, &connected);
    return connected != 0;
}

void renderArgs(OfxPropertySetHandle in, OfxTime& t, OfxRectI& window) {
    gProp->propGetDouble(in, kOfxPropTime, 0, &t);
    gProp->propGetIntN(in, kOfxImageEffectPropRenderWindow, 4, &window.x1);
}

// ================================================================ Gain

OfxStatus gainDescribeInContext(OfxImageEffectHandle e) {
    defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
    defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);

    OfxPropertySetHandle p = defineParam(e, kOfxParamTypeDouble, "gain");
    gProp->propSetDouble(p, kOfxParamPropDefault, 0, 1.0);
    p = defineParam(e, kOfxParamTypeRGBA, "offset");  // default 0,0,0,0
    p = defineParam(e, kOfxParamTypeBoolean, "invert");
    p = defineParam(e, kOfxParamTypeChoice, "mode");
    gProp->propSetString(p, kOfxParamPropChoiceOption, 0, "multiply");
    gProp->propSetString(p, kOfxParamPropChoiceOption, 1, "add");
    p = defineParam(e, kOfxParamTypeString, "note");
    gProp->propSetString(p, kOfxParamPropDefault, 0, "hello");
    p = defineParam(e, kOfxParamTypeBoolean, "fail");
    p = defineParam(e, kOfxParamTypeInteger, "count");
    gProp->propSetInt(p, kOfxParamPropDefault, 0, 3);
    p = defineParam(e, kOfxParamTypeDouble2D, "size");
    gProp->propSetDouble(p, kOfxParamPropDefault, 0, 1.5);
    gProp->propSetDouble(p, kOfxParamPropDefault, 1, 2.5);
    defineParam(e, kOfxParamTypeGroup, "extras");  // has no value
    return kOfxStatOK;
}

OfxStatus gainRender(OfxImageEffectHandle e, OfxPropertySetHandle in) {
    OfxTime t;
    OfxRectI w;
    renderArgs(in, t, w);

    double gain = 0, off[4] = {0, 0, 0, 0}, size[2] = {0, 0};
    int invert = 0, mode = 0, failFlag = 0, count = 0;
    const char* note = nullptr;
    if (gParam->paramGetValue(param(e, "fail"), &failFlag) != kOfxStatOK) return kOfxStatFailed;
    if (failFlag) return fail(e, "gain plugin asked to fail");
    if (gParam->paramGetValue(param(e, "gain"), &gain) != kOfxStatOK ||
        gParam->paramGetValueAtTime(param(e, "offset"), t, &off[0], &off[1], &off[2], &off[3]) != kOfxStatOK ||
        gParam->paramGetValue(param(e, "invert"), &invert) != kOfxStatOK ||
        gParam->paramGetValue(param(e, "mode"), &mode) != kOfxStatOK ||
        gParam->paramGetValue(param(e, "note"), &note) != kOfxStatOK ||
        gParam->paramGetValue(param(e, "count"), &count) != kOfxStatOK ||
        gParam->paramGetValue(param(e, "size"), &size[0], &size[1]) != kOfxStatOK)
        return kOfxStatFailed;  // the host has already said why
    if (count != 3 && count != 7) return fail(e, "unexpected count " + std::to_string(count));
    if (std::string(note) != "hello" && std::string(note) != "world") return fail(e, "unexpected note");
    if (size[0] != 1.5 || size[1] != 2.5) return fail(e, "unexpected size");

    Img src, dst;
    if (!dst.fetch(e, kOfxImageEffectOutputClipName, t)) return fail(e, "no output image");
    if (!src.fetch(e, kOfxImageEffectSimpleSourceClipName, t)) return fail(e, "no source image");
    if (w.x1 < dst.bounds.x1 || w.y1 < dst.bounds.y1 || w.x2 > dst.bounds.x2 || w.y2 > dst.bounds.y2)
        return fail(e, "render window outside the output image");

    for (int y = w.y1; y < w.y2; ++y)
        for (int x = w.x1; x < w.x2; ++x) {
            float s[4] = {0, 0, 0, 0};
            if (src.inside(x, y)) std::memcpy(s, src.at(x, y), sizeof s);
            float* d = dst.at(x, y);
            for (int c = 0; c < 3; ++c) {
                float v = (mode == 0 ? s[c] * float(gain) : s[c] + float(gain)) + float(off[c]);
                d[c] = invert ? 1.0f - v : v;
            }
            d[3] = s[3] + float(off[3]);
        }
    return kOfxStatOK;
}

OfxStatus gainMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Gain", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) return gainDescribeInContext(e);
    if (!std::strcmp(action, kOfxImageEffectActionRender)) return gainRender(e, in);
    return kOfxStatReplyDefault;
}

// ================================================================ Shift

OfxStatus shiftMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Shift", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderInstanceSafe, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        defineParam(e, kOfxParamTypeInteger2D, "shift");
        return kOfxStatOK;
    }
    int dx = 0, dy = 0;
    if (e && (!std::strcmp(action, kOfxImageEffectActionGetRegionOfDefinition) ||
              !std::strcmp(action, kOfxImageEffectActionGetRegionsOfInterest) ||
              !std::strcmp(action, kOfxImageEffectActionRender)))
        if (gParam->paramGetValue(param(e, "shift"), &dx, &dy) != kOfxStatOK) return kOfxStatFailed;

    if (!std::strcmp(action, kOfxImageEffectActionGetRegionOfDefinition)) {
        OfxImageClipHandle src;
        gEffect->clipGetHandle(e, kOfxImageEffectSimpleSourceClipName, &src, nullptr);
        OfxRectD rod;
        gEffect->clipGetRegionOfDefinition(src, 0, &rod);
        rod.x1 += dx, rod.x2 += dx, rod.y1 += dy, rod.y2 += dy;
        gProp->propSetDoubleN(out, kOfxImageEffectPropRegionOfDefinition, 4, &rod.x1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionGetRegionsOfInterest)) {
        OfxRectD roi;
        gProp->propGetDoubleN(in, kOfxImageEffectPropRegionOfInterest, 4, &roi.x1);
        roi.x1 -= dx, roi.x2 -= dx, roi.y1 -= dy, roi.y2 -= dy;
        gProp->propSetDoubleN(out, "OfxImageClipPropRoI_Source", 4, &roi.x1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        Img src, dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t) || !src.fetch(e, kOfxImageEffectSimpleSourceClipName, t))
            return fail(e, "missing image");
        // The shift is in canonical (full-size) pixels; images are at the
        // render scale.
        double scale[2] = {1, 1};
        gProp->propGetDoubleN(in, kOfxImageEffectPropRenderScale, 2, scale);
        const int px = static_cast<int>(std::lround(dx * scale[0])), py = static_cast<int>(std::lround(dy * scale[1]));
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                const int sx = x - px, sy = y - py;
                if (src.inside(sx, sy)) std::memcpy(d, src.at(sx, sy), 4 * sizeof(float));
                else std::memset(d, 0, 4 * sizeof(float));
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ MaskMultiply

std::atomic<int> gMaskRenders{0};

OfxStatus maskMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Mask Multiply", kOfxImageEffectContextGeneral, kOfxBitDepthFloat,
                       kOfxImageEffectRenderUnsafe, 0);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        OfxPropertySetHandle m = defineClip(e, "Mask", kOfxImageComponentAlpha);
        gProp->propSetInt(m, kOfxImageClipPropOptional, 0, 1);
        gProp->propSetInt(m, kOfxImageClipPropIsMask, 0, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        // Declared unsafe: the host must never run two of these at once.
        if (gMaskRenders.fetch_add(1) != 0) {
            gMaskRenders.fetch_sub(1);
            return fail(e, "rendered concurrently despite being thread unsafe");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));  // widen the window for overlaps
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        Img src, dst, mask;
        OfxStatus status = kOfxStatOK;
        const bool hasMask = isConnected(e, "Mask");
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t) || !src.fetch(e, kOfxImageEffectSimpleSourceClipName, t) ||
            (hasMask && !mask.fetch(e, "Mask", t))) {
            status = fail(e, "missing image");
        } else if (hasMask && mask.nch != 1) {
            status = fail(e, "mask isn't alpha-only");
        } else {
            for (int y = w.y1; y < w.y2; ++y)
                for (int x = w.x1; x < w.x2; ++x) {
                    const float m = !hasMask ? 1.0f : mask.inside(x, y) ? *mask.at(x, y) : 0.0f;
                    float* d = dst.at(x, y);
                    for (int c = 0; c < 4; ++c) d[c] = (src.inside(x, y) ? src.at(x, y)[c] : 0.0f) * m;
                }
        }
        gMaskRenders.fetch_sub(1);
        return status;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Coords

OfxStatus coordsMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Coords", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        double offset[2], size[2];
        gProp->propGetDoubleN(effectProps(e), kOfxImageEffectPropProjectOffset, 2, offset);
        gProp->propGetDoubleN(effectProps(e), kOfxImageEffectPropProjectSize, 2, size);
        Img dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t)) return fail(e, "no output image");
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                d[0] = float(x), d[1] = float(y), d[2] = float(offset[1]), d[3] = float(offset[1] + size[1]);
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Generator
// No inputs. Each pixel: (red of the color param, OFX x, OFX y, project
// height), so tests can check the coordinates and the project size. Offers
// General too, to check puke picks Generator.

OfxStatus generatorMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Generator", kOfxImageEffectContextGeneral, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        gProp->propSetString(effectProps(e), kOfxImageEffectPropSupportedContexts, 1, kOfxImageEffectContextGenerator);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        char* context;
        gProp->propGetString(in, kOfxImageEffectPropContext, 0, &context);
        if (std::strcmp(context, kOfxImageEffectContextGenerator)) return fail(e, "expected the Generator context");
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        OfxPropertySetHandle p = defineParam(e, kOfxParamTypeRGBA, "color");
        for (int i = 0; i < 4; ++i) gProp->propSetDouble(p, kOfxParamPropDefault, i, 0.5);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        double rgba[4], size[2];
        gParam->paramGetValueAtTime(param(e, "color"), t, &rgba[0], &rgba[1], &rgba[2], &rgba[3]);
        gProp->propGetDoubleN(effectProps(e), kOfxImageEffectPropProjectSize, 2, size);
        Img dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t)) return fail(e, "no output image");
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                d[0] = float(rgba[0]), d[1] = float(x), d[2] = float(y), d[3] = float(size[1]);
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Point
// A pass-through filter with a "point" (canonical pixels) and an overlay:
// a red cross at the point, dragged with the pen; R resets it.

struct PointState {
    bool dragging = false;
};

OfxStatus pointOverlayMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto interact = static_cast<OfxInteractHandle>(const_cast<void*>(handle));
    OfxPropertySetHandle props;
    gInteract->interactGetPropertySet(interact, &props);
    if (!std::strcmp(action, kOfxActionDescribe)) return kOfxStatOK;
    if (!std::strcmp(action, kOfxActionCreateInstance)) {
        gProp->propSetPointer(props, kOfxPropInstanceData, 0, new PointState);
        return kOfxStatOK;
    }
    void* data = nullptr;
    gProp->propGetPointer(props, kOfxPropInstanceData, 0, &data);
    auto* state = static_cast<PointState*>(data);
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
        delete state;
        return kOfxStatOK;
    }
    void* effect = nullptr;
    gProp->propGetPointer(in, kOfxPropEffectInstance, 0, &effect);
    auto e = static_cast<OfxImageEffectHandle>(effect);
    double scale[2] = {1, 1};
    gProp->propGetDoubleN(in, kOfxInteractPropPixelScale, 2, scale);
    double px = 0, py = 0;
    gParam->paramGetValue(param(e, "point"), &px, &py);

    if (!std::strcmp(action, kOfxInteractActionDraw)) {
#ifdef PUKE_TEST_GL
        const double r = 10 * scale[0];
        glColor3f(1, 0, 0);
        glLineWidth(1);
        glBegin(GL_LINES);
        glVertex2d(px - r, py);
        glVertex2d(px + r, py);
        glVertex2d(px, py - r);
        glVertex2d(px, py + r);
        glEnd();
#endif
        return kOfxStatOK;
    }
    double pen[2] = {0, 0};
    if (!std::strcmp(action, kOfxInteractActionPenDown)) {
        gProp->propGetDoubleN(in, kOfxInteractPropPenPosition, 2, pen);
        if (std::hypot(pen[0] - px, pen[1] - py) > 6 * scale[0]) return kOfxStatReplyDefault;
        state->dragging = true;
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionPenMotion)) {
        if (!state->dragging) return kOfxStatReplyDefault;
        gProp->propGetDoubleN(in, kOfxInteractPropPenPosition, 2, pen);
        gParam->paramSetValue(param(e, "point"), pen[0], pen[1]);
        gInteract->interactRedraw(interact);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionPenUp)) {
        if (!state->dragging) return kOfxStatReplyDefault;
        state->dragging = false;
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionKeyDown)) {
        int sym = 0;
        gProp->propGetInt(in, kOfxPropKeySym, 0, &sym);
        if (sym != 'r') return kOfxStatReplyDefault;
        gParam->paramSetValue(param(e, "point"), 10.0, 10.0);
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// The "level" parameter's interact: a green bar filling that fraction of
// its area from the left; the pen sets the level where it's pressed and
// dragged, and Z sets it to 0.
OfxStatus levelInteractMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto interact = static_cast<OfxInteractHandle>(const_cast<void*>(handle));
    OfxPropertySetHandle props;
    gInteract->interactGetPropertySet(interact, &props);
    if (!std::strcmp(action, kOfxActionDescribe)) return kOfxStatOK;
    if (!std::strcmp(action, kOfxActionCreateInstance)) {
        gProp->propSetPointer(props, kOfxPropInstanceData, 0, new PointState);
        return kOfxStatOK;
    }
    void* data = nullptr;
    gProp->propGetPointer(props, kOfxPropInstanceData, 0, &data);
    auto* state = static_cast<PointState*>(data);
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
        delete state;
        return kOfxStatOK;
    }
    void* effect = nullptr;
    gProp->propGetPointer(in, kOfxPropEffectInstance, 0, &effect);
    auto e = static_cast<OfxImageEffectHandle>(effect);
    OfxParamHandle level = param(e, "level");
    OfxPropertySetHandle levelProps;
    gParam->paramGetPropertySet(level, &levelProps);
    double size[2] = {0, 0};  // the area, as the host says it is now
    gProp->propGetDoubleN(levelProps, kOfxParamPropInteractSize, 2, size);
    double value = 0;
    gParam->paramGetValue(level, &value);

    if (!std::strcmp(action, kOfxInteractActionDraw)) {
#ifdef PUKE_TEST_GL
        glColor3f(0, 1, 0);
        glBegin(GL_QUADS);
        glVertex2d(0, 0);
        glVertex2d(value * size[0], 0);
        glVertex2d(value * size[0], size[1] / 2);  // the bottom half only, to show which way is up
        glVertex2d(0, size[1] / 2);
        glEnd();
#endif
        return kOfxStatOK;
    }
    double pen[2] = {0, 0};
    const bool down = !std::strcmp(action, kOfxInteractActionPenDown);
    if (down || (!std::strcmp(action, kOfxInteractActionPenMotion) && state->dragging)) {
        gProp->propGetDoubleN(in, kOfxInteractPropPenPosition, 2, pen);
        if (down && pen[1] > size[1] / 2) return kOfxStatReplyDefault;  // only the bar's half takes the pen
        state->dragging = true;
        gParam->paramSetValue(level, size[0] > 0 ? pen[0] / size[0] : 0.0);
        gInteract->interactRedraw(interact);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionPenUp)) {
        if (!state->dragging) return kOfxStatReplyDefault;
        state->dragging = false;
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionKeyDown)) {
        int sym = 0;
        gProp->propGetInt(in, kOfxPropKeySym, 0, &sym);
        if (sym != 'z') return kOfxStatReplyDefault;
        gParam->paramSetValue(level, 0.0);
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

OfxStatus pointMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Point", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        gProp->propSetPointer(effectProps(e), kOfxImageEffectPluginPropOverlayInteractV1, 0,
                              reinterpret_cast<void*>(&pointOverlayMain));
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        OfxPropertySetHandle p = defineParam(e, kOfxParamTypeDouble2D, "point");
        gProp->propSetDouble(p, kOfxParamPropDefault, 0, 10.0);
        gProp->propSetDouble(p, kOfxParamPropDefault, 1, 10.0);
        p = defineParam(e, kOfxParamTypeDouble, "level");
        gProp->propSetDouble(p, kOfxParamPropDefault, 0, 0.25);
        gProp->propSetPointer(p, kOfxParamPropInteractV1, 0, reinterpret_cast<void*>(&levelInteractMain));
        gProp->propSetInt(p, kOfxParamPropInteractPreferedSize, 0, 100);
        gProp->propSetInt(p, kOfxParamPropInteractPreferedSize, 1, 20);
        gProp->propSetDouble(p, kOfxParamPropInteractMinimumSize, 0, 40);
        gProp->propSetDouble(p, kOfxParamPropInteractSizeAspect, 0, 0);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {  // passes its input through
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        Img src, dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t) || !src.fetch(e, kOfxImageEffectSimpleSourceClipName, t))
            return fail(e, "missing image");
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                if (src.inside(x, y)) std::memcpy(d, src.at(x, y), 4 * sizeof(float));
                else std::memset(d, 0, 4 * sizeof(float));
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Marker

struct MarkerState {
    OfxDrawContextHandle lastContext = nullptr;  // from the last draw, now stale
    bool staleFailed = true;                     // using it outside a draw failed
};

// Draws, around the "point" parameter (canonical coordinates): a filled
// 6x6 square in the host's deselected colour; a red, 2-pixel dashed line
// strip from the point 10 right then 10 up; a 16-wide ellipse outline; and
// "checks ok" (or what failed) centred on the baseline 12 below the point.
// The pen, anywhere, tries the last draw's context: it must fail.
OfxStatus markerOverlayMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto interact = static_cast<OfxInteractHandle>(const_cast<void*>(handle));
    OfxPropertySetHandle props;
    gInteract->interactGetPropertySet(interact, &props);
    if (!std::strcmp(action, kOfxActionDescribe)) return kOfxStatOK;
    if (!std::strcmp(action, kOfxActionCreateInstance)) {
        gProp->propSetPointer(props, kOfxPropInstanceData, 0, new MarkerState);
        return kOfxStatOK;
    }
    void* data = nullptr;
    gProp->propGetPointer(props, kOfxPropInstanceData, 0, &data);
    auto* state = static_cast<MarkerState*>(data);
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
        delete state;
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionPenDown)) {
        const OfxRGBAColourF red{1, 0, 0, 1};
        if (state->lastContext && gDraw->setColour(state->lastContext, &red) != kOfxStatFailed)
            state->staleFailed = false;
        return kOfxStatReplyDefault;
    }
    if (std::strcmp(action, kOfxInteractActionDraw)) return kOfxStatReplyDefault;

    void* ctx = nullptr;
    gProp->propGetPointer(in, kOfxInteractPropDrawContext, 0, &ctx);
    if (!gDraw || !ctx) return kOfxStatFailed;
    auto dc = static_cast<OfxDrawContextHandle>(ctx);
    state->lastContext = dc;
    void* effect = nullptr;
    gProp->propGetPointer(in, kOfxPropEffectInstance, 0, &effect);
    double px = 0, py = 0;
    gParam->paramGetValue(param(static_cast<OfxImageEffectHandle>(effect), "point"), &px, &py);

    std::string failed;
    auto expect = [&](bool ok, const char* what) {
        if (!ok) failed += failed.empty() ? what : std::string(", ") + what;
    };
    OfxRGBAColourF c{};
    expect(gDraw->getColour(dc, kOfxStandardColourOverlayDeselected, &c) == kOfxStatOK, "getColour");
    expect(gDraw->setColour(dc, &c) == kOfxStatOK, "setColour");
    const OfxPointD square[2] = {{px - 3, py - 3}, {px + 3, py + 3}};
    expect(gDraw->draw(dc, kOfxDrawPrimitiveRectangle, square, 2) == kOfxStatOK, "rectangle");

    const OfxRGBAColourF red{1, 0, 0, 1};
    gDraw->setColour(dc, &red);
    expect(gDraw->setLineWidth(dc, 2) == kOfxStatOK, "setLineWidth");
    expect(gDraw->setLineStipple(dc, kOfxDrawLineStipplePatternDash) == kOfxStatOK, "setLineStipple");
    const OfxPointD strip[3] = {{px, py}, {px + 10, py}, {px + 10, py + 10}};
    expect(gDraw->draw(dc, kOfxDrawPrimitiveLineStrip, strip, 3) == kOfxStatOK, "line strip");
    gDraw->setLineStipple(dc, kOfxDrawLineStipplePatternSolid);
    const OfxPointD ellipse[2] = {{px - 8, py - 8}, {px + 8, py + 8}};
    expect(gDraw->draw(dc, kOfxDrawPrimitiveEllipse, ellipse, 2) == kOfxStatOK, "ellipse");

    // Bad arguments are refused.
    expect(gDraw->draw(dc, kOfxDrawPrimitiveLines, strip, 3) == kOfxStatErrValue, "odd lines");
    expect(gDraw->draw(dc, kOfxDrawPrimitiveRectangle, strip, 3) == kOfxStatErrValue, "3-point rectangle");
    expect(gDraw->draw(dc, kOfxDrawPrimitivePolygon, strip, 2) == kOfxStatErrValue, "2-point polygon");
    expect(gDraw->draw(dc, static_cast<OfxDrawPrimitive>(99), strip, 2) == kOfxStatErrValue, "bad primitive");
    expect(gDraw->getColour(dc, static_cast<OfxStandardColour>(99), &c) == kOfxStatErrValue, "bad colour");
    expect(gDraw->setLineStipple(dc, static_cast<OfxDrawLineStipplePattern>(99)) == kOfxStatErrValue, "bad stipple");
    expect(gDraw->drawText(dc, nullptr, &strip[0], 0) == kOfxStatErrValue, "no text");
    expect(state->staleFailed, "stale context");

    gDraw->setColour(dc, &c);
    const OfxPointD at{px, py - 12};
    gDraw->drawText(dc, failed.empty() ? "checks ok" : ("failed: " + failed).c_str(), &at,
                    kOfxDrawTextAlignmentCenterH | kOfxDrawTextAlignmentBaseline);
    return kOfxStatOK;
}

// The OpenGL overlay a host before OFX 1.5 would use: draws nothing here,
// so a host that wrongly picks it draws no marker.
OfxStatus markerGLOverlayMain(const char* action, const void*, OfxPropertySetHandle, OfxPropertySetHandle) {
    if (!std::strcmp(action, kOfxActionDescribe) || !std::strcmp(action, kOfxActionCreateInstance) ||
        !std::strcmp(action, kOfxActionDestroyInstance) || !std::strcmp(action, kOfxInteractActionDraw))
        return kOfxStatOK;
    return kOfxStatReplyDefault;
}

OfxStatus markerMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Marker", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        gProp->propSetPointer(effectProps(e), kOfxImageEffectPluginPropOverlayInteractV1, 0,
                              reinterpret_cast<void*>(&markerGLOverlayMain));
        gProp->propSetPointer(effectProps(e), kOfxImageEffectPluginPropOverlayInteractV2, 0,
                              reinterpret_cast<void*>(&markerOverlayMain));
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        OfxPropertySetHandle p = defineParam(e, kOfxParamTypeDouble2D, "point");
        gProp->propSetDouble(p, kOfxParamPropDefault, 0, 20.0);
        gProp->propSetDouble(p, kOfxParamPropDefault, 1, 20.0);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {  // passes its input through
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        Img src, dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t) || !src.fetch(e, kOfxImageEffectSimpleSourceClipName, t))
            return fail(e, "missing image");
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                if (src.inside(x, y)) std::memcpy(d, src.at(x, y), 4 * sizeof(float));
                else std::memset(d, 0, 4 * sizeof(float));
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Stall

OfxStatus stallMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Stall", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        OfxTime t;
        OfxRectI w;
        renderArgs(in, t, w);
        if (t >= 2) {
            const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!gEffect->abort(e)) {
                if (std::chrono::steady_clock::now() > giveUp) return fail(e, "never told to stop");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return fail(e, "stopped: the host aborted the render");
        }
        Img src, dst;
        if (!dst.fetch(e, kOfxImageEffectOutputClipName, t) || !src.fetch(e, kOfxImageEffectSimpleSourceClipName, t))
            return fail(e, "missing image");
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                float* d = dst.at(x, y);
                if (src.inside(x, y)) std::memcpy(d, src.at(x, y), 4 * sizeof(float));
                else std::memset(d, 0, 4 * sizeof(float));
            }
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ ones puke should refuse

OfxStatus transitionMain(const char* action, const void* handle, OfxPropertySetHandle, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Transition", kOfxImageEffectContextTransition, kOfxBitDepthFloat,
                       kOfxImageEffectRenderFullySafe, 1);
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

OfxStatus byteOnlyMain(const char* action, const void* handle, OfxPropertySetHandle, OfxPropertySetHandle) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Byte Only", kOfxImageEffectContextFilter, kOfxBitDepthByte,
                       kOfxImageEffectRenderFullySafe, 1);
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// ================================================================ Echo

// The frames Echo reads at `t`: t - spread to t + spread, inside the
// Source's frame range.
bool echoRange(OfxImageEffectHandle e, OfxTime t, double& from, double& to) {
    int spread = 0;
    if (gParam->paramGetValueAtTime(param(e, "spread"), t, &spread) != kOfxStatOK) return false;
    OfxImageClipHandle c;
    OfxPropertySetHandle props;
    if (gEffect->clipGetHandle(e, kOfxImageEffectSimpleSourceClipName, &c, &props) != kOfxStatOK) return false;
    double range[2] = {0, 0};
    gProp->propGetDoubleN(props, kOfxImageEffectPropFrameRange, 2, range);
    from = std::max(t - spread, range[0]);
    to = std::min(t + spread, range[1]);
    return true;
}

OfxStatus echoRender(OfxImageEffectHandle e, OfxPropertySetHandle in) {
    OfxTime t;
    OfxRectI w;
    renderArgs(in, t, w);
    double from, to, scale = 0;
    if (!echoRange(e, t, from, to)) return fail(e, "no frame range");
    if (gParam->paramGetValueAtTime(param(e, "scale"), t - 1, &scale) != kOfxStatOK) return kOfxStatFailed;

    Img dst;
    if (!dst.fetch(e, kOfxImageEffectOutputClipName, t)) return fail(e, "no output image");
    {
        Img extra;  // one past what it asked for
        if (extra.fetch(e, kOfxImageEffectSimpleSourceClipName, to + 1)) return fail(e, "got a frame it didn't ask for");
    }
    OfxImageClipHandle c;
    gEffect->clipGetHandle(e, kOfxImageEffectSimpleSourceClipName, &c, nullptr);
    OfxRectD rod;
    if (gEffect->clipGetRegionOfDefinition(c, from, &rod) != kOfxStatOK) return fail(e, "no region of definition");

    const int n = static_cast<int>(to - from) + 1;
    for (int y = w.y1; y < w.y2; ++y)
        for (int x = w.x1; x < w.x2; ++x) std::memset(dst.at(x, y), 0, 4 * sizeof(float));
    for (int i = 0; i < n; ++i) {
        Img src;
        if (!src.fetch(e, kOfxImageEffectSimpleSourceClipName, from + i))
            return fail(e, "no source image at " + std::to_string(from + i));
        for (int y = w.y1; y < w.y2; ++y)
            for (int x = w.x1; x < w.x2; ++x) {
                if (!src.inside(x, y)) continue;
                float* d = dst.at(x, y);
                const float* s = src.at(x, y);
                for (int k = 0; k < 3; ++k) d[k] += s[k] * float(scale) / n;
                d[3] += s[3] / n;
            }
    }
    return kOfxStatOK;
}

OfxStatus echoMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
    auto e = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionDescribe)) {
        describeCommon(e, "Test Echo", kOfxImageEffectContextFilter, kOfxBitDepthFloat,
                       kOfxImageEffectRenderInstanceSafe, 1);
        gProp->propSetInt(effectProps(e), kOfxImageEffectPropTemporalClipAccess, 0, 1);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        defineClip(e, kOfxImageEffectOutputClipName, kOfxImageComponentRGBA);
        OfxPropertySetHandle src = defineClip(e, kOfxImageEffectSimpleSourceClipName, kOfxImageComponentRGBA);
        gProp->propSetInt(src, kOfxImageEffectPropTemporalClipAccess, 0, 1);
        OfxPropertySetHandle p = defineParam(e, kOfxParamTypeInteger, "spread");
        gProp->propSetInt(p, kOfxParamPropDefault, 0, 1);
        p = defineParam(e, kOfxParamTypeDouble, "scale");
        gProp->propSetDouble(p, kOfxParamPropDefault, 0, 1.0);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionGetFramesNeeded)) {
        OfxTime t;
        gProp->propGetDouble(in, kOfxPropTime, 0, &t);
        double range[2];
        if (!echoRange(e, t, range[0], range[1])) return kOfxStatFailed;
        gProp->propSetDoubleN(out, "OfxImageClipPropFrameRange_Source", 2, range);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) return echoRender(e, in);
    return kOfxStatReplyDefault;
}

OfxPlugin plugins[] = {
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Gain", 1, 0, setHost, gainMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Shift", 1, 2, setHost, shiftMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.MaskMultiply", 1, 0, setHost, maskMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Coords", 1, 0, setHost, coordsMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Generator", 1, 0, setHost, generatorMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.ByteOnly", 1, 0, setHost, byteOnlyMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Transition", 1, 0, setHost, transitionMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Point", 1, 0, setHost, pointMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Stall", 1, 0, setHost, stallMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Marker", 1, 0, setHost, markerMain},
    {kOfxImageEffectPluginApi, 1, "org.puke.test.Echo", 1, 0, setHost, echoMain},
};

}  // namespace

EXPORT int OfxGetNumberOfPlugins(void) { return sizeof plugins / sizeof plugins[0]; }
EXPORT OfxPlugin* OfxGetPlugin(int i) { return &plugins[i]; }
