#pragma once

#include "CloseButton.hpp"

namespace kj::ui {

// A panel that KJ draws over the workspace, with a title, an X and any content (#239). It is a child of the workspace, so
// it has no window of the system, follows the theme and leaves everything around it usable. Drag its title to move it.
// Content that does not fit the room scrolls. The corners are those of the native instrument panel, a CallOutBox.
class PanelFrame final : public juce::Component, private juce::ComponentListener {
public:
    static constexpr int title_height = 34, border = 1, radius = 9;

    explicit PanelFrame(Theme& appearance) : theme(appearance), close(appearance) {
        setWantsKeyboardFocus(true);
        setBroughtToFrontOnMouseClick(true);
        setFocusContainerType(FocusContainerType::keyboardFocusContainer);
        addAndMakeVisible(scroll);
        addAndMakeVisible(close);
        close.onClick = [this] { if (dismissed) dismissed(); };
    }
    ~PanelFrame() override { clear(); }

    std::function<void()> dismissed; // The X or Escape. The owner closes the panel.
    std::function<juce::Rectangle<int>()> room; // Where the panel may be, in the coordinates of its parent.

    void show(juce::Component& component) { attach(component, false); }
    void show(std::unique_ptr<juce::Component> component) { attach(*component.release(), true); }
    void clear() {
        if (auto* shown = content()) shown->removeComponentListener(this);
        scroll.setViewedComponent(nullptr); // Deletes only content that the panel owns.
    }
    juce::Component* content() const { return scroll.getViewedComponent(); }

    // Controls of the content that belong beside its title. The owner keeps the component.
    void set_tools(juce::Component& component) {
        tools = &component;
        addAndMakeVisible(component);
    }
    void set_title(const juce::String& text, bool failed = false) {
        if (text == getTitle() && failed == alarm) return;
        alarm = failed;
        setTitle(text);
        repaint(0, 0, getWidth(), title_height);
    }

    // Takes the size of its content, as far as the room allows, and stays inside the room.
    void fit() {
        const auto* shown = content();
        const auto limits = room ? room() : juce::Rectangle<int>{};
        if (!shown || limits.isEmpty()) return;
        constexpr int extra = title_height + radius;
        const auto bar = scroll.getScrollBarThickness();
        auto width = shown->getWidth() + 2 * border, height = shown->getHeight() + extra;
        const bool tall = height > limits.getHeight(), wide = width + (tall ? bar : 0) > limits.getWidth();
        if (tall) width += bar;
        if (wide) height += bar;
        setBounds(juce::Rectangle<int>(getX(), getY(), std::min(width, limits.getWidth()), std::min(height, limits.getHeight()))
                      .constrainedWithin(limits));
    }
    void place(juce::Point<int> corner) {
        setTopLeftPosition(corner);
        fit();
    }

    void resized() override {
        auto area = getLocalBounds();
        auto bar = area.removeFromTop(title_height);
        close.setBounds(bar.removeFromRight(title_height).withSizeKeepingCentre(CloseButton::size, CloseButton::size));
        if (tools) tools->setBounds(bar.removeFromRight(bar.getWidth() / 2).reduced(0, 4));
        scroll.setBounds(area.reduced(border, 0).withTrimmedBottom(radius)); // Content stays clear of the corners.
    }
    void paint(juce::Graphics& g) override {
        const auto& colors = theme.colors;
        const auto shape = outline();
        g.setColour(colors.panel);
        g.fillPath(shape);
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(shape);
        const auto bar = getLocalBounds().removeFromTop(title_height);
        g.setColour(colors.panel.interpolatedWith(colors.ink, 0.07f));
        g.fillRect(bar);
        g.setColour(colors.accent);
        g.fillRect(0, 0, 3, title_height);
        g.setColour(colors.line);
        g.drawHorizontalLine(title_height - 1, 0, static_cast<float>(getWidth()));
        text(g, getTitle(), bar.withTrimmedLeft(14).withRight(tools ? tools->getX() + tools_start() : getWidth() - title_height),
             alarm ? colors.danger : colors.ink, 14, true);
    }
    void paintOverChildren(juce::Graphics& g) override {
        g.setColour(theme.colors.muted);
        g.strokePath(outline(), juce::PathStrokeType(static_cast<float>(border)));
    }
    bool hitTest(int x, int y) override { return outline().contains(static_cast<float>(x), static_cast<float>(y)); }

    void mouseDown(const juce::MouseEvent& e) override { held = e.getPosition(); }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (held.y >= title_height || !room) return;
        setBounds(getBounds().translated(e.x - held.x, e.y - held.y).constrainedWithin(room()));
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::escapeKey) {
            if (dismissed) dismissed();
            return true;
        }
        return !passes(key);
    }

private:
    Theme& theme;
    CloseButton close;
    // Opaque, so that a moving meter does not repaint the workspace behind the rounded frame.
    struct Body final : juce::Viewport {
        explicit Body(Theme& appearance) : palette(appearance) { setOpaque(true); }
        void paint(juce::Graphics& g) override { g.fillAll(palette.colors.panel); }
        Theme& palette;
    };
    Body scroll{theme};
    juce::Point<int> held;
    juce::Component* tools{};
    bool alarm{};

    // The title takes the room that the visible tools leave.
    int tools_start() const {
        auto first = tools->getWidth();
        for (const auto* child : tools->getChildren()) if (child->isVisible()) first = std::min(first, child->getX());
        return first;
    }

    juce::Path outline() const {
        juce::Path shape;
        shape.addRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), static_cast<float>(radius));
        return shape;
    }

    void attach(juce::Component& component, bool owned) {
        clear();
        component.addComponentListener(this);
        scroll.setViewedComponent(&component, owned);
        fit();
    }
    void componentMovedOrResized(juce::Component&, bool, bool was_resized) override { if (was_resized) fit(); }

    // Playback, history and files work from a panel. A key that edits the arrangement behind it, such as Delete, does not.
    static bool passes(const juce::KeyPress& key) {
        const auto code = key.getKeyCode();
        if (key.getModifiers().isCommandDown() || key.getModifiers().isCtrlDown())
            return juce::String("zysnormbk,").containsChar(juce::CharacterFunctions::toLowerCase(static_cast<juce::juce_wchar>(code)));
        return code == juce::KeyPress::tabKey || code == juce::KeyPress::spaceKey || code == juce::KeyPress::homeKey ||
               code == juce::KeyPress::endKey || code == juce::KeyPress::F4Key;
    }
};

} // namespace kj::ui
