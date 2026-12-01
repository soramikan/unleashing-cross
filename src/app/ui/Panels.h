// 上の帯・縦長の列・マスター・モニター（仕様書 10 章）。寸法は見本 mock-v2.html の値に揃える。
#pragma once

#include <JuceHeader.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "Controls.h"
#include "MixerModel.h"
#include "Theme.h"

namespace unleashing::ui {

constexpr int kStripWidth = 128;
constexpr int kFoldedWidth = 40;
// 畳んだ列の小さなミュート（2.23）
constexpr int kFoldedMuteWidth = 34;
constexpr int kFoldedMuteHeight = 26;
constexpr int kFoldedMuteSpace = kFoldedMuteHeight + 6;
constexpr int kStripPad = 8;
constexpr int kNameShift = 14;     // 名前の前の ■ の分（仕様書 2.40）
constexpr float kSwatchRoom = 18.0f;   // 畳んだ列で縦の名前の上に置く ■ の分
constexpr int kFaderHeight = 186;
// センドへ送る行が多い列では VST の欄をこの高さまで残し、足りない分だけフェーダーを短くする（仕様書 10.1）
constexpr int kMinListHeight = 30;
constexpr int kMinFaderHeight = 120;

inline void drawDashedBox(juce::Graphics& g, juce::Rectangle<float> r, float radius, juce::Colour colour_)
{
    juce::Path box;
    box.addRoundedRectangle(r.reduced(0.5f), radius);
    const float dashes[] = {4.0f, 3.0f};
    juce::Path dashed;
    juce::PathStrokeType(1.0f).createDashedStroke(dashed, box, dashes, 2);
    g.setColour(colour_);
    g.fillPath(dashed);
}

// 読める音のファイル（BGM とポン出しで同じ）
inline juce::String audioFilePattern() { return "*.wav;*.wave;*.aif;*.aiff;*.flac;*.mp3;*.ogg;*.opus;*.m4a;*.aac"; }   // m4a と aac は 2.41
inline bool isAudioFilePath(const juce::String& path) { return juce::File(path).hasFileExtension("wav;wave;aif;aiff;flac;mp3;ogg;opus;m4a;aac"); }

// フェーダーの目盛り。x は目盛りの右端
inline void drawFaderScale(juce::Graphics& g, float right, float top, float height)
{
    g.setColour(colour::muted);
    g.setFont(uiFont(9.5f));
    const bool ticks = skinStyle().scaleTicks;
    static const struct { float db; const char* text; } marks[] = {{6.0f, "+6"}, {0.0f, "0"}, {-12.0f, "−12"}, {-24.0f, "−24"}, {-48.0f, "−48"}};
    for (const auto& m : marks) {
        const float cy = top + (1.0f - faderTaper().posOf(m.db)) * height;
        // 目盛りの線があるスキンでは、数字を線の分だけ左へ寄せる
        const float textRight = ticks ? right - 8.0f : right;
        fitText(g, juce::String::fromUTF8(m.text), juce::Rectangle<float>(textRight - 24.0f, cy - 7.0f, 24.0f, 14.0f), juce::Justification::centredRight, false);
        if (ticks)
            g.fillRect(right - 4.0f, cy - 0.5f, 4.0f, 1.0f);
    }
    if (ticks) {
        g.setColour(colour::muted.withAlpha(0.45f));
        for (const float db : {3.0f, -6.0f, -18.0f, -30.0f, -36.0f, -42.0f})
            g.fillRect(right - 2.0f, top + (1.0f - faderTaper().posOf(db)) * height - 0.5f, 2.0f, 1.0f);
    }
}

// フェーダーの周り。箱の入るスキンの箱と、音量の数字の上の線（仕様書 2.50）
inline void drawFaderArea(juce::Graphics& g, float x, float w, const juce::Component& fader, const juce::Component& value)
{
    drawFaderBox(g, {x, static_cast<float>(fader.getY()) - 2.0f, w, static_cast<float>(fader.getHeight()) + 6.0f});
    if (skinStyle().valueLine) {
        g.setColour(colour::sep);
        g.fillRect(x, static_cast<float>(value.getY()) - 3.0f, w, 1.0f);
    }
}

// 畳むボタン（仕様書 10.1）
class FoldButton final : public juce::Component, public juce::TooltipClient {
public:
    FoldButton() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    std::function<void()> onClick;

    juce::String getTooltip() override { return folded_ ? ja("このトラックを広げます") : ja("このトラックを細く畳みます。音はそのまま流れます"); }

    void setFolded(bool folded)
    {
        if (folded != folded_) {
            folded_ = folded;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        if (!drawSkinPart(g, "fold", r, this))   // プレミアムスキンパック（仕様書 2.106）
            drawWhiteBox(g, r, 4.0f);
        g.setColour(skinText("fold", skinStyle().gradientRing ? colour::off : colour::muted, this));
        g.setFont(uiFont(11.0f));
        fitText(g, juce::String::fromUTF8(folded_ ? "›" : "‹"), r, juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()) && onClick)
            onClick();
    }

private:
    bool folded_ = false;
};

// 列の色（仕様書 2.40）。名前の前の ■。押すと 12 色と「色なし」から選ぶ
class ColourSwatch final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kSize = 16;   // 押せる広さ。■ は 11

    ColourSwatch(MixerModel& model, int id) : model_(model), id_(id)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("トラックの色を選ぶ"));
        colour_ = model_.trackColour(id_);
    }

    std::function<void()> onChanged;

    int colourIndex() const { return colour_; }

    // 保存の切り替えなどで外から変わったら描き直す
    void sync()
    {
        const int now = model_.trackColour(id_);
        if (now != colour_) {
            colour_ = now;
            repaint();
            if (onChanged)
                onChanged();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const float size = skinStyle().heartSwatch ? 10.0f : 11.0f;
        drawTrackSwatch(g, getLocalBounds().toFloat().withSizeKeepingCentre(size, size), colour_);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()))
            showMenu();
    }

    void showMenu()
    {
        juce::PopupMenu menu;
        menu.addItem(1, trackColourName(-1), true, colour_ < 0, icon(-1));
        for (int i = 0; i < kTrackColourCount; ++i)
            menu.addItem(i + 2, trackColourName(i), true, colour_ == i, icon(i));
        juce::Component::SafePointer<ColourSwatch> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [safe](int chosen) {
            if (safe != nullptr && chosen > 0)
                safe->choose(chosen - 2);
        });
    }

    // 試験でも使う
    void choose(int index)
    {
        model_.setTrackColour(id_, index);
        colour_ = model_.trackColour(id_);
        repaint();
        if (onChanged)
            onChanged();
    }

private:
    static std::unique_ptr<juce::Drawable> icon(int index)
    {
        juce::Image image(juce::Image::ARGB, 28, 28, true);
        {
            juce::Graphics g(image);
            drawTrackSwatch(g, juce::Rectangle<float>(3.0f, 3.0f, 22.0f, 22.0f), index);
        }
        auto drawable = std::make_unique<juce::DrawableImage>();
        drawable->setImage(image);
        return drawable;
    }

    MixerModel& model_;
    int id_;
    int colour_ = -1;
};

// --- VST の行 -----------------------------------------------------------------

class SlotList;

class SlotRow final : public juce::Component, public juce::TooltipClient {
public:
    static constexpr int kTopHeight = 24;
    static constexpr int kTallHeight = 46;

    SlotRow(SlotList& owner, int index, const SlotView& view);

    // 1 行目は VST の名前（止めた理由）。2 行目に乗せた場所（丸・×・再開・名前）を押したときの動き（最終チェック 1 回目の G11）
    juce::String getTooltip() override;

    // サイドチェインの欄か、言葉の行があれば背が高くなる
    static int heightFor(const SlotView& v) { return v.hasSide || hasMessage(v) ? kTallHeight : kTopHeight; }
    static bool hasMessage(const SlotView& v)
    {
        return v.state == SlotView::State::Failed || v.state == SlotView::State::Isolated || v.state == SlotView::State::RateBlocked || v.state == SlotView::State::NotLoaded;
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent&) override { hoverClose_ = false; repaint(); }

    SelectBox* keyBox() { return key_.get(); }

private:
    enum class Zone { Power, Name, Close, Resume };
    Zone zoneAt(juce::Point<int> p) const;

    SlotList& owner_;
    int index_;
    SlotView view_;
    std::unique_ptr<SelectBox> key_;
    Zone pressed_ = Zone::Name;
    bool dragging_ = false;
    int startY_ = 0;
    bool hoverClose_ = false;
    juce::String baseTip_;                  // VST の名前と止めた理由
    juce::Point<int> lastMouse_{30, 2};     // 最後に乗せた場所。説明文を場所で分ける
};

class AddButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit AddButton(const juce::String& text = {}) : text_(text)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("VST を選んでこのトラックに足します"));
    }
    std::function<void()> onClick;

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        if (!drawSkinPart(g, "addVst", r, this)) {   // プレミアムスキンパック（仕様書 2.106）
            g.setColour(colour::addBg);
            g.fillRoundedRectangle(r, boxRadius(r, 6.0f));
            if (skinStyle().dashedAdd)
                drawDashedBox(g, r, 6.0f, colour::addEdge);
        }
        g.setColour(skinText("addVst", colour::addText, this));
        g.setFont(uiFont(11.0f, true));
        fitText(g, text_, r, juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && onClick)
            onClick();
    }

private:
    juce::String text_;
};

class SlotList final : public juce::Component {
public:
    static constexpr int kGap = 4;

    SlotList(MixerModel& model, Column column, const juce::String& addText)
        : model_(model), column_(column), add_(model.audioBackend().isEmpty() ? addText : ja("＋ VST / AU"))
    {
        if (model.audioBackend().isNotEmpty())
            add_.setTooltip(ja("VST または AU をこのトラックに追加します"));
        addAndMakeVisible(viewport_);
        viewport_.setViewedComponent(&content_, false);
        viewport_.setScrollBarsShown(true, false, true, false);
        viewport_.setScrollBarThickness(6);
        content_.addAndMakeVisible(add_);
        add_.onClick = [this] {
            if (onAdd)
                onAdd();
        };
    }

    std::function<void()> onAdd;
    // サイドチェインの音を選んだ。読み込みの窓を出すために外へ渡す
    std::function<void(int row, int choice)> onChooseKey;
    // VST の行の × を押した。外す前に確かめる小窓を出すために外へ渡す（最終チェック 1 回目の G5・仕様書 2.148）
    std::function<void(int row, const juce::String& name)> onRemove;

    const juce::String& alert() const { return alert_; }   // 試験用
    juce::String alertTip() { return label_.getTooltip(); }
    // tip は札に触れたときの説明文（仕様書 2.114 のアプリの列の二重の知らせ）
    void setAlert(const juce::String& text, const juce::String& tip = {})
    {
        label_.setTooltip(tip);
        if (text != alert_) {
            alert_ = text;
            layoutContent();
            repaint();
        }
    }

    void refresh()
    {
        auto views = model_.slots(column_);
        const int wanted = filter_ != nullptr ? model_.filterRow(column_) : -1;
        const int at = wanted < 0 ? -1 : std::min(wanted, static_cast<int>(views.size()));
        if (views == views_ && at == filterAt_)
            return;
        filterAt_ = at;
        if (views != views_) {
            views_ = std::move(views);
            rows_.clear();
            for (size_t i = 0; i < views_.size(); ++i) {
                auto row = std::make_unique<SlotRow>(*this, static_cast<int>(i), views_[i]);
                content_.addAndMakeVisible(*row);
                rows_.push_back(std::move(row));
            }
        }
        layoutContent();
    }

    // 内蔵フィルタの行を欄の中に置く（仕様書 2.19）。行は列が持つ
    void setFilterRow(juce::Component& row, int height)
    {
        filter_ = &row;
        filterHeight_ = height;
        content_.addAndMakeVisible(row);
        // VST の行と同じ回に読み直して、番号を揃える
        filterAt_ = -2;
        refresh();
    }

    int filterRowIndex() const { return filterAt_; }

    // VST の番号から、内蔵フィルタも入れた行の番号へ
    int rowOfSlot(int slot) const { return filterAt_ >= 0 && slot >= filterAt_ ? slot + 1 : slot; }

    // 内蔵フィルタを落とした場所へ動かす
    void dropFilter(int centreY)
    {
        if (filterAt_ < 0)
            return;
        const int target = indexForY(centreY);
        if (target != filterAt_)
            model_.moveRow(column_, filterAt_, target);
        afterChange();
    }

    void resized() override
    {
        viewport_.setBounds(getLocalBounds());
        layoutContent();
    }

    MixerModel& model() { return model_; }
    int usedHeight() const { return content_.getHeight(); }
    Column column() const { return column_; }
    int rowCount() const { return static_cast<int>(rows_.size()); }
    SlotRow* row(int i) { return juce::isPositiveAndBelow(i, rowCount()) ? rows_[static_cast<size_t>(i)].get() : nullptr; }

    // ドラッグした行の中心の高さから、置く場所を決める。内蔵フィルタも 1 行に数える
    int indexForY(int centreY) const
    {
        int y = labelHeight() > 0 ? labelHeight() + kGap : 0;
        const int rows = combinedCount();
        for (int r = 0; r < rows; ++r) {
            const int h = heightOfRow(r);
            if (centreY < y + h + kGap / 2)
                return r;
            y += h + kGap;
        }
        return rows - 1;
    }

    void afterChange()
    {
        // 行を押した処理の途中で行を消さないように、次の回に作り直す
        juce::Component::SafePointer<SlotList> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr)
                self->refresh();
        });
    }

    void chooseKey(int row, int choice)
    {
        if (onChooseKey)
            onChooseKey(row, choice);
        else
            model_.selectSlotKey(column_, row, choice);
        afterChange();
    }

    // VST の行の ×。渡す先があれば確かめてから外してもらう。なければすぐ外す
    void requestRemove(int row)
    {
        if (onRemove && juce::isPositiveAndBelow(row, static_cast<int>(views_.size())))
            onRemove(row, views_[static_cast<size_t>(row)].name);
        else
            model_.removeSlot(column_, row);
    }

private:
    class Label final : public juce::Component, public juce::SettableTooltipClient {
    public:
        void paint(juce::Graphics& g) override
        {
            g.setColour(colour::warnText);
            g.setFont(uiFont(10.0f, true));
            fitText(g, text, getLocalBounds().toFloat().withTrimmedLeft(2.0f), juce::Justification::centredLeft, true);
        }
        juce::String text;
    };

    int labelHeight() const { return alert_.isNotEmpty() ? 18 : 0; }

    int combinedCount() const { return static_cast<int>(views_.size()) + (filterAt_ >= 0 ? 1 : 0); }

    int heightOfRow(int r) const
    {
        if (r == filterAt_)
            return filterHeight_;
        const int slot = filterAt_ >= 0 && r > filterAt_ ? r - 1 : r;
        return juce::isPositiveAndBelow(slot, static_cast<int>(views_.size())) ? SlotRow::heightFor(views_[static_cast<size_t>(slot)]) : SlotRow::kTopHeight;
    }

    void layoutContent()
    {
        const int width = getWidth();
        if (width <= 0)
            return;
        int y = 0;
        const int top = labelHeight();
        if (top > 0) {
            label_.text = alert_;
            label_.setBounds(0, 0, width, top);
            content_.addAndMakeVisible(label_);
            label_.repaint();
            y = top + kGap;
        } else {
            label_.setVisible(false);
        }
        const int rows = combinedCount();
        int total = y + SlotRow::kTopHeight;
        for (int r = 0; r < rows; ++r)
            total += heightOfRow(r) + kGap;
        const int rowWidth = total > getHeight() ? width - 8 : width;
        if (filter_ != nullptr)
            filter_->setVisible(filterAt_ >= 0);
        for (int r = 0; r < rows; ++r) {
            const int h = heightOfRow(r);
            if (r == filterAt_) {
                filter_->setBounds(0, y, rowWidth, h);
            } else {
                const int slot = filterAt_ >= 0 && r > filterAt_ ? r - 1 : r;
                rows_[static_cast<size_t>(slot)]->setBounds(0, y, rowWidth, h);
            }
            y += h + kGap;
        }
        add_.setBounds(0, y, rowWidth, SlotRow::kTopHeight);
        content_.setSize(width, y + SlotRow::kTopHeight);
    }

    MixerModel& model_;
    Column column_;
    juce::String alert_;
    juce::Viewport viewport_;
    juce::Component content_;
    Label label_;
    AddButton add_;
    std::vector<std::unique_ptr<SlotRow>> rows_;
    std::vector<SlotView> views_;
    juce::Component* filter_ = nullptr;   // 内蔵フィルタの行。ない列は空
    int filterHeight_ = 0;
    int filterAt_ = -1;                   // 内蔵フィルタが何行目か。ないときは −1
};

inline SlotRow::SlotRow(SlotList& owner, int index, const SlotView& view) : owner_(owner), index_(index), view_(view)
{
    baseTip_ = hasMessage(view_) && view_.message.isNotEmpty() ? view_.name + "\n" + view_.message : view_.name;
    if (view_.hasSide && !hasMessage(view_)) {
        key_ = std::make_unique<SelectBox>(9.5f, 4.0f);
        key_->setTooltip(ja("サイドチェイン（この VST に聞かせる別の音）を選びます"));   // 仕様書 2.105
        key_->setText(view_.keyText);
        key_->items = [this] { return owner_.model().slotKeys(owner_.column(), index_).items; };
        key_->onSelect = [this](int choice) { owner_.chooseKey(index_, choice); };
        addAndMakeVisible(*key_);
    }
}

inline void SlotRow::resized()
{
    if (key_)
        key_->setBounds(22, kTopHeight, getWidth() - 22 - 5, 17);
}

inline SlotRow::Zone SlotRow::zoneAt(juce::Point<int> p) const
{
    // 2 段目は丸も × もない。押すと名前と同じ動きになる
    if (p.y >= kTopHeight)
        return Zone::Name;
    if (p.x < 22)
        return Zone::Power;
    if (p.x >= getWidth() - 18)
        return Zone::Close;
    if (view_.state == SlotView::State::Isolated && p.x >= getWidth() - 18 - 28)
        return Zone::Resume;
    return Zone::Name;
}

inline void SlotRow::paint(juce::Graphics& g)
{
    using State = SlotView::State;
    const auto r = getLocalBounds().toFloat();
    const bool red = view_.state == State::Failed || view_.state == State::Isolated || view_.state == State::RateBlocked;
    const bool grey = view_.state == State::Off || view_.state == State::NotLoaded;
    // 平らな行のスキンでは箱にせず、下の線だけで区切る（仕様書 2.50）。止まっている行は目立たせるので箱のまま
    const bool flat = skinStyle().flatRows && !red;
    if (flat) {
        g.setColour(colour::sep);
        g.fillRect(r.getX() + 3.0f, r.getBottom() - 1.0f, r.getWidth() - 6.0f, 1.0f);
    } else if (!red && !grey && drawSkinPart(g, "vstRow", r, this)) {
        // スキンパックの箱（仕様書 2.105・2.106 の vstRow）。止まっている行と切った行は色のまま目立たせる
    } else {
        const auto fill = red ? colour::warnBg : grey ? colour::offRow : colour::box;
        g.setColour(fill);
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(red ? colour::warnBorder : colour::frame);
        g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
    }

    const float rowH = static_cast<float>(kTopHeight);

    // ON/OFF の丸
    const juce::Rectangle<float> power(6.0f, rowH * 0.5f - 5.5f, 11.0f, 11.0f);
    if (red) {
        g.setColour(colour::red);
        g.fillEllipse(power);
    } else if (grey) {
        g.setColour(colour::muted.withAlpha(0.45f));
        g.fillEllipse(flat ? power.withSizeKeepingCentre(7.0f, 7.0f) : power);
    } else if (skinStyle().gradientAccent) {
        fillConicDisc(g, power);
    } else {
        g.setColour(colour::bullet);
        g.fillEllipse(power.withSizeKeepingCentre(7.0f, 7.0f));
    }

    const float right = r.getRight() - 5.0f;
    const juce::Rectangle<float> close(right - 10.0f, 0.0f, 10.0f, rowH);
    g.setColour(hoverClose_ ? colour::text : colour::muted);
    g.setFont(uiFont(11.0f));
    fitText(g, juce::String::fromUTF8("×"), close, juce::Justification::centred, false);

    float nameRight = close.getX() - 3.0f;
    if (view_.state == State::Isolated) {
        const juce::Rectangle<float> resume(nameRight - 26.0f, rowH * 0.5f - 8.0f, 26.0f, 16.0f);
        drawWhiteBox(g, resume, 4.0f, colour::warnBorder);
        g.setColour(colour::warnText);
        g.setFont(uiFont(9.5f, true));
        fitText(g, ja("再開"), resume, juce::Justification::centred, false);
        nameRight = resume.getX() - 3.0f;
    } else if (view_.mono && (view_.state == State::Normal || view_.state == State::Off)) {
        const auto smallText = uiFont(9.5f);
        const auto mono = ja("モノ");
        const float w = textWidth(mono, smallText) + 1.0f;
        g.setColour(colour::muted);
        g.setFont(smallText);
        fitText(g, mono, juce::Rectangle<float>(nameRight - w, 0.0f, w, rowH), juce::Justification::centredRight, false);
        nameRight -= w + 3.0f;
    }

    const juce::Rectangle<float> name(22.0f, 0.0f, nameRight - 22.0f, rowH);
    g.setColour(red ? colour::warnText : grey ? colour::muted : colour::text);
    g.setFont(uiFont(10.5f, true));
    fitText(g, view_.name, name, juce::Justification::centredLeft, true);

    const auto lower = juce::Rectangle<float>(6.0f, rowH, r.getWidth() - 11.0f, r.getHeight() - rowH - 3.0f);
    if (hasMessage(view_)) {
        // 2 段目に理由を出す。幅が足りないときは名前と一緒にカーソルで全部読める
        const auto text = view_.state == State::NotLoaded ? ja("未読み込み") : view_.message;
        g.setColour(red ? colour::warnText : colour::muted);
        g.setFont(uiFont(9.5f, red));
        fitText(g, text, lower, juce::Justification::centredLeft, true);
    } else if (key_) {
        g.setColour(colour::muted);
        g.setFont(uiFont(9.5f));
        fitText(g, "SC", lower.withWidth(16.0f), juce::Justification::centredLeft, false);
    }
}

inline juce::String SlotRow::getTooltip()
{
    using State = SlotView::State;
    juce::String how;
    switch (zoneAt(lastMouse_)) {
        case Zone::Power: how = view_.state == State::Off ? ja("押すとこの VST を戻します") : ja("押すとこの VST を止めます。もう一度押すと戻ります"); break;
        case Zone::Close: how = ja("この VST を外します（外す前に確かめます）"); break;
        case Zone::Resume: how = ja("押すとこの VST をもう一度動かします"); break;
        case Zone::Name:
            // 読めなかった行と未読み込みの行は、押すとその VST だけ読み込む（仕様書 9.4）
            how = view_.state == State::Failed || view_.state == State::NotLoaded ? ja("押すとこの VST をもう一度読み込みます。上下に引くと並べ替えます") : ja("押すと VST の画面を開きます。上下に引くと並べ替えます");
            break;
    }
    return baseTip_ + "\n" + how;
}

inline void SlotRow::mouseMove(const juce::MouseEvent& e)
{
    lastMouse_ = e.getPosition();
    const bool over = zoneAt(e.getPosition()) == Zone::Close && e.y < kTopHeight;
    if (over != hoverClose_) {
        hoverClose_ = over;
        repaint();
    }
    setMouseCursor(zoneAt(e.getPosition()) == Zone::Name ? juce::MouseCursor::NormalCursor : juce::MouseCursor::PointingHandCursor);
}

inline void SlotRow::mouseDown(const juce::MouseEvent& e)
{
    pressed_ = zoneAt(e.getPosition());
    dragging_ = false;
    startY_ = getY();
}

inline void SlotRow::mouseDrag(const juce::MouseEvent& e)
{
    if (pressed_ != Zone::Name || std::abs(e.getDistanceFromDragStartY()) < 4)
        return;
    if (!dragging_) {
        dragging_ = true;
        toFront(false);
    }
    setTopLeftPosition(getX(), startY_ + e.getDistanceFromDragStartY());
}

inline void SlotRow::mouseUp(const juce::MouseEvent& e)
{
    auto& model = owner_.model();
    const auto column = owner_.column();
    if (dragging_) {
        const int centre = startY_ + e.getDistanceFromDragStartY() + getHeight() / 2;
        const int target = owner_.indexForY(centre);
        const int from = owner_.rowOfSlot(index_);
        setTopLeftPosition(getX(), startY_);
        dragging_ = false;
        // 内蔵フィルタの行も数えた番号で動かす（仕様書 2.19）
        if (target != from)
            model.moveRow(column, from, target);
        owner_.afterChange();
        return;
    }
    if (!e.mouseWasClicked() || zoneAt(e.getPosition()) != pressed_)
        return;
    // VST が画面の更新を回すと、下の呼び出しの間にこの行が消えることがある。先に控える（0.31・D2）
    auto& list = owner_;
    switch (pressed_) {
        case Zone::Power: model.toggleSlot(column, index_); break;
        case Zone::Close: list.requestRemove(index_); break;   // 外す前に確かめる（最終チェック 1 回目の G5）
        case Zone::Name: model.openSlot(column, index_); break;
        case Zone::Resume: model.resumeSlot(column, index_); break;
    }
    list.afterChange();
}

// --- 配信ミュートと、列の下のボタン -------------------------------------------

class MuteButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    MuteButton(std::atomic<bool>& state, const juce::String& smallText, const juce::String& mainText = ja("ミュート")) : state_(state), small_(smallText), main_(mainText)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すとこのトラックの音を止めます。もう一度押すと戻ります"));
    }

    void setSmallText(const juce::String& text)
    {
        if (text != small_) {
            small_ = text;
            repaint();
        }
    }

    void sync()
    {
        const bool now = state_.load(std::memory_order_relaxed);
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const bool on = state_.load(std::memory_order_relaxed);
        const bool compact = getWidth() < 50;   // 畳んだ列の小さなミュート（2.23）
        const char* part = compact ? (on ? "muteSmallOn" : "muteSmall") : (on ? "muteOn" : "mute");
        if (drawSkinPart(g, part, r, this)) {
            // スキンパックの画像（仕様書 2.105・2.106）
        } else if (on) {
            g.setColour(colour::red);
            g.fillRoundedRectangle(r, compact ? 6.0f : 8.0f);
        } else {
            // 赤くするのはミュート中だけ（2026-11-05 ゆるいこ）
            drawWhiteBox(g, r, compact ? 6.0f : 8.0f, colour::buttonEdge);
        }
        if (compact) {
            g.setColour(skinText(part, on ? juce::Colours::white : colour::text, this));
            g.setFont(uiFont(9.5f, true));
            fitFittedText(g, main_, r.reduced(2.0f, 1.0f).toNearestInt(), juce::Justification::centred, 1, 0.6f);
            return;
        }
        const float y = r.getCentreY() - 15.0f;
        g.setColour(skinText(part, on ? juce::Colours::white : colour::text, this));
        g.setFont(uiFont(12.0f, true));
        fitText(g, main_, juce::Rectangle<float>(r.getX(), y, r.getWidth(), 17.0f), juce::Justification::centred, false);
        g.setColour(skinText(part, on ? juce::Colours::white : colour::muted, this));
        g.setFont(uiFont(9.0f));
        fitText(g, small_, juce::Rectangle<float>(r.getX(), y + 17.0f, r.getWidth(), 13.0f), juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && getLocalBounds().contains(e.getPosition())) {
            state_.store(!state_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            repaint();
        }
    }

private:
    std::atomic<bool>& state_;
    juce::String small_;
    juce::String main_;
    bool shown_ = false;
};

// マイクのミュート（仕様書 2.115・2026-11-18 ゆるいこ「両方ミュートが一番でかくて、下の左右にどちらか一方ずつが入る感じ」）。
// 今のミュートと同じ場所と高さ（42）の中に、上の「ミュート」（両方）と、下の左「配信だけ」・右「配信以外」。
// 畳んだ列（幅 50 未満）では小さなミュート 1 つで、上の「ミュート」と同じ動き
class VoiceMuteButtons final : public juce::Component, public juce::TooltipClient {
public:
    static constexpr int kBigHeight = 23;
    static constexpr int kGap = 2;

    VoiceMuteButtons(MixerModel& model, int strip) : model_(model), strip_(strip) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    // 説明文に足す言葉。左右別のときの「左の列」と、上のボタンのキー
    void setNotes(const juce::String& side, const juce::String& key)
    {
        side_ = side;
        key_ = key;
    }

    void sync()
    {
        const auto v = voiceMuteState(model_.params(), strip_);
        const auto& p = model_.params();
        const int reason = v.usable ? 0 : p.extraActive.load(std::memory_order_relaxed) ? 2 : 1;
        if (v.both != shown_.both || v.stream != shown_.stream || v.other != shown_.other || v.usable != shown_.usable || reason != reason_) {
            shown_ = v;
            reason_ = reason;
            repaint();
        }
    }

    bool compact() const { return getWidth() < 50; }
    juce::Rectangle<int> bigArea() const { return compact() ? getLocalBounds() : getLocalBounds().withHeight(kBigHeight); }
    juce::Rectangle<int> smallArea(bool right) const
    {
        if (compact())
            return {};
        auto row = getLocalBounds().withTrimmedTop(kBigHeight + kGap);
        const int half = (row.getWidth() - kGap) / 2;
        return right ? row.withTrimmedLeft(half + kGap) : row.withWidth(half);
    }

    // 試験で使う。押した場所のボタン
    void press(VoiceMuteSide side)
    {
        pressVoiceMute(model_.params(), strip_, side);
        sync();
        repaint();
    }

    juce::String tooltipFor(VoiceMuteSide side) const
    {
        const juce::String where = side_.isNotEmpty() ? ja("（") + side_ + ja("）") : juce::String();
        if (side == VoiceMuteSide::Both) {
            juce::String text = ja("押すとマイクの音を、配信にも配信以外（OBS 以外の出力）にも流さなくなります。もう一度押すと戻ります") + where;
            if (key_.isNotEmpty())
                text << "\n" << ja("キー：") << key_;
            return text;
        }
        if (!shown_.usable) {
            return reason_ == 2 ? ja("OBS 以外の出力が「配信の音」のときは、配信以外の出力も配信の音と同じなので分けられません。上の「ミュート」を使ってください")
                                : ja("OBS 以外の出力がないので使えません。上の「ミュート」を使ってください");
        }
        return side == VoiceMuteSide::Stream ? ja("押すとマイクの音を配信（OBS へ渡す音と録音）にだけ流さなくなります。OBS 以外の出力（Discord など）には流れたままです") + where
                                             : ja("押すとマイクの音を配信以外（OBS 以外の出力・Discord など）にだけ流さなくなります。配信には流れたままです") + where;
    }

    juce::String getTooltip() override { return tooltipFor(sideAt(getMouseXYRelative())); }

    void paint(juce::Graphics& g) override
    {
        if (compact()) {
            paintButton(g, getLocalBounds().toFloat(), shown_.both, ja("ミュート"), true, true);
            return;
        }
        paintButton(g, bigArea().toFloat(), shown_.both, ja("ミュート"), true, false);
        paintButton(g, smallArea(false).toFloat(), shown_.usable && shown_.stream, ja("配信だけ"), shown_.usable, true);
        paintButton(g, smallArea(true).toFloat(), shown_.usable && shown_.other, ja("配信以外"), shown_.usable, true);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        const auto side = sideAt(e.getPosition());
        if (side != VoiceMuteSide::Both && !shown_.usable)
            return;
        press(side);
    }

private:
    VoiceMuteSide sideAt(juce::Point<int> at) const
    {
        if (compact() || bigArea().contains(at) || at.y < kBigHeight + kGap)
            return VoiceMuteSide::Both;
        return at.x >= smallArea(true).getX() ? VoiceMuteSide::Other : VoiceMuteSide::Stream;
    }

    void paintButton(juce::Graphics& g, juce::Rectangle<float> r, bool on, const juce::String& text, bool enabled, bool lower)
    {
        if (r.isEmpty())
            return;
        const char* part = lower && compact() ? (on ? "muteSmallOn" : "muteSmall") : (on ? "muteOn" : "mute");
        const float radius = lower ? 6.0f : 8.0f;
        if (!enabled)
            g.beginTransparencyLayer(0.4f);
        // 押せない間は部品の地図に載せない（ほかの押せない部品と同じく、薄く描くだけ）
        const juce::Component* owner = enabled ? this : nullptr;
        if (drawSkinPart(g, part, r, owner)) {
            // スキンパックの画像（仕様書 2.105・2.106）。3 つとも今のミュートの絵を伸ばして使う（2.115）
        } else if (on) {
            g.setColour(colour::red);
            g.fillRoundedRectangle(r, radius);
        } else {
            drawWhiteBox(g, r, radius, colour::buttonEdge);
        }
        g.setColour(skinText(part, on ? juce::Colours::white : colour::text, owner));
        g.setFont(uiFont(compact() ? 9.5f : lower ? 10.0f : 12.0f, true));
        fitFittedText(g, text, r.reduced(2.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1, 0.7f);
        if (!enabled)
            g.endTransparencyLayer();
    }

    MixerModel& model_;
    int strip_;
    VoiceMuteState shown_;
    int reason_ = -1;   // 下の 2 つを押せない理由。0 は押せる・1 は出力がない・2 は「配信の音」を送っている
    juce::String side_, key_;
};

// ON/OFF のボタン。押すたびに切り替わる。ON は黒、OFF は白（2026-11-06 ゆるいこ）
class SegSwitch final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit SegSwitch(std::atomic<bool>& state) : state_(state)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すと ON と OFF が切り替わります"));
    }
    std::function<void()> onChange;

    void sync()
    {
        const bool now = state_.load(std::memory_order_relaxed);
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const bool on = state_.load(std::memory_order_relaxed);
        if (drawSkinPart(g, on ? "switchOn" : "switchOff", r, this)) {
            // スキンパックの画像（仕様書 2.105）
        } else if (on) {
            g.setColour(colour::off);
            g.fillRoundedRectangle(r, 6.0f);
        } else {
            drawWhiteBox(g, r, 6.0f);
        }
        g.setFont(uiFont(juce::jmin(10.5f, r.getHeight() * 0.72f), true));
        g.setColour(skinText(on ? "switchOn" : "switchOff", on ? colour::onOff : colour::muted, this));
        fitText(g, on ? "ON" : "OFF", r, juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (isEnabled() && e.mouseWasClicked() && getLocalBounds().contains(e.getPosition())) {
            state_.store(!state_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            repaint();
            if (onChange)
                onChange();
        }
    }

private:
    std::atomic<bool>& state_;
    bool shown_ = true;
};

// 声の「1 つ」と「左右別」（仕様書 5.5）
class SplitSwitch final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit SplitSwitch(MixerModel& model) : model_(model)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("2 本の入力を 1 つのトラックで使うか、左と右の 2 つのトラックに分けるかを選びます"));
    }

    void sync()
    {
        const bool now = model_.voiceSplit();
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        drawWhiteBox(g, r, 6.0f);
        const bool split = model_.voiceSplit();
        const float half = r.getWidth() * 0.5f;
        const auto left = r.withWidth(half);
        const auto right = r.withTrimmedLeft(half);
        {
            juce::Graphics::ScopedSaveState save(g);
            juce::Path clip;
            clip.addRoundedRectangle(r.reduced(1.0f), 5.0f);
            g.reduceClipRegion(clip);
            g.setColour(colour::off);
            g.fillRect(split ? right : left);
        }
        g.setFont(uiFont(9.5f, true));
        g.setColour(split ? colour::muted : colour::onOff);
        fitText(g, ja("1 つ"), left, juce::Justification::centred, false);
        g.setColour(split ? colour::onOff : colour::muted);
        fitText(g, ja("左右別"), right, juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && onChoose)
            onChoose(e.x >= getWidth() / 2);
    }

    std::function<void(bool split)> onChoose;

private:
    MixerModel& model_;
    bool shown_ = false;
};

// 畳んだ列の名前を縦に書く。伸ばす棒は縦向きにする
inline void drawVerticalName(juce::Graphics& g, const juce::String& name, juce::Rectangle<float> area, juce::Colour textColour = colour::text)
{
    const auto font = uiFont(13.0f, true);
    g.setFont(font);
    g.setColour(textColour);
    // 英語は 1 字ずつ積むと読みにくいので、本の背と同じく右へ 90 度回して上から書く（仕様書 2.145）。日本語と韓国語は積む
    if (lang::current() == lang::Lang::En) {
        juce::Graphics::ScopedSaveState save(g);
        g.addTransform(juce::AffineTransform::rotation(juce::MathConstants<float>::halfPi).translated(area.getRight(), area.getY()));
        fitText(g, name, juce::Rectangle<float>(0.0f, 0.0f, area.getHeight(), area.getWidth()), juce::Justification::centredLeft, true);
        return;
    }
    float y = area.getY();
    for (int i = 0; i < name.length() && y + 15.0f < area.getBottom(); ++i) {
        const juce::String c = juce::String::charToString(name[i]);
        const juce::Rectangle<float> cell(area.getX(), y, area.getWidth(), 16.0f);
        if (c == juce::String::fromUTF8("ー") || c == "-") {
            juce::Graphics::ScopedSaveState save(g);
            g.addTransform(juce::AffineTransform::rotation(juce::MathConstants<float>::halfPi, cell.getCentreX(), cell.getCentreY()));
            fitText(g, c, cell, juce::Justification::centred, false);
        } else {
            fitText(g, c, cell, juce::Justification::centred, false);
        }
        y += c == " " ? 6.0f : 16.0f;
    }
}

// 内蔵の行の説明文（仕様書 2.105）。行の名前・ON/OFF・「設定」に出す
namespace help {
inline juce::String filter() { return ja("内蔵フィルタ：ハイパス・エキスパンダー・ディエッサー・コンプレッサー・ゲインで配信の声を整えます。ON/OFF で 5 つをまとめて切り替えます"); }
// 開く物は説明書と同じく「設定ウィンドウ」「ウィンドウ」と呼ぶ（仕様書 2.134）
inline juce::String filterSettings() { return ja("内蔵フィルタの 5 つのつまみの設定ウィンドウを開きます。つまみごとに「使う」を外せます"); }
inline juce::String reverb() { return ja("内蔵リバーブ：このトラックの音に軽い響きを足します。強さと長さは「設定」で変えます"); }
inline juce::String reverbSettings() { return ja("内蔵リバーブの強さと長さの設定ウィンドウを開きます"); }
// 別の入力のずれ調整（仕様書 2.142）
inline juce::String trim() { return ja("ずれ調整：このトラックの音が声や映像とずれるときにずらします。＋で遅らせ、−で早めます。値は「設定」で変えます"); }
inline juce::String trimSettings() { return ja("ずれ調整の設定ウィンドウを開きます"); }
inline juce::String limiter() { return ja("内蔵リミッター：このトラックの音の山を −1.0 dBTP で抑えて音割れを防ぎます。センドへ送る音とモニターの①②③には掛かりません"); }
inline juce::String eq() { return ja("内蔵 EQ：1500 Hz のあたりを少し下げて、この音が鳴っていても声が聞き取りやすくなるようにします"); }
inline juce::String pcEq() { return ja("内蔵 EQ：PC の音の 1500 Hz のあたりを少し下げて、声を通りやすくします"); }
inline juce::String masterLimiter() { return ja("内蔵リミッター：配信に流す音の山を −1.0 dBTP で抑えて音割れを防ぎます"); }
inline juce::String autoGain() { return ja("音量の自動調整：配信の音が目標ラウドネス（LUFS）に近づくように、音量をゆっくり上げ下げします。内蔵リミッターが ON のときだけ使えます。「設定」で ON にしたときだけ動きます"); }
inline juce::String autoGainSettings() { return ja("音量の自動調整の設定ウィンドウ（目標ラウドネス・ON/OFF・最初の音量の測定）を開きます"); }
inline juce::String onOff(const juce::String& what) { return what + "\n" + ja("押すと ON と OFF が切り替わります"); }
}

// 内蔵フィルタの ON/OFF と「設定」（仕様書 5.9）。VST の欄の中の 1 行で、ドラッグで VST の前・間・後へ動かす（2.19）
class StripFxRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kButtonHeight = 21;
    static constexpr int kPad = 2;
    // 説明の文字は消した（2.34）。空いた高さは VST の一覧へ回す
    static constexpr int kHeight = kPad + kButtonHeight + kPad;

    StripFxRow(MixerModel& model, int fxIndex) : model_(model), on_(model.params().stripFx[static_cast<size_t>(fxIndex)].on), open_(jc("設定", "小さなボタン"))
    {
        addAndMakeVisible(on_);
        addAndMakeVisible(open_);
        open_.setFontSize(10.0f);
        on_.onChange = [this] { model_.changed(); };
        open_.onClick = [this] {
            if (onOpen)
                onOpen();
        };
        setTooltip(help::filter() + "\n" + ja("行を上下にドラッグすると、VST の前・間・後へ動かせます"));
        on_.setTooltip(help::onOff(help::filter()));
        open_.setTooltip(help::filterSettings());
    }

    std::function<void()> onOpen;
    // ドラッグして離した。親の中での行の中心の高さを渡す
    std::function<void(int centreY)> onDropped;

    SegSwitch& power() { return on_; }
    BoxButton& settings() { return open_; }
    void sync() { on_.sync(); }

    void paint(juce::Graphics& g) override
    {
        // VST の行と見分けられるように色を付ける
        const auto r = getLocalBounds().toFloat();
        if (!drawSkinPart(g, "filterRow", r, this)) {   // プレミアムスキンパック（仕様書 2.106）
            const float round = boxRadius(r, 6.0f);
            g.setColour(colour::filterBg);
            g.fillRoundedRectangle(r, round);
            g.setColour(colour::filterEdge);
            g.drawRoundedRectangle(r.reduced(0.5f), round, 1.0f);
        }
        g.setColour(skinText("filterRow", colour::muted, this));
        g.setFont(uiFont(10.0f));
        const float left = 4.0f;
        // 欄に縦の棒が出て幅が狭いときは、文字を少し詰めて入れる。ON/OFF との間は 3 ピクセル空ける
        fitFittedText(g, ja("内蔵フィルタ"), juce::Rectangle<int>(static_cast<int>(left), kPad, on_.getX() - static_cast<int>(left) - 3, kButtonHeight), juce::Justification::centredLeft, 1, 0.8f);
    }

    void resized() override
    {
        const int w = getWidth() - 3;   // 枠の丸みにボタンが掛からないように
        open_.setBounds(w - 25, kPad, 25, kButtonHeight);
        on_.setBounds(w - 25 - 2 - 27, kPad, 27, kButtonHeight);
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        dragging_ = false;
        startY_ = getY();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (std::abs(e.getDistanceFromDragStartY()) < 4)
            return;
        if (!dragging_) {
            dragging_ = true;
            toFront(false);
        }
        setTopLeftPosition(getX(), startY_ + e.getDistanceFromDragStartY());
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!dragging_)
            return;
        const int centre = startY_ + e.getDistanceFromDragStartY() + getHeight() / 2;
        setTopLeftPosition(getX(), startY_);
        dragging_ = false;
        if (onDropped)
            onDropped(centre);
    }

private:
    MixerModel& model_;
    SegSwitch on_;
    BoxButton open_;
    bool dragging_ = false;
    int startY_ = 0;
};

// 名前と ON/OFF だけの行。内蔵リバーブと内蔵リミッターで使う（仕様書 5.11・5.12）。
// ボタンは内蔵フィルタのボタンと同じ大きさ（2026-11-06 ゆるいこ）
// 内蔵リバーブは「設定」も持つ（強さと長さの小窓を開く。2.23・2026-11-07 ゆるいこ）
class OnOffRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kHeight = StripFxRow::kButtonHeight;

    OnOffRow(MixerModel& model, const juce::String& name, std::atomic<bool>& state, bool withSettings = false)
        : model_(model), name_(name), on_(state), open_(jc("設定", "小さなボタン"))
    {
        addAndMakeVisible(on_);
        on_.onChange = [this] { model_.changed(); };
        if (withSettings) {
            addAndMakeVisible(open_);
            open_.setFontSize(10.0f);
            open_.onClick = [this] {
                if (onOpen)
                    onOpen();
            };
        }
    }

    std::function<void()> onOpen;
    SegSwitch& power() { return on_; }
    BoxButton& settings() { return open_; }
    void sync() { on_.sync(); }

    // 説明文（仕様書 2.105）。名前・ON/OFF・「設定」に出す
    void setHelp(const juce::String& text, const juce::String& settingsText = {})
    {
        setTooltip(text);
        on_.setTooltip(help::onOff(text));
        open_.setTooltip(settingsText);
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, name_, juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(on_.getX()), static_cast<float>(getHeight())), juce::Justification::centredLeft, false);
    }

    void resized() override
    {
        // 内蔵フィルタの行と同じ並び（ON/OFF・設定）。設定がなければ ON/OFF を右に寄せる
        if (open_.isVisible()) {
            open_.setBounds(getWidth() - 3 - 25, 0, 25, getHeight());
            on_.setBounds(getWidth() - 3 - 25 - 2 - 27, 0, 27, getHeight());
        } else {
            on_.setBounds(getWidth() - 27, 0, 27, getHeight());
        }
    }

private:
    MixerModel& model_;
    juce::String name_;
    SegSwitch on_;
    BoxButton open_;
};

// ずれ調整の行（仕様書 2.142）。別の入力の内蔵リバーブの行の代わり。名前・今の値・「設定」。
// 高さと「設定」の大きさは内蔵リバーブの行と同じ
class TrimRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kHeight = OnOffRow::kHeight;

    TrimRow(MixerModel& model, int slot) : model_(model), slot_(slot), open_(jc("設定", "小さなボタン"))
    {
        addAndMakeVisible(open_);
        open_.setFontSize(10.0f);
        open_.onClick = [this] {
            if (onOpen)
                onOpen();
        };
        // 説明文（仕様書 2.105）
        setTooltip(help::trim());
        open_.setTooltip(help::trimSettings());
        sync();
    }

    std::function<void()> onOpen;
    BoxButton& settings() { return open_; }
    const juce::String& shownValue() const { return value_; }

    // 値の字。0 は「0 ms」、それ以外は符号を付ける（「+40 ms」「−40 ms」）
    static juce::String valueText(int ms)
    {
        if (ms == 0)
            return "0 ms";
        return (ms > 0 ? juce::String("+") : ja("−")) + juce::String(std::abs(ms)) + " ms";
    }

    void sync()
    {
        const auto text = valueText(model_.slotTrimMs(slot_));
        if (text != value_) {
            value_ = text;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const float right = static_cast<float>(open_.getX() - 4);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, ja("ずれ調整"), juce::Rectangle<float>(0.0f, 0.0f, right, static_cast<float>(getHeight())), juce::Justification::centredLeft, false);
        g.setColour(colour::text);
        g.setFont(uiFont(10.0f, true));
        fitText(g, value_, juce::Rectangle<float>(0.0f, 0.0f, right, static_cast<float>(getHeight())), juce::Justification::centredRight, false);
    }

    void resized() override { open_.setBounds(getWidth() - 3 - 25, 0, 25, getHeight()); }

private:
    MixerModel& model_;
    int slot_;
    BoxButton open_;
    juce::String value_;
};

// --- 声の列 --------------------------------------------------------------------

inline void disableControl(juce::Component& component)
{
    component.setEnabled(false);
    component.setAlpha(0.4f);
}

class VoiceStrip final : public juce::Component {
public:
    VoiceStrip(MixerModel& model, int strip)
        : model_(model), strip_(strip), fader_(model.params().voiceFaders[static_cast<size_t>(strip)]), value_(fader_, ValueBox::Style::Boxed), slots_(model, voiceColumn(strip), ja("＋ VST")),
          input_(11.0f, 6.0f), split_(model), pan_(model.params().pan[static_cast<size_t>(strip)], strip == 0 ? -1.0f : 1.0f),
          mute_(model, strip), fx_(model, stripFxOfVoice(strip)),
          reverb_(model, ja("内蔵リバーブ"), model.params().stripFx[static_cast<size_t>(stripFxOfVoice(strip))].reverbOn, true),
          limiter_(model, ja("内蔵リミッター"), model.params().stripFx[static_cast<size_t>(stripFxOfVoice(strip))].limiterOn)
    {
        for (auto* c : std::initializer_list<juce::Component*>{&fold_, &swatch_, &input_, &split_, &hMeter_, &slots_, &reverb_, &limiter_, &pan_, &fader_, &meter_, &meterRight_, &value_, &mute_})
            addAndMakeVisible(c);
        swatch_.onChanged = [this] { repaint(); };
        // 内蔵フィルタは VST の欄の中の 1 行（仕様書 2.19）
        slots_.setFilterRow(fx_, StripFxRow::kHeight);
        fx_.onDropped = [this](int centreY) { slots_.dropFilter(centreY); };
        fader_.onChange = [this] { model_.changed(); };
        // 説明文（仕様書 2.105）
        reverb_.setHelp(help::reverb(), help::reverbSettings());
        limiter_.setHelp(help::limiter());
        fader_.setHelp(ja("マイクの音量（配信に流す分）"));
        input_.setTooltip(inputTip(false));
        if (model_.audioBackend().isNotEmpty())
            input_.setTooltip(ja("マイクの入力チャンネルを選びます"));
        pan_.onChange = [this] { model_.changed(); repaint(); };
        fold_.onClick = [this] {
            model_.setFolded(foldIdOfVoice(strip_), !model_.isFolded(foldIdOfVoice(strip_)));
            if (onStructureChanged)
                onStructureChanged();
        };
        input_.items = [this] {
            model_.refreshDeviceLists();
            return model_.voiceInputs(strip_).items;
        };
        input_.onSelect = [this](int i) { model_.selectVoiceInput(strip_, i); };
        split_.onChoose = [this](bool split) {
            if (onChooseSplit)
                onChooseSplit(split);
        };
        for (int i = 0; i < kMaxSends; ++i) {
            auto& row = sendRows_[static_cast<size_t>(i)];
            // ダブルクリックで足したときの値へ戻る（仕様書 5.10）
            row.slider = std::make_unique<SendBar>(model.params().sendAmount[static_cast<size_t>(strip)][static_cast<size_t>(i)], -12.0f);
            row.slider->setHelp(ja("センドへ送る量"));
            row.value = std::make_unique<ValueBox>(*row.slider, ValueBox::Style::Small);
            addChildComponent(*row.slider);
            addChildComponent(*row.value);
            row.slider->onChange = [this] { model_.changed(); };
        }
    }

    std::function<void()> onStructureChanged;
    std::function<void(bool split)> onChooseSplit;

    SlotList& slots() { return slots_; }
    VoiceMuteButtons& mute() { return mute_; }
    StripFxRow& fx() { return fx_; }
    OnOffRow& reverb() { return reverb_; }
    OnOffRow& limiter() { return limiter_; }
    juce::String shownNameForTest() const { return displayName(); }   // 仕様書 2.104 の「マイク」
    SplitSwitch& splitSwitch() { return split_; }
    SelectBox& input() { return input_; }
    PanSlider& pan() { return pan_; }
    VFader& fader() { return fader_; }
    VMeter& meter() { return meter_; }
    VMeter& meterRight() { return meterRight_; }   // 仕様書 2.87
    SendBar* sendSlider(int index) { return sendRows_[static_cast<size_t>(index)].slider.get(); }

    void setAddHandler(std::function<void()> handler) { slots_.onAdd = std::move(handler); }

    bool folded() const { return folded_; }

    // マイクの入力の欄の説明文。WASAPI のときは Windows の録音デバイスを選ぶ（最終チェック 1 回目の G12）
    static juce::String inputTip(bool wasapi) { return wasapi ? ja("マイクの入力（Windows の録音デバイス）を選びます") : ja("マイクの入力（ASIO の入力）を選びます"); }
    void setWasapi(bool wasapi)
    {
        if (wasapi != wasapiTip_) {
            wasapiTip_ = wasapi;
            input_.setTooltip(inputTip(wasapi));
        }
    }

    void setStructure(const std::vector<SendInfo>& sends, bool split, bool folded, bool twoInputs)
    {
        // 入力とポン出しの列へは送らない。声が送れるのはセンドだけ。センドの側で声を送る元にしたものだけ行を出す（仕様書 2.28）
        sends_.clear();
        for (const auto& s : sends)
            if (s.kind == SlotSend && s.fromVoice)
                sends_.push_back(s);
        splitOn_ = split;
        folded_ = folded;
        twoInputs_ = twoInputs;
        layout();
        repaint();
    }

    void resized() override { layout(); }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        drawPanelBackground(g, bounds);
        drawTrackBand(g, bounds, swatch_.colourIndex());   // 仕様書 2.141
        if (folded_) {
            drawVerticalName(g, displayName(), juce::Rectangle<float>(0.0f, 32.0f + kSwatchRoom, bounds.getWidth(), bounds.getHeight() - kFaderHeight - 44.0f - kFoldedMuteSpace - kSwatchRoom));
            return;
        }
        const float x = kStripPad;
        const float w = bounds.getWidth() - kStripPad * 2.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(15.0f, true));
        fitText(g, displayName(), juce::Rectangle<float>(x + kNameShift, 7.0f, w - 20.0f - kNameShift, 20.0f), juce::Justification::centredLeft, false);

        // 内蔵リバーブの上の線。センドへ送るがあるときはその上にも（仕様書 2.112）
        g.setColour(colour::sep);
        g.fillRect(x, static_cast<float>(sectionY_), w, 1.0f);
        if (upperLineY_ >= 0)
            g.fillRect(x, static_cast<float>(upperLineY_), w, 1.0f);

        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        if (!sends_.empty())
            fitText(g, ja("センドへ送る"), juce::Rectangle<float>(x, static_cast<float>(sendLabelY_), w, 13.0f), juce::Justification::centredLeft, false);
        for (size_t i = 0; i < sends_.size(); ++i) {
            const auto& row = sendRows_[static_cast<size_t>(sends_[i].index)];
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, sends_[i].name, juce::Rectangle<float>(x, static_cast<float>(row.value->getY()), w - 34.0f, 13.0f), juce::Justification::centredLeft, true);
        }
        if (splitOn_) {
            const float y = static_cast<float>(pan_.getY() - 13);
            g.setColour(colour::muted);
            fitText(g, ja("パン"), juce::Rectangle<float>(x, y, 30.0f, 13.0f), juce::Justification::centredLeft, false);
            g.setColour(colour::text);
            fitText(g, pan_.text(), juce::Rectangle<float>(x + 30.0f, y, w - 30.0f, 13.0f), juce::Justification::centredRight, false);
        }
        // 足した列と同じ線と「音量」（2026-11-15 ゆるいこ）
        if (volumeBand_) {
            const float lineY = static_cast<float>(fader_.getY()) - 20.0f;
            g.setColour(colour::sep);
            g.fillRect(x, lineY, w, 1.0f);
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, ja("音量"), juce::Rectangle<float>(x, lineY + 5.0f, w, 13.0f), juce::Justification::centredLeft, false);
        }
        drawFaderArea(g, x, w, fader_, value_);
        drawFaderScale(g, static_cast<float>(fader_.getX()) - 3.0f, static_cast<float>(fader_.getY()), static_cast<float>(fader_.getHeight()));
    }

    ColourSwatch& swatch() { return swatch_; }

    void tick(float seconds, const MeterPeaks& peaks, bool slow)
    {
        if (slow)
            swatch_.sync();
        fader_.syncFromTarget();
        value_.refresh();
        // 「1 つ」でステレオの入力なら左右 2 本。モノと左右別は大きい方を 1 本で（仕様書 2.87）
        const auto at = static_cast<size_t>(strip_);
        const bool stereo = stereoMeter();
        ballistics_.update(stereo ? peaks.voice[at] : std::max(peaks.voice[at], peaks.voiceRight[at]), seconds);
        ballisticsRight_.update(peaks.voiceRight[at], seconds);
        ballisticsIn_.update(peaks.voiceIn[at], seconds);
        meter_.setValue(ballistics_.levelDb(), ballistics_.clipping());
        meterRight_.setValue(ballisticsRight_.levelDb(), ballisticsRight_.clipping());
        hMeter_.setValue(ballisticsIn_.levelDb());
        mute_.sync();
        fx_.sync();
        reverb_.sync();
        limiter_.sync();
        split_.sync();
        pan_.syncFromTarget();
        for (const auto& s : sends_) {
            auto& row = sendRows_[static_cast<size_t>(s.index)];
            row.slider->syncFromTarget();
            row.value->refresh();
        }
        if (slow) {
            slots_.refresh();
            // 欄の字は選んでいる 1 つの名前だけを読む。一覧は欄を開くときに作る（最終チェック 1 回目の F4）
            const auto choice = model_.voiceInputChosen(strip_);
            input_.setText(juce::isPositiveAndBelow(choice.selected, choice.items.size()) ? choice.items[choice.selected] : ja("選んでください"));
            // 3 つに分けたので字は入らない。左右別と上のボタンのキーは説明文に出す（仕様書 2.115）
            mute_.setNotes(splitOn_ ? (strip_ == 0 ? ja("左のトラックだけ") : ja("右のトラックだけ")) : juce::String(), model_.hotkeyText());
        }
    }

private:
    struct SendRow {
        std::unique_ptr<SendBar> slider;
        std::unique_ptr<ValueBox> value;
    };

    // 声の入力に 2 本の組を選んで「1 つ」にしているか（仕様書 2.87）
    bool stereoMeter() const { return twoInputs_ && !splitOn_; }

    juce::String displayName() const
    {
        if (!splitOn_)
            return ja("マイク");
        return strip_ == 0 ? ja("マイク 左") : ja("マイク 右");
    }

    void layout()
    {
        const int w = getWidth();
        const int h = getHeight();
        if (w <= 0)
            return;
        const auto showAll = [&](bool show) {
            for (auto* c : std::initializer_list<juce::Component*>{&input_, &hMeter_, &slots_, &reverb_, &limiter_, &fader_, &value_, &mute_})
                c->setVisible(show);
        };
        if (folded_) {
            showAll(false);
            split_.setVisible(false);
            pan_.setVisible(false);
            for (auto& row : sendRows_) {
                row.slider->setVisible(false);
                row.value->setVisible(false);
            }
            fold_.setFolded(true);
            fold_.setBounds((w - 18) / 2, 8, 18, 18);
            swatch_.setBounds((w - ColourSwatch::kSize) / 2, 30, ColourSwatch::kSize, ColourSwatch::kSize);
            // 畳んでも音量バーとミュートを出す。バーはミュートの分だけ上げる（2.23・2026-11-07 ゆるいこ）
            mute_.setVisible(true);
            mute_.setBounds((w - kFoldedMuteWidth) / 2, h - kStripPad - kFoldedMuteHeight, kFoldedMuteWidth, kFoldedMuteHeight);
            meterRight_.setVisible(stereoMeter());
            if (stereoMeter()) {
                meter_.setBounds(w / 2 - 10, mute_.getY() - 6 - kFaderHeight, 9, kFaderHeight);
                meterRight_.setBounds(w / 2 + 1, mute_.getY() - 6 - kFaderHeight, 9, kFaderHeight);
            } else {
                meter_.setBounds((w - 9) / 2, mute_.getY() - 6 - kFaderHeight, 9, kFaderHeight);
            }
            return;
        }
        showAll(true);
        fold_.setFolded(false);
        const int x = kStripPad;
        const int inner = w - kStripPad * 2;
        fold_.setBounds(w - kStripPad - 18, 8, 18, 18);
        swatch_.setBounds(x - 3, 9, ColourSwatch::kSize, ColourSwatch::kSize);
        // センドが多いときは上の段も詰めて VST の場所を残す
        const bool tightTop = sends_.size() >= 3;
        int y = 32;
        input_.setBounds(x, y, inner, 24);
        y += tightTop ? 27 : 30;
        split_.setVisible(twoInputs_);
        if (twoInputs_) {
            split_.setBounds(x, y, inner, 22);
            y += tightTop ? 25 : 28;
        }
        hMeter_.setBounds(x, y, inner, 7);
        y += tightTop ? 11 : 13;

        // 下から積む。センドへ送る行が多くて VST の欄が残らないときだけ、フェーダーを短くする（仕様書 10.1）。
        // 内蔵フィルタの行は VST の欄の中にある（仕様書 2.19）
        const int minList = kMinListHeight + StripFxRow::kHeight + SlotList::kGap;
        // フェーダーの上に足した列と同じ「音量」の帯を置いて、下の行を足した列と同じ高さから積む。
        // 内蔵リミッターが隣の効果音の内蔵 EQ と並ぶ（2026-11-15 ゆるいこ）。VST の欄が残らないときは帯をやめて前の詰め方に戻す
        volumeBand_ = true;
        int room = layoutLower(x, inner, y, h, kFaderHeight);
        if (room < minList) {
            volumeBand_ = false;
            room = layoutLower(x, inner, y, h, kFaderHeight);
        }
        if (room < minList)
            room = layoutLower(x, inner, y, h, std::max(kMinFaderHeight, kFaderHeight - (minList - room)));
        // フェーダーが一番短くなっても足りないとき（横のスクロールバーで列が低い形など）は、VST の欄を縮めてスクロールで見せる。
        // 前は欄の高さを守って、下のセンドへ送るの線と字にかぶっていた（v1.00 の検査 3 回目）
        slots_.setBounds(x, y, inner, std::max(kMinListHeight, room));
    }

    // フェーダーから VST の欄の下までを並べる。VST の欄に残る高さを返す
    int layoutLower(int x, int inner, int top, int h, int faderH)
    {
        int bottom = h - kStripPad;
        mute_.setBounds(x, bottom - 42, inner, 42);
        bottom -= 42 + 6;
        value_.setBounds(x, bottom - 24, inner, 24);
        bottom -= 24 + 6;
        const int faderX = x + 22 + 3;
        const int meterW = 9;
        const int faderW = 24;
        // ステレオなら配信に流す音と同じく 2 本を 3 ずつ空けて並べる（仕様書 2.87）
        const bool stereo = stereoMeter();
        const int total = 22 + 3 + faderW + 7 + meterW + (stereo ? 3 + meterW : 0);
        const int offset = (inner - total) / 2;
        fader_.setBounds(faderX + offset, bottom - faderH, faderW, faderH);
        meter_.setBounds(fader_.getRight() + 7, bottom - faderH, meterW, faderH);
        meterRight_.setVisible(stereo);
        if (stereo)
            meterRight_.setBounds(meter_.getRight() + 3, bottom - faderH, meterW, faderH);
        // 帯の高さは足した列と同じ（SlotStrip の fader_.getY() - 26）
        bottom -= faderH + (volumeBand_ ? 26 : 6);

        // センドが多いときは行を詰めて VST の場所を残す
        const bool tight = sends_.size() >= 3;
        // 帯をやめた形（ほかの列と高さが揃わない）では、隙間を 2.112 の前の詰め方に戻す。
        // センド 6 本と左右別で VST の欄がセンドへ送るの上の線と字に 7 かぶっていた（v1.00 の検査 3 回目）
        const bool compact = tight && !volumeBand_;
        // 内蔵リバーブと内蔵リミッターは一番下（仕様書 2.112）。内蔵リミッターはほかの列の内蔵 EQ と内蔵リミッターと同じ高さ、
        // 内蔵リバーブの上の線はほかの列の線と同じ高さ。どちらもセンドへ送る音には掛からないので、並びも音の流れと同じ
        bottom -= OnOffRow::kHeight + (compact ? 1 : 2);
        limiter_.setBounds(x, bottom, inner, OnOffRow::kHeight);
        bottom -= OnOffRow::kHeight + 2;
        reverb_.setBounds(x, bottom, inner, OnOffRow::kHeight);
        bottom -= compact ? 3 : 5;
        sectionY_ = bottom;
        // センドへ送る行とパンは線の上。あるときはその上（VST の欄との間）にも線を引く
        const bool upper = splitOn_ || !sends_.empty();
        const int lineGap = compact ? 1 : tight ? 3 : 5;
        if (upper)
            bottom -= lineGap;

        // センドとパン
        pan_.setVisible(splitOn_);
        if (splitOn_) {
            bottom -= 10;
            pan_.setBounds(x, bottom, inner, 10);
            bottom -= 13 + (tight ? 2 : 6);
        }
        std::array<bool, kMaxSends> shown{};
        const int rowGap = tight ? 0 : 3;
        const int barH = tight ? SendBar::kTightHeight : SendBar::kHeight;
        for (auto s = sends_.rbegin(); s != sends_.rend(); ++s) {
            auto& row = sendRows_[static_cast<size_t>(s->index)];
            shown[static_cast<size_t>(s->index)] = true;
            bottom -= barH;
            row.slider->setBounds(x, bottom, inner, barH);
            bottom -= tight ? 12 : 13;
            row.value->setBounds(x + inner - 34, bottom, 34, 13);
            bottom -= rowGap;
        }
        for (size_t i = 0; i < sendRows_.size(); ++i) {
            sendRows_[i].slider->setVisible(shown[i]);
            sendRows_[i].value->setVisible(shown[i]);
        }
        if (!sends_.empty()) {
            bottom -= tight ? 14 : 15;
            sendLabelY_ = bottom;
        }
        upperLineY_ = -1;
        if (upper) {
            bottom -= lineGap;
            upperLineY_ = bottom;
        }
        return bottom - (tight ? 3 : 6) - top;
    }

    MixerModel& model_;
    int strip_;
    FoldButton fold_;
    ColourSwatch swatch_{model_, foldIdOfVoice(strip_)};
    VFader fader_;
    ValueBox value_;
    SlotList slots_;
    SelectBox input_;
    SplitSwitch split_;
    PanSlider pan_;
    VMeter meter_, meterRight_;
    HMeter hMeter_;
    MeterBallistics ballistics_, ballisticsRight_, ballisticsIn_;
    VoiceMuteButtons mute_;   // 3 つに分けたミュート（仕様書 2.115）
    StripFxRow fx_;
    OnOffRow reverb_;
    OnOffRow limiter_;
    std::array<SendRow, kMaxSends> sendRows_;
    std::vector<SendInfo> sends_;
    bool splitOn_ = false;
    bool folded_ = false;
    bool twoInputs_ = false;
    bool wasapiTip_ = false;   // 入力の欄の説明文に使った流し方（最終チェック 1 回目の G12）
    int sectionY_ = 0;
    int sendLabelY_ = 0;
    int upperLineY_ = -1;   // センドへ送るの上の線。なければ -1（仕様書 2.112）
    bool volumeBand_ = true;   // フェーダーの上の「音量」の帯（2026-11-15）

public:
    bool volumeBandShown() const { return volumeBand_; }   // 試験用
    int reverbLineY() const { return sectionY_; }          // 試験用：内蔵リバーブの上の線（仕様書 2.112）
    int upperLineY() const { return upperLineY_; }         // 試験用：センドへ送るの上の線。なければ -1
};

// --- 足した列（仕様書 5.6・5.10）------------------------------------------------------

// センド・入力・ポン出しに共通の部分。上から名前・種類・列ごとの部品・VST の行・列ごとの部品・フェーダー・ミュート
class SlotStrip : public juce::Component, public juce::TooltipClient {
public:
    struct Setup {
        juce::String kindText, faderText, muteSmall, muteMain;
        bool hasVst = true;
        std::atomic<float>* fader = nullptr;   // 空なら列の戻す量
        std::atomic<bool>* mute = nullptr;     // 空なら列のミュート
        float faderDefaultDb = 0.0f;
    };

    SlotStrip(MixerModel& model, int slot, const Setup& setup)
        : model_(model), slot_(slot), kindText_(setup.kindText), faderText_(setup.faderText), hasVst_(setup.hasVst),
          muteTarget_(setup.mute != nullptr ? *setup.mute : model.params().sendMutes[static_cast<size_t>(slot)]),
          fader_(setup.fader != nullptr ? *setup.fader : model.params().sendReturn[static_cast<size_t>(slot)], setup.faderDefaultDb), value_(fader_, ValueBox::Style::Boxed),
          slots_(model, sendColumn(slot), ja("＋ VST")), mute_(muteTarget_, setup.muteSmall, setup.muteMain)
    {
        for (auto* c : std::initializer_list<juce::Component*>{&fold_, &swatch_, &slots_, &fader_, &meterL_, &meterR_, &value_, &mute_})
            addAndMakeVisible(c);
        swatch_.onChanged = [this] { repaint(); };
        fader_.onChange = [this] { model_.changed(); };
        fader_.setHelp(ja("このトラックの音量"));   // 説明文（仕様書 2.105）
        fold_.onClick = [this] {
            model_.setFolded(foldIdOfSend(slot_), !model_.isFolded(foldIdOfSend(slot_)));
            if (onStructureChanged)
                onStructureChanged();
        };
    }

    std::function<void()> onStructureChanged;
    std::function<void()> onRename;
    std::function<void()> onRemove;
    // 名前のあたりを持って横へ動かすと並べ替える（仕様書 10.1）
    std::function<void(SlotStrip&)> onDragStart, onDragEnd;
    std::function<void(SlotStrip&, int dx)> onDragMove;

    SlotList& slots() { return slots_; }
    MuteButton& mute() { return mute_; }
    VFader& fader() { return fader_; }
    void setAddHandler(std::function<void()> handler) { slots_.onAdd = std::move(handler); }
    bool folded() const { return folded_; }
    const juce::String& name() const { return name_; }
    int index() const { return slot_; }

    void setStructure(const juce::String& name, bool folded, const std::vector<SendInfo>& sends)
    {
        name_ = name;
        folded_ = folded;
        setSends(sends);
        // 列の種類が変わったら、内蔵フィルタの行をすぐ出し入れする（仕様書 2.19）
        if (hasVst_)
            slots_.refresh();
        layout();
        repaint();
    }

    void resized() override { layout(); }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        drawPanelBackground(g, bounds);
        drawTrackBand(g, bounds, swatch_.colourIndex());   // 仕様書 2.141
        if (folded_) {
            // 畳むとボタンが見えないので、ミュート中は名前を赤くする
            drawVerticalName(g, name_, juce::Rectangle<float>(0.0f, 32.0f + kSwatchRoom, bounds.getWidth(), bounds.getHeight() - kFaderHeight - 44.0f - kFoldedMuteSpace - kSwatchRoom), mutedShown_ ? colour::red : colour::text);
            return;
        }
        const float x = kStripPad;
        const float w = bounds.getWidth() - kStripPad * 2.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(15.0f, true));
        fitFittedText(g, name_, nameArea(), juce::Justification::centredLeft, 1, 0.7f);
        // 列を外す × は名前の行の、畳むボタンのすぐ左。名前の下の小さな字は出さない（仕様書 2.105）
        g.setColour(colour::muted);
        g.setFont(uiFont(13.0f));
        fitText(g, juce::String::fromUTF8("×"), removeArea().toFloat(), juce::Justification::centred, false);
        const float lineY = static_cast<float>(fader_.getY()) - 20.0f;
        g.setColour(colour::sep);
        g.fillRect(x, lineY, w, 1.0f);
        g.setColour(colour::muted);
        // マイクと PC の音と配信の音の「音量」と同じ 10。2.105 で × を 13 にしたとき、ここが × の大きさのままになっていた
        g.setFont(uiFont(10.0f));
        fitText(g, faderText_, juce::Rectangle<float>(x, lineY + 5.0f, w, 13.0f), juce::Justification::centredLeft, false);
        // 上の段と下の段の間の線（仕様書 2.102）。声の列の内蔵リバーブの上の線と同じ
        if (midLineY_ >= 0) {
            g.setColour(colour::sep);
            g.fillRect(x, static_cast<float>(midLineY_), w, 1.0f);
        }
        // 効果音と BGM の「設定」の上の線（仕様書 2.104）
        if (topLineY_ >= 0) {
            g.setColour(colour::sep);
            g.fillRect(x, static_cast<float>(topLineY_), w, 1.0f);
        }
        drawFaderArea(g, x, w, fader_, value_);
        drawFaderScale(g, static_cast<float>(fader_.getX()) - 3.0f, static_cast<float>(fader_.getY()), static_cast<float>(fader_.getHeight()));
        paintMiddle(g, x, w);
    }

    // 名前と × の説明文（仕様書 2.105）
    juce::String getTooltip() override
    {
        const auto at = getMouseXYRelative();
        if (folded_)
            return {};
        if (removeArea().contains(at))
            return ja("このトラックを消します（消す前に確かめます）");
        if (nameArea().contains(at))
            return ja("押すと名前を変えられます。横へドラッグすると並べ替えます");
        return {};
    }
    juce::Rectangle<int> removeAreaForTest() const { return removeArea(); }
    FoldButton& foldButton() { return fold_; }

    // 試験用：上の段と下の段の間の線の高さ。線がなければ -1
    int midLineY() const { return midLineY_; }
    int topLineY() const { return topLineY_; }   // 「設定」の上の線（仕様書 2.104）

    void mouseMove(const juce::MouseEvent& e) override
    {
        setMouseCursor(inGrabArea(e.getPosition()) ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        pressedGrab_ = inGrabArea(e.getPosition());
        dragging_ = false;
        pressX_ = xInParent(e);
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (!pressedGrab_)
            return;
        const int dx = xInParent(e) - pressX_;
        if (!dragging_) {
            if (std::abs(dx) < 5)
                return;
            dragging_ = true;
            if (onDragStart)
                onDragStart(*this);
        }
        if (onDragMove)
            onDragMove(*this, dx);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (dragging_) {
            dragging_ = false;
            if (onDragEnd)
                onDragEnd(*this);
            return;
        }
        if (!e.mouseWasClicked())
            return;
        if (!folded_ && removeArea().contains(e.getPosition()) && onRemove)
            onRemove();
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        if (!folded_ && nameArea().contains(e.getPosition()) && onRename)
            onRename();
    }

    ColourSwatch& swatch() { return swatch_; }

    void tick(float seconds, const MeterPeaks& peaks, bool slow)
    {
        if (slow)
            swatch_.sync();
        fader_.syncFromTarget();
        value_.refresh();
        ballisticsL_.update(peakLeft(peaks), seconds);
        ballisticsR_.update(peakRight(peaks), seconds);
        meterL_.setValue(ballisticsL_.levelDb(), ballisticsL_.clipping());
        meterR_.setValue(ballisticsR_.levelDb(), ballisticsR_.clipping());
        mute_.sync();
        const bool muted = muteTarget_.load(std::memory_order_relaxed);
        if (muted != mutedShown_) {
            mutedShown_ = muted;
            if (folded_)
                repaint();
        }
        if (slow && hasVst_)
            slots_.refresh();
        tickMiddle(seconds, peaks, slow);
    }

protected:
    // 列ごとの部品。layoutUpper は y から下へ並べて次の y を返す。layoutLower は bottom から上へ並べて次の bottom を返す
    virtual float peakLeft(const MeterPeaks& p) const { return p.sendL[static_cast<size_t>(slot_)]; }
    virtual float peakRight(const MeterPeaks& p) const { return p.sendR[static_cast<size_t>(slot_)]; }
    virtual void setSends(const std::vector<SendInfo>&) {}
    virtual int layoutUpper(int, int, int y) { return y; }
    virtual int layoutLower(int, int, int bottom) { return bottom; }
    virtual void setMiddleVisible(bool) {}
    virtual void paintMiddle(juce::Graphics&, float, float) {}
    virtual void tickMiddle(float, const MeterPeaks&, bool) {}
    // VST の欄に残す一番低い高さ。内蔵フィルタの行がある列は、その分を足す
    virtual int minListHeight() const { return kMinListHeight; }

    MixerModel& model_;
    int slot_;

private:
    juce::Rectangle<int> nameArea() const { return {kStripPad + kNameShift, 7, getWidth() - kStripPad * 2 - 40 - kNameShift, 20}; }
    juce::Rectangle<int> removeArea() const { return {getWidth() - kStripPad - 18 - 4 - 16, 9, 16, 16}; }

    // 持てるのは名前と種類のあたり。畳んでいるときは名前の縦の帯
    bool inGrabArea(juce::Point<int> p) const
    {
        if (folded_)
            return p.y >= 28 && p.y < getHeight() - kFaderHeight - kStripPad - kFoldedMuteSpace;
        return p.y < 30 && !removeArea().contains(p);
    }

    int xInParent(const juce::MouseEvent& e) const
    {
        return getParentComponent() != nullptr ? e.getEventRelativeTo(getParentComponent()).x : e.x;
    }

    void layout()
    {
        const int w = getWidth();
        const int h = getHeight();
        if (w <= 0)
            return;
        const bool show = !folded_;
        for (auto* c : std::initializer_list<juce::Component*>{&fader_, &value_, &mute_})
            c->setVisible(show);
        slots_.setVisible(show && hasVst_);
        setMiddleVisible(show);
        fold_.setFolded(folded_);
        if (folded_) {
            fold_.setBounds((w - 18) / 2, 8, 18, 18);
            swatch_.setBounds((w - ColourSwatch::kSize) / 2, 30, ColourSwatch::kSize, ColourSwatch::kSize);
            // 畳んでも音量バーとミュートを出す。バーはミュートの分だけ上げる（2.23・2026-11-07 ゆるいこ）
            mute_.setVisible(true);
            mute_.setBounds((w - kFoldedMuteWidth) / 2, h - kStripPad - kFoldedMuteHeight, kFoldedMuteWidth, kFoldedMuteHeight);
            const int meterTop = mute_.getY() - 6 - kFaderHeight;
            meterL_.setBounds(w / 2 - 10, meterTop, 9, kFaderHeight);
            meterR_.setBounds(w / 2 + 1, meterTop, 9, kFaderHeight);
            return;
        }
        const int x = kStripPad;
        const int inner = w - kStripPad * 2;
        fold_.setBounds(w - kStripPad - 18, 8, 18, 18);
        swatch_.setBounds(x - 3, 9, ColourSwatch::kSize, ColourSwatch::kSize);
        mute_.setBounds(x, h - kStripPad - 42, inner, 42);
        int bottom = h - kStripPad - 42 - 6;
        value_.setBounds(x, bottom - 24, inner, 24);
        bottom -= 24 + 6;
        const int total = 22 + 3 + 24 + 7 + 21;
        const int offset = (inner - total) / 2;
        const int top = layoutUpper(x, inner, 32);   // 名前の下の小さな字をやめた（仕様書 2.105）
        const auto placeFader = [&](int faderH) {
            fader_.setBounds(x + 25 + offset, bottom - faderH, 24, faderH);
            meterL_.setBounds(fader_.getRight() + 7, bottom - faderH, 9, faderH);
            meterR_.setBounds(meterL_.getRight() + 3, bottom - faderH, 9, faderH);
            return layoutLower(x, inner, fader_.getY() - 26) - top;
        };
        int room = placeFader(kFaderHeight);
        // センドへ送る行が多くて VST の欄が残らないときだけ、フェーダーを短くする（仕様書 10.1）
        const int minList = minListHeight();
        if (hasVst_ && room < minList)
            room = placeFader(std::max(kMinFaderHeight, kFaderHeight - (minList - room)));
        slots_.setBounds(x, top, inner, std::max(minList, room));
    }

protected:
    int midLineY_ = -1;   // 上の段と下の段の間の線（仕様書 2.102）。layoutLower で決める
    int topLineY_ = -1;   // 効果音と BGM の「設定」の上の線（仕様書 2.104）

private:
    juce::String kindText_, faderText_;
    bool hasVst_;
    std::atomic<bool>& muteTarget_;
    FoldButton fold_;
    ColourSwatch swatch_{model_, foldIdOfSend(slot_)};
    VFader fader_;
    ValueBox value_;
    SlotList slots_;
    VMeter meterL_, meterR_;
    MeterBallistics ballisticsL_, ballisticsR_;
    MuteButton mute_;
    juce::String name_;
    bool folded_ = false;
    bool mutedShown_ = false;
    bool pressedGrab_ = false;
    bool dragging_ = false;
    int pressX_ = 0;
};

class SendStrip final : public SlotStrip {
public:
    SendStrip(MixerModel& model, int slot) : SlotStrip(model, slot, Setup{ja("センド"), ja("センドの音量"), ja("配信もヘッドホンも"), ja("ミュート")}) {}

    // 送る元のボタン（仕様書 2.28）。最初は「声」、ASIO の入力の列を足すと増える
    int sourceCount() const { return static_cast<int>(sources_.size()); }
    BoxButton& sourceButton(int i) { return *sources_[static_cast<size_t>(i)].button; }
    int sourceOf(int i) const { return sources_[static_cast<size_t>(i)].source; }
    bool sourceOn(int i) const { return sources_[static_cast<size_t>(i)].on; }
    bool noSourceShown() const { return noneY_ >= 0 && !anyOn_; }

protected:
    void setSends(const std::vector<SendInfo>& sends) override
    {
        const SendInfo* me = nullptr;
        for (const auto& s : sends)
            if (s.index == slot_)
                me = &s;
        // 声と、入力の列（ASIO の入力だけ・仕様書 2.80）
        std::vector<std::pair<int, juce::String>> wanted{{-1, ja("マイク")}};
        for (const auto& s : sends)
            if (s.kind == SlotInput)
                wanted.emplace_back(s.index, s.name);
        bool same = wanted.size() == sources_.size();
        for (size_t i = 0; same && i < wanted.size(); ++i)
            same = sources_[i].source == wanted[i].first && sources_[i].button->text() == wanted[i].second;
        if (!same) {
            for (auto& c : sources_)
                removeChildComponent(c.button.get());
            sources_.clear();
            for (const auto& [source, label] : wanted) {
                Source c;
                c.source = source;
                c.button = std::make_unique<BoxButton>(label);
                c.button->setFontSize(10.0f);
                c.button->setMeasureAsName(source >= 0);   // トラックの名前は字そのものの幅で（仕様書 2.146）。「マイク」は訳なので日本語の幅のまま
                c.button->setSkinParts("chip", "chipOn");   // プレミアムスキンパック（仕様書 2.106）
                c.button->setTooltip(ja("押すと「") + label + ja("」の音をこのセンドへ送ります。もう一度押すと送らなくなります"));   // 仕様書 2.105
                const int src = source;
                c.button->onClick = [this, src] {
                    for (auto& s : sources_)
                        if (s.source == src) {
                            model_.setSendSource(slot_, src, !s.on);
                            break;
                        }
                    if (onStructureChanged)
                        onStructureChanged();
                };
                addChildComponent(*c.button);
                sources_.push_back(std::move(c));
            }
        }
        anyOn_ = false;
        for (auto& c : sources_) {
            c.on = me != nullptr && (c.source < 0 ? me->fromVoice : c.source < kMaxSends && me->fromSlot[static_cast<size_t>(c.source)]);
            c.button->setAccent(c.on);
            c.button->setVisible(middleShown_);
            anyOn_ = anyOn_ || c.on;
        }
    }

    // VST の欄は名前の行のすぐ下から（仕様書 2.105）
    int layoutUpper(int, int, int y) override { return y; }

    // センド受取先のボタンは音量の帯のすぐ上。上に「センド受取先」の字、その上に線。
    // 線はほかの列の線と同じ高さ。ボタンが 2 段以上になったら上へずれる（仕様書 2.105）
    int layoutLower(int x, int inner, int bottom) override
    {
        constexpr int h = 20;
        constexpr int gap = 4;
        std::vector<juce::Point<int>> at;
        int cx = 0, cy = 0;
        for (auto& c : sources_) {
            const int w = juce::jmin(inner, static_cast<int>(std::ceil(c.button->preferredWidth())));
            if (cx > 0 && cx + w > inner) {
                cx = 0;
                cy += h + gap;
            }
            at.push_back({cx, cy});
            cx += w + gap;
        }
        const int height = sources_.empty() ? 0 : cy + h;
        int lineY = bottom - OnOffRow::kHeight * 2 - 9;
        int chipsTop = lineY + 4 + 15;
        if (const int over = chipsTop + height - (bottom - 4); over > 0) {
            lineY -= over;
            chipsTop -= over;
        }
        for (size_t i = 0; i < sources_.size(); ++i) {
            auto& b = *sources_[i].button;
            const int w = juce::jmin(inner, static_cast<int>(std::ceil(b.preferredWidth())));
            b.setBounds(x + at[i].x, chipsTop + at[i].y, w, h);
        }
        topLineY_ = lineY;
        labelY_ = lineY + 4;
        noneY_ = anyOn_ ? -1 : labelY_;
        return lineY - 6;
    }

    void setMiddleVisible(bool show) override
    {
        middleShown_ = show;
        for (auto& c : sources_)
            c.button->setVisible(show);
    }

    void paintMiddle(juce::Graphics& g, float x, float w) override
    {
        if (!middleShown_ || labelY_ < 0)
            return;
        g.setColour(anyOn_ ? colour::muted : colour::warnText);
        g.setFont(uiFont(10.0f));
        fitText(g, anyOn_ ? ja("センド受取先") : ja("センド受取先がありません"), juce::Rectangle<float>(x, static_cast<float>(labelY_), w, 13.0f), juce::Justification::centredLeft, true);
    }

public:
    int labelYForTest() const { return labelY_; }

protected:

private:
    struct Source {
        int source = -1;   // -1 は声、0 以上は入力の列の置き場
        bool on = false;
        std::unique_ptr<BoxButton> button;
    };
    std::vector<Source> sources_;
    bool anyOn_ = true;
    bool middleShown_ = true;
    int noneY_ = -1;
    int labelY_ = -1;   // 「センド受取先」の字（仕様書 2.105）
};

// 別の入力の列（仕様書 5.10・2.80・2.142）。ASIO の入力か Windows の入力デバイスを受け取る。声の列と同じように VST・センド・配信ミュートが使える。
// 内蔵リバーブの行は 2.142 で「ずれ調整」の行に替えた
class InputStrip final : public SlotStrip {
public:
    InputStrip(MixerModel& model, int slot)
        : SlotStrip(model, slot, Setup{ja("別の入力"), ja("音量"), ja("このトラックだけ"), ja("ミュート")}), input_(11.0f, 6.0f), fx_(model, stripFxOfSlot(slot)),
          trim_(model, slot),
          limiter_(model, ja("内蔵リミッター"), model.params().stripFx[static_cast<size_t>(stripFxOfSlot(slot))].limiterOn)
    {
        addAndMakeVisible(input_);
        addAndMakeVisible(hMeter_);
        addAndMakeVisible(trim_);
        addAndMakeVisible(limiter_);
        // 内蔵フィルタは VST の欄の中の 1 行（仕様書 2.19）
        slots().setFilterRow(fx_, StripFxRow::kHeight);
        fx_.onDropped = [this](int centreY) { slots().dropFilter(centreY); };
        // 説明文（仕様書 2.105）
        limiter_.setHelp(help::limiter());
        input_.setTooltip(inputTip());
        input_.items = [this] {
            model_.refreshOkeInputs();
            return model_.slotInputs(slot_).items;
        };
        input_.onSelect = [this](int i) { model_.selectSlotInput(slot_, i); };
        // Windows の入力デバイスは見出しの下に並べる（仕様書 2.142）
        input_.customMenu = [this] {
            model_.refreshOkeInputs();
            const auto choice = model_.slotInputs(slot_);
            juce::PopupMenu menu;
            size_t next = 0;
            for (int i = 0; i < choice.items.size(); ++i) {
                while (next < choice.sections.size() && choice.sections[next].before == i) {
                    menu.addSeparator();
                    menu.addSectionHeader(choice.sections[next].title);
                    ++next;
                }
                menu.addItem(i + 1, choice.items[i], true, i == choice.selected);
            }
            return menu;
        };
        input_.onCustomChoice = [this](int id) {
            model_.selectSlotInput(slot_, id - 1);
            syncInput();
        };
        for (int k = 0; k < kMaxSends; ++k) {
            auto& row = rows_[static_cast<size_t>(k)];
            row.slider = std::make_unique<SendBar>(model.params().inputSendAmount[static_cast<size_t>(slot)][static_cast<size_t>(k)], -12.0f);
            row.slider->setHelp(ja("センドへ送る量"));
            row.value = std::make_unique<ValueBox>(*row.slider, ValueBox::Style::Small);
            addChildComponent(*row.slider);
            addChildComponent(*row.value);
            row.slider->onChange = [this] { model_.changed(); };
        }
    }

    SelectBox& input() { return input_; }
    StripFxRow& fx() { return fx_; }
    TrimRow& trim() { return trim_; }
    OnOffRow& limiter() { return limiter_; }

    // 欄の字と理由（仕様書 2.142）。受け取れないときは理由を警告の色で出して、名前は欄に触れたときのヒントにする（出力する場所と同じ形）
    void syncInput()
    {
        // 選んでいる 1 つの名前だけを読む。一覧は欄を開くときに作る（最終チェック 1 回目の F4）
        const auto choice = model_.slotInputChosen(slot_);
        const auto name = juce::isPositiveAndBelow(choice.selected, choice.items.size()) ? choice.items[choice.selected] : ja("選んでください");
        const auto problem = model_.slotInputProblem(slot_);
        input_.setText(problem.isNotEmpty() ? problem : name);
        input_.setWarn(problem.isNotEmpty());
        auto tip = inputTip();
        if (problem.isNotEmpty())
            tip << "\n" << name << "\n" << problem;
        input_.setTooltip(tip);
    }
    SendBar* sendSlider(int index) { return rows_[static_cast<size_t>(index)].slider.get(); }
    bool sendShown(int index) const { return rows_[static_cast<size_t>(index)].slider->isVisible(); }

protected:
    void setSends(const std::vector<SendInfo>& sends) override
    {
        sends_.clear();
        // センドの側でこの列を送る元にしたものだけ行を出す（仕様書 2.28）
        for (const auto& s : sends)
            if (s.kind == SlotSend && s.fromSlot[static_cast<size_t>(slot_)])
                sends_.push_back(s);
    }

    int layoutUpper(int x, int inner, int y) override
    {
        input_.setBounds(x, y, inner, 24);
        y += 30;
        hMeter_.setBounds(x, y, inner, 7);
        return y + 13;
    }

    int minListHeight() const override { return kMinListHeight + StripFxRow::kHeight + SlotList::kGap; }

    int layoutLower(int x, int inner, int bottom) override
    {
        std::array<bool, kMaxSends> shown{};
        // 4 本からは声の列と同じく行を詰める。太くしたバーでフェーダーが 30 短くなっていた（0.30 の検査）
        const bool tight = sends_.size() >= 4;
        // 内蔵リバーブと内蔵リミッターは一番下。センドへ送る行は内蔵リバーブの上の線の上で、あるときはその上にも線
        // （仕様書 2.112。マイクの列と同じ並び）。内蔵リバーブの上の線は声の列と同じく 5 上（仕様書 2.102）
        bottom -= OnOffRow::kHeight + 2;
        limiter_.setBounds(x, bottom, inner, OnOffRow::kHeight);
        bottom -= OnOffRow::kHeight + 2;
        trim_.setBounds(x, bottom, inner, TrimRow::kHeight);   // 内蔵リバーブの行があった所（仕様書 2.142）
        midLineY_ = bottom - 5;
        bottom = midLineY_ - (tight ? 3 : 5);
        const int rowGap = tight ? 0 : 3;
        const int barH = tight ? SendBar::kTightHeight : SendBar::kHeight;
        for (auto s = sends_.rbegin(); s != sends_.rend(); ++s) {
            auto& row = rows_[static_cast<size_t>(s->index)];
            shown[static_cast<size_t>(s->index)] = true;
            bottom -= barH;
            row.slider->setBounds(x, bottom, inner, barH);
            bottom -= tight ? 12 : 13;
            row.value->setBounds(x + inner - 34, bottom, 34, 13);
            bottom -= rowGap;
        }
        for (size_t i = 0; i < rows_.size(); ++i) {
            rows_[i].slider->setVisible(shown[i]);
            rows_[i].value->setVisible(shown[i]);
        }
        topLineY_ = -1;
        if (sends_.empty())
            return midLineY_ - 6;   // VST の欄は線の 6 上まで
        bottom -= 15;
        sectionY_ = bottom;   // 「センドへ送る」の字
        bottom -= tight ? 3 : 5;
        topLineY_ = bottom;   // センドへ送るの上の線
        return topLineY_ - 6;
    }

    void setMiddleVisible(bool show) override
    {
        input_.setVisible(show);
        hMeter_.setVisible(show);
        trim_.setVisible(show);
        limiter_.setVisible(show);
        if (!show)
            for (auto& row : rows_) {
                row.slider->setVisible(false);
                row.value->setVisible(false);
            }
    }

    void paintMiddle(juce::Graphics& g, float x, float w) override
    {
        // いちごの飾り（カワイイ）。VST の欄の空いている所
        if (skinStyle().strawberries) {
            const auto& list = slots();
            const int freeH = list.getHeight() - list.usedHeight();
            if (freeH >= 90)
                drawBerryCluster(g, {x + w * 0.5f, static_cast<float>(list.getBottom()) - static_cast<float>(freeH) * 0.5f});
        }
        if (sends_.empty())
            return;
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, ja("センドへ送る"), juce::Rectangle<float>(x, static_cast<float>(sectionY_), w, 13.0f), juce::Justification::centredLeft, false);
        for (const auto& s : sends_)
            fitText(g, s.name, juce::Rectangle<float>(x, static_cast<float>(rows_[static_cast<size_t>(s.index)].value->getY()), w - 34.0f, 13.0f), juce::Justification::centredLeft, true);
    }

    void tickMiddle(float seconds, const MeterPeaks& peaks, bool slow) override
    {
        ballisticsIn_.update(peaks.slotIn[static_cast<size_t>(slot_)], seconds);
        hMeter_.setValue(ballisticsIn_.levelDb());
        fx_.sync();
        trim_.sync();
        limiter_.sync();
        for (const auto& s : sends_) {
            auto& row = rows_[static_cast<size_t>(s.index)];
            row.slider->syncFromTarget();
            row.value->refresh();
        }
        if (slow)
            syncInput();
    }

private:
    struct Row {
        std::unique_ptr<SendBar> slider;
        std::unique_ptr<ValueBox> value;
    };

    static juce::String inputTip() { return ja("このトラックで使う入力（ASIO の入力か Windows の入力デバイス）を選びます"); }

    SelectBox input_;
    HMeter hMeter_;
    MeterBallistics ballisticsIn_;
    StripFxRow fx_;
    TrimRow trim_;
    OnOffRow limiter_;

    std::array<Row, kMaxSends> rows_;
    std::vector<SendInfo> sends_;
    int sectionY_ = 0;
};

// 内蔵 EQ の ON/OFF（仕様書 5.3）。ポン出しとジュークボックスの列で使う
class EqRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kHeight = 35;
    static constexpr int kRowHeight = 21;   // 文字とスイッチの高さ。下の行間を入れない

    EqRow(MixerModel& model, std::atomic<bool>& state) : model_(model), on_(state)
    {
        addAndMakeVisible(on_);
        on_.onChange = [this] { model_.changed(); };
    }

    SegSwitch& power() { return on_; }
    void sync() { on_.sync(); }

    // 説明文（仕様書 2.105）
    void setHelp(const juce::String& text)
    {
        setTooltip(text);
        on_.setTooltip(help::onOff(text));
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, ja("内蔵 EQ"), juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(on_.getX()), 21.0f), juce::Justification::centredLeft, false);
    }

    // ほかの列の ON/OFF と同じ幅 27・高さ 21 で右端に寄せる（仕様書 2.107）
    void resized() override { on_.setBounds(getWidth() - 27, 0, 27, 21); }

private:
    MixerModel& model_;
    SegSwitch on_;
};

// 出力する場所（仕様書 2.62）。ポン出しとジュークボックスの列。出力デバイスを選ぶと配信には流れない。
// 出せないときは理由を欄の中に警告の色で出す。欄が細いので、名前は欄に触れたときのヒントで見せる
class TargetRow final : public juce::Component {
public:
    static constexpr int kHeight = 22;

    TargetRow(MixerModel& model, int slot) : model_(model), slot_(slot), box_(10.5f, 5.0f)
    {
        addAndMakeVisible(box_);
        if (model_.audioBackend().isNotEmpty())
            disableControl(box_);
        box_.items = [this] { return model_.slotTargets(slot_).items; };
        box_.onSelect = [this](int i) {
            model_.selectSlotTarget(slot_, i);
            sync();
        };
        sync();
    }

    SelectBox& box() { return box_; }
    const juce::String& shownProblem() const { return problem_; }

    void sync()
    {
        const auto name = model_.slotTargetName(slot_);
        problem_ = name.isNotEmpty() ? model_.slotTargetProblem(slot_) : juce::String();
        const auto shown = name.isNotEmpty() ? name : ja("配信に流れる音");
        box_.setText(problem_.isNotEmpty() ? problem_ : shown);
        box_.setWarn(problem_.isNotEmpty());
        auto tip = ja("出力する場所：") + shown;
        if (problem_.isNotEmpty())
            tip << "\n" << problem_;
        tip << "\n" << (name.isNotEmpty() ? ja("配信には流れません。ヘッドホンにはモニターの行で聞こえます") : ja("出力デバイスを選ぶと、配信に流さずにそこへ出します"));
        box_.setTooltip(tip);
    }

    void resized() override { box_.setBounds(getLocalBounds()); }

private:
    MixerModel& model_;
    int slot_;
    SelectBox box_;
    juce::String problem_;
};

// ポン出しの 1 行（仕様書 5.10）。音があれば押した瞬間に頭から鳴る。もう一度押すと、「再生停止」なら止まり、「重ねて再生」（初期値・2.137）なら重ねて鳴る。
// 空の行を押すと選ぶ。右の × で外す
class PadRow final : public juce::Component, public juce::SettableTooltipClient, public juce::FileDragAndDropTarget {
public:
    static constexpr int kHeight = 18;

    PadRow(MixerModel& model, int slot, int pad) : model_(model), slot_(slot), pad_(pad)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すと音のファイルを選びます。ファイルを落としても入ります"));   // 空の行の説明文（仕様書 2.105）
    }

    std::function<void()> onChoose;

    void update()
    {
        auto now = model_.padRowView(slot_, pad_);   // 鎖のマークの相手は使わない（v1.00 の最適化）
        const bool overlap = model_.padOverlap(slot_);
        if (now.path == view_.path && now.problem == view_.problem && now.playing == view_.playing && now.key == view_.key && now.hint == view_.hint && overlap == overlap_)
            return;
        if (now.path != view_.path || now.problem != view_.problem || now.key != view_.key || now.hint != view_.hint || overlap != overlap_) {
            overlap_ = overlap;
            auto tip = now.problem.isNotEmpty() ? now.problem + "\n" + now.path : now.path;
            if (now.key.isNotEmpty())
                tip << (tip.isNotEmpty() ? "\n" : "") << ja("キー：") << now.key;
            // 大きさを揃える倍率（仕様書 2.65）
            if (now.hint.isNotEmpty() && now.problem.isEmpty())
                tip << (tip.isNotEmpty() ? "\n" : "") << now.hint;
            // 押し方（仕様書 2.105）
            // 押し方は「再生中に同じボタンを押した時」（仕様書 2.137）で分ける。初期値の「重ねて再生」では止まらない（最終チェック 1 回目の G7）
            tip << (tip.isNotEmpty() ? "\n" : "")
                << (now.path.isEmpty() ? ja("押すと音のファイルを選びます。ファイルを落としても入ります")
                    : overlap          ? ja("押すたびに頭から鳴らします。前の音も最後まで鳴ります。右の × で外します")
                                       : ja("押すと鳴ります。もう一度押すと止まります。右の × で外します"));
            setTooltip(tip);
        }
        view_ = std::move(now);
        repaint();
    }

    const PadView& view() const { return view_; }
    juce::String shownName() const { return view_.path.isEmpty() ? juce::String() : juce::File(view_.path).getFileNameWithoutExtension(); }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const bool hasFile = view_.path.isNotEmpty();
        const char* part = view_.playing ? "padRowOn" : "padRow";   // プレミアムスキンパック（仕様書 2.106）
        if (drawSkinPart(g, part, r, this)) {
        } else if (view_.playing) {
            fillAccent(g, r, 5.0f);
        } else {
            drawWhiteBox(g, r, 5.0f);
        }
        auto text = r.withTrimmedLeft(5.0f).withTrimmedRight(hasFile ? static_cast<float>(kRemoveWidth) : 5.0f);
        g.setFont(uiFont(10.0f, hasFile));
        if (!hasFile) {
            g.setColour(skinText(part, colour::muted, this));
            fitText(g, juce::String(pad_ + 1) + " " + ja("音を選ぶ"), text, juce::Justification::centredLeft, true);
            return;
        }
        // 音が使えないときは、理由が切れないように先に出す
        g.setColour(view_.problem.isNotEmpty() && !view_.playing ? colour::red : skinText(part, view_.playing ? colour::onAccent : colour::text, this));
        fitText(g, view_.problem.isNotEmpty() ? view_.problem : shownName(), text, juce::Justification::centredLeft, true);
        g.setColour(view_.playing ? colour::onAccent : colour::muted);
        fitText(g, juce::String::fromUTF8("×"), r.withLeft(r.getRight() - static_cast<float>(kRemoveWidth)), juce::Justification::centred, false);
    }

    // 押した瞬間に鳴らす。離すまで待つと遅れて聞こえる
    void mouseDown(const juce::MouseEvent& e) override
    {
        if (view_.path.isEmpty() || view_.problem.isNotEmpty() || e.x >= getWidth() - kRemoveWidth)
            return;
        model_.togglePad(slot_, pad_);
        update();
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        if (view_.path.isNotEmpty() && e.x >= getWidth() - kRemoveWidth)
            model_.setPadFile(slot_, pad_, {});
        else if ((view_.path.isEmpty() || view_.problem.isNotEmpty()) && onChoose)
            onChoose();
        update();
    }

    bool isInterestedInFileDrag(const juce::StringArray& files) override { return files.size() == 1 && isAudioFilePath(files[0]); }

    void filesDropped(const juce::StringArray& files, int, int) override
    {
        if (files.size() == 1 && isAudioFilePath(files[0]))
            model_.setPadFile(slot_, pad_, files[0]);
    }

private:
    static constexpr int kRemoveWidth = 16;

    MixerModel& model_;
    int slot_, pad_;
    PadView view_;
    bool overlap_ = false;   // 説明文を作ったときの「重ねて再生」
};

// ポン出しとジュークボックスの列の下の 2 行（仕様書 2.62）。下から内蔵 EQ・出力する場所の順。次の bottom を返す
// 効果音と BGM の下の段（仕様書 2.105）。内蔵 EQ は音量の線のすぐ上、「設定」はその上、線はほかの列と同じ高さ。lineY に線の高さを返す
inline int layoutKeysAndEq(BoxButton& keys, EqRow& eq, int x, int inner, int bottom, int& lineY)
{
    eq.setBounds(x, bottom - (EqRow::kRowHeight + 2), inner, EqRow::kRowHeight);
    lineY = bottom - OnOffRow::kHeight * 2 - 9;
    const int keysY = lineY + 5;
    keys.setBounds(x, keysY, inner, juce::jmax(16, eq.getY() - 3 - keysY));
    return lineY;
}

// ポン出しの列（仕様書 5.10）
class PadStrip final : public SlotStrip {
public:
    PadStrip(MixerModel& model, int slot)
        : SlotStrip(model, slot, Setup{ja("効果音"), ja("音量"), ja("配信もヘッドホンも"), ja("ミュート"), false}), keys_(ja("設定")), eq_(model, model.params().slotEqOn[static_cast<size_t>(slot)]),
          target_(model, slot)
    {
        addAndMakeVisible(eq_);
        addAndMakeVisible(target_);
        eq_.setHelp(help::eq());   // 説明文（仕様書 2.105）
        keys_.setTooltip(ja("効果音の詳細設定（再生中に同じボタンを押した時）と、1〜11 のキー設定のウィンドウを開きます"));   // 仕様書 2.134
        for (int p = 0; p < PadPlayer::kPads; ++p) {
            auto& row = rows_[static_cast<size_t>(p)];
            row = std::make_unique<PadRow>(model, slot, p);
            addAndMakeVisible(*row);
            row->onChoose = [this, p] {
                if (onChoosePad)
                    onChoosePad(p);
            };
        }
        addAndMakeVisible(keys_);
        keys_.setFontSize(11.0f);
        keys_.onClick = [this] {
            if (onKeys)
                onKeys();
        };
    }

    std::function<void(int pad)> onChoosePad;
    std::function<void()> onKeys;

    PadRow& row(int pad) { return *rows_[static_cast<size_t>(pad)]; }
    BoxButton& keys() { return keys_; }
    EqRow& eq() { return eq_; }
    TargetRow& target() { return target_; }

protected:
    void setSends(const std::vector<SendInfo>&) override { target_.sync(); }

    // 出力する場所は名前の行のすぐ下。その下に 1〜11 の行（仕様書 2.105・2.110。行の間は 1・2.62）
    int layoutUpper(int x, int inner, int y) override
    {
        target_.setBounds(x, y, inner, TargetRow::kHeight);
        y += TargetRow::kHeight + 6;
        placeRows(x, inner, y, PadRow::kHeight);
        return y + (PadRow::kHeight + 1) * PadPlayer::kPads;
    }

    // 線・「設定」・内蔵 EQ。線はほかの列と同じ高さで 1 本だけ（仕様書 2.105）
    // 横のスクロールバーで列が低くなると 11 行目が線にかかるので、そのときだけ行を詰める（仕様書 2.110）
    int layoutLower(int x, int inner, int bottom) override
    {
        midLineY_ = -1;
        const int line = layoutKeysAndEq(keys_, eq_, x, inner, bottom, topLineY_);
        const int top = rows_.front()->getY();
        if (rows_.back()->getBottom() > line - 3) {
            const int height = juce::jmax(kMinRowHeight, (line - 3 - top - (PadPlayer::kPads - 1)) / PadPlayer::kPads);
            placeRows(x, inner, top, height);
        }
        return line;
    }

    void setMiddleVisible(bool show) override
    {
        for (auto& row : rows_)
            row->setVisible(show);
        keys_.setVisible(show);
        eq_.setVisible(show);
        target_.setVisible(show);
    }

    void tickMiddle(float, const MeterPeaks&, bool slow) override
    {
        for (auto& row : rows_)
            row->update();
        eq_.sync();
        if (slow)
            target_.sync();
    }

private:
    static constexpr int kMinRowHeight = 14;

    void placeRows(int x, int inner, int y, int height)
    {
        for (auto& row : rows_) {
            row->setBounds(x, y, inner, height);
            y += height + 1;
        }
    }

    std::array<std::unique_ptr<PadRow>, PadPlayer::kPads> rows_;
    BoxButton keys_;
    EqRow eq_;
    TargetRow target_;
};

// 前・▶・⏸・次と、録音機の ●・■・◀◀・▶▶。文字だと環境で形が変わるので図形で描く
class TransportButton final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer {
public:
    enum class Kind { Previous, Play, Pause, Next, Record, Stop, Rewind, FastForward, Trash, Folder };

    explicit TransportButton(Kind kind) : kind_(kind) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    ~TransportButton() override { stopTimer(); }

    std::function<void()> onClick;
    // 押している間くり返す（録音機の ◀◀ と ▶▶）。押した瞬間に 1 回、0.4 秒後からは 0.1 秒ごと
    std::function<void()> onRepeat;

    void setLit(bool lit)
    {
        if (lit != lit_) {
            lit_ = lit;
            repaint();
        }
    }
    bool lit() const { return lit_; }
    void setKind(Kind kind)
    {
        if (kind != kind_) {
            kind_ = kind;
            repaint();
        }
    }
    Kind kind() const { return kind_; }
    // プレミアムスキンパックの部品の名前（仕様書 2.106）。BGM は transport、録音機は roundButton
    void setSkinParts(const char* off, const char* on)
    {
        offPart_ = off;
        onPart_ = on;
    }
    // 使えないときは薄くして押せなくする
    void setUsable(bool usable)
    {
        if (usable != isEnabled()) {
            setEnabled(usable);
            setAlpha(usable ? 1.0f : 0.4f);
            if (!usable)
                stopTimer();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const char* part = lit_ ? onPart_ : offPart_;   // プレミアムスキンパック（仕様書 2.106）
        if (lit_ && kind_ == Kind::Record) {
            // 録音中は赤
            g.setColour(colour::red);
            g.fillRoundedRectangle(r, 6.0f);
            g.setColour(juce::Colours::white);
        } else if (lit_) {
            if (!drawSkinPart(g, part, r, this))
                fillAccent(g, r, 6.0f);
            g.setColour(skinText(part, colour::onAccent, this));
        } else {
            if (!drawSkinPart(g, part, r, this))
                drawWhiteBox(g, r, 6.0f);
            g.setColour(kind_ == Kind::Record ? colour::red : skinText(part, colour::text, this));
        }
        const auto c = r.getCentre();
        switch (kind_) {
            case Kind::Record:
                g.fillEllipse(c.x - 5.0f, c.y - 5.0f, 10.0f, 10.0f);
                break;
            case Kind::Stop:
                g.fillRoundedRectangle(c.x - 4.5f, c.y - 4.5f, 9.0f, 9.0f, 1.0f);
                break;
            case Kind::Rewind: {
                juce::Path p;
                p.addTriangle(c.x, c.y - 5.0f, c.x, c.y + 5.0f, c.x - 7.0f, c.y);
                p.addTriangle(c.x + 7.0f, c.y - 5.0f, c.x + 7.0f, c.y + 5.0f, c.x, c.y);
                g.fillPath(p);
                break;
            }
            case Kind::FastForward: {
                juce::Path p;
                p.addTriangle(c.x - 7.0f, c.y - 5.0f, c.x - 7.0f, c.y + 5.0f, c.x, c.y);
                p.addTriangle(c.x, c.y - 5.0f, c.x, c.y + 5.0f, c.x + 7.0f, c.y);
                g.fillPath(p);
                break;
            }
            case Kind::Play: {
                juce::Path p;
                p.addTriangle(c.x - 3.5f, c.y - 5.0f, c.x - 3.5f, c.y + 5.0f, c.x + 5.0f, c.y);
                g.fillPath(p);
                break;
            }
            case Kind::Trash: {
                // ふた・取っ手・本体
                g.fillRoundedRectangle(c.x - 5.0f, c.y - 4.5f, 10.0f, 1.6f, 0.8f);
                g.fillRect(c.x - 1.6f, c.y - 6.0f, 3.2f, 1.6f);
                juce::Path body;
                body.startNewSubPath(c.x - 3.9f, c.y - 2.2f);
                body.lineTo(c.x + 3.9f, c.y - 2.2f);
                body.lineTo(c.x + 3.1f, c.y + 5.5f);
                body.lineTo(c.x - 3.1f, c.y + 5.5f);
                body.closeSubPath();
                g.fillPath(body);
                break;
            }
            case Kind::Folder:
                // フォルダーのつまみと本体（仕様書 2.67）
                g.fillRoundedRectangle(c.x - 6.0f, c.y - 5.0f, 5.5f, 3.0f, 1.0f);
                g.fillRoundedRectangle(c.x - 6.0f, c.y - 3.0f, 12.0f, 8.5f, 1.4f);
                break;
            case Kind::Pause:
                g.fillRect(c.x - 4.0f, c.y - 5.0f, 3.0f, 10.0f);
                g.fillRect(c.x + 1.0f, c.y - 5.0f, 3.0f, 10.0f);
                break;
            case Kind::Previous: {
                juce::Path p;
                p.addTriangle(c.x + 4.5f, c.y - 4.5f, c.x + 4.5f, c.y + 4.5f, c.x - 3.0f, c.y);
                g.fillPath(p);
                g.fillRect(c.x - 5.0f, c.y - 4.5f, 2.0f, 9.0f);
                break;
            }
            case Kind::Next: {
                juce::Path p;
                p.addTriangle(c.x - 4.5f, c.y - 4.5f, c.x - 4.5f, c.y + 4.5f, c.x + 3.0f, c.y);
                g.fillPath(p);
                g.fillRect(c.x + 3.0f, c.y - 4.5f, 2.0f, 9.0f);
                break;
            }
        }
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        if (!onRepeat || !isEnabled())
            return;
        onRepeat();
        startTimer(400);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (onRepeat) {
            stopTimer();
            return;
        }
        // JUCE は押せない部品にもマウスを渡す
        if (isEnabled() && e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()) && onClick)
            onClick();
    }

private:
    void timerCallback() override
    {
        if (!isMouseButtonDown() || !onRepeat) {
            stopTimer();
            return;
        }
        onRepeat();
        if (getTimerInterval() != 100)
            startTimer(100);
    }

    Kind kind_;
    bool lit_ = false;
    const char* offPart_ = "transport";   // プレミアムスキンパック（仕様書 2.106）
    const char* onPart_ = "transportOn";
};

// 2 つから選ぶ部品。左を選ぶと state が true になる
class TwoChoice final : public juce::Component, public juce::SettableTooltipClient {
public:
    TwoChoice(std::atomic<bool>& state, const juce::String& left, const juce::String& right, float split) : state_(state), left_(left), right_(right), split_(split)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    std::function<void()> onChange;

    void sync()
    {
        const bool now = state_.load(std::memory_order_relaxed);
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        drawWhiteBox(g, r, 6.0f);
        const bool leftOn = state_.load(std::memory_order_relaxed);
        const auto leftSide = r.withWidth(r.getWidth() * split_);
        const auto rightSide = r.withTrimmedLeft(r.getWidth() * split_);
        {
            juce::Graphics::ScopedSaveState save(g);
            juce::Path clip;
            clip.addRoundedRectangle(r.reduced(1.0f), 5.0f);
            g.reduceClipRegion(clip);
            g.setColour(colour::off);
            g.fillRect(leftOn ? leftSide : rightSide);
        }
        g.setFont(uiFont(9.5f, true));
        g.setColour(leftOn ? colour::onOff : colour::muted);
        fitFittedText(g, left_, leftSide.toNearestInt().reduced(2, 0), juce::Justification::centred, 1, 0.7f);
        g.setColour(leftOn ? colour::muted : colour::onOff);
        fitText(g, right_, rightSide, juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        state_.store(static_cast<float>(e.x) < static_cast<float>(getWidth()) * split_, std::memory_order_relaxed);
        repaint();
        if (onChange)
            onChange();
    }

private:
    std::atomic<bool>& state_;
    juce::String left_, right_;
    float split_;
    bool shown_ = false;
};

// ジュークボックスの 1 行（仕様書 5.7）。押すとその曲へ飛んで流す。空の行を押すと選ぶ。右の × で外す
class SongRow final : public juce::Component, public juce::SettableTooltipClient, public juce::FileDragAndDropTarget {
public:
    static constexpr int kHeight = 18;

    SongRow(MixerModel& model, int row) : model_(model), row_(row)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すと曲のファイルを選びます。何曲でも一度に選べます。ファイルを落としても入ります"));   // 空の行の説明文（仕様書 2.105）
    }

    std::function<void()> onChoose;

    void update()
    {
        auto now = model_.songView(row_);
        if (now.path == view_.path && now.problem == view_.problem && now.current == view_.current && now.playing == view_.playing && now.hint == view_.hint && now.note == view_.note)
            return;
        if (now.path != view_.path || now.problem != view_.problem || now.hint != view_.hint) {
            auto tip = now.problem.isNotEmpty() ? now.problem + "\n" + now.path : now.path;
            // 大きさを揃える倍率（仕様書 2.65）
            if (now.hint.isNotEmpty() && now.problem.isEmpty())
                tip << "\n" << now.hint;
            // 押し方（仕様書 2.105）
            tip << (tip.isNotEmpty() ? "\n" : "") << (now.path.isEmpty() ? ja("押すと曲のファイルを選びます。何曲でも一度に選べます。ファイルを落としても入ります") : ja("押すとこの曲を流します。右の × で外します"));
            setTooltip(tip);
        }
        view_ = std::move(now);
        repaint();
    }

    const SongView& view() const { return view_; }
    juce::String shownName() const { return view_.path.isEmpty() ? juce::String() : juce::File(view_.path).getFileNameWithoutExtension(); }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const bool hasFile = view_.path.isNotEmpty();
        const char* part = view_.playing ? "songRowOn" : "songRow";   // プレミアムスキンパック（仕様書 2.106）
        if (drawSkinPart(g, part, r, this)) {
        } else if (view_.playing) {
            fillAccent(g, r, 5.0f);
        } else {
            drawWhiteBox(g, r, 5.0f, view_.current ? colour::off : juce::Colour());
        }
        const auto number = juce::String(row_ + 1);
        auto text = r.withTrimmedLeft(5.0f).withTrimmedRight(hasFile ? static_cast<float>(kRemoveWidth) : 5.0f);
        g.setFont(uiFont(10.0f, hasFile));
        if (!hasFile) {
            g.setColour(skinText(part, colour::muted, this));
            fitText(g, number + " " + ja("曲を選ぶ"), text, juce::Justification::centredLeft, true);
            return;
        }
        // 曲が使えないときは、理由が切れないように先に出す
        g.setColour(view_.playing ? colour::onAccent : view_.problem.isNotEmpty() ? colour::red : colour::text);
        // 流す前に大きさを測っている間は、その一言を出す（仕様書 2.65。最大 3 秒）
        const auto shown = view_.problem.isNotEmpty() ? view_.problem : view_.note.isNotEmpty() ? view_.note : shownName();
        fitText(g, number + " " + shown, text, juce::Justification::centredLeft, true);
        g.setColour(view_.playing ? colour::onAccent : colour::muted);
        fitText(g, juce::String::fromUTF8("×"), r.withLeft(r.getRight() - static_cast<float>(kRemoveWidth)), juce::Justification::centred, false);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        if (view_.path.isNotEmpty() && e.x >= getWidth() - kRemoveWidth)
            model_.setSong(row_, {});
        else if (view_.path.isEmpty() || view_.problem.isNotEmpty()) {
            if (onChoose)
                onChoose();
        } else
            model_.jumpToSong(row_);
        update();
    }

    bool isInterestedInFileDrag(const juce::StringArray& files) override
    {
        return std::any_of(files.begin(), files.end(), [](const juce::String& f) { return isAudioFilePath(f); });
    }

    // 何曲でも落とせる。この行から下へ入る
    void filesDropped(const juce::StringArray& files, int, int) override
    {
        juce::StringArray songs;
        for (const auto& file : files)
            if (isAudioFilePath(file))
                songs.add(file);
        model_.addSongs(row_, songs);
        update();
    }

private:
    static constexpr int kRemoveWidth = 16;

    MixerModel& model_;
    int row_;
    SongView view_;
};

// ジュークボックスの列（仕様書 5.7）。1 本だけ。音は BGM の経路を通るので、フェーダーとミュートもそちらにつなぐ
class JukeboxStrip final : public SlotStrip {
public:
    JukeboxStrip(MixerModel& model, int slot)
        : SlotStrip(model, slot, Setup{ja("BGM"), ja("音量"), ja("配信だけ"), ja("ミュート"), false, &model.params().bgmGain, &model.params().bgmMute, -12.0f}),
          previous_(TransportButton::Kind::Previous), play_(TransportButton::Kind::Play), pause_(TransportButton::Kind::Pause), next_(TransportButton::Kind::Next),
          keys_(ja("設定")), eq_(model, model.params().bgmEqOn), target_(model, slot)
    {
        // 「1 曲ループ／順に」と「PC の音ミュートで再生／常に」は v1.00 から設定の小窓（仕様書 2.104）
        for (auto* c : std::initializer_list<juce::Component*>{&list_, &previous_, &play_, &pause_, &next_, &keys_, &eq_, &target_})
            addAndMakeVisible(c);
        keys_.setFontSize(11.0f);
        // 説明文（仕様書 2.105）
        eq_.setHelp(help::eq());
        // BGM のミュートは配信だけ（仕様書 2.116）
        mute().setTooltip(ja("押すと BGM を配信に流さなくなります。ヘッドホンでは聞こえたままです。もう一度押すと戻ります"));
        keys_.setTooltip(ja("BGM の詳細設定（ループ・フェード・クロスフェード）とキー設定のウィンドウを開きます"));   // 仕様書 2.134
        keys_.onClick = [this] {
            if (onKeys)
                onKeys();
        };
        list_.setViewedComponent(&content_, false);
        list_.setScrollBarsShown(true, false);
        list_.setScrollBarThickness(6);
        for (int r = 0; r < kJukeboxSongs; ++r) {
            auto& row = rows_[static_cast<size_t>(r)];
            row = std::make_unique<SongRow>(model, r);
            content_.addAndMakeVisible(*row);
            row->onChoose = [this, r] {
                if (onChooseSong)
                    onChooseSong(r);
            };
        }
        // 説明文（仕様書 2.105）
        previous_.setTooltip(ja("前の曲へ戻ります"));
        play_.setTooltip(ja("BGM を流します"));
        pause_.setTooltip(ja("BGM を一時停止します"));
        next_.setTooltip(ja("次の曲へ進みます"));
        previous_.onClick = [this] { model_.previousSong(); };
        play_.onClick = [this] { model_.setBgmTransport(BgmPlayer::Playing); };
        pause_.onClick = [this] { model_.setBgmTransport(BgmPlayer::Paused); };
        next_.onClick = [this] { model_.nextSong(); };
    }

    std::function<void(int row)> onChooseSong;
    std::function<void()> onKeys;   // キー設定（仕様書 2.63）

    SongRow& row(int r) { return *rows_[static_cast<size_t>(r)]; }
    BoxButton& keys() { return keys_; }
    TargetRow& target() { return target_; }
    TransportButton& previous() { return previous_; }
    TransportButton& play() { return play_; }
    TransportButton& pause() { return pause_; }
    TransportButton& next() { return next_; }
    EqRow& eq() { return eq_; }
    int visibleListHeight() const { return list_.getHeight(); }
    int visibleListTop() const { return list_.getY(); }
    int contentHeight() const { return content_.getHeight(); }

protected:
    float peakLeft(const MeterPeaks& p) const override { return p.bgmL; }
    float peakRight(const MeterPeaks& p) const override { return p.bgmR; }
    void setSends(const std::vector<SendInfo>&) override { target_.sync(); }

    // 曲の一覧は上から、ほかの部品は音量の線から上へ並べる。一覧は残った高さで、入らない曲はスクロールで見る（仕様書 2.62）
    // 出力する場所は名前の行のすぐ下。その下から曲の一覧（仕様書 2.105）
    int layoutUpper(int x, int inner, int y) override
    {
        target_.setBounds(x, y, inner, TargetRow::kHeight);
        listTop_ = y + TargetRow::kHeight + 6;
        return listTop_;
    }

    int layoutLower(int x, int inner, int bottom) override
    {
        // 線・「設定」・内蔵 EQ は効果音と同じ（仕様書 2.105）。線の上に前／再生／一時停止／次
        midLineY_ = -1;
        layoutKeysAndEq(keys_, eq_, x, inner, bottom, topLineY_);
        bottom = topLineY_ - 4 - 22;
        const int buttonWidth = (inner - 3 * 2) / 4;
        int bx = x;
        for (auto* b : {&previous_, &play_, &pause_, &next_}) {
            b->setBounds(bx, bottom, buttonWidth, 22);
            bx += buttonWidth + 2;
        }
        bottom -= 3;
        const int step = SongRow::kHeight + 2;
        list_.setBounds(x, listTop_, inner, juce::jmax(step * kMinVisibleRows, bottom - listTop_));
        content_.setSize(inner - 8, step * kJukeboxSongs);
        for (int r = 0; r < kJukeboxSongs; ++r)
            rows_[static_cast<size_t>(r)]->setBounds(0, r * step, inner - 8, SongRow::kHeight);
        return listTop_;
    }

    void setMiddleVisible(bool show) override
    {
        for (auto* c : std::initializer_list<juce::Component*>{&list_, &previous_, &play_, &pause_, &next_, &keys_, &eq_, &target_})
            c->setVisible(show);
    }

    void tickMiddle(float, const MeterPeaks&, bool slow) override
    {
        bool anySong = false;
        int current = -1;
        for (int r = 0; r < kJukeboxSongs; ++r) {
            auto& row = *rows_[static_cast<size_t>(r)];
            row.update();
            anySong = anySong || row.view().path.isNotEmpty();
            if (row.view().current)
                current = r;
        }
        const int transport = model_.params().bgmTransport.load(std::memory_order_relaxed);
        play_.setLit(anySong && transport == BgmPlayer::Playing);
        pause_.setLit(anySong && transport == BgmPlayer::Paused);
        eq_.sync();
        if (slow)
            target_.sync();
        // 今の曲が変わったら、見える場所へ動かす
        if (current != currentShown_) {
            currentShown_ = current;
            if (current >= 0) {
                const int step = SongRow::kHeight + 2;
                const int top = current * step;
                const auto view = list_.getViewArea();
                if (top < view.getY() || top + step > view.getBottom())
                    list_.setViewPosition(0, juce::jmax(0, top - step));
            }
        }
    }

private:
    static constexpr int kMinVisibleRows = 3;

    juce::Viewport list_;
    juce::Component content_;
    std::array<std::unique_ptr<SongRow>, kJukeboxSongs> rows_;
    TransportButton previous_, play_, pause_, next_;
    BoxButton keys_;
    EqRow eq_;
    TargetRow target_;
    int listTop_ = 0;
    int currentShown_ = -1;
};

// 「＋ 追加」（仕様書 5.10）。センド・入力・ポン出し・ジュークボックスから選ぶ
class AddSendButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    AddSendButton()
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("トラックを足します。センド・別の入力・効果音・BGM・アプリから選びます"));   // アプリ（2.114）も足す（最終チェック 1 回目の G9）
    }

    std::function<void(int kind)> onChoose;
    std::function<bool()> hasJukebox;
    bool allowApp = true;

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        if (!drawSkinPart(g, "addColumn", r, this)) {   // プレミアムスキンパック（仕様書 2.106）
            g.setColour(colour::addColumnBg);
            g.fillRoundedRectangle(r, 10.0f);
            if (skinStyle().dashedAdd)
                drawDashedBox(g, r, 10.0f, colour::addEdge);
        }
        g.setColour(skinText("addColumn", colour::addText, this));
        g.setFont(uiFont(12.0f, true));
        const juce::String chars[] = {ja("＋"), ja("追"), ja("加")};
        float y = r.getCentreY() - 25.5f;
        for (const auto& c : chars) {
            fitText(g, c, juce::Rectangle<float>(0.0f, y, r.getWidth(), 17.0f), juce::Justification::centred, false);
            y += 17.0f;
        }
    }

    // 試験でも使う。番号は種類 + 1
    static juce::PopupMenu buildMenu(bool jukeboxExists, bool allowApp = true)
    {
        juce::PopupMenu menu;
        menu.addItem(SlotSend + 1, ja("センド"));
        menu.addItem(SlotInput + 1, ja("別の入力"));   // 仕様書 2.80
        menu.addItem(SlotPad + 1, ja("効果音"));   // 2.88。前は「ポン出し」
        menu.addItem(SlotJukebox + 1, "BGM", !jukeboxExists);   // 1 本だけ（仕様書 5.7）。v0.29 までは「ジュークボックス」（2.48）
        menu.addItem(SlotApp + 1, ja("アプリ"), allowApp);   // 仕様書 2.114
        return menu;
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        juce::Component::SafePointer<AddSendButton> self(this);
        buildMenu(hasJukebox && hasJukebox(), allowApp).showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [self](int chosen) {
            if (self != nullptr && chosen > 0 && self->onChoose)
                self->onChoose(chosen - 1);
        });
    }
};

// 「OBS 以外の出力を増やす」の箱。押すと、OBS と同時に出す先と送る音を選ぶ（仕様書 8.4・v0.27）
class OutputBox final : public juce::Component, public juce::SettableTooltipClient {
public:
    enum { kFirstOutput = 1, kSendMaster = 1000, kSendVoice = 1001, kFirstMic = 2000, kDetachMic = 3000, kRepairMic = 3001 };

    // Windows のマイクとして送る（仕様書 8.5）。確かめの窓を出す側（MainComponent）が受け取る
    std::function<void(int index)> onMicChosen;
    std::function<void()> onMicDetach;
    std::function<void()> onMicRepair;

    explicit OutputBox(MixerModel& model) : model_(model)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すと OBS 以外の出力（ASIO の出力や Windows のマイク）へも音を送れます"));   // 仕様書 2.105
    }

    void update()
    {
        const auto name = model_.extraOutputName();
        const auto problem = model_.extraOutputProblem();
        const auto send = model_.extraSend();
        if (name == name_ && problem == problem_ && send == send_)
            return;
        name_ = name;
        problem_ = problem;
        send_ = send;
        setTooltip(name.isEmpty() ? ja("押すと OBS 以外の出力（ASIO の出力や Windows のマイク）へも音を送れます") : (problem.isNotEmpty() ? problem + "\n" : juce::String()) + name + sendSuffix(send));
        repaint();
    }

    // 箱とカーソルの説明に付ける言葉（仕様書 2.71）
    static juce::String sendSuffix(MixerModel::ExtraSend send)
    {
        switch (send) {
            case MixerModel::ExtraSend::Voice: return ja("（声だけ）");
            case MixerModel::ExtraSend::Master: break;
        }
        return {};
    }

    const juce::String& shownName() const { return name_; }
    const juce::String& shownProblem() const { return problem_; }

    // モニターのいちばん下に幅いっぱいで置く。選ぶ前は「＋ VST」と同じ足すボタンの形（仕様書 2.98・2026-11-15 ゆるいこ「少し大きくわかりやすく」）
    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        if (name_.isEmpty()) {
            g.setColour(colour::addBg);
            g.fillRoundedRectangle(r, boxRadius(r, 8.0f));
            if (skinStyle().dashedAdd)
                drawDashedBox(g, r, 8.0f, colour::addEdge);
            g.setColour(colour::addText);
            g.setFont(uiFont(13.0f, true));
            fitFittedText(g, ja("＋ OBS 以外の出力を増やす"), r.reduced(6.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1, 0.8f);
            return;
        }
        drawWhiteBox(g, r, 8.0f);
        const float y = r.getCentreY() - 16.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(13.0f, true));
        fitText(g, ja("OBS 以外の出力"), juce::Rectangle<float>(r.getX(), y, r.getWidth(), 18.0f), juce::Justification::centred, false);
        const auto second = ja("＋ ") + (problem_.isNotEmpty() ? problem_ : name_ + sendSuffix(send_));
        g.setColour(problem_.isNotEmpty() ? colour::red : colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, second, juce::Rectangle<float>(r.getX() + 6.0f, y + 18.0f, r.getWidth() - 12.0f, 14.0f), juce::Justification::centred, true);
    }

    // 試験でも使う
    juce::PopupMenu buildMenu()
    {
        const auto outputs = model_.extraOutputs();
        juce::PopupMenu menu;
        menu.addSectionHeader(ja("OBS と同時に出す先"));
        for (int i = 0; i < outputs.items.size(); ++i)
            menu.addItem(kFirstOutput + i, outputs.items[i], true, i == outputs.selected);
        const auto mics = model_.micOutputs();
        shownMics_ = mics;   // 選ぶときはこの一覧で引く（v0.34 の検査 2 回目）
        if (!mics.names.isEmpty()) {
            menu.addSeparator();
            menu.addSectionHeader(ja("マイクを Unleashing の音にする"));   // 2026-11-07 ゆるいこの案。0.29 で β版を外した（2.33）
            for (int i = 0; i < mics.names.size(); ++i) {
                auto label = mics.names[i];
                if (mics.rates[i] > 0)   // レートの分からないマイクは名前だけ
                    label += ja("（") + formatSampleRate(mics.rates[i]) + ja("）");
                menu.addItem(kFirstMic + i, label, true, i == mics.selected);
            }
            if (mics.attached >= 0) {
                if (mics.broken)
                    menu.addItem(kRepairMic, ja("つなぎ直す（") + mics.names[mics.attached] + ja("）"));
                menu.addItem(kDetachMic, ja("このデバイスから外す（") + mics.names[mics.attached] + ja("）"));
            }
        }
        menu.addSeparator();
        menu.addSectionHeader(ja("送る音"));
        // 「声だけ」に入力の列は入らない（仕様書 2.71）。「声と入力の列」は紛らわしいのでやめた（2.86）
        const auto send = model_.extraSend();
        menu.addItem(kSendMaster, ja("配信の音"), true, send == MixerModel::ExtraSend::Master);   // 名前は 2.98
        menu.addItem(kSendVoice, ja("声だけ"), true, send == MixerModel::ExtraSend::Voice);
        return menu;
    }

    const MixerModel::MicChoice& shownMics() const { return shownMics_; }

    void choose(int id)
    {
        if (id == kSendMaster)
            model_.setExtraSend(MixerModel::ExtraSend::Master);
        else if (id == kSendVoice)
            model_.setExtraSend(MixerModel::ExtraSend::Voice);
        else if (id == kDetachMic) {
            if (onMicDetach)
                onMicDetach();
        } else if (id == kRepairMic) {
            if (onMicRepair)
                onMicRepair();
        } else if (id >= kFirstMic) {
            if (onMicChosen)
                onMicChosen(id - kFirstMic);
        } else if (id >= kFirstOutput)
            model_.selectExtraOutput(id - kFirstOutput);
        update();
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        juce::Component::SafePointer<OutputBox> self(this);
        buildMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [self](int chosen) {
            if (self != nullptr && chosen > 0)
                self->choose(chosen);
        });
    }

private:
    MixerModel& model_;
    MixerModel::ExtraSend send_ = MixerModel::ExtraSend::Master;
    juce::String name_, problem_;
    MixerModel::MicChoice shownMics_;   // 欄を開いたときのマイクの一覧（v0.34 の検査 2 回目）
};

// --- マスターとPC の音（仕様書 10.1）------------------------------------------------

// 「配信の音」の名前の下の LUFS（仕様書 2.42・2.98）。下の「リセット」で全体を測り直す
class LoudnessLabel final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit LoudnessLabel(MixerModel& model) : model_(model) {}

    static juce::String valueText(float lufs) { return lufs < -900.0f ? juce::String::fromUTF8("—") : formatDb(lufs); }

    static juce::String durationText(double seconds)
    {
        const int total = static_cast<int>(seconds);
        const int h = total / 3600, m = (total / 60) % 60, s = total % 60;
        if (h > 0)
            return juce::String(h) + ja(" 時間 ") + juce::String(m) + ja(" 分");
        if (m > 0)
            return juce::String(m) + ja(" 分 ") + juce::String(s) + ja(" 秒");
        return juce::String(s) + ja(" 秒");
    }

    // 0.5 秒ごとに書き換える
    void tick(float seconds)
    {
        since_ += seconds;
        if (since_ < 0.5f && shown_)
            return;
        since_ = 0.0f;
        shown_ = true;
        const auto v = model_.loudness();
        const auto shortText = valueText(v.shortTerm);
        const auto wholeText = valueText(v.integrated);
        setTooltip(ja("瞬間 ") + valueText(v.momentary) + ja(" LUFS・短期 ") + shortText + ja(" LUFS・全体 ") + wholeText + ja(" LUFS（測り始めてから ") + durationText(v.seconds) + ja("）"));
        if (shortText != shortText_ || wholeText != wholeText_) {
            shortText_ = shortText;
            wholeText_ = wholeText;
            repaint();
        }
    }

    const juce::String& shortText() const { return shortText_; }
    const juce::String& wholeText() const { return wholeText_; }

    void paint(juce::Graphics& g) override
    {
        // 縦の列に入るように「短期」と「全体」を 2 行にする。右に LUFS（仕様書 2.98）
        const float w = static_cast<float>(getWidth());
        const float rowH = getHeight() >= 40 ? (static_cast<float>(getHeight()) - 6.0f) / 2.0f : static_cast<float>(getHeight());
        const auto row = [&](float y, const juce::String& name, const juce::String& value) {
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, name, juce::Rectangle<float>(0.0f, y, 30.0f, rowH), juce::Justification::centredLeft, false);
            fitText(g, "LUFS", juce::Rectangle<float>(w - 28.0f, y, 28.0f, rowH), juce::Justification::centredRight, false);
            g.setColour(colour::text);
            g.setFont(uiFont(12.0f, true));
            fitText(g, value, juce::Rectangle<float>(30.0f, y, w - 30.0f - 32.0f, rowH), juce::Justification::centredRight, false);
        };
        row(0.0f, ja("短期"), shortText_);
        row(rowH + 6.0f, ja("全体"), wholeText_);
    }

    // 「リセット」のボタンから
    void resetNow()
    {
        model_.resetLoudness();
        shown_ = false;
    }

private:
    MixerModel& model_;
    juce::String shortText_ = juce::String::fromUTF8("—"), wholeText_ = juce::String::fromUTF8("—");
    float since_ = 0.0f;
    bool shown_ = false;
};

// OBS のランプ（仕様書 2.103）。v1.00 から配信の音の列の名前の下に出す（0.35 までは上の帯）。
// 未接続のときは触れると理由を出す（0.31・C13 と同じ言葉）
class ObsLamp final : public juce::Component, public juce::SettableTooltipClient {
public:
    ObsLamp() { setTooltip(reasonText()); }

    void setConnected(bool on)
    {
        if (on == on_)
            return;
        on_ = on;
        setTooltip(on ? juce::String() : reasonText());
        repaint();
    }
    bool connected() const { return on_; }
    juce::String text() const { return on_ ? ja("OBS 接続中") : ja("OBS 未接続"); }
    static juce::String reasonText() { return ja("OBS が開いていないか、Unleashing のソースが今のシーンに映っていません"); }

    void paint(juce::Graphics& g) override
    {
        const float h = static_cast<float>(getHeight());
        const juce::Rectangle<float> lamp(4.0f, h * 0.5f - 5.0f, 10.0f, 10.0f);
        if (!drawSkinPartFitted(g, on_ ? "lampOn" : "lampOff", lamp.expanded(3.0f), this)) {   // プレミアムスキンパック（仕様書 2.106）
            if (on_) {
                g.setColour(colour::lampOn.withAlpha(0.2f));
                g.fillEllipse(lamp.expanded(3.0f));
            }
            g.setColour(on_ ? colour::lampOn : colour::lampOff);
            g.fillEllipse(lamp);
        }
        const int textX = juce::roundToInt(lamp.getRight()) + 7;
        g.setColour(colour::text);
        g.setFont(uiFont(13.0f, true));
        fitFittedText(g, text(), juce::Rectangle<int>(textX, 0, getWidth() - textX, getHeight()), juce::Justification::centredLeft, 1, 0.8f);
    }

private:
    bool on_ = false;
};

// --- アプリの列（仕様書 2.114）---------------------------------------------------
// 上から、名前の行・「音を入れるアプリを選択」・＋ VST・線・内蔵 EQ・内蔵リミッター・線・音量（PC の音の列と同じ）。
class AppStrip final : public SlotStrip {
public:
    AppStrip(MixerModel& model, int slot)
        : SlotStrip(model, slot, Setup{ja("アプリ"), ja("音量"), ja("配信だけ"), ja("ミュート")}), apps_(ja("音を入れるアプリを選択")),
          eq_(model, ja("内蔵 EQ"), model.params().slotEqOn[static_cast<size_t>(slot)]), limiter_(model, ja("内蔵リミッター"), model.params().stripFx[static_cast<size_t>(stripFxOfSlot(slot))].limiterOn)
    {
        for (auto* c : std::initializer_list<juce::Component*>{&apps_, &eq_, &limiter_})
            addAndMakeVisible(c);
        apps_.setFontSize(10.0f);   // 細い列に入る大きさ（PC の音の列と同じ）
        apps_.onClick = [this] {
            if (onChooseApp)
                onChooseApp();
        };
        // 説明文（仕様書 2.105）。PC の音の流し方で分ける（sync）
        apps_.setTooltip(chooseTip(model.okeDirect()));
        eq_.setHelp(help::eq());
        limiter_.setHelp(help::limiter());
        mute().setTooltip(ja("押すとこのアプリの音を配信に流さなくなります。自分に聞こえる音は変わりません。もう一度押すと戻ります"));
        sync();
    }

    std::function<void()> onChooseApp;
    BoxButton& apps() { return apps_; }
    OnOffRow& eq() { return eq_; }
    OnOffRow& limiter() { return limiter_; }
    const juce::String& shownText() const { return shown_; }   // 試験用。ボタンの字
    int lineAboveEqY() const { return midLineY_; }

    // 「音を入れるアプリを選択」の説明文。「別の再生先から取る」では選んだアプリを PC の音から外せない（仕様書 2.114）ので、
    // 外れると言い切らない。前はどちらでも「PC の音から外れて」と言っていた（最終チェック 1 回目の G10）
    static juce::String chooseTip(bool direct)
    {
        return direct ? ja("このトラックに入れるアプリを 1 つ選びます。選んだアプリの音は PC の音から外れて、このトラックだけに入ります")
                      : ja("このトラックに入れるアプリを 1 つ選びます。選んだアプリの音をこのトラックで受け取ります。PC の音の再生先にも出していると二重になります");
    }

    // 選んだアプリの名前をボタンに出す。二重のときは VST の欄の上に注意の札
    void sync()
    {
        if (!model_.supportsPcAudio()) {
            const auto unavailable = ja("PC 音の取り込みには macOS 14.2 以降が必要です");
            for (auto* control : std::initializer_list<juce::Component*>{&apps_, &eq_, &limiter_, &slots(), &fader(), &mute()})
                control->setEnabled(false);
            apps_.setText(ja("取り込み非対応"));
            apps_.setTooltip(unavailable);
            shown_ = ja("取り込み非対応");
            return;
        }
        const bool direct = model_.okeDirect();
        if (direct != tipDirect_) {
            tipDirect_ = direct;
            apps_.setTooltip(chooseTip(direct));
        }
        const auto v = model_.appColumn(slot_);
        juce::String text = ja("音を入れるアプリを選択");
        if (v.key.isNotEmpty())
            text = v.running ? v.name : v.name + ja("（起動していません）");
        if (text != shown_) {
            shown_ = text;
            apps_.setText(text);
            apps_.setAccent(v.key.isNotEmpty() && v.running);
        }
        // 列は細いので札は短く。詳しくは札に触れたときに出す
        if (v.doubled)
            slots().setAlert(ja("二重になっています"), ja("このアプリは PC の音の再生先（") + v.doubledOn + ja("）にも出ているので、配信で二重になります。Windows の設定で、このアプリの出力先を変えてください"));
        else
            slots().setAlert({}, {});
        eq_.sync();
        limiter_.sync();
    }

protected:
    int layoutUpper(int x, int inner, int y) override
    {
        apps_.setBounds(x, y, inner, 24);
        return y + 30;   // 「＋ VST」は PC の音の列と同じく、その下から
    }

    // 内蔵 EQ と内蔵リミッターは一番下（ほかの列の内蔵 EQ・内蔵リミッターと同じ高さ）。その上の線はほかの列の線と同じ高さ
    int layoutLower(int x, int inner, int bottom) override
    {
        bottom -= OnOffRow::kHeight + 2;
        limiter_.setBounds(x, bottom, inner, OnOffRow::kHeight);
        bottom -= OnOffRow::kHeight + 2;
        eq_.setBounds(x, bottom, inner, OnOffRow::kHeight);
        midLineY_ = bottom - 5;
        return midLineY_ - 6;   // VST の欄は線の 6 上まで
    }

    void setMiddleVisible(bool show) override
    {
        for (auto* c : std::initializer_list<juce::Component*>{&apps_, &eq_, &limiter_})
            c->setVisible(show);
    }

    void tickMiddle(float, const MeterPeaks&, bool slow) override
    {
        if (slow)
            sync();
        else {
            eq_.sync();
            limiter_.sync();
        }
    }

private:
    BoxButton apps_;
    OnOffRow eq_, limiter_;
    juce::String shown_;
    bool tipDirect_ = false;   // 説明文に使った流し方
};

// +3.1 dB のように 0.1 で丸めて符号をつける。0 は「0.0 dB」（仕様書 2.113）
inline juce::String signedGainText(double db, bool withUnit = true)
{
    const double r = std::round(db * 10.0) / 10.0;
    juce::String s = juce::String(std::abs(r), 1);
    if (r > 0.0)
        s = "+" + s;
    else if (r < 0.0)
        s = juce::String::fromUTF8("−") + s;
    return withUnit ? s + " dB" : s;
}

// 音量の自動調整の行（仕様書 2.113）。名前と「設定」だけ。ON の間は名前と「設定」の間に今の量を小さく出す
class AutoGainRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit AutoGainRow(MixerModel& model) : model_(model), open_(jc("設定", "小さなボタン"))
    {
        addAndMakeVisible(open_);
        open_.setFontSize(10.0f);
        open_.onClick = [this] {
            if (onOpen)
                onOpen();
        };
        setTooltip(help::autoGain());
        open_.setTooltip(help::autoGainSettings());
    }

    std::function<void()> onOpen;
    BoxButton& settings() { return open_; }
    const juce::String& valueText() const { return value_; }   // 試験用。OFF のときは空

    // 画面の時計から。字が変わったときだけ描き直す
    void sync()
    {
        juce::String text;
        const bool on = model_.params().autoGainOn.load(std::memory_order_relaxed);
        // ON の間は「設定」を黄色にする（仕様書 2.125）
        open_.setFill(on ? colour::autoGainOn : juce::Colour(), on ? colour::autoGainOnText : juce::Colour());
        if (on)
            text = signedGainText(model_.autoGain().db);
        if (text != value_) {
            value_ = text;
            repaint();
        }
    }

    // 名前（内蔵リミッターの名前と同じ字）と今の量の字の場所。試験でも使う。
    // 列は細く、名前と「設定」の間には「+3.1」も入らない。ON の間は名前を上に寄せて、その下に小さく出す
    static constexpr float kNameHeight = 12.0f;
    static constexpr float kValueSize = 8.5f;
    juce::Rectangle<float> nameArea() const
    {
        const float w = std::ceil(textWidth(name(), uiFont(10.0f))) + 2.0f;
        const float h = static_cast<float>(getHeight());
        return value_.isEmpty() ? juce::Rectangle<float>(0.0f, 0.0f, w, h) : juce::Rectangle<float>(0.0f, 0.0f, w, kNameHeight);
    }
    juce::Rectangle<float> valueArea() const
    {
        const float right = static_cast<float>(open_.getX()) - 3.0f;
        return {0.0f, kNameHeight, juce::jmax(0.0f, right), static_cast<float>(getHeight()) - kNameHeight};
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, name(), nameArea(), juce::Justification::centredLeft, false);
        if (value_.isEmpty())
            return;
        g.setColour(colour::text);
        g.setFont(uiFont(kValueSize));
        fitFittedText(g, value_, valueArea().toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
    }

    void resized() override { open_.setBounds(getWidth() - 3 - 25, 0, 25, getHeight()); }

private:
    static juce::String name() { return ja("音量の自動調整"); }

    MixerModel& model_;
    BoxButton open_;
    juce::String value_;
};

class MasterPanel final : public juce::Component {
public:
    // PC の音と配信の音の縦の列 2 本（仕様書 2.98・2026-11-15 ゆるいこ）。声の列と同じ幅で、間は列の間と同じ 8
    static constexpr int kColumnGap = 8;
    static constexpr int kWidth = kStripWidth * 2 + kColumnGap;

    explicit MasterPanel(MixerModel& model)
        : model_(model), masterSlots_(model, Column::Master, ja("＋ VST")), okeSlots_(model, Column::Oke, ja("＋ VST")),
          mode_(11.0f, 6.0f), endpoint_(11.0f, 6.0f), apps_(ja("音を入れるアプリを選択")), eq_(model.params().eqOn), limiter_(model.params().limiterOn),
          okeFader_(model.params().okeFader), okeValue_(okeFader_, ValueBox::Style::Boxed), okeMute_(model.params().okeMute, ja("PC の音だけ")),
          masterFader_(model.params().masterFader), masterValue_(masterFader_, ValueBox::Style::Boxed), masterMute_(model.params().masterMute, ja("配信の音を全部")),
          loudness_(model), loudnessReset_(ja("リセット")), autoGain_(model)
    {
        autoGain_.onOpen = [this] {
            if (onAutoGainSettings)
                onAutoGainSettings();
        };
        addAndMakeVisible(autoGain_);
        loudnessReset_.setFontSize(11.0f);
        loudnessReset_.setTooltip(ja("全体の LUFS を 0 から測り直します"));   // 仕様書 2.105
        loudnessReset_.onClick = [this] { loudness_.resetNow(); };
        for (auto* c : std::initializer_list<juce::Component*>{&okeFold_, &masterFold_, &obsLamp_, &loudness_, &loudnessReset_, &okeSwatch_, &masterSwatch_, &masterLock_, &masterSlots_, &limiter_, &okeSlots_, &mode_, &endpoint_, &apps_, &eq_,
                                                                &okeFader_, &okeValue_, &okeMute_, &okeL_, &okeR_, &masterFader_, &masterValue_, &masterMute_, &masterL_, &masterR_})
            addAndMakeVisible(c);
        // ■ の色が変わったら上の帯も描き直す（仕様書 2.141）
        okeSwatch_.onChanged = [this] { repaint(); };
        masterSwatch_.onChanged = [this] { repaint(); };
        apps_.setFontSize(10.0f);   // 細い列に入る大きさ（仕様書 2.98）
        apps_.onClick = [this] {
            if (onAppsClicked)
                onAppsClicked();
        };
        okeFader_.onChange = [this] { model_.changed(); };
        masterFader_.onChange = [this] { model_.changed(); };
        // 説明文（仕様書 2.105）
        eq_.setTooltip(help::onOff(help::pcEq()));
        limiter_.setTooltip(help::onOff(help::masterLimiter()));
        okeFader_.setHelp(ja("PC の音の音量（配信に流す分）"));
        masterFader_.setHelp(ja("配信に流す音の全体の音量"));
        okeMute_.setTooltip(ja("押すと PC の音だけを配信に流さなくなります。もう一度押すと戻ります"));
        masterMute_.setTooltip(ja("押すと配信に流す音を全部止めます。もう一度押すと戻ります"));
        // 配信の音のフェーダーのロック（仕様書 2.92）
        masterLock_.onClick = [this] {
            model_.setMasterLocked(!model_.masterLocked());
            syncLock();
        };
        syncLock();
        eq_.onChange = [this] { model_.changed(); };
        limiter_.onChange = [this] { model_.changed(); };
        // 声の列と同じ畳むボタン（仕様書 2.98）
        okeFold_.onClick = [this] { toggleFold(kOkeFoldId); };
        masterFold_.onClick = [this] { toggleFold(kMasterFoldId); };
        const bool coreAudio = model_.audioBackend().isNotEmpty();
        mode_.items = [coreAudio] {
            return juce::StringArray{ja("デスクトップ音声を直接"), coreAudio ? ja("取り込まない") : ja("別の再生先から取る")};
        };
        mode_.selected = [this] { return model_.okeDirect() ? 0 : 1; };   // 欄の字は短くしているので番号で印を付ける（仕様書 2.146）
        mode_.setTooltip(coreAudio ? ja("デスクトップ音声を取り込むかを選びます")
                                   : ja("PC の音をどう取り込むかを選びます（デスクトップ音声を直接・別の再生先から取る）"));
        endpoint_.setTooltip(ja("PC の音を取る再生先（仮想ケーブルなど）を選びます"));
        mode_.onSelect = [this](int i) {
            model_.setOkeDirect(i == 0);
            syncMode();
        };
        endpoint_.items = [this] {
            model_.refreshOkeInputs();
            return model_.okeInputs().items;
        };
        endpoint_.onSelect = [this](int i) { model_.selectOkeInput(i); };
        if (!model_.supportsPcAudio()) {
            for (auto* c : std::initializer_list<juce::Component*>{&mode_, &endpoint_, &apps_, &okeSwatch_, &okeSlots_, &eq_,
                    &okeFader_, &okeValue_, &okeMute_, &okeFold_})
                disableControl(*c);
        }
        syncMode();
    }

    SlotList& masterSlots() { return masterSlots_; }
    SlotList& okeSlots() { return okeSlots_; }
    MuteButton& okeMute() { return okeMute_; }
    MuteButton& masterMute() { return masterMute_; }
    SelectBox& mode() { return mode_; }
    SelectBox& endpoint() { return endpoint_; }
    BoxButton& apps() { return apps_; }
    ObsLamp& obsLamp() { return obsLamp_; }   // 仕様書 2.103
    int okeLineY() const { return okeLineY_; }   // 試験用。PC の音の再生先の欄の上の線（仕様書 2.103）
    SegSwitch& eq() { return eq_; }
    SegSwitch& limiter() { return limiter_; }
    FoldButton& okeFold() { return okeFold_; }
    // PC の音と配信の音の列の地の場所（仕様書 2.106・窓が描く）
    std::vector<std::pair<juce::Rectangle<int>, juce::String>> columnAreas() const
    {
        return {{{leftX_, 0, leftW_, getHeight()}, "column.pc"}, {{rightX_, 0, rightW_, getHeight()}, "column.master"}};
    }
    FoldButton& masterFold() { return masterFold_; }
    VFader& okeFader() { return okeFader_; }
    std::function<void()> onAppsClicked;   // 「音を入れるアプリを選択」の小窓を開く（仕様書 2.55）
    std::function<void()> onAutoGainSettings;   // 音量の自動調整の小窓を開く（仕様書 2.113）
    AutoGainRow& autoGain() { return autoGain_; }
    int masterLineY() const { return masterLineY_; }   // 試験用。音量の自動調整の上の線
    std::function<void()> onStructureChanged;   // 畳んだ・戻した。窓の幅を変える（仕様書 2.98）

    // 今の幅。畳むと 40 になって右（モニターの側）に寄る（仕様書 2.98）
    int currentWidth() const { return (okeFolded_ ? kFoldedWidth : kStripWidth) + kColumnGap + (masterFolded_ ? kFoldedWidth : kStripWidth); }
    bool okeFolded() const { return okeFolded_; }

    void setFolded(bool oke, bool master)
    {
        if (oke == okeFolded_ && master == masterFolded_ && laidOut_)
            return;
        okeFolded_ = oke;
        masterFolded_ = master;
        layout();
        repaint();
    }

    void resized() override { layout(); }

    void paint(juce::Graphics& g) override
    {
        const float h = static_cast<float>(getHeight());
        const float leftX = static_cast<float>(leftX_);
        const float rightX = static_cast<float>(rightX_);
        drawPanelBackground(g, {leftX, 0.0f, static_cast<float>(leftW_), h});
        drawPanelBackground(g, {rightX, 0.0f, static_cast<float>(rightW_), h});
        // ■ と同じ色の帯（仕様書 2.141）。PC の音と配信の音で別々
        drawTrackBand(g, {leftX, 0.0f, static_cast<float>(leftW_), h}, okeSwatch_.colourIndex());
        drawTrackBand(g, {rightX, 0.0f, static_cast<float>(rightW_), h}, masterSwatch_.colourIndex());
        const float pad = static_cast<float>(kStripPad);
        const float w = static_cast<float>(kStripWidth) - pad * 2.0f;
        const auto foldedName = [&](const juce::String& name, float colX, float colW) {
            drawVerticalName(g, name, juce::Rectangle<float>(colX, 32.0f + kSwatchRoom, colW, h - kFaderHeight - 44.0f - kFoldedMuteSpace - kSwatchRoom));
        };
        // 名前は声の列と同じ 15 の太字。畳むボタンの左まで
        const auto title = [&](const juce::String& name, float colX) {
            g.setColour(colour::text);
            g.setFont(uiFont(15.0f, true));
            fitText(g, name, juce::Rectangle<float>(colX + pad + kNameShift, 7.0f, w - 20.0f - kNameShift, 20.0f), juce::Justification::centredLeft, false);
        };
        // 声の列と同じ線と「音量」の帯（仕様書 2.98）
        const auto band = [&](float colX, const juce::Component& fader, const juce::Component& value) {
            const float lineY = static_cast<float>(fader.getY()) - 20.0f;
            g.setColour(colour::sep);
            g.fillRect(colX + pad, lineY, w, 1.0f);
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, ja("音量"), juce::Rectangle<float>(colX + pad, lineY + 5.0f, w, 13.0f), juce::Justification::centredLeft, false);
            drawFaderArea(g, colX + pad, w, fader, value);
            drawFaderScale(g, static_cast<float>(fader.getX()) - 3.0f, static_cast<float>(fader.getY()), static_cast<float>(fader.getHeight()));
        };
        // 内蔵 EQ と内蔵リミッターは VST の欄の下の線の下で、同じ高さに並ぶ。一言の説明は出さない（仕様書 2.98）
        const auto onOffRow = [&](const juce::String& name, float colX, const juce::Component& button, int lineY) {
            g.setColour(colour::sep);
            g.fillRect(colX + pad, static_cast<float>(lineY), w, 1.0f);
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, name, juce::Rectangle<float>(colX + pad, static_cast<float>(button.getY()), w, static_cast<float>(button.getHeight())), juce::Justification::centredLeft, false);
        };

        if (okeFolded_) {
            foldedName(ja("PC の音"), leftX, static_cast<float>(leftW_));
        } else {
            title(ja("PC の音"), leftX);
            onOffRow(ja("内蔵 EQ"), leftX, eq_, okeLineY_);
            band(leftX, okeFader_, okeValue_);
        }
        if (masterFolded_) {
            foldedName(ja("配信の音"), rightX, static_cast<float>(rightW_));
        } else {
            title(ja("配信の音"), rightX);
            g.setColour(colour::sep);
            g.fillRect(rightX + pad, static_cast<float>(masterVstLineY_), w, 1.0f);
            // 「リセット」の左に「ラウドネス」。内蔵リミッターの名前と同じ字（仕様書 2.104）
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, ja("ラウドネス"), juce::Rectangle<float>(rightX + pad, static_cast<float>(loudnessReset_.getY()), static_cast<float>(loudnessReset_.getX()) - rightX - pad - 4.0f, static_cast<float>(loudnessReset_.getHeight())),
                       juce::Justification::centredLeft, false);
            onOffRow(ja("内蔵リミッター"), rightX, limiter_, masterLineY_);
            band(rightX, masterFader_, masterValue_);
        }
    }

    LoudnessLabel& loudness() { return loudness_; }
    BoxButton& loudnessReset() { return loudnessReset_; }
    int masterVstLineY() const { return masterVstLineY_; }   // 試験用（仕様書 2.102）
    ColourSwatch& okeSwatch() { return okeSwatch_; }
    ColourSwatch& masterSwatch() { return masterSwatch_; }
    LockButton& masterLock() { return masterLock_; }
    VFader& masterFader() { return masterFader_; }
    ValueBox& masterValue() { return masterValue_; }

    void tick(float seconds, const MeterPeaks& peaks, const TopInfo& info, bool slow)
    {
        obsLamp_.setConnected(info.obsConnected);   // 仕様書 2.103
        okeFader_.syncFromTarget();
        okeValue_.refresh();
        masterFader_.syncFromTarget();
        masterValue_.refresh();
        okeB_[0].update(peaks.okeL, seconds);
        okeB_[1].update(peaks.okeR, seconds);
        masterB_[0].update(peaks.masterL, seconds);
        masterB_[1].update(peaks.masterR, seconds);
        okeL_.setValue(okeB_[0].levelDb(), okeB_[0].clipping());
        okeR_.setValue(okeB_[1].levelDb(), okeB_[1].clipping());
        masterL_.setValue(masterB_[0].levelDb(), masterB_[0].clipping());
        masterR_.setValue(masterB_[1].levelDb(), masterB_[1].clipping());
        loudness_.tick(seconds);
        if (slow) {
            okeSwatch_.sync();
            masterSwatch_.sync();
        }
        syncLock();   // セーブデータの切り替えで変わる
        okeMute_.sync();
        masterMute_.sync();
        eq_.sync();
        limiter_.sync();
        autoGain_.sync();
        if (slow) {
            masterSlots_.refresh();
            okeSlots_.refresh();
            okeSlots_.setAlert(model_.okeStatus());
            syncMode();
        }
    }

private:
    void toggleFold(int id)
    {
        model_.setFolded(id, !model_.isFolded(id));
        if (onStructureChanged)
            onStructureChanged();
    }

    void syncLock()
    {
        const bool locked = model_.masterLocked();
        // ロックに変わったときに数字の打ち込みが開いていたら閉じる（v0.34 の検査 1 回目）
        if (locked && !masterFader_.locked())
            masterValue_.cancelEdit();
        masterLock_.setLocked(locked);
        masterFader_.setLocked(locked);
    }

    void syncMode()
    {
        const bool direct = model_.okeDirect();
        // 細い列に「デスクトップ音声を直接」は入らないので、欄の中だけ短くする。選ぶ一覧はそのまま（仕様書 2.98）
        const bool coreAudio = model_.audioBackend().isNotEmpty();
        mode_.setText(direct ? ja("デスクトップ音声") : coreAudio ? ja("取り込まない") : ja("別の再生先から取る"));
        if (!direct && !coreAudio) {
            const auto choice = model_.okeInputs();
            endpoint_.setText(juce::isPositiveAndBelow(choice.selected, choice.items.size()) ? choice.items[choice.selected] : ja("選んでください"));
        }
        apps_.setAccent(direct);   // 全部の音を入れているときも点いた色（仕様書 2.104）
        if (direct != direct_ || !laidOut_) {
            direct_ = direct;
            layout();
            repaint();
        }
    }

    void layout()
    {
        const int h = getHeight();
        if (getWidth() <= 0)
            return;
        laidOut_ = true;
        // 左が PC の音、右が配信の音。畳むと細くなって右（モニターの側）に寄る（仕様書 2.98）
        leftW_ = okeFolded_ ? kFoldedWidth : kStripWidth;
        rightW_ = masterFolded_ ? kFoldedWidth : kStripWidth;
        rightX_ = getWidth() - rightW_;
        leftX_ = rightX_ - kColumnGap - leftW_;
        const int inner = kStripWidth - kStripPad * 2;
        const int left = leftX_ + kStripPad;
        const int right = rightX_ + kStripPad;
        okeFold_.setFolded(okeFolded_);
        masterFold_.setFolded(masterFolded_);

        // 下から積む。声の列と同じ高さに揃える
        const int muteY = h - kStripPad - 42;
        const int valueY = muteY - 6 - 24;
        const int faderY = valueY - 6 - kFaderHeight;
        const int bandTop = faderY - 26;
        const int total = 22 + 3 + 24 + 7 + 9 + 3 + 9;
        const int offset = (inner - total) / 2;

        // 畳んだ列：畳むボタン・■・縦の名前・音量バー・小さなミュート（声の列を畳んだ形と同じ）
        const auto foldedColumn = [&](int colX, int colW, FoldButton& fold, ColourSwatch& swatch, VMeter& l, VMeter& r, MuteButton& mute) {
            fold.setBounds(colX + (colW - 18) / 2, 8, 18, 18);
            swatch.setBounds(colX + (colW - ColourSwatch::kSize) / 2, 30, ColourSwatch::kSize, ColourSwatch::kSize);
            mute.setBounds(colX + (colW - kFoldedMuteWidth) / 2, h - kStripPad - kFoldedMuteHeight, kFoldedMuteWidth, kFoldedMuteHeight);
            l.setBounds(colX + colW / 2 - 10, mute.getY() - 6 - kFaderHeight, 9, kFaderHeight);
            r.setBounds(colX + colW / 2 + 1, mute.getY() - 6 - kFaderHeight, 9, kFaderHeight);
        };

        // PC の音：流し方・再生先・VST・内蔵 EQ（音の通る順。内蔵 EQ は VST の後・仕様書 2.98）
        for (auto* c : std::initializer_list<juce::Component*>{&mode_, &okeSlots_, &eq_, &okeFader_, &okeValue_})
            c->setVisible(!okeFolded_);
        if (okeFolded_) {
            endpoint_.setVisible(false);
            apps_.setVisible(false);
            foldedColumn(leftX_, leftW_, okeFold_, okeSwatch_, okeL_, okeR_, okeMute_);
        } else {
            okeFold_.setBounds(leftX_ + kStripWidth - kStripPad - 18, 8, 18, 18);
            okeSwatch_.setBounds(left - 3, 9, ColourSwatch::kSize, ColourSwatch::kSize);
            okeMute_.setBounds(left, muteY, inner, 42);
            okeValue_.setBounds(left, valueY, inner, 24);
            okeFader_.setBounds(left + 25 + offset, faderY, 24, kFaderHeight);
            okeL_.setBounds(okeFader_.getRight() + 7, faderY, 9, kFaderHeight);
            okeR_.setBounds(okeL_.getRight() + 3, faderY, 9, kFaderHeight);
            int y = 32;
            mode_.setBounds(left, y, inner, 24);
            y += 30;
            // 内蔵 EQ は配信の音の内蔵リミッターと同じ高さ（2026-11-15 ゆるいこ）
            eq_.setBounds(left + inner - 27, bandTop - OnOffRow::kHeight, 27, OnOffRow::kHeight);
            // 再生先の欄と「音を入れるアプリを選択」は内蔵 EQ のすぐ上。同じ場所に出し分ける（仕様書 2.55）。
            // その上の線は、声と別の入力の内蔵リバーブの上の線と同じ高さ（仕様書 2.103）。内蔵 EQ の上の線はやめた
            okeLineY_ = bandTop - OnOffRow::kHeight * 2 - 9;
            const int sourceY = okeLineY_ + 5;
            const int sourceH = eq_.getY() - 3 - sourceY;
            endpoint_.setVisible(!direct_ && model_.audioBackend().isEmpty());
            apps_.setVisible(direct_);
            apps_.setBounds(left, sourceY, inner, sourceH);
            endpoint_.setBounds(left, sourceY, inner, sourceH);
            // 「＋ VST」は流し方の欄のすぐ下から。配信の音の「＋ VST」と同じ高さ（仕様書 2.103）
            okeSlots_.setBounds(left, y, inner, std::max(28, okeLineY_ - 6 - y));
        }

        // 配信の音：LUFS（2 行）・リセット・VST・内蔵リミッター（音の通る順）
        for (auto* c : std::initializer_list<juce::Component*>{&obsLamp_, &loudness_, &loudnessReset_, &masterSlots_, &autoGain_, &limiter_, &masterFader_, &masterValue_, &masterLock_})
            c->setVisible(!masterFolded_);
        if (masterFolded_) {
            foldedColumn(rightX_, rightW_, masterFold_, masterSwatch_, masterL_, masterR_, masterMute_);
        } else {
            masterFold_.setBounds(rightX_ + kStripWidth - kStripPad - 18, 8, 18, 18);
            masterSwatch_.setBounds(right - 3, 9, ColourSwatch::kSize, ColourSwatch::kSize);   // 仕様書 2.91
            masterMute_.setBounds(right, muteY, inner, 42);
            masterValue_.setBounds(right, valueY, inner, 24);
            masterFader_.setBounds(right + 25 + offset, faderY, 24, kFaderHeight);
            masterL_.setBounds(masterFader_.getRight() + 7, faderY, 9, kFaderHeight);
            masterR_.setBounds(masterL_.getRight() + 3, faderY, 9, kFaderHeight);
            // 錠はフェーダーの錠なので「音量」の帯の右端に置く（仕様書 2.92・2.98）
            masterLock_.setBounds(right + inner - 15, faderY - 18, 15, 17);
            // VST の後で掛かるので、VST の欄の下に置く
            limiter_.setBounds(right + inner - 27, bandTop - OnOffRow::kHeight, 27, OnOffRow::kHeight);
            // 音量の自動調整は VST の後・音量の前なので、内蔵リミッターの上（仕様書 2.113）。
            // その上の線は PC の音の線と同じ高さ（マイクの列の内蔵リバーブの上の線とも同じ）
            masterLineY_ = bandTop - OnOffRow::kHeight * 2 - 9;
            autoGain_.setBounds(right, masterLineY_ + 5, inner, OnOffRow::kHeight);
            // LUFS の 2 行と「リセット」（仕様書 2.42・2026-11-08 ゆるいこ「全体平均にはリセットボタンないと意味わかんなくならない？」）。
            // VST の欄の下、内蔵リミッターの上の線のすぐ上に置く。「＋ VST」は名前のすぐ下（仕様書 2.100）
            // 「ラウドネス」と「リセット」の行を短期・全体の上に置く（仕様書 2.104）
            loudness_.setBounds(right, masterLineY_ - 6 - 54, inner, 54);
            const int resetY = loudness_.getY() - 4 - OnOffRow::kHeight;
            loudnessReset_.setBounds(right + inner - 58, resetY, 58, OnOffRow::kHeight);
            // VST の欄と LUFS の間の線。「ラウドネス」の行の 5 上で、VST の欄は線の 6 上まで（仕様書 2.102・2.104）
            masterVstLineY_ = resetY - 5;
            // 名前のすぐ下に OBS のランプ（PC の音の流し方の欄と同じ高さ）。「＋ VST」は PC の音の「＋ VST」と同じ高さから（仕様書 2.103）
            obsLamp_.setBounds(right, 32, inner, 24);
            const int listTop = 32 + 30;
            masterSlots_.setBounds(right, listTop, inner, std::max(28, masterVstLineY_ - 6 - listTop));
        }
    }

    MixerModel& model_;
    ObsLamp obsLamp_;
    SlotList masterSlots_, okeSlots_;
    SelectBox mode_, endpoint_;
    BoxButton apps_;
    SegSwitch eq_, limiter_;
    VFader okeFader_;
    ValueBox okeValue_;
    MuteButton okeMute_;
    VMeter okeL_, okeR_;
    VFader masterFader_;
    ValueBox masterValue_;
    MuteButton masterMute_;
    VMeter masterL_, masterR_;
    std::array<MeterBallistics, 2> okeB_, masterB_;
    LoudnessLabel loudness_;
    BoxButton loudnessReset_;
    AutoGainRow autoGain_;
    FoldButton okeFold_, masterFold_;
    ColourSwatch okeSwatch_{model_, kOkeColourId};
    ColourSwatch masterSwatch_{model_, kMasterColourId};
    LockButton masterLock_;
    int okeLineY_ = 0, masterLineY_ = 0, masterVstLineY_ = 0;
    int leftX_ = 0, leftW_ = kStripWidth, rightX_ = kStripWidth + kColumnGap, rightW_ = kStripWidth;
    bool okeFolded_ = false, masterFolded_ = false;
    bool direct_ = false;
    bool laidOut_ = false;
};

// --- モニター -------------------------------------------------------------------

class MonitorButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    MonitorButton(std::atomic<bool>& state, const juce::String& text) : state_(state), text_(text)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }
    std::function<void()> onChange;

    void setText(const juce::String& text)
    {
        if (text != text_) {
            text_ = text;
            repaint();
        }
    }

    // 操作を止めても保存された状態は変えない
    void setBlocked(bool blocked)
    {
        if (blocked != blocked_) {
            blocked_ = blocked;
            setMouseCursor(blocked ? juce::MouseCursor::NormalCursor : juce::MouseCursor::PointingHandCursor);
            repaint();
        }
    }
    bool blocked() const { return blocked_; }

    void sync()
    {
        const bool now = state_.load(std::memory_order_relaxed);
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const bool on = state_.load(std::memory_order_relaxed);
        const auto& style = skinStyle();
        const float round = boxRadius(r, 7.0f);
        // プレミアムスキンパックのモニターのボタン（仕様書 2.106）
        const char* part = blocked_ ? "monitorBlocked" : on ? "monitorOn" : "monitorOff";
        if (drawSkinPart(g, part, r, this)) {
            g.setColour(skinText(part, blocked_ ? colour::blockedText : on ? colour::monitorOnText : colour::text, this));
        } else if (blocked_) {
            g.setColour(colour::blockedBg);
            g.fillRoundedRectangle(r, round);
            drawDashedBox(g, r, round, colour::frame);
            g.setColour(colour::blockedText);
        } else if (on && style.gradientAccent) {
            juce::ColourGradient grad(colour::m1, r.getTopLeft(), colour::m3, r.getBottomRight().withY(r.getY() + r.getHeight() * 0.8f), false);
            grad.addColour(0.6, colour::m2);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(r, 7.0f);
            g.setColour(colour::onAccent);
        } else if (on) {
            if (style.accentVertical)
                g.setGradientFill(juce::ColourGradient(colour::m1, r.getTopLeft(), colour::m3, r.getBottomLeft(), false));
            else
                g.setColour(colour::monitorOn);
            g.fillRoundedRectangle(r, round);
            if (!colour::accentEdge.isTransparent()) {
                g.setColour(colour::accentEdge);
                g.drawRoundedRectangle(r.reduced(0.5f), round, 1.0f);
            }
            if (style.monitorBar) {
                g.setColour(colour::monitorBar);
                g.fillRoundedRectangle(r.getX() + 3.0f, r.getY() + 5.0f, 2.0f, r.getHeight() - 10.0f, 1.0f);
            }
            g.setColour(colour::monitorOnText);
        } else {
            drawWhiteBox(g, r, 7.0f);
            g.setColour(colour::text);
        }
        g.setFont(uiFont(11.0f, true));
        fitFittedText(g, text_, r.reduced(3.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1, 0.7f);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!blocked_ && e.mouseWasClicked() && getLocalBounds().contains(e.getPosition())) {
            state_.store(!state_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            repaint();
            if (onChange)
                onChange();
        }
    }

private:
    std::atomic<bool>& state_;
    juce::String text_;
    bool blocked_ = false;
    bool shown_ = false;
};

// 足した列のモニターの行。ジュークボックスの音は BGM の経路を通る
inline MonitorPoint monitorPointOf(const SendInfo& s)
{
    return s.kind == SlotJukebox ? BgmOut : sendReturnPoint(s.index);
}

// 録音機（仕様書 2.49・2026-11-08 ゆるいこ）。ヘッドホン全体の上に置く。
// 配信に流す音をテープレコーダーのように録って、ヘッドホンだけで聞き直す。編集はしない。● 録音・■ 止める・◀◀ 戻す・▶ 再生・▶▶ 送る・保存
class RecorderPanel final : public juce::Component {
public:
    static constexpr int kHeight = 90;
    static constexpr double kStepSeconds = 5.0;   // ◀◀ と ▶▶ を 1 回押して動く秒数。押し続けると 0.1 秒ごとにくり返す

    explicit RecorderPanel(MixerModel& model)
        : model_(model), record_(TransportButton::Kind::Record), stop_(TransportButton::Kind::Stop), rewind_(TransportButton::Kind::Rewind),
          play_(TransportButton::Kind::Play), forward_(TransportButton::Kind::FastForward), trash_(TransportButton::Kind::Trash), folder_(TransportButton::Kind::Folder), save_(ja("保存"))
    {
        for (auto* c : std::initializer_list<juce::Component*>{&record_, &stop_, &rewind_, &play_, &forward_, &folder_, &trash_, &save_})
            addAndMakeVisible(c);
        // 録音機のボタンはプレミアムスキンパックの roundButton（仕様書 2.106）
        for (auto* b : {&record_, &stop_, &rewind_, &play_, &forward_, &folder_, &trash_})
            b->setSkinParts("roundButton", "buttonOn");
        // 録音の保存先を開く（仕様書 2.67）。録音中も再生中も保存中も押せる。音には触れない
        folder_.setTooltip(ja("録音の保存先のフォルダーを開きます"));
        folder_.onClick = [this] { model_.openRecordingSaveFolder(); };
        trash_.setTooltip(ja("今の録音を捨てます。保存したファイルは消えません"));
        trash_.onClick = [this] {
            if (onDiscard)
                onDiscard();
            else
                model_.recorderDiscard();
            update();
        };
        save_.setFontSize(11.0f);
        record_.setTooltip(ja("配信の音を録り始めます。録音は 1 本だけで、新しく録ると前の録音は消えます"));
        stop_.setTooltip(ja("録音か再生を止めます"));
        play_.setTooltip(ja("ヘッドホンだけで再生します。配信には流れません"));
        rewind_.setTooltip(ja("5 秒戻します。押し続けると速く戻ります"));
        forward_.setTooltip(ja("5 秒進めます。押し続けると速く進みます"));
        record_.onClick = [this] {
            if (view_.state == RecorderView::Recording)
                return;
            if (onRecord)
                onRecord();
            else
                model_.recorderRecord();
            update();
        };
        stop_.onClick = [this] {
            model_.recorderStop();
            update();
        };
        play_.onClick = [this] {
            model_.recorderPlay();
            update();
        };
        rewind_.onRepeat = [this] {
            model_.recorderSeek(-kStepSeconds);
            update();
        };
        forward_.onRepeat = [this] {
            model_.recorderSeek(kStepSeconds);
            update();
        };
        save_.onClick = [this] {
            if (onSave)
                onSave();
        };
        update(true);
    }

    // 録り始める前に、保存していないテープを消してよいかを聞く（MainComponent）
    std::function<void()> onRecord;
    std::function<void()> onSave;
    std::function<void()> onDiscard;

    TransportButton& recordButton() { return record_; }
    TransportButton& stopButton() { return stop_; }
    TransportButton& rewindButton() { return rewind_; }
    TransportButton& playButton() { return play_; }
    TransportButton& forwardButton() { return forward_; }
    TransportButton& trashButton() { return trash_; }
    TransportButton& folderButton() { return folder_; }
    BoxButton& saveButton() { return save_; }
    const RecorderView& shown() const { return view_; }

    // 1:02:03 か 12:34。withHours なら 1 時間より短くても 0:12:34 と書く（全体が 1 時間を超えるときに桁を揃える）
    static juce::String clockText(double seconds, bool withHours = false)
    {
        const int s = juce::jmax(0, static_cast<int>(std::floor(seconds)));
        const int h = s / 3600;
        const int m = (s / 60) % 60;
        const int sec = s % 60;
        return h > 0 || withHours ? juce::String::formatted("%d:%02d:%02d", h, m, sec) : juce::String::formatted("%02d:%02d", m, sec);
    }

    void update(bool force = false)
    {
        const auto v = model_.recorder();
        const bool none = model_.phonesNone();   // 再生してもヘッドホンに出ない（仕様書 2.77）
        const bool same = v.state == view_.state && clockText(v.position) == clockText(view_.position) && clockText(v.length) == clockText(view_.length) && v.saved == view_.saved && v.gap == view_.gap &&
                          v.saving == view_.saving && juce::roundToInt(v.saveProgress * 100.0) == juce::roundToInt(view_.saveProgress * 100.0) && v.problem == view_.problem && juce::roundToInt(barFraction(v) * 400.0) == juce::roundToInt(barFraction(view_) * 400.0) &&
                          none == phonesNone_;
        if (same && !force)
            return;
        view_ = v;
        phonesNone_ = none;
        const bool recording = v.state == RecorderView::Recording;
        const bool playing = v.state == RecorderView::Playing;
        const bool hasTape = v.state != RecorderView::Empty && !recording && v.length > 0.0;
        record_.setLit(recording);
        record_.setUsable(!v.saving && (model_.audioBackend().isEmpty() || !none));
        stop_.setUsable(recording || playing);
        play_.setKind(playing ? TransportButton::Kind::Pause : TransportButton::Kind::Play);
        play_.setLit(playing);
        play_.setUsable(hasTape && (model_.audioBackend().isEmpty() || !none));
        rewind_.setUsable(hasTape);
        forward_.setUsable(hasTape);
        const bool canSave = hasTape && !v.saving;
        save_.setEnabled(canSave);
        save_.setAlpha(canSave ? 1.0f : 0.4f);
        trash_.setUsable(canSave);
        repaint();
    }

    void resized() override
    {
        const int w = getWidth();
        save_.setBounds(w - 52, 24, 52, 24);
        trash_.setBounds(save_.getX() - 4 - 24, 24, 24, 24);
        folder_.setBounds(trash_.getX() - 4 - 24, 24, 24, 24);
        constexpr int gap = 4;
        const int bw = (w - gap * 4) / 5;
        int x = 0;
        for (auto* b : {&record_, &stop_, &rewind_, &play_, &forward_}) {
            b->setBounds(x, kHeight - 28, bw, 28);
            x += bw + gap;
        }
    }

    void paint(juce::Graphics& g) override
    {
        const float w = static_cast<float>(getWidth());
        g.setColour(colour::sep);
        g.fillRect(0.0f, 0.0f, w, 1.0f);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, ja("録音"), juce::Rectangle<float>(0.0f, 6.0f, 40.0f, 14.0f), juce::Justification::centredLeft, false);

        // 右上の一言
        juce::String note;
        juce::Colour noteColour = colour::muted;
        bool bold = false;
        if (view_.saving) {
            note = ja("保存しています ") + juce::String(juce::roundToInt(view_.saveProgress * 100.0)) + " %";
        } else if (view_.problem.isNotEmpty()) {
            note = view_.problem;
            noteColour = colour::warnText;
        } else if (view_.state == RecorderView::Recording) {
            note = juce::String::fromUTF8("● ") + ja("録音中");
            noteColour = colour::red;
            bold = true;
        } else if (view_.state == RecorderView::Playing) {
            note = phonesNone_ ? ja("ヘッドホンの出力が「なし」です") : view_.gap ? ja("再生中・一部が欠けています") : ja("ヘッドホンだけで再生中");
        } else if (view_.state == RecorderView::Empty) {
            note = ja("配信の音を録ります");
        } else if (!view_.saved) {
            note = view_.gap ? ja("未保存・一部が欠けています") : ja("まだ保存していません");
            noteColour = colour::warnText;
        } else {
            note = view_.gap ? ja("保存しました・一部が欠けています") : ja("保存しました");
            if (view_.gap)
                noteColour = colour::warnText;
        }
        g.setColour(noteColour);
        g.setFont(uiFont(10.0f, bold));
        fitText(g, note, juce::Rectangle<float>(36.0f, 6.0f, w - 36.0f, 14.0f), juce::Justification::centredRight, true);

        // 時間。録音中は録った長さ、それ以外は今の位置と全体の長さ
        const bool recording = view_.state == RecorderView::Recording;
        const auto main = recording ? clockText(view_.length) : clockText(view_.position, view_.length >= 3600.0);
        g.setColour(recording ? colour::red : colour::text);
        g.setFont(uiFont(17.0f, true));
        const float mainW = textWidth(main, uiFont(17.0f, true)) + 2.0f;
        fitText(g, main, juce::Rectangle<float>(0.0f, 24.0f, mainW, 24.0f), juce::Justification::centredLeft, false);
        if (!recording && view_.state != RecorderView::Empty) {
            // フォルダーのボタンの分だけ狭い。1 時間を超えて入らないときは字を小さくする（仕様書 2.67）
            const auto total = "/ " + clockText(view_.length);
            const float room = juce::jmax(0.0f, static_cast<float>(folder_.getX()) - 3.0f - (mainW + 4.0f));
            float size = 11.0f;
            const float need = textWidth(total, uiFont(size));
            if (need > room && need > 0.0f)
                size = juce::jmax(8.0f, size * room / need);
            g.setColour(colour::muted);
            g.setFont(uiFont(size));
            fitText(g, total, juce::Rectangle<float>(mainW + 4.0f, 24.0f, room, 24.0f), juce::Justification::centredLeft, false);
        }

        // テープの位置
        const juce::Rectangle<float> bar(0.0f, 53.0f, w, 6.0f);
        g.setColour(colour::track);
        g.fillRoundedRectangle(bar, 3.0f);
        const float fraction = static_cast<float>(barFraction(view_));
        if (fraction > 0.0f) {
            const auto filled = bar.withWidth(juce::jmax(6.0f, bar.getWidth() * fraction));
            if (recording) {
                g.setColour(colour::red.withAlpha(0.75f));
            } else {
                g.setGradientFill(juce::ColourGradient(colour::g1, bar.getTopLeft(), colour::g2, bar.getTopRight(), false));
            }
            g.fillRoundedRectangle(filled, 3.0f);
        }
    }

private:
    // 録音中は端まで塗って、テープが回っていることだけを見せる
    static double barFraction(const RecorderView& v)
    {
        if (v.state == RecorderView::Recording)
            return 1.0;
        return v.length > 0.0 ? juce::jlimit(0.0, 1.0, v.position / v.length) : 0.0;
    }

    MixerModel& model_;
    TransportButton record_, stop_, rewind_, play_, forward_, trash_, folder_;
    BoxButton save_;
    RecorderView view_;
    bool phonesNone_ = false;   // 仕様書 2.77
};

class MonitorPanel final : public juce::Component {
public:
    static constexpr int kWidth = 238;

    explicit MonitorPanel(MixerModel& model)
        : model_(model), area_(*this), recorder_(model), phones_(model.params().headphones, -6.0f), phonesValue_(phones_, ValueBox::Style::Plain), output_(11.0f, 6.0f), extra_(model)
    {
        addAndMakeVisible(output_);
        addAndMakeVisible(swatch_);   // 名前の前の ■（仕様書 2.98）
        swatch_.onChanged = [this] { repaint(); };   // 上の帯も描き直す（仕様書 2.141）
        addAndMakeVisible(extra_);    // OBS 以外の出力はモニターのいちばん下（仕様書 2.98）
        addAndMakeVisible(view_);
        addAndMakeVisible(recorder_);
        // モニターの行は録音機の上の枠に入れる。入らないときだけ縦のスクロールバーが出る（2026-11-08 ゆるいこ）
        view_.setViewedComponent(&area_, false);
        view_.setScrollBarsShown(true, false);
        view_.setScrollBarThickness(6);
        view_.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::never);
        output_.setTooltip(ja("ヘッドホンに出す ASIO の出力を選びます"));   // 仕様書 2.105
        // いちばん上に「なし」（仕様書 2.77）。その下は ASIO の出力の組だけ（2.80）
        output_.customMenu = [this] {
            model_.refreshDeviceLists();
            const auto choice = model_.headphoneMenu();
            juce::PopupMenu menu;
            for (int i = 0; i < choice.items.size(); ++i)
                menu.addItem(i + 1, choice.items[i], true, i == choice.selected);
            if (choice.items.isEmpty())
                menu.addItem(kNoChoice, ja("選べるものがありません"), false);
            return menu;
        };
        output_.onCustomChoice = [this](int chosen) {
            if (chosen != kNoChoice)
                model_.selectHeadphoneOutput(chosen - 1);
        };
        auto& p = model.params();
        for (int i = 0; i < kMonitorPointCount; ++i) {
            auto& row = rows_[static_cast<size_t>(i)];
            row.button = std::make_unique<MonitorButton>(p.monitorOn[static_cast<size_t>(i)], fixedText(i));
            row.slider = std::make_unique<HSlider>(p.monitorGain[static_cast<size_t>(i)]);
            row.value = std::make_unique<ValueBox>(*row.slider, ValueBox::Style::Plain);
            // 説明文（仕様書 2.105）
            row.button->setTooltip(ja("押すとこの音をヘッドホンで聞きます。もう一度押すと止めます"));
            row.slider->setHelp(ja("ヘッドホンで聞くこの音の量"));
            area_.addAndMakeVisible(*row.button);
            area_.addAndMakeVisible(*row.slider);
            area_.addAndMakeVisible(*row.value);
            row.button->onChange = [this] {
                model_.changed();
                layoutAll();
            };
            row.slider->onChange = [this] { model_.changed(); };
        }
        addAndMakeVisible(phones_);
        addAndMakeVisible(phonesValue_);
        phones_.onChange = [this] { model_.changed(); };
        phones_.setHelp(ja("ヘッドホン全体の音量"));   // 説明文（仕様書 2.105）
        if (model_.audioBackend().isNotEmpty())
            output_.setTooltip(ja("ヘッドホンをつないだ音声デバイスを選びます"));
    }

    SelectBox& output() { return output_; }
    OutputBox& extraOutput() { return extra_; }   // OBS 以外の出力（仕様書 2.98）
    ColourSwatch& swatch() { return swatch_; }
    HSlider& phones() { return phones_; }
    MonitorButton& button(MonitorPoint p) { return *rows_[static_cast<size_t>(p)].button; }
    RecorderPanel& recorder() { return recorder_; }
    juce::Viewport& rowsView() { return view_; }

    void setSends(const std::vector<SendInfo>& sends)
    {
        sends_ = sends;
        for (const auto& s : sends_)
            rows_[static_cast<size_t>(monitorPointOf(s))].button->setText(s.name);
        layoutAll();
    }

    void resized() override { layoutAll(); }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        if (skinOwnsColumns()) {
            // プレミアムスキンパックでは窓がモニターの列の地を描く（仕様書 2.106）
        } else if (skinStyle().gradientRing) {
            // 2 ピクセルのグラデーションの枠（160 度）
            g.setGradientFill(gradient3(bounds.getTopLeft(), bounds.getBottomRight()));
            g.fillRoundedRectangle(bounds, 10.0f);
            const auto inner = bounds.reduced(2.0f);
            g.setGradientFill(juce::ColourGradient(colour::top, inner.getTopLeft(), colour::bottom, inner.getBottomLeft(), false));
            g.fillRoundedRectangle(inner, 8.0f);
        } else {
            drawPanelBackground(g, bounds);
        }
        // ■ と同じ色の帯（仕様書 2.141）。クラシックのグラデーションの枠は角の丸みが 10
        drawTrackBand(g, bounds, swatch_.colourIndex(), !skinOwnsColumns() && skinStyle().gradientRing ? 10.0f : -1.0f);

        const float x = kPadX;
        const float w = bounds.getWidth() - kPadX * 2.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(15.0f, true));
        fitText(g, ja("モニター"), juce::Rectangle<float>(x + kNameShift, 7.0f, w - kNameShift, 20.0f), juce::Justification::centredLeft, false);   // ほかの列の名前と同じ高さ（仕様書 2.104）

        // ヘッドホンの出力と全体の音量は名前のすぐ下（仕様書 2.98・2026-11-15 ゆるいこ）
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, ja("出力"), juce::Rectangle<float>(x, static_cast<float>(output_.getY()), 30.0f, 24.0f), juce::Justification::centredLeft, false);
        fitText(g, ja("ヘッドホン全体"), juce::Rectangle<float>(x, static_cast<float>(phones_.getY()) - 3.0f, 72.0f, 22.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::sep);
        g.fillRect(x, static_cast<float>(topLineY_), w, 1.0f);
        g.fillRect(x, static_cast<float>(allY_), w, 1.0f);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, "Created by Yuruico Vaisravana", juce::Rectangle<float>(x, static_cast<float>(getHeight() - 22), w, 14.0f), juce::Justification::centred, false);
    }

    void tick(bool slowUpdate)
    {
        for (auto& row : rows_) {
            row.button->sync();
            row.slider->syncFromTarget();
            row.value->refresh();
        }
        phones_.syncFromTarget();
        phonesValue_.refresh();
        recorder_.update();
        if (slowUpdate) {
            swatch_.sync();
            extra_.update();
        }
        const auto note = wantedNote();
        const bool outputUnavailable = model_.audioBackend().isNotEmpty() && model_.phonesNone();
        if (model_.audioBackend().isNotEmpty()) {
            const bool canOutput = !outputUnavailable && model_.canSelectExtraOutput();
            extra_.setEnabled(canOutput);
            extra_.setAlpha(canOutput ? 1.0f : 0.4f);
        }
        if (note != noteKind_ || outputUnavailable != outputUnavailable_)
            layoutAll();
        if (slowUpdate) {
            const auto outputs = model_.headphoneOutputs();
            output_.setText(juce::isPositiveAndBelow(outputs.selected, outputs.items.size()) ? outputs.items[outputs.selected] : ja("出力を選ぶ"));
        }
    }

private:
    static constexpr float kPadX = 12.0f;
    static constexpr int kNoChoice = 9999;   // 「選べるものがありません」

    enum class Note { None, MasterHeard, Direct, DesktopMonitor };

    struct Row {
        std::unique_ptr<MonitorButton> button;
        std::unique_ptr<HSlider> slider;
        std::unique_ptr<ValueBox> value;
    };
    struct Group {
        int y;
        juce::String text;
    };

    // スクロールする中身。見出しと注意書きもここに描く
    class RowsArea final : public juce::Component {
    public:
        explicit RowsArea(MonitorPanel& owner) : owner_(owner) {}

        void paint(juce::Graphics& g) override
        {
            const float w = static_cast<float>(getWidth());
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            for (const auto& group : owner_.groups_)
                fitText(g, group.text, juce::Rectangle<float>(0.0f, static_cast<float>(group.y), w, 14.0f), juce::Justification::centredLeft, false);
            if (owner_.noteKind_ == Note::None)
                return;
            const auto box = owner_.noteBounds_.toFloat();
            const bool warn = owner_.noteKind_ == Note::MasterHeard;
            g.setColour(warn ? colour::warnBg : colour::noteBg);
            g.fillRoundedRectangle(box, 6.0f);
            g.setColour(warn ? colour::warnBorder : colour::noteEdge);
            g.drawRoundedRectangle(box.reduced(0.5f), 6.0f, 1.0f);
            g.setColour(warn ? colour::warnText : skinStyle().gradientRing ? colour::off : colour::muted);
            g.setFont(uiFont(10.0f));
            auto text = ja("デスクトップ音声はそのまま聞こえています。二重になる音は選べません");
            if (warn)
                text = ja("配信の音でPC の音を聞いて歌うと、ずれが残ります。歌うときはPC の音の行を聞いてください。");
            else if (owner_.noteKind_ == Note::DesktopMonitor)
                text = ja("PC の音は元の出力先でも鳴ります。モニターをオンにすると二重に聞こえることがあります");
            fitFittedText(g, text, owner_.noteBounds_.reduced(6, 3), juce::Justification::topLeft, 3, 1.0f);
        }

    private:
        MonitorPanel& owner_;
    };

    static juce::String fixedText(int point)
    {
        switch (point) {
            case VoicePre: return ja("VST 前");
            case VoicePost: return ja("VST 後");
            case OkePre: return ja("そのまま");
            case OkePost: return ja("VST・EQ 後");   // 内蔵 EQ は VST の後（仕様書 2.98）
            case MasterOut: return ja("VST 後");
            case BgmOut: return "BGM";
            default: return {};
        }
    }

    Note wantedNote() const
    {
        if (model_.audioBackend().isNotEmpty())
            return model_.okeDirect() ? Note::DesktopMonitor : Note::None;
        if (model_.okeDirect())
            return Note::Direct;
        return model_.params().monitorOn[MasterOut].load(std::memory_order_relaxed) ? Note::MasterHeard : Note::None;
    }

    // 中身の幅 w で行を並べて、要る高さを返す
    int layoutRows(int w)
    {
        groups_.clear();
        const bool direct = model_.okeDirect();
        const bool coreAudio = model_.audioBackend().isNotEmpty();
        outputUnavailable_ = coreAudio && model_.phonesNone();
        int y = 0;
        std::array<bool, kMonitorPointCount> shown{};
        const int step = 34;
        const auto addRow = [&](MonitorPoint point) {
            auto& row = rows_[static_cast<size_t>(point)];
            shown[static_cast<size_t>(point)] = true;
            row.button->setBounds(0, y, 84, 28);
            row.slider->setBounds(90, y + 6, w - 84 - 6 - 36, 16);
            row.value->setBounds(w - 30, y + 6, 30, 16);
            const bool pc = point == OkePre || point == OkePost;
            const bool blocked = coreAudio ? outputUnavailable_ || (!direct && pc)
                : direct && (pc || point == MasterOut);
            row.button->setBlocked(blocked);
            row.slider->setEnabled(!blocked);
            row.slider->setAlpha(blocked ? 0.35f : 1.0f);
            row.value->setAlpha(blocked ? 0.35f : 1.0f);
            y += step;
        };
        const auto addGroup = [&](const char* text) {
            groups_.push_back({y, ja(text)});
            y += 17;
        };
        addGroup("マイク");
        addRow(VoicePre);
        addRow(VoicePost);
        if (!sends_.empty()) {
            addGroup("追加");
            for (const auto& s : sends_)
                addRow(monitorPointOf(s));
        }
        addGroup("PC の音");
        addRow(OkePre);
        addRow(OkePost);
        addGroup("配信の音");
        addRow(MasterOut);
        for (size_t i = 0; i < rows_.size(); ++i) {
            rows_[i].button->setVisible(shown[i]);
            rows_[i].slider->setVisible(shown[i]);
            rows_[i].value->setVisible(shown[i]);
        }
        noteKind_ = wantedNote();
        noteBounds_ = {0, y + 2, w, noteKind_ == Note::Direct ? 34 : 44};
        return noteKind_ == Note::None ? y - 6 : noteBounds_.getBottom() + 2;
    }

    void layoutAll()
    {
        const int x = static_cast<int>(kPadX);
        const int w = getWidth() - x * 2;
        if (w <= 0)
            return;
        // 上から名前・ヘッドホンの出力・ヘッドホン全体・モニターの行・録音機・OBS 以外の出力（仕様書 2.98）
        swatch_.setBounds(x - 3, 11, ColourSwatch::kSize, ColourSwatch::kSize);
        output_.setBounds(x + 30, 36, w - 30, 24);
        phones_.setBounds(x + 74, 70, w - 74 - 36, 16);
        phonesValue_.setBounds(x + w - 30, 70, 30, 16);
        topLineY_ = 96;
        const int rowsTop = topLineY_ + 8;
        extra_.setBounds(x, getHeight() - 26 - 46, w, 46);
        allY_ = extra_.getY() - 10;
        recorder_.setBounds(x, allY_ - 10 - RecorderPanel::kHeight, w, RecorderPanel::kHeight);
        const int viewH = juce::jmax(0, recorder_.getY() - 10 - rowsTop);
        view_.setBounds(x, rowsTop, w, viewH);
        int needed = layoutRows(w);
        if (needed > viewH)
            needed = layoutRows(w - view_.getScrollBarThickness() - 4);   // スクロールバーの分を空ける
        area_.setSize(needed > viewH ? w - view_.getScrollBarThickness() - 4 : w, needed);
        area_.repaint();
        repaint();
    }

    MixerModel& model_;
    std::array<Row, kMonitorPointCount> rows_;
    std::vector<SendInfo> sends_;
    juce::Viewport view_;
    RowsArea area_;
    RecorderPanel recorder_;
    HSlider phones_;
    ValueBox phonesValue_;
    SelectBox output_;
    ColourSwatch swatch_{model_, kMonitorColourId};
    OutputBox extra_;
    int topLineY_ = 0, allY_ = 0;
    std::vector<Group> groups_;
    Note noteKind_ = Note::None;
    bool outputUnavailable_ = false;
    juce::Rectangle<int> noteBounds_;
};

// --- 上の帯（仕様書 10.5）。数字は今のサンプルレートとバッファだけ出す（2.23） ---------------

// 製品名の下の小さな文字（仕様書 2.68・2026-11-10 ゆるいこ）
inline constexpr const char* kSubtitle = "- Extra Stream Mixer -";

class TopBar final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit TopBar(MixerModel& model) : model_(model), asioPanel_(ja("ASIO 設定")), settings_(ja("設定")), driver_(12.0f, 6.0f), backend_(model.audioBackend())
    {
        driver_.setOnBar(true);
        asioPanel_.setOnBar(true);
        settings_.setOnBar(true);
        addAndMakeVisible(driver_);
        addAndMakeVisible(asioPanel_);
        addAndMakeVisible(settings_);
        driver_.items = [this] { auto list = model_.drivers(); for (auto& s : list) s = tr(s); return list; };
        driver_.onSelect = [this](int i) {
            const auto list = model_.drivers();
            if (juce::isPositiveAndBelow(i, list.size()))
                model_.selectDriver(list[i]);
        };
        asioPanel_.onClick = [this] { model_.showAsioPanel(); };
        settings_.onClick = [this] {
            if (onSettings)
                onSettings();
        };
        // 説明文（仕様書 2.105）
        driver_.setTooltip(ja("使う機材（ASIO のドライバーか USB マイクの接続）を選びます"));   // 一覧には WASAPI も入る（最終チェック 1 回目の G12）
        // 機材を開かずに始めた（--no-asio）ときも出す。update はドライバーの名前が変わったときだけ書くので、最初の空のままだと何も出なかった（v1.00 の検査 3 回目）
        driver_.setText(ja("ASIO を選んでください"));
        asioPanel_.setTooltip(ja("ASIO のドライバーの設定のウィンドウを開きます（バッファの大きさなど）"));   // 「窓」は「ウィンドウ」（仕様書 2.140）
        settings_.setTooltip(ja("設定ウィンドウを開きます（スキン・ホットキー・VST のフォルダなど）"));   // 仕様書 2.134
        if (backend_.isNotEmpty()) {
            driver_.setText(ja("音声デバイスを選ぶ"));
            driver_.setTooltip(ja("マイクとヘッドホンに使う音声デバイスを選びます"));
            asioPanel_.setVisible(false);
        }
    }

    std::function<void()> onSettings;

    // OBS のランプは v1.00 から配信の音の列に出す（仕様書 2.103）。上の帯では理由を出さない
    juce::String getTooltip() override { return tooltipAt(getMouseXYRelative()); }
    juce::String tooltipAt(juce::Point<int>) { return juce::SettableTooltipClient::getTooltip(); }

    // 上の帯に出す本体の版（仕様書 2.103）
    static juce::String versionText() { return "v" + juce::String(kAppVersion); }

    // 出しているのはドライバー・形式・ASIO か WASAPI かだけ。注意の言葉とミュートは 2.98 からセーブデータの段に出すので見ない
    // （v1.00 の最適化。前はミュートを押すたびと VST を調べる 1 本ごとに、上の帯を並べ直して描き直していた）
    void update(const TopInfo& info)
    {
        const bool same = info.driver == driverName_ && info.format == format_ && info.wasapi == wasapi_;
        if (same)
            return;
        // WASAPI のときは名前の前を「WASAPI」に、設定のボタンを Windows のサウンドの設定にする（仕様書 2.36）
        wasapi_ = info.wasapi;
        asioPanel_.setText(wasapi_ ? ja("サウンド設定") : ja("ASIO 設定"));
        driverName_ = info.driver;
        format_ = info.format;
        driver_.setText(info.driver.isNotEmpty() ? tr(info.driver)
            : backend_.isNotEmpty() ? ja("音声デバイスを選ぶ") : ja("ASIO を選んでください"));
        resized();
        repaint();
    }

    // ミュートのまま喋っているときの札の言葉（仕様書 2.64）。札はセーブデータの段に出す（2.98）
    static juce::String muteAlertText() { return ja("ミュート中です（声が入っています）"); }

    const BoxButton& panelButton() const { return asioPanel_; }
    const SelectBox& driverBox() const { return driver_; }   // 試験用
    juce::String kindShown() const
    {
        if (backend_.isNotEmpty())
            return backend_;
        return wasapi_ ? juce::String("WASAPI") : juce::String("ASIO");
    }

    void resized() override
    {
        const int h = getHeight();
        const int boxY = (h - 26) / 2;
        int x = 14 + brandWidth();
        x += 11 + 1 + 11;
        x += static_cast<int>(textWidth(kindShown(), uiFont(11.0f))) + 1 + 6;
        driver_.setBounds(x, boxY, 190, 26);
        x += 190 + 7;
        asioPanel_.setBounds(x, boxY, static_cast<int>(asioPanel_.preferredWidth()), 26);

        const int settingsW = static_cast<int>(settings_.preferredWidth());
        settings_.setBounds(getWidth() - 14 - settingsW, boxY, settingsW, 26);
    }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        drawBarBackground(g, bounds);
        const float h = bounds.getHeight();
        float x = 14.0f;

        // 製品名
        g.setColour(colour::text);
        g.setFont(uiFont(18.0f, true));
        fitText(g, brandName(), juce::Rectangle<float>(x, 7.0f, backend_.isEmpty() ? 130.0f : static_cast<float>(brandWidth()), 22.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.0f));
        fitText(g, kSubtitle, juce::Rectangle<float>(x, 28.0f, 160.0f, 14.0f), juce::Justification::centredLeft, false);
        x += static_cast<float>(brandWidth()) + 11.0f;
        g.setColour(colour::sep);
        g.fillRect(x, h * 0.5f - 13.0f, 1.0f, 26.0f);
        x += 12.0f;
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, kindShown(), juce::Rectangle<float>(x, 0.0f, textWidth(kindShown(), uiFont(11.0f)) + 2.0f, h), juce::Justification::centredLeft, false);
        float leftEnd = static_cast<float>(backend_.isNotEmpty() ? driver_.getRight() : asioPanel_.getRight()) + 10.0f;
        // 字の入った小さな箱。サンプルレートの欄と版の欄で同じ形
        const auto textBox = [&](const juce::String& text) {
            const auto font = uiFont(11.0f);
            const float w = textWidth(text, font) + 16.0f;
            const juce::Rectangle<float> box(leftEnd, h * 0.5f - 12.0f, w, 24.0f);
            if (skinStyle().gradientRing) {
                g.setColour(colour::offRow);
                g.fillRoundedRectangle(box, 6.0f);
                g.setColour(colour::frame);
                g.drawRoundedRectangle(box.reduced(0.5f), 6.0f, 1.0f);
            } else {
                drawBarBox(g, box, 6.0f, this);
            }
            g.setColour(colour::text);
            g.setFont(font);
            fitText(g, text, box, juce::Justification::centred, false);
            leftEnd = box.getRight() + 10.0f;
        };
        // 今のサンプルレートとバッファ（2.23・2026-11-07 ゆるいこ「ここに今のサンプルレートとバッファサイズを表示する欄を作ろう！」）
        if (format_.isNotEmpty())
            textBox(format_);
        // 本体の版は「設定」の左隣（仕様書 2.103・2.104）
        float right = static_cast<float>(settings_.getX()) - 8.0f;
        {
            const auto font = uiFont(11.0f);
            const float w = textWidth(versionText(), font) + 16.0f;
            const auto keep = leftEnd;
            leftEnd = right - w;
            textBox(versionText());
            versionArea_ = {right - w, h * 0.5f - 12.0f, w, 24.0f};
            right -= w + 10.0f;
            leftEnd = keep;
        }

        // いちごの帯（カワイイ）。上の帯の字に場所を譲る。入る幅があればいつも出す（仕様書 2.98）。
        // OBS のランプは v1.00 から配信の音の列に出す（仕様書 2.103）
        if (skinStyle().strawberries) {
            const float bandRight = right - 20.0f;
            const float bandW = juce::jmin(236.0f, bandRight - leftEnd - 12.0f);
            if (bandW >= 120.0f)
                drawGinghamBand(g, {leftEnd + juce::jmax(6.0f, (bandRight - leftEnd - bandW) * 0.5f), h * 0.5f - 12.0f, bandW, 24.0f});
        }

        // 注意の言葉とミュートの札はセーブデータの段の右に出す。上の帯には何も出さない（仕様書 2.98）
    }

public:
    juce::Rectangle<float> versionAreaForTest() const { return versionArea_; }

private:
    juce::Rectangle<float> versionArea_;
    // 製品名は 2 行のうち長いほうに合わせる
    const char* brandName() const { return backend_.isNotEmpty() ? "Unleashing Cross" : "Unleashing"; }
    int brandWidth() const { return juce::roundToInt(juce::jmax(textWidth(brandName(), uiFont(18.0f, true)), textWidth(kSubtitle, uiFont(10.0f)))) + 1; }

    MixerModel& model_;
    BoxButton asioPanel_, settings_;
    SelectBox driver_;
    juce::String backend_;
    juce::String driverName_, format_;
    bool wasapi_ = false;
};

// セーブデータの欄（仕様書 10.9）
class SaveBar final : public juce::Component {
public:
    static constexpr int kWidth = 262;
    static constexpr int kHeight = 22;

    explicit SaveBar(MixerModel& model) : model_(model), select_(11.0f, 6.0f), save_(ja("保存"))
    {
        addAndMakeVisible(select_);
        addAndMakeVisible(save_);
        save_.setFontSize(11.0f);
        select_.customMenu = [this] { return buildMenu(); };
        select_.onCustomChoice = [this](int id) { choose(id); };
        // 説明文（仕様書 2.105）
        select_.setTooltip(ja("セーブデータを切り替えます。名前の変更・別名で保存・バックアップもここから"));
        save_.setTooltip(ja("今の状態をこのセーブデータに保存します"));
        save_.onClick = [this] {
            if (onSave)
                onSave();
        };
        update();
    }

    std::function<void()> onSave, onSaveAs, onRename, onDelete, onBackup, onImport;
    std::function<void(const juce::String&)> onSwitch;

    void update()
    {
        const auto info = model_.saves();
        const auto name = info.current.isEmpty() ? ja("名前なし") : info.current;
        // 名前・＊・欄の幅・スキン（字の形）が前と同じなら出す字も同じ。1 秒に 5 回、長い名前を 1 字ずつ測り直していた（最終チェック 1 回目の F3）
        if (shownKnown_ && name == shownFor_ && info.modified == shownModified_ && select_.getWidth() == shownWidth_ && skinGeneration() == shownSkin_)
            return;
        shownKnown_ = true;
        shownFor_ = name;
        shownModified_ = info.modified;
        shownWidth_ = select_.getWidth();
        shownSkin_ = skinGeneration();
        if (!info.modified) {
            select_.setText(name);
            return;
        }
        // 長い名前でも ＊ が見えるように、名前の方を詰める
        const auto mark = ja(" ＊");
        const auto font = uiFont(11.0f);
        const float room = static_cast<float>(select_.getWidth()) - 30.0f - textWidth(mark, font);
        auto shown = name;
        // 名前は人が付けた字なので、字そのものの幅で測る。訳と同じ字の名前（「Default」など）を日本語の幅で測らない（仕様書 2.146）
        if (select_.getWidth() > 0 && rawTextWidth(shown, font) > room) {
            const auto dots = juce::String::fromUTF8("…");
            while (shown.length() > 1 && rawTextWidth(shown + dots, font) > room)
                shown = shown.dropLastCharacters(1);
            shown += dots;
        }
        select_.setText(shown + mark);
    }

    const juce::String& shownName() const { return select_.text(); }
    juce::Component& saveButton() { return save_; }

    void paint(juce::Graphics& g) override
    {
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, ja("セーブデータ"), getLocalBounds().withWidth(kLabelWidth).toFloat(), juce::Justification::centredLeft, false);
    }

    void resized() override
    {
        select_.setBounds(kLabelWidth, 0, 120, kHeight);
        save_.setBounds(select_.getRight() + 6, 0, getWidth() - select_.getRight() - 6, kHeight);
    }

private:
    static constexpr int kLabelWidth = 70;
    enum { kSaveAs = 1, kRename = 2, kDelete = 3, kBackup = 4, kImport = 5, kNone = 9, kFirstName = 100 };

public:
    // 試験で使う。一覧のメニューと同じ番号
    juce::PopupMenu menuForTest() { return buildMenu(); }

private:

    juce::PopupMenu buildMenu()
    {
        model_.refreshSaves();
        const auto info = model_.saves();
        names_ = info.names;
        juce::PopupMenu menu;
        for (int i = 0; i < names_.size(); ++i)
            menu.addItem(kFirstName + i, names_[i], true, names_[i].equalsIgnoreCase(info.current));   // ファイル名と同じく大文字と小文字を区別しない（仕様書 2.146）
        if (names_.isEmpty())
            menu.addItem(kNone, ja("セーブデータはまだありません"), false);
        menu.addSeparator();
        menu.addItem(kSaveAs, ja("複製する…"));   // 今の状態を別の名前で残して、それを開く（仕様書 11.1）
        menu.addItem(kRename, ja("名前を変える…"), info.current.isNotEmpty());
        menu.addItem(kDelete, ja("削除…"), info.current.isNotEmpty());
        // 設定をバックアップ・読み込む（仕様書 2.70）。エクスポートとインポートの言葉は使わない
        menu.addSeparator();
        menu.addItem(kBackup, ja("設定をバックアップ…"));
        menu.addItem(kImport, ja("設定を読み込む…"));
        return menu;
    }

    void choose(int id)
    {
        if (id >= kFirstName) {
            const auto name = names_[id - kFirstName];
            if (!name.equalsIgnoreCase(model_.saves().current) && onSwitch)
                onSwitch(name);
        } else if (id == kSaveAs && onSaveAs) {
            onSaveAs();
        } else if (id == kRename && onRename) {
            onRename();
        } else if (id == kDelete && onDelete) {
            onDelete();
        } else if (id == kBackup && onBackup) {
            onBackup();
        } else if (id == kImport && onImport) {
            onImport();
        }
    }

    MixerModel& model_;
    SelectBox select_;
    BoxButton save_;
    juce::StringArray names_;
    // 最後に欄の字を作ったときの名前・＊・欄の幅・スキン（最終チェック 1 回目の F3）
    juce::String shownFor_;
    bool shownModified_ = false;
    bool shownKnown_ = false;
    int shownWidth_ = -1;
    int shownSkin_ = -1;
};

// セーブデータの右の段（仕様書 10.11・2.98）。保存の隣に音量テストと休憩。時計と今の曲の名前はやめて、
// 右の方に注意の言葉とミュートの札を出す（2026-11-15 ゆるいこ）
class InfoBar final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer {
public:
    static constexpr int kHeight = 22;

    explicit InfoBar(MixerModel& model) : model_(model), check_(ja("音量テスト")), topMost_(ja("最前面化"))
    {
        addAndMakeVisible(button_);
        addAndMakeVisible(check_);
        // 最前面化（仕様書 2.105）。全ミュートの右
        addAndMakeVisible(topMost_);
        topMost_.setFontSize(11.0f);
        topMost_.setTooltip(ja("Unleashing のウィンドウをほかのウィンドウより前に出したままにします。もう一度押すと戻ります"));   // 仕様書 2.140
        topMost_.onClick = [this] {
            model_.setAlwaysOnTop(!model_.alwaysOnTop());
            topMost_.setAccent(model_.alwaysOnTop());
        };
        topMost_.setAccent(model_.alwaysOnTop());
        button_.owner = this;
        // 配信前の音合わせ（仕様書 2.66）。休憩中は押せない
        check_.setFontSize(11.0f);
        check_.onClick = [this] {
            if (!model_.onBreak() && onSoundCheck)
                onSoundCheck();
        };
        update();
    }

    std::function<void()> onSoundCheck;
    BoxButton& soundCheckButton() { return check_; }

    class BreakButton final : public juce::Component, public juce::SettableTooltipClient {
    public:
        BreakButton()
        {
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
            setTooltip(ja("全部のトラックをまとめてミュートします。もう一度押すと押す前の状態に戻ります"));
        }

        void paint(juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat();
            const bool on = owner != nullptr && owner->model_.onBreak();
            const char* part = on ? "muteOn" : "button";   // プレミアムスキンパック（仕様書 2.106）
            if (drawSkinPart(g, part, r, this)) {
            } else if (on) {
                g.setColour(colour::red);
                g.fillRoundedRectangle(r, 6.0f);
            } else {
                drawWhiteBox(g, r, 6.0f);
            }
            g.setColour(skinText(part, on ? juce::Colours::white : colour::text, this));
            g.setFont(uiFont(11.0f, true));
            fitText(g, on ? ja("全ミュート中") : ja("全ミュート"), r, juce::Justification::centred, false);   // 0.35 までは「休憩」（仕様書 2.104）
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            if (e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()) && owner != nullptr) {
                owner->model_.setBreak(!owner->model_.onBreak());
                repaint();
            }
        }

        InfoBar* owner = nullptr;
    };

    BreakButton& breakButton() { return button_; }
    BoxButton& topMostButton() { return topMost_; }

    static juce::String masterMuteText() { return ja("配信の音をミュート中"); }

    // 上の帯から移した注意の言葉（仕様書 2.98・10.6）
    void setWarnings(const juce::String& problem, const juce::String& notice)
    {
        if (problem == problem_ && notice == notice_)
            return;
        problem_ = problem;
        notice_ = notice;
        setTooltip(problem_.isNotEmpty() ? problem_ : notice_);   // 狭い窓で切れた言葉も読めるように
        repaint();
    }

    // ミュートのまま喋っているとき（仕様書 2.64）。赤い札を点滅させて言葉を変える
    void setMuteAlert(bool on)
    {
        if (on == muteAlert_)
            return;
        muteAlert_ = on;
        blinkOn_ = true;
        if (on)
            startTimer(500);
        else
            stopTimer();
        repaint();
    }
    bool muteAlertShown() const { return muteAlert_; }
    juce::Rectangle<float> muteTagForTest() const { return muteTag_; }
    juce::Rectangle<float> masterTagForTest() const { return masterTag_; }
    juce::Rectangle<float> problemTagForTest() const { return problemTag_; }
    // 注意の言葉を出せる左の端（休憩のボタンの右）
    float warningsLeft() const { return static_cast<float>(topMost_.getRight()) + 14.0f; }

    void update()
    {
        const bool breakOn = model_.onBreak();
        const auto& p = model_.params();
        // 声のミュートの札（仕様書 2.115）。どこへも出ていない列があれば「ミュート中」、なければ配信だけ・配信以外の順
        const int strips = p.voiceSplit.load(std::memory_order_relaxed) ? 2 : 1;
        int muted = 0;
        for (int s = 0; s < strips; ++s) {
            const auto v = voiceMuteState(p, s);
            const int kind = v.both ? 1 : v.stream ? 2 : v.other && v.usable ? 3 : 0;
            if (kind != 0 && (muted == 0 || kind < muted))
                muted = kind;
        }
        const bool masterMuted = p.masterMute.load(std::memory_order_relaxed);
        if (muted != muted_ || masterMuted != masterMuted_) {
            muted_ = muted;
            masterMuted_ = masterMuted;
            repaint();
        }
        if (breakOn != breakShown_) {
            breakShown_ = breakOn;
            button_.repaint();
        }
        if (topMost_.accent() != model_.alwaysOnTop())
            topMost_.setAccent(model_.alwaysOnTop());
        const bool canCheck = !breakOn && (model_.audioBackend().isEmpty() || !model_.phonesNone());
        if (check_.isEnabled() != canCheck) {
            check_.setEnabled(canCheck);
            check_.setAlpha(canCheck ? 1.0f : 0.4f);
        }
        if (const auto tip = breakOn ? ja("全ミュート中は測れません") : ja("配信に流れる音と声の大きさを 10 秒測って、目安を出します"); tip != checkTip_) {
            checkTip_ = tip;
            check_.setTooltip(tip);
        }
    }

    // 右端から「配信の音をミュート中」→「ミュート中」→ 理由の札（仕様書 2.98）
    void paint(juce::Graphics& g) override
    {
        const float h = static_cast<float>(getHeight());
        float right = static_cast<float>(getWidth());
        const float leftEnd = warningsLeft();
        const auto tagFont = uiFont(12.0f, true);
        muteTag_ = {};
        masterTag_ = {};
        problemTag_ = {};
        const auto redTag = [&](const juce::String& text, bool solid) {
            const float w = textWidth(text, tagFont) + 16.0f;
            const juce::Rectangle<float> tag(right - w, 0.0f, w, h);
            if (tag.getX() < leftEnd)
                return juce::Rectangle<float>();
            g.setColour(solid ? colour::red : colour::warnBg);
            g.fillRoundedRectangle(tag, 6.0f);
            if (!solid) {
                g.setColour(colour::red);
                g.drawRoundedRectangle(tag.reduced(0.75f), 6.0f, 1.5f);
            }
            g.setColour(solid ? juce::Colours::white : colour::red);
            g.setFont(tagFont);
            fitText(g, text, tag, juce::Justification::centred, false);
            right = tag.getX() - 8.0f;
            return tag;
        };
        if (masterMuted_)
            masterTag_ = redTag(masterMuteText(), true);
        if (muted_ != 0) {
            // 声が入っているときは長い言葉にする（2.64）。入らないときは短い言葉のまま点滅だけさせる
            const bool solid = !muteAlert_ || blinkOn_;
            const bool longFits = right - (textWidth(TopBar::muteAlertText(), tagFont) + 16.0f) - leftEnd >= (problem_.isEmpty() ? 0.0f : 110.0f);
            muteTag_ = redTag(muteAlert_ && longFits ? TopBar::muteAlertText() : muteTagText(muted_), solid);
        }
        if (problem_.isNotEmpty() || notice_.isNotEmpty()) {
            const bool problem = problem_.isNotEmpty();
            const auto& text = problem ? problem_ : notice_;
            const auto font = uiFont(11.0f, true);
            const float w = juce::jmin(textWidth(text, font) + 16.0f, right - leftEnd);
            if (w > 40.0f) {
                const juce::Rectangle<float> tag(right - w, 0.0f, w, h);
                problemTag_ = tag;
                g.setColour(problem ? colour::warnBg : colour::offRow);
                g.fillRoundedRectangle(tag, 6.0f);
                g.setColour(problem ? colour::warnBorder : colour::frame);
                g.drawRoundedRectangle(tag.reduced(0.5f), 6.0f, 1.0f);
                g.setColour(problem ? colour::warnText : colour::text);
                g.setFont(font);
                // 入らないときは 80 % まで詰めて、それでも入らなければ「…」で切る。乗せると全部読める
                fitFittedText(g, text, tag.reduced(7.0f, 1.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
            }
        }
    }

    // 保存の隣に音量テスト・休憩の順（仕様書 2.98・2026-11-15 ゆるいこ）
    void resized() override
    {
        // 「音量テスト」は 5 文字で 70 に収まらないので、文字に合わせて広げる（2.89）
        const int checkW = std::max(70, static_cast<int>(std::ceil(check_.preferredWidth())));
        check_.setBounds(0, 0, checkW, getHeight());
        // 「全ミュート中」が入る幅（仕様書 2.104）
        const int breakW = static_cast<int>(std::ceil(textWidth(ja("全ミュート中"), uiFont(11.0f, true)))) + 16;
        button_.setBounds(check_.getRight() + 6, 0, breakW, getHeight());
        const int topW = std::max(70, static_cast<int>(std::ceil(topMost_.preferredWidth())));
        topMost_.setBounds(button_.getRight() + 6, 0, topW, getHeight());
    }

private:
    void timerCallback() override
    {
        blinkOn_ = !blinkOn_;
        repaint();
    }

    MixerModel& model_;
    BreakButton button_;
    BoxButton check_;
    BoxButton topMost_;   // 最前面化（仕様書 2.105）
    juce::String checkTip_;
    juce::String problem_, notice_;
    juce::Rectangle<float> muteTag_, masterTag_, problemTag_;
    bool breakShown_ = false;
    int muted_ = 0;   // 0 なし・1 両方（どこへも出ていない）・2 配信だけ・3 配信以外（仕様書 2.115）
    bool masterMuted_ = false;
    bool muteAlert_ = false;
    bool blinkOn_ = true;

public:
    static juce::String muteTagText(int kind)
    {
        return kind == 2 ? ja("配信だけミュート中") : kind == 3 ? ja("配信以外をミュート中") : ja("ミュート中");
    }
    int muteKindForTest() const { return muted_; }
};

} // namespace unleashing::ui
