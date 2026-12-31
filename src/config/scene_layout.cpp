#include "config/scene_layout.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>
#include <unordered_map>

namespace octa::config {

namespace {

std::string str_field(const CfgValue *v, const char *key, const std::string &def = {})
{
    const CfgValue *f = v ? v->find(key) : nullptr;
    return (f && f->type == CfgValue::Type::String) ? f->s : def;
}

f64 num_field(const CfgValue *v, const char *key, f64 def = 0.0)
{
    const CfgValue *f = v ? v->find(key) : nullptr;
    return f ? f->as_float(def) : def;
}

bool bool_field(const CfgValue *v, const char *key, bool def = false)
{
    const CfgValue *f = v ? v->find(key) : nullptr;
    return f ? f->as_bool(def) : def;
}

vec3 vec3_field(const CfgValue *v, const char *key, vec3 def = {})
{
    const CfgValue *f = v ? v->find(key) : nullptr;
    return f ? f->as_vec3(def) : def;
}

vec4 vec4_field(const CfgValue *v, const char *key, vec4 def = {1, 1, 1, 1})
{
    const CfgValue *f = v ? v->find(key) : nullptr;
    if (!f) return def;
    f32 rgba[4] = {};
    if (f->color_hex(rgba)) return {rgba[0], rgba[1], rgba[2], rgba[3]};
    return f->as_vec4(def);
}

bool finite_vec3(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite_vec4(const vec4 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
           std::isfinite(v.w);
}

std::string value_str(const CfgValue &v)
{
    return v.as_string();
}

CfgValue array_value(const vec3 &v)
{
    CfgValue a = CfgValue::make_array();
    a.arr.push_back(CfgValue::make_float(v.x));
    a.arr.push_back(CfgValue::make_float(v.y));
    a.arr.push_back(CfgValue::make_float(v.z));
    return a;
}

CfgValue array_value(const vec4 &v)
{
    CfgValue a = CfgValue::make_array();
    a.arr.push_back(CfgValue::make_float(v.x));
    a.arr.push_back(CfgValue::make_float(v.y));
    a.arr.push_back(CfgValue::make_float(v.z));
    a.arr.push_back(CfgValue::make_float(v.w));
    return a;
}

void copy_scene_entities(const scene::Scene &src, scene::Scene &dst)
{
    const scene::Scene &view = src;
    std::unordered_map<scene::EntityId, scene::EntityId> id_map;
    std::vector<std::pair<scene::EntityId, scene::EntityId>> parents;
    for (scene::EntityId id : view.entities()) {
        const auto *n = view.get_name(id);
        const scene::EntityId nid = dst.create_entity(n ? n->name.c_str() : nullptr);
        if (nid == scene::kInvalidEntity) continue;
        id_map[id] = nid;
        if (const auto *t = view.get_transform(id)) *dst.get_transform(nid) = *t;
        if (const auto *m = view.get_mesh_renderer(id)) *dst.get_mesh_renderer(nid) = *m;
        if (const auto *c = view.get_camera(id)) *dst.get_camera(nid) = *c;
        if (const auto *l = view.get_light(id)) *dst.get_light(nid) = *l;
        if (const auto *g = view.get_instance_group(id)) *dst.get_instance_group(nid) = *g;
        if (const auto *a = view.get_animation(id)) *dst.get_animation(nid) = *a;
        std::vector<scene::CustomComponentBlob> blobs;
        src.encode_custom_components(src.world(), id, blobs);
        if (!blobs.empty()) dst.decode_custom_components(dst.world(), nid, blobs);
        const scene::EntityId p = src.world().parent_of(id);
        if (p != scene::kInvalidEntity) parents.emplace_back(nid, p);
    }
    for (const auto &pr : parents) {
        auto it = id_map.find(pr.second);
        if (it != id_map.end()) dst.set_parent(pr.first, it->second);
    }
}

}  // namespace

SceneLayoutResult SceneLayout::load(const std::string &path,
                                    resource::ResourceRegistry *registry,
                                    SceneLayoutResult *out)
{
    doc_.clear();
    if (!doc_.load_file(path)) {
        last_.ok = false;
        last_.error = doc_.diags().empty() ? "parse failed" : doc_.diags().front().message;
        if (out) *out = last_;
        return last_;
    }
    return validate(registry, out);
}

SceneLayoutResult SceneLayout::parse_text(const std::string &text, const std::string &source,
                                          resource::ResourceRegistry *registry,
                                          SceneLayoutResult *out)
{
    if (!doc_.parse_text(text, source)) {
        last_.ok = false;
        last_.error = doc_.diags().empty() ? "parse failed" : doc_.diags().front().message;
        if (out) *out = last_;
        return last_;
    }
    return validate(registry, out);
}

SceneLayoutResult SceneLayout::validate(resource::ResourceRegistry *registry,
                                        SceneLayoutResult *out)
{
    last_ = SceneLayoutResult{};

    if (const CfgValue *scene = doc_.get("scene")) {
        const f64 fov = num_field(scene, "camera_fov_deg", 55.0);
        if (!std::isfinite(fov) || fov <= 1.0 || fov >= 179.0) {
            last_.error = "invalid scene.camera_fov_deg";
            if (out) *out = last_;
            return last_;
        }
        const vec3 eye = vec3_field(scene, "camera_eye");
        const vec3 target = vec3_field(scene, "camera_target");
        const vec4 clear = vec4_field(scene, "clear_color");
        if (!finite_vec3(eye) || !finite_vec3(target) || !finite_vec4(clear)) {
            last_.error = "invalid scene camera/clear_color vector";
            if (out) *out = last_;
            return last_;
        }
    }

    for (u32 i = 0; i < doc_.array_table_count("texture"); ++i) {
        const CfgValue *t = doc_.array_table("texture", i);
        const std::string name = str_field(t, "name");
        const std::string path_v = str_field(t, "path");
        if (name.empty() || path_v.empty()) {
            last_.error = "texture entry requires name and path";
            if (out) *out = last_;
            return last_;
        }
        if (registry) {
            rhi::TextureFilter minf = str_field(t, "min_filter", "linear") == "nearest"
                ? rhi::TextureFilter::Nearest : rhi::TextureFilter::Linear;
            rhi::TextureFilter magf = str_field(t, "mag_filter", "linear") == "nearest"
                ? rhi::TextureFilter::Nearest : rhi::TextureFilter::Linear;
            rhi::TextureWrap wrap = str_field(t, "wrap_u", "repeat") == "clamp"
                ? rhi::TextureWrap::ClampToEdge : rhi::TextureWrap::Repeat;
            registry->get_or_load_texture(name, path_v, minf, magf, wrap);
        }
        ++last_.textures;
    }
    for (u32 i = 0; i < doc_.array_table_count("mesh"); ++i) {
        const CfgValue *m = doc_.array_table("mesh", i);
        const std::string name = str_field(m, "name");
        const std::string path_v = str_field(m, "path");
        if (name.empty() || path_v.empty()) {
            last_.error = "mesh entry requires name and path";
            if (out) *out = last_;
            return last_;
        }
        if (registry) registry->get_or_load_mesh(name, path_v);
        ++last_.meshes;
    }
    for (u32 i = 0; i < doc_.array_table_count("material"); ++i) {
        const CfgValue *m = doc_.array_table("material", i);
        const std::string name = str_field(m, "name");
        if (name.empty()) {
            last_.error = "material entry requires name";
            if (out) *out = last_;
            return last_;
        }
        const f64 em = num_field(m, "emissive", 1.0);
        const f64 ns = num_field(m, "normal_strength", 1.0);
        const vec4 tint = vec4_field(m, "tint");
        if (!std::isfinite(em) || !std::isfinite(ns) || !finite_vec4(tint)) {
            last_.error = "invalid material scalar/vector";
            if (out) *out = last_;
            return last_;
        }
        if (registry) {
            resource::VSlot slot;
            slot.name = name;
            slot.texture = str_field(m, "texture");
            slot.pipeline = str_field(m, "pipeline", "textured");
            slot.emissive = static_cast<f32>(em);
            slot.tint = tint;
            slot.normal_map = str_field(m, "normal_map");
            slot.normal_strength = static_cast<f32>(ns);
            registry->get_or_load_material(name, slot);
        }
        ++last_.materials;
    }

    std::set<std::string> names;
    for (u32 i = 0; i < doc_.array_table_count("entity"); ++i) {
        const CfgValue *e = doc_.array_table("entity", i);
        const std::string name = str_field(e, "name");
        if (name.empty() || !names.insert(name).second) {
            last_.error = "entity requires unique name";
            if (out) *out = last_;
            return last_;
        }
        const vec3 pos = vec3_field(e, "position");
        const vec3 rot = vec3_field(e, "rotation_deg");
        const vec3 scl = vec3_field(e, "scale", {1, 1, 1});
        const vec4 tint = vec4_field(e, "tint");
        const f64 em = num_field(e, "emissive_scale", 1.0);
        if (!finite_vec3(pos) || !finite_vec3(rot) || !finite_vec3(scl) ||
            std::fabs(scl.x) < 1e-5f || std::fabs(scl.y) < 1e-5f || std::fabs(scl.z) < 1e-5f ||
            !finite_vec4(tint) || !std::isfinite(em)) {
            last_.error = "invalid entity transform/tint in '" + name + "'";
            if (out) *out = last_;
            return last_;
        }
        const std::string parent = str_field(e, "parent");
        if (!parent.empty() && !doc_.get("entity")) {
            last_.error = "invalid parent in '" + name + "'";
            if (out) *out = last_;
            return last_;
        }
        if (const CfgValue *insts = e->find("instances")) {
            if (insts->type != CfgValue::Type::Array || str_field(e, "mesh").empty()) {
                last_.error = "instance group requires mesh and instances array";
                if (out) *out = last_;
                return last_;
            }
            for (const auto &inst : insts->arr) {
                if (inst.type != CfgValue::Type::Table ||
                    !finite_vec3(vec3_field(&inst, "position")) ||
                    !finite_vec3(vec3_field(&inst, "rotation_deg")) ||
                    !finite_vec3(vec3_field(&inst, "scale", {1, 1, 1})) ||
                    !finite_vec4(vec4_field(&inst, "tint"))) {
                    last_.error = "invalid instance transform in '" + name + "'";
                    if (out) *out = last_;
                    return last_;
                }
            }
        }
        ++last_.entities;
    }
    last_.ok = true;
    if (out) *out = last_;
    return last_;
}

bool SceneLayout::apply(scene::Scene &scene, io::SceneMeta &meta) const
{
    if (!doc_.ok()) {
        log(LogLevel::Error, "scene_layout: cannot apply invalid document");
        return false;
    }
    if (const CfgValue *sc = doc_.get("scene")) {
        io::SceneMeta m = meta;
        m.name = str_field(sc, "name", m.name);
        m.camera_eye = vec3_field(sc, "camera_eye", m.camera_eye);
        m.camera_target = vec3_field(sc, "camera_target", m.camera_target);
        m.camera_fov_deg = static_cast<f32>(num_field(sc, "camera_fov_deg", m.camera_fov_deg));
        m.clear_color = vec4_field(sc, "clear_color", m.clear_color);
        if (m.camera_fov_deg <= 1.0f || m.camera_fov_deg >= 179.0f ||
            !finite_vec3(m.camera_eye) || !finite_vec3(m.camera_target) ||
            !finite_vec4(m.clear_color)) {
            return false;
        }
        meta = m;
    }
    scene::Scene tmp(scene.registry());
    for (const auto &codec : scene.custom_components()) {
        tmp.register_custom_component(codec.name, codec.encode, codec.decode);
    }
    std::unordered_map<std::string, scene::EntityId> by_name;
    std::vector<std::pair<scene::EntityId, std::string>> parents;
    for (u32 i = 0; i < doc_.array_table_count("entity"); ++i) {
        const CfgValue *e = doc_.array_table("entity", i);
        const std::string name = str_field(e, "name");
        const scene::EntityId id = tmp.create_entity(name.c_str());
        if (id == scene::kInvalidEntity) return false;
        by_name[name] = id;
        auto *tr = tmp.get_transform(id);
        tr->position = vec3_field(e, "position");
        tr->rotation_deg = vec3_field(e, "rotation_deg");
        tr->scale = vec3_field(e, "scale", {1, 1, 1});

        const std::string mesh = str_field(e, "mesh");
        const std::string material = str_field(e, "material");
        const CfgValue *slots = e->find("slots");
        const bool has_renderer = !mesh.empty() || !material.empty() ||
                                  (slots && slots->type == CfgValue::Type::Table);
        if (has_renderer) {
            auto *mr = tmp.get_mesh_renderer(id);
            mr->mesh_name = mesh;
            if (!material.empty()) {
                for (const auto &vslot : scene.registry().find_mesh(mesh)
                         ? scene.registry().find_mesh(mesh)->cpu.submeshes
                         : std::vector<resource::Submesh>{}) {
                    mr->slot_overrides[vslot.vslot_name] = material;
                }
                if (mr->slot_overrides.empty()) mr->slot_overrides["default"] = material;
            }
            if (slots && slots->type == CfgValue::Type::Table) {
                for (const auto &kv : slots->table) {
                    mr->slot_overrides[kv.first] = value_str(kv.second);
                }
            }
            mr->emissive = bool_field(e, "emissive", false);
            mr->emissive_scale = static_cast<f32>(num_field(e, "emissive_scale", 1.0));
            mr->tint = vec4_field(e, "tint");
        }
        if (const CfgValue *cam = e->find("camera")) {
            auto *cc = tmp.get_camera(id);
            cc->fov_deg = static_cast<f32>(num_field(cam, "fov_deg", 55.0));
            cc->active = bool_field(cam, "active", false);
        } else if (const CfgValue *act = e->find("camera_active")) {
            auto *cc = tmp.get_camera(id);
            cc->fov_deg = static_cast<f32>(num_field(e, "camera_fov_deg", 75.0));
            cc->active = act->as_bool(false);
        }
        if (const CfgValue *lt = e->find("light")) {
            auto *lc = tmp.get_light(id);
            lc->color = vec3_field(lt, "color", {1, 1, 1});
            lc->intensity = static_cast<f32>(num_field(lt, "intensity", 1.0));
            lc->radius = static_cast<f32>(num_field(lt, "radius", 10.0));
        }
        if (const CfgValue *an = e->find("animation")) {
            auto *ac = tmp.get_animation(id);
            ac->mesh_name = str_field(an, "mesh", mesh);
            ac->clip = str_field(an, "clip");
            ac->time = static_cast<f32>(num_field(an, "time", 0.0));
            ac->speed = static_cast<f32>(num_field(an, "speed", 1.0));
            ac->loop = bool_field(an, "loop", true);
            ac->dual_quat = bool_field(an, "dual_quat", true);
        }
        if (const CfgValue *insts = e->find("instances")) {
            auto *ig = tmp.get_instance_group(id);
            ig->mesh_name = mesh;
            for (const auto &elem : insts->arr) {
                const CfgValue *it = &elem;
                scene::Transform t;
                t.position = vec3_field(it, "position");
                t.rotation_deg = vec3_field(it, "rotation_deg");
                t.scale = vec3_field(it, "scale", {1, 1, 1});
                ig->transforms.push_back(t.matrix());
                ig->tints.push_back(vec4_field(it, "tint"));
                ig->emissives.push_back(static_cast<f32>(num_field(it, "emissive", 1.0)));
            }
        }
        const std::string parent = str_field(e, "parent");
        if (!parent.empty()) parents.emplace_back(id, parent);
    }
    for (const auto &pr : parents) {
        auto it = by_name.find(pr.second);
        if (it == by_name.end() || it->second == pr.first) {
            log(LogLevel::Error, "scene_layout: unknown or cyclic parent '%s'", pr.second.c_str());
            return false;
        }
        if (!tmp.set_parent(pr.first, it->second)) return false;
    }
    scene.clear();
    copy_scene_entities(tmp, scene);
    log(LogLevel::Info, "scene_layout: applied '%s' (entities=%u)",
        doc_.source_path().c_str(), scene.entity_count());
    return true;
}

bool SceneLayout::reload(const std::string &path, scene::Scene &scene, io::SceneMeta &meta,
                         resource::ResourceRegistry *registry, SceneLayoutResult *out)
{
    SceneLayout candidate;
    const auto res = candidate.load(path, registry, out);
    if (!res.ok) return false;
    if (!candidate.apply(scene, meta)) {
        last_.ok = false;
        last_.error = "failed to apply layout";
        if (out) *out = last_;
        return false;
    }
    doc_ = candidate.doc_;
    last_ = candidate.last_;
    if (out) *out = last_;
    return true;
}

ReloadHooks SceneLayout::make_hooks(scene::Scene &scene, io::SceneMeta &meta,
                                    resource::ResourceRegistry *registry)
{
    ReloadHooks h;
    h.user = this;
    h.apply = [&scene, &meta, registry](const std::string &path, const CfgDoc &, void *user) {
        auto *self = static_cast<SceneLayout *>(user);
        return self->reload(path, scene, meta, registry, nullptr);
    };
    return h;
}

std::string SceneLayout::dump_scene(const scene::Scene &scene, const io::SceneMeta &meta)
{
    CfgDoc doc;
    CfgValue sc = CfgValue::make_table();
    sc.set("name", CfgValue::make_string(meta.name));
    sc.set("camera_eye", array_value(meta.camera_eye));
    sc.set("camera_target", array_value(meta.camera_target));
    sc.set("camera_fov_deg", CfgValue::make_float(meta.camera_fov_deg));
    sc.set("clear_color", array_value(meta.clear_color));
    doc.root().set("scene", std::move(sc));

    std::vector<std::string> mat_names;
    for (scene::EntityId id : scene.entities()) {
        const auto *mr = scene.get_mesh_renderer(id);
        if (!mr) continue;
        for (const auto &kv : mr->slot_overrides) {
            if (std::find(mat_names.begin(), mat_names.end(), kv.second) == mat_names.end()) {
                mat_names.push_back(kv.second);
            }
        }
    }
    CfgValue mats = CfgValue::make_array();
    for (const auto &name : mat_names) {
        const auto *m = scene.registry().find_material(name);
        CfgValue e = CfgValue::make_table();
        e.set("name", CfgValue::make_string(name));
        if (m) {
            e.set("texture", CfgValue::make_string(m->slot.texture));
            e.set("pipeline", CfgValue::make_string(m->slot.pipeline));
            e.set("emissive", CfgValue::make_float(m->slot.emissive));
            e.set("tint", array_value(m->slot.tint));
            if (!m->slot.normal_map.empty()) {
                e.set("normal_map", CfgValue::make_string(m->slot.normal_map));
                e.set("normal_strength", CfgValue::make_float(m->slot.normal_strength));
            }
        }
        mats.arr.push_back(std::move(e));
    }
    doc.root().set("material", std::move(mats));

    CfgValue ents = CfgValue::make_array();
    for (scene::EntityId id : scene.entities()) {
        const auto *n = scene.get_name(id);
        const auto *tr = scene.get_transform(id);
        const auto *mr = scene.get_mesh_renderer(id);
        const auto *cam = scene.get_camera(id);
        const auto *lt = scene.get_light(id);
        const auto *ig = scene.get_instance_group(id);
        const auto *an = scene.get_animation(id);
        CfgValue e = CfgValue::make_table();
        e.set("name", CfgValue::make_string(n ? n->name : ""));
        if (tr) {
            e.set("position", array_value(tr->position));
            e.set("rotation_deg", array_value(tr->rotation_deg));
            e.set("scale", array_value(tr->scale));
        }
        if (mr) {
            if (!mr->mesh_name.empty()) e.set("mesh", CfgValue::make_string(mr->mesh_name));
            e.set("emissive", CfgValue::make_bool(mr->emissive));
            e.set("emissive_scale", CfgValue::make_float(mr->emissive_scale));
            e.set("tint", array_value(mr->tint));
            if (!mr->slot_overrides.empty()) {
                CfgValue slots = CfgValue::make_table();
                for (const auto &kv : mr->slot_overrides) {
                    slots.set(kv.first, CfgValue::make_string(kv.second));
                }
                e.set("slots", std::move(slots));
            }
        }
        if (cam) {
            CfgValue c = CfgValue::make_table();
            c.set("fov_deg", CfgValue::make_float(cam->fov_deg));
            c.set("active", CfgValue::make_bool(cam->active));
            e.set("camera", std::move(c));
        }
        if (lt) {
            CfgValue c = CfgValue::make_table();
            c.set("color", array_value(lt->color));
            c.set("intensity", CfgValue::make_float(lt->intensity));
            c.set("radius", CfgValue::make_float(lt->radius));
            e.set("light", std::move(c));
        }
        if (an) {
            CfgValue c = CfgValue::make_table();
            c.set("mesh", CfgValue::make_string(an->mesh_name));
            c.set("clip", CfgValue::make_string(an->clip));
            c.set("time", CfgValue::make_float(an->time));
            c.set("speed", CfgValue::make_float(an->speed));
            c.set("loop", CfgValue::make_bool(an->loop));
            c.set("dual_quat", CfgValue::make_bool(an->dual_quat));
            e.set("animation", std::move(c));
        }
        if (ig) {
            CfgValue list = CfgValue::make_array();
            for (std::size_t k = 0; k < ig->transforms.size(); ++k) {
                scene::Transform t;
                t.position = {ig->transforms[k].m[12], ig->transforms[k].m[13],
                              ig->transforms[k].m[14]};
                t.scale = {std::sqrt(ig->transforms[k].m[0] * ig->transforms[k].m[0] +
                                     ig->transforms[k].m[1] * ig->transforms[k].m[1] +
                                     ig->transforms[k].m[2] * ig->transforms[k].m[2]),
                           std::sqrt(ig->transforms[k].m[4] * ig->transforms[k].m[4] +
                                     ig->transforms[k].m[5] * ig->transforms[k].m[5] +
                                     ig->transforms[k].m[6] * ig->transforms[k].m[6]),
                           std::sqrt(ig->transforms[k].m[8] * ig->transforms[k].m[8] +
                                     ig->transforms[k].m[9] * ig->transforms[k].m[9] +
                                     ig->transforms[k].m[10] * ig->transforms[k].m[10])};
                CfgValue iv = CfgValue::make_table();
                iv.set("position", array_value(t.position));
                iv.set("rotation_deg", array_value(t.rotation_deg));
                iv.set("scale", array_value(t.scale));
                iv.set("tint", array_value(k < ig->tints.size() ? ig->tints[k]
                                                                : vec4{1, 1, 1, 1}));
                iv.set("emissive", CfgValue::make_float(k < ig->emissives.size()
                                                            ? ig->emissives[k] : 1.0f));
                list.arr.push_back(std::move(iv));
            }
            e.set("instances", std::move(list));
        }
        const scene::EntityId p = scene.world().parent_of(id);
        if (p != scene::kInvalidEntity) {
            const auto *pn = scene.get_name(p);
            if (pn) e.set("parent", CfgValue::make_string(pn->name));
        }
        ents.arr.push_back(std::move(e));
    }
    doc.root().set("entity", std::move(ents));
    return doc.serialize();
}

}  // namespace octa::config
