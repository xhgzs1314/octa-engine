#pragma once

#include "config/hot_reload.h"
#include "core/cfg_doc.h"
#include "core/input.h"
#include "editor/ui.h"

#include <functional>
#include <string>
#include <vector>

namespace octa::config {

struct UiLabel {
    std::string id;
    std::string text;
    f32 x = 0.0f, y = 0.0f, scale = 1.0f;
    std::string color = "white";
    std::string anchor = "left";  // left / center / right（相对视口宽度）
};

struct UiButton {
    std::string id;
    std::string label;
    f32 x = 0.0f, y = 0.0f, w = 100.0f, h = 40.0f;
    bool accent = false;
    std::string anchor = "left";
};

struct UiPanel {
    std::string id;
    f32 x = 0.0f, y = 0.0f, w = 100.0f, h = 100.0f, border_px = 1.0f;
    std::string fill = "panel_fill";
    std::string border = "cyan";
    std::string anchor = "left";
    bool stretch_width = false;  // true：宽度铺满视口
};

// 人类可编辑 UI 文案/配色/布局：[ui.palette]、[ui.text]、[[ui.label]]、[[ui.button]]、[[ui.panel]]。
// 缺失项回退默认值，支持 @include 与热重载。
class UiLayout {
public:
    bool load(const std::string &path);
    bool parse_text(const std::string &text, const std::string &source = "<memory>");
    bool reload(const std::string &path);

    bool ok() const { return ok_; }
    const std::string &last_error() const { return error_; }
    const CfgDoc &doc() const { return doc_; }
    const std::vector<UiLabel> &labels() const { return labels_; }
    const std::vector<UiButton> &buttons() const { return buttons_; }
    const std::vector<UiPanel> &panels() const { return panels_; }

    editor::UiColor color(const std::string &name,
                          editor::UiColor fallback = {1, 1, 1, 1}) const;
    std::string text(const std::string &id, const std::string &fallback = {}) const;
    const UiLabel *label(const std::string &id) const;
    const UiButton *button(const std::string &id) const;
    const UiPanel *panel(const std::string &id) const;
    // 按 id 前缀把 panel/label 追加进绘制列表（面板先于文字）；viewport_width 用于 anchor
    void emit(editor::UiDrawList &draw, const std::string &id_prefix = "",
              f32 viewport_width = 0.0f) const;
    // 命中点击：返回被点击按钮的 id（空串表示无）
    std::string hit_button(const InputState &input, const std::string &id_prefix = "",
                           f32 viewport_width = 0.0f) const;
    // 解析 anchor 偏移
    static f32 anchor_x(const std::string &anchor, f32 x, f32 w, f32 viewport_width);
    // 文案解析器钩子：key 未命中时返回 fallback（用于多语言覆盖）
    void set_text_resolver(std::function<std::string(const std::string &,
                                                     const std::string &)> fn)
    {
        text_resolver_ = std::move(fn);
    }

    ReloadHooks make_hooks();

private:
    void rebuild();
    std::string doc_text(const std::string &id, const std::string &fallback = {}) const;

    CfgDoc doc_;
    std::function<std::string(const std::string &, const std::string &)> text_resolver_;
    std::vector<UiLabel> labels_;
    std::vector<UiButton> buttons_;
    std::vector<UiPanel> panels_;
    std::string error_;
    bool ok_ = false;
};

}  // namespace octa::config
