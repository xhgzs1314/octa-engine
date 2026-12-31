#pragma once

#include "config/hot_reload.h"
#include "core/cfg_doc.h"
#include "io/scene_format.h"
#include "resource/resource_registry.h"
#include "scene/scene.h"

#include <string>
#include <vector>

namespace octa::config {

struct SceneLayoutResult {
    bool ok = false;
    u32 entities = 0;
    u32 materials = 0;
    u32 meshes = 0;
    u32 textures = 0;
    std::string error;
};

// 人类可编辑 .octalayout 文本 → scene::Scene 的声明式构建与原子热重载。
// _section: [scene] / [[material]] / [[texture]] / [[mesh]] / [[entity]]；
// 支持 @include、实例组、父子层级、材质覆盖、灯光/相机/动画组件。
class SceneLayout {
public:
    SceneLayoutResult load(const std::string &path, resource::ResourceRegistry *registry,
                           SceneLayoutResult *out = nullptr);
    SceneLayoutResult parse_text(const std::string &text, const std::string &source,
                                 resource::ResourceRegistry *registry,
                                 SceneLayoutResult *out = nullptr);
    // 完整构建到临时 Scene 后原子替换目标 Scene；失败不改目标 Scene 与 meta
    bool apply(scene::Scene &scene, io::SceneMeta &meta) const;
    bool reload(const std::string &path, scene::Scene &scene, io::SceneMeta &meta,
                resource::ResourceRegistry *registry, SceneLayoutResult *out = nullptr);

    const CfgDoc &doc() const { return doc_; }
    const SceneLayoutResult &last_result() const { return last_; }
    const std::string &last_error() const { return last_.error; }

    // 供 HotReloadManager 直接驱动（失败保留当前 Scene）
    ReloadHooks make_hooks(scene::Scene &scene, io::SceneMeta &meta,
                           resource::ResourceRegistry *registry);

    static std::string dump_scene(const scene::Scene &scene, const io::SceneMeta &meta);

private:
    SceneLayoutResult validate(resource::ResourceRegistry *registry,
                               SceneLayoutResult *out);
    CfgDoc doc_;
    SceneLayoutResult last_{};
};

}  // namespace octa::config
