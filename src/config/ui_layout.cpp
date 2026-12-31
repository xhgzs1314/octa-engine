#include "config/ui_layout.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>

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

editor::UiColor parse_color(const CfgValue &v, editor::UiColor fallback)
{
    f32 rgba[4] = {};
    if (v.color_hex(rgba)) return {rgba[0], rgba[1], rgba[2], rgba[3]};
    const vec4 vec = v.as_vec4();
    if (v.type == CfgValue::Type::Array || v.type == CfgValue::Type::String) {
        return {vec.x, vec.y, vec.z, vec.w};
    }
    return fallback;
}

bool starts_with(const std::string &s, const std::string &prefix)
{
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

}  // namespace

bool UiLayout::load(const std::string &path)
{
    if (!doc_.load_file(path)) {
        ok_ = false;
        error_ = doc_.diags().empty() ? "parse failed" : doc_.diags().front().message;
        return false;
    }
    rebuild();
    return ok_;
}

bool UiLayout::parse_text(const std::string &text, const std::string &source)
{
    if (!doc_.parse_text(text, source)) {
        ok_ = false;
        error_ = doc_.diags().empty() ? "parse failed" : doc_.diags().front().message;
        return false;
    }
    rebuild();
    return ok_;
}

bool UiLayout::reload(const std::string &path)
{
    UiLayout candidate;
    candidate.text_resolver_ = text_resolver_;
    if (!candidate.load(path)) {
        error_ = candidate.last_error();
        return false;
    }
    *this = candidate;
    return true;
}

std::string UiLayout::doc_text(const std::string &id, const std::string &fallback) const
{
    if (const CfgValue *v = doc_.get("ui.text." + id)) return v->as_string();
    if (const auto *t = doc_.get_table("ui.text")) {
        for (const auto &kv : *t) {
            if (kv.first == id) return kv.second.as_string();
        }
    }
    return fallback;
}

void UiLayout::rebuild()
{
    labels_.clear();
    buttons_.clear();
    panels_.clear();
    error_.clear();
    ok_ = true;

    auto find_text = [&](const std::string &key) -> std::string {
        if (key.empty()) return {};
        const std::string local = doc_text(key);
        return text_resolver_ ? text_resolver_(key, local) : local;
    };

    for (u32 i = 0; i < doc_.array_table_count("ui.label"); ++i) {
        const CfgValue *e = doc_.array_table("ui.label", i);
        UiLabel l;
        l.id = str_field(e, "id");
        const std::string text_key = str_field(e, "text_key");
        l.text = str_field(e, "text");
        if (l.text.empty() && !text_key.empty()) l.text = find_text(text_key);
        l.x = static_cast<f32>(num_field(e, "x"));
        l.y = static_cast<f32>(num_field(e, "y"));
        l.scale = static_cast<f32>(num_field(e, "scale", 1.0));
        l.color = str_field(e, "color", "white");
        l.anchor = str_field(e, "anchor", "left");
        if (l.id.empty() || !std::isfinite(l.x) || !std::isfinite(l.y) ||
            !std::isfinite(l.scale) || l.scale <= 0.0f) {
            error_ = "invalid ui.label entry";
            ok_ = false;
            return;
        }
        labels_.push_back(std::move(l));
    }
    for (u32 i = 0; i < doc_.array_table_count("ui.button"); ++i) {
        const CfgValue *e = doc_.array_table("ui.button", i);
        UiButton b;
        b.id = str_field(e, "id");
        b.label = str_field(e, "label");
        if (b.label.empty()) {
            const std::string key = str_field(e, "label_key");
            if (!key.empty()) b.label = find_text(key);
        }
        b.x = static_cast<f32>(num_field(e, "x"));
        b.y = static_cast<f32>(num_field(e, "y"));
        b.w = static_cast<f32>(num_field(e, "w", 100.0));
        b.h = static_cast<f32>(num_field(e, "h", 40.0));
        b.accent = bool_field(e, "accent", false);
        b.anchor = str_field(e, "anchor", "left");
        if (b.id.empty() || b.w <= 0.0f || b.h <= 0.0f ||
            !std::isfinite(b.x) || !std::isfinite(b.y) ||
            !std::isfinite(b.w) || !std::isfinite(b.h)) {
            error_ = "invalid ui.button entry";
            ok_ = false;
            return;
        }
        buttons_.push_back(std::move(b));
    }
    for (u32 i = 0; i < doc_.array_table_count("ui.panel"); ++i) {
        const CfgValue *e = doc_.array_table("ui.panel", i);
        UiPanel p;
        p.id = str_field(e, "id");
        p.x = static_cast<f32>(num_field(e, "x"));
        p.y = static_cast<f32>(num_field(e, "y"));
        p.w = static_cast<f32>(num_field(e, "w", 100.0));
        p.h = static_cast<f32>(num_field(e, "h", 100.0));
        p.border_px = static_cast<f32>(num_field(e, "border_px", 1.0));
        p.fill = str_field(e, "fill", "panel_fill");
        p.border = str_field(e, "border", "cyan");
        p.anchor = str_field(e, "anchor", "left");
        p.stretch_width = bool_field(e, "stretch_width", false);
        if (p.id.empty() || p.w <= 0.0f || p.h <= 0.0f ||
            !std::isfinite(p.x) || !std::isfinite(p.y) ||
            !std::isfinite(p.w) || !std::isfinite(p.h) ||
            !std::isfinite(p.border_px)) {
            error_ = "invalid ui.panel entry";
            ok_ = false;
            return;
        }
        panels_.push_back(std::move(p));
    }
}

editor::UiColor UiLayout::color(const std::string &name, editor::UiColor fallback) const
{
    if (const auto *pal = doc_.get_table("ui.palette")) {
        for (const auto &kv : *pal) {
            if (kv.first == name) return parse_color(kv.second, fallback);
        }
    }
    if (starts_with(name, "#")) {
        f32 rgba[4] = {};
        CfgValue hex = CfgValue::make_string(name);
        if (hex.color_hex(rgba)) return {rgba[0], rgba[1], rgba[2], rgba[3]};
    }
    return fallback;
}

std::string UiLayout::text(const std::string &id, const std::string &fallback) const
{
    const std::string local = doc_text(id, fallback);
    return text_resolver_ ? text_resolver_(id, local) : local;
}

const UiLabel *UiLayout::label(const std::string &id) const
{
    for (const auto &l : labels_) if (l.id == id) return &l;
    return nullptr;
}

const UiButton *UiLayout::button(const std::string &id) const
{
    for (const auto &b : buttons_) if (b.id == id) return &b;
    return nullptr;
}

const UiPanel *UiLayout::panel(const std::string &id) const
{
    for (const auto &p : panels_) if (p.id == id) return &p;
    return nullptr;
}

f32 UiLayout::anchor_x(const std::string &anchor, f32 x, f32 w, f32 viewport_width)
{
    (void)w;
    if (anchor == "center") return viewport_width * 0.5f + x;
    if (anchor == "right") return viewport_width + x;
    return x;
}

void UiLayout::emit(editor::UiDrawList &draw, const std::string &id_prefix,
                    f32 viewport_width) const
{
    const editor::UiColor white{1, 1, 1, 1};
    for (const auto &p : panels_) {
        if (!starts_with(p.id, id_prefix)) continue;
        const f32 w = p.stretch_width ? viewport_width : p.w;
        const f32 x = anchor_x(p.anchor, p.x, w, viewport_width);
        draw.panel({x, p.y, w, p.h}, color(p.fill, {0.02f, 0.06f, 0.12f, 0.9f}),
                   color(p.border, {0.25f, 0.62f, 0.80f, 0.9f}), p.border_px);
    }
    for (const auto &l : labels_) {
        if (!starts_with(l.id, id_prefix)) continue;
        if (l.text.empty()) continue;
        const f32 x = anchor_x(l.anchor, l.x, 0.0f, viewport_width);
        draw.text(x, l.y, l.text.c_str(), color(l.color, white), l.scale);
    }
}

std::string UiLayout::hit_button(const InputState &input, const std::string &id_prefix,
                                 f32 viewport_width) const
{
    for (std::size_t i = buttons_.size(); i > 0; --i) {
        const auto &b = buttons_[i - 1];
        if (!starts_with(b.id, id_prefix)) continue;
        const f32 x = anchor_x(b.anchor, b.x, b.w, viewport_width);
        if (input.mouse_pressed(0) && input.mouse_x() >= x && input.mouse_x() <= x + b.w &&
            input.mouse_y() >= b.y && input.mouse_y() <= b.y + b.h) {
            return b.id;
        }
    }
    return {};
}

ReloadHooks UiLayout::make_hooks()
{
    ReloadHooks h;
    h.user = this;
    h.apply = [](const std::string &path, const CfgDoc &, void *user) {
        return static_cast<UiLayout *>(user)->reload(path);
    };
    return h;
}

}  // namespace octa::config
