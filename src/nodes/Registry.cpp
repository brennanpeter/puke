#include "puke/nodes/Registry.h"

#include <functional>
#include <map>

#include "puke/nodes/BackdropNode.h"
#include "puke/nodes/CameraNodes.h"
#include "puke/nodes/ColorSpaceNode.h"
#include "puke/nodes/ConstantNode.h"
#include "puke/nodes/CornerPinNode.h"
#include "puke/nodes/DespillNode.h"
#include "puke/nodes/GrainNodes.h"
#include "puke/nodes/KeyerNode.h"
#include "puke/nodes/LensDistortionNode.h"
#include "puke/nodes/STMapNode.h"
#include "puke/nodes/ShuffleNode.h"
#include "puke/nodes/TimeNodes.h"
#include "puke/nodes/PlanarTrackerNode.h"
#include "puke/nodes/TrackerNode.h"
#include "puke/nodes/ReformatNode.h"
#include "puke/nodes/RotoNode.h"
#include "puke/nodes/PremultNode.h"
#include "puke/nodes/CropNode.h"
#include "puke/nodes/BlurNode.h"
#include "puke/nodes/GradeNode.h"
#include "puke/nodes/MergeNode.h"
#include "puke/nodes/MotionVectorsNode.h"
#include "puke/nodes/ReadNode.h"
#include "puke/nodes/TransformNode.h"
#include "puke/nodes/VectorBlurNode.h"
#include "puke/nodes/VectorWarpNode.h"
#include "puke/nodes/EdgeNodes.h"
#include "puke/nodes/PanoramaNodes.h"
#include "puke/nodes/WriteNode.h"
#include "puke/ofx/OfxHost.h"

namespace puke {
namespace {

using Factory = std::function<std::unique_ptr<Node>(const std::string& name)>;

template <typename T>
Factory make() {
    return [](const std::string& name) { return std::make_unique<T>(name); };
}

// std::map, so nodeTypes() comes out sorted.
const std::map<std::string, Factory>& registry() {
    static const std::map<std::string, Factory> types{
        {"AddGrain", make<AddGrainNode>()},
        {"Backdrop", make<BackdropNode>()},
        {"Blur", make<BlurNode>()},
        {"Camera", make<CameraNode>()},
        {"Card", make<CardNode>()},
        {"ColorSpace", make<ColorSpaceNode>()},
        {"Constant", make<ConstantNode>()},
        {"CornerPin", make<CornerPinNode>()},
        {"Crop", make<CropNode>()},
        {"Denoise", make<DenoiseNode>()},
        {"Despill", make<DespillNode>()},
        {"Erode", make<ErodeNode>()},
        {"FrameBlend", make<FrameBlendNode>()},
        {"TimeBlur", make<TimeBlurNode>()},
        {"Retime", make<RetimeNode>()},
        {"FrameHold", make<FrameHoldNode>()},
        {"Grade", make<GradeNode>()},
        {"HDRMerge", make<HDRMergeNode>()},
        {"Keyer", make<KeyerNode>()},
        {"LensDistortion", make<LensDistortionNode>()},
        {"LightWrap", make<LightWrapNode>()},
        {"Merge", make<MergeNode>()},
        {"MotionVectors", make<MotionVectorsNode>()},
        {"PlanarTracker", make<PlanarTrackerNode>()},
        {"Premult", make<PremultNode>()},
        {"Read", make<ReadNode>()},
        {"Reformat", make<ReformatNode>()},
        {"Roto", make<RotoNode>()},
        {"STMap", make<STMapNode>()},
        {"Shuffle", make<ShuffleNode>()},
        {"Stitch360", make<Stitch360Node>()},
        {"TimeOffset", make<TimeOffsetNode>()},
        {"Tracker", make<TrackerNode>()},
        {"Transform", make<TransformNode>()},
        {"VectorBlur", make<VectorBlurNode>()},
        {"VectorWarp", make<VectorWarpNode>()},
        {"Unpremult", make<UnpremultNode>()},
        {"Write", make<WriteNode>()},
    };
    return types;
}

}  // namespace

std::vector<std::string> nodeTypes() {
    std::vector<std::string> names;
    for (const auto& [name, factory] : registry()) names.push_back(name);
    for (const auto& p : ofx::plugins()) names.push_back(ofx::kNodeTypePrefix + p.identifier);
    return names;
}

std::unique_ptr<Node> createNode(const std::string& type, const std::string& name) {
    const std::string prefix = ofx::kNodeTypePrefix;
    if (type.rfind(prefix, 0) == 0) return ofx::createNode(type.substr(prefix.size()), name);
    auto it = registry().find(type);
    if (it == registry().end()) {
        std::string known;
        for (const auto& [t, factory] : registry()) known += (known.empty() ? "" : ", ") + t;
        throw Error("unknown node type '" + type + "' (built-in types: " + known +
                    "; OFX plugins are \"ofx:<plugin id>\")");
    }
    return it->second(name);
}

}  // namespace puke
