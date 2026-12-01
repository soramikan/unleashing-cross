// 窓の上に重ねる画面：VST の一覧・設定（仕様書 10.7）・前回が正常に終わらなかったとき（9.4）。
#pragma once

#include <JuceHeader.h>

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <vector>

#include "Controls.h"
#include "MixerModel.h"
#include "Panels.h"
#include "SoundCheck.h"
#include "Theme.h"

namespace unleashing::ui {

// 小窓の「閉じる」の説明文（仕様書 2.105）
inline juce::String closeTip() { return ja("このウィンドウを閉じます。Esc でも閉じます"); }   // 説明書の呼び方（仕様書 2.134）
inline juce::String keyTip() { return ja("押してからキーを押すと、このキーを決められます（1〜3 個の組み合わせ）。Esc でやめます"); }
inline juce::String clearKeyTip() { return ja("このキーを外します"); }

class Overlay : public juce::Component {
public:
    explicit Overlay(juce::Rectangle<int> panel, bool closable = true) : panel_(panel), closable_(closable) { setWantsKeyboardFocus(true); }

    std::function<void()> onClose;

    void paint(juce::Graphics& g) override
    {
        g.fillAll(colour::scrim);
        const auto r = panel_.toFloat();
        noteSkinPart(this, "popup", r);
        if (const auto* part = skinResolve("popup")) {
            // スキンパック（仕様書 2.105）。光のはみ出しと飾り（2.106）
            const auto o = part->outset;
            drawNineSlice(g, *part, r.withTrimmedLeft(static_cast<float>(-o[0])).withTrimmedTop(static_cast<float>(-o[1])).withTrimmedRight(static_cast<float>(-o[2])).withTrimmedBottom(static_cast<float>(-o[3])));
        } else {
            g.setColour(colour::popup);
            g.fillRoundedRectangle(r, 12.0f);
            g.setColour(colour::frame);
            g.drawRoundedRectangle(r.reduced(0.5f), 12.0f, 1.0f);
        }
        drawSkinDecor(g, "popup", r);
        paintPanel(g, r);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (closable_ && !panel_.contains(e.getPosition()))
            close();
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (closable_ && key == juce::KeyPress::escapeKey) {
            close();
            return true;
        }
        return false;
    }

protected:
    virtual void paintPanel(juce::Graphics&, juce::Rectangle<float>) {}

    void close()
    {
        if (onClose)
            onClose();
    }

    juce::Rectangle<int> panel_;

private:
    bool closable_;
};

// --- チャンネルストリップの小窓（仕様書 5.9）--------------------------------------------

class ChannelStripPanel final : public Overlay {
public:
    static constexpr int kKnobWidth = 96;
    static constexpr int kPad = 20;
    static constexpr int kHeight = 190;

    ChannelStripPanel(MixerModel& model, int fxIndex, const juce::String& stripName, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kPad * 2 + kKnobWidth * kKnobs, kHeight).withCentre(area.getCentre())), title_(stripName + ja(" の内蔵フィルタ")), close_(ja("閉じる"))
    {
        close_.setTooltip(closeTip());
        auto& fx = model.params().stripFx[static_cast<size_t>(fxIndex)];
        const auto add = [&](std::atomic<float>& target, Knob::Spec spec) {
            knobs_.push_back(std::make_unique<Knob>(target, std::move(spec)));
            addAndMakeVisible(*knobs_.back());
            knobs_.back()->onChange = [&model] { model.changed(); };
        };
        // リバーブ以外の 5 つは名前の左のチェックで部分ごとに切れる（v0.25）
        add(fx.highPassHz, {ja("ハイパス"), 0.0f, 150.0f, 80.0f, false, [](float v) { return v < 1.0f ? juce::String("OFF") : juce::String(juce::roundToInt(v)) + " Hz"; }, 1.0f, &fx.highPassOn});
        add(fx.expanderRatio, {ja("エキスパンダー"), 1.0f, 20.0f, 2.1f, true, [](float v) { return juce::String(v, 1) + ":1"; }, 1.0f, &fx.expanderOn});
        add(fx.compReduction, {ja("コンプレッサー"), 0.0f, 100.0f, 0.0f, false, [](float v) { return juce::String(juce::roundToInt(v)); }, 1.0f, &fx.compOn});
        add(fx.compGainDb, {ja("ゲイン"), 0.0f, 30.0f, 0.0f, false, [](float v) { return juce::String(v, 1) + " dB"; }, 1.0f, &fx.gainOn});
        add(fx.deEssThresholdDb, {ja("ディエッサー"), -60.0f, 0.0f, -20.0f, false, [](float v) { return formatDb(v, true); }, 1.0f, &fx.deEssOn});
        // 内蔵リバーブの強さと長さは、内蔵リバーブの行の「設定」の小窓へ移した（2.23・2026-11-07 ゆるいこ）
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.onClick = [this] { close(); };
    }

    int knobCount() const { return static_cast<int>(knobs_.size()); }
    Knob& knob(int i) { return *knobs_[static_cast<size_t>(i)]; }

    void resized() override
    {
        // 同じ幅で均等に並べる
        int x = panel_.getX() + kPad;
        for (auto& k : knobs_) {
            k->setBounds(x, panel_.getY() + 46, kKnobWidth, kHeight - 46 - 14);
            x += kKnobWidth;
        }
        close_.setBounds(panel_.getRight() - kPad - 58, panel_.getY() + 14, 58, 24);
    }

private:
    static constexpr int kKnobs = 5;

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getY() + 12.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f - 64.0f, 28.0f), juce::Justification::centredLeft, true);
    }

    juce::String title_;
    BoxButton close_;
    std::vector<std::unique_ptr<Knob>> knobs_;
};

// --- 内蔵リバーブの小窓（仕様書 5.11・2.23）。内蔵リバーブの行の「設定」で開く --------------------

class ReverbPanel final : public Overlay {
public:
    static constexpr int kKnobWidth = 110;
    static constexpr int kPad = 20;
    static constexpr int kHeight = 190;

    ReverbPanel(MixerModel& model, int fxIndex, const juce::String& stripName, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kPad * 2 + kKnobWidth * 2 + 60, kHeight).withCentre(area.getCentre())), title_(stripName + ja(" の内蔵リバーブ")), close_(ja("閉じる"))
    {
        close_.setTooltip(closeTip());
        auto& fx = model.params().stripFx[static_cast<size_t>(fxIndex)];
        const auto add = [&](std::atomic<float>& target, Knob::Spec spec) {
            knobs_.push_back(std::make_unique<Knob>(target, std::move(spec)));
            addAndMakeVisible(*knobs_.back());
            knobs_.back()->onChange = [&model] { model.changed(); };
        };
        // ON/OFF は列のボタン。強さと長さはここで決める（v0.27 までは内蔵フィルタの小窓にあった）
        // ダブルクリックは初期値の 60 に戻す（仕様書 2.97）
        add(fx.reverbAmount, {ja("強さ"), 0.0f, 1.0f, kReverbStartAmount, false, [](float v) { return juce::String(juce::roundToInt(v * 100.0f)); }, 0.01f});
        add(fx.reverbSeconds, {ja("長さ"), 0.5f, 3.0f, 1.5f, false, [](float v) { return juce::String(v, 1) + ja(" 秒"); }});
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.onClick = [this] { close(); };
    }

    int knobCount() const { return static_cast<int>(knobs_.size()); }
    Knob& knob(int i) { return *knobs_[static_cast<size_t>(i)]; }

    void resized() override
    {
        int x = panel_.getX() + kPad + 30;
        for (auto& k : knobs_) {
            k->setBounds(x, panel_.getY() + 46, kKnobWidth, kHeight - 46 - 14);
            x += kKnobWidth;
        }
        close_.setBounds(panel_.getRight() - kPad - 58, panel_.getY() + 14, 58, 24);
    }

private:
    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getY() + 12.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f - 64.0f, 28.0f), juce::Justification::centredLeft, true);
    }

    juce::String title_;
    BoxButton close_;
    std::vector<std::unique_ptr<Knob>> knobs_;
};

// 別の入力のずれ調整（仕様書 2.142）。詳しい情報の「PC の音の微調整」と同じ形のボタンで、−300〜＋300 ms
class TrimPanel final : public Overlay {
public:
    static constexpr int kPad = 20;
    static constexpr int kWidth = 420;
    static constexpr int kHeight = 200;

    TrimPanel(MixerModel& model, int slot, const juce::String& stripName, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kWidth, kHeight).withCentre(area.getCentre())), model_(model), slot_(slot), title_(stripName + ja(" のずれ調整")),
          down10_(ja("−10")), down_(ja("−1")), up_(ja("＋1")), up10_(ja("＋10")), reset_(ja("0 に戻す")), close_(ja("閉じる"))
    {
        for (auto* b : {&down10_, &down_, &up_, &up10_, &reset_, &close_})
            addAndMakeVisible(b);
        close_.setFontSize(11.0f);
        // 説明文（仕様書 2.105）
        close_.setTooltip(closeTip());
        down10_.setTooltip(ja("このトラックのずれ調整を 10 ms 減らします"));
        down_.setTooltip(ja("このトラックのずれ調整を 1 ms 減らします"));
        up_.setTooltip(ja("このトラックのずれ調整を 1 ms 増やします"));
        up10_.setTooltip(ja("このトラックのずれ調整を 10 ms 増やします"));
        reset_.setTooltip(ja("このトラックのずれ調整を 0 ms に戻します"));
        down10_.onClick = [this] { step(-10); };
        down_.onClick = [this] { step(-1); };
        up_.onClick = [this] { step(1); };
        up10_.onClick = [this] { step(10); };
        reset_.onClick = [this] {
            model_.setSlotTrimMs(slot_, 0);
            repaint();
        };
        close_.onClick = [this] { close(); };
    }

    // 試験用
    BoxButton& down10() { return down10_; }
    BoxButton& down() { return down_; }
    BoxButton& up() { return up_; }
    BoxButton& up10() { return up10_; }
    BoxButton& reset() { return reset_; }
    BoxButton& closeButton() { return close_; }
    const juce::String& title() const { return title_; }

    void resized() override
    {
        const int y = panel_.getY() + 92;
        const int x = panel_.getX() + kPad;
        down10_.setBounds(x, y, 44, 28);
        down_.setBounds(x + 48, y, 40, 28);
        up_.setBounds(x + 92, y, 40, 28);
        up10_.setBounds(x + 136, y, 44, 28);
        reset_.setBounds(x + 184, y, 80, 28);
        close_.setBounds(panel_.getRight() - kPad - 58, panel_.getY() + 14, 58, 24);
    }

private:
    void step(int ms)
    {
        model_.setSlotTrimMs(slot_, model_.slotTrimMs(slot_) + ms);
        repaint();
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + static_cast<float>(kPad);
        const float w = r.getWidth() - static_cast<float>(kPad) * 2.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(x, r.getY() + 12.0f, w - 64.0f, 28.0f), juce::Justification::centredLeft, true);
        g.setColour(colour::muted);
        g.setFont(uiFont(12.0f));
        fitText(g, ja("ずれ調整"), juce::Rectangle<float>(x, r.getY() + 52.0f, 70.0f, 28.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::text);
        g.setFont(uiFont(14.0f, true));
        fitText(g, TrimRow::valueText(model_.slotTrimMs(slot_)), juce::Rectangle<float>(x + 70.0f, r.getY() + 52.0f, 120.0f, 28.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.5f));
        // 「、」は一文に 2 つまで
        const juce::String lines[] = {
            ja("＋はこのトラックの音を配信で遅らせます（−300〜＋300 ms）。"),
            ja("− は早めます。早めるとほかの音が遅れるので、配信の音全体が遅れます。"),
            ja("配信・録音機・OBS 以外の出力に効きます。ヘッドホンには効きません。"),
        };
        float y = r.getY() + 132.0f;
        for (const auto& line : lines) {
            fitText(g, line, juce::Rectangle<float>(x, y, w, 16.0f), juce::Justification::centredLeft, true);
            y += 17.0f;
        }
    }

    MixerModel& model_;
    int slot_;
    juce::String title_;
    BoxButton down10_, down_, up_, up10_, reset_, close_;
};

// --- キーを入れる（仕様書 2.101）------------------------------------------------------

// 鎖のマーク。同じキーや重なる組の行のキーのボタンの左に出す。触れると一緒に動く行を出す。
// 被っていても全部動くので、警告の色にはしない（2026-11-16 ゆるいこ「警告は出ないけど鎖みたいなマークが出て被っていること自体はわかるようにしよう」）
class ChainMark final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int kSize = 18;

    void setLinks(const juce::String& text)
    {
        setVisible(text.isNotEmpty());
        setTooltip(text);
    }

    void paint(juce::Graphics& g) override
    {
        const auto c = getLocalBounds().toFloat().getCentre();
        juce::Path p;
        p.addRoundedRectangle(-7.5f, -2.75f, 9.0f, 5.5f, 2.75f);
        p.addRoundedRectangle(-1.5f, -2.75f, 9.0f, 5.5f, 2.75f);
        p.applyTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::pi * 0.25f).translated(c.x, c.y));
        g.setColour(colour::muted);
        g.strokePath(p, juce::PathStrokeType(1.5f));
    }
};

// キーを入れている間の見張り。組みたいキーを全部押してから離すと onDone に Code を渡す。
// キーは本体のフックが受け取るので、JUCE の keyPressed では受け取らない（X + L + T や Ctrl だけも入る）
class KeyCaptureWatch final : private juce::Timer {
public:
    explicit KeyCaptureWatch(MixerModel& model) : model_(model) {}
    ~KeyCaptureWatch() override { stop(); }

    std::function<void(unsigned key)> onDone;
    std::function<void(const juce::String& reason)> onRefused;
    std::function<void()> onCancelled;
    std::function<void()> onChanged;   // 押しているキーが変わった

    // 登録してあるキーを押しても働きが動かないように、入れている間は全部のキーを止めておく
    void start()
    {
        if (!active_)
            model_.pauseHotkeys(true);
        active_ = true;
        held_.clear();
        model_.beginKeyCapture();
        startTimerHz(60);
    }
    void stop()
    {
        if (!active_)
            return;
        active_ = false;
        stopTimer();
        held_.clear();
        model_.endKeyCapture();
        model_.pauseHotkeys(false);
    }
    bool active() const { return active_; }
    const juce::String& heldText() const { return held_; }
    void pollForTest() { timerCallback(); }
    // 試験用：本物のキーを押さずに、入れ終わった形にする（key が 0 ならやめた形）
    void finishForTest(unsigned key)
    {
        if (!active_)
            return;
        stop();
        if (key == 0) {
            if (onCancelled)
                onCancelled();
        } else if (onDone) {
            onDone(key);
        }
    }

    static juce::String waitingText() { return ja("組みたいキーを全部押してから離してください（3 つまで）。Esc でやめます"); }
    static juce::String tooManyText() { return ja("キーは 3 つまでです"); }

private:
    void timerCallback() override
    {
        if (!active_)
            return;
        const auto v = model_.keyCapture();
        if (v.text != held_) {
            held_ = v.text;
            if (onChanged)
                onChanged();
        }
        if (v.phase == ChordCapture::Done) {
            stop();
            if (onDone)
                onDone(v.key);
        } else if (v.phase == ChordCapture::TooMany) {
            stop();
            if (onRefused)
                onRefused(tooManyText());
        } else if (v.phase == ChordCapture::Cancelled) {
            stop();
            if (onCancelled)
                onCancelled();
        }
    }

    MixerModel& model_;
    bool active_ = false;
    juce::String held_;
};

// --- ポン出しの詳細設定とキー設定の小窓（仕様書 5.10・2.126）--------------------------------
// 上に「効果音の詳細設定」（再生中に同じボタンを押した時）、その下にキー設定。BGM の小窓と同じ形

class PadKeysPanel final : public Overlay {
public:
    static constexpr int kPad = 20;
    static constexpr int kRowHeight = 30;
    static constexpr int kDetailTop = 50;
    static constexpr int kDetailRow = 30;
    static constexpr int kKeysHeading = kDetailTop + kDetailRow + 8;
    static constexpr int kTop = kKeysHeading + 36;   // キーの行の上
    static constexpr int kBottom = 44;
    static constexpr int kControlLeft = 216;   // 詳細設定の部品の左（小窓の左から）

    PadKeysPanel(MixerModel& model, int slot, const juce::String& name, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 470, kTop + kRowHeight * PadPlayer::kPads + kBottom).withCentre(area.getCentre())), model_(model), slot_(slot),
          title_(name + ja(" の詳細設定")), keysTitle_(name + ja(" のキー設定")), close_(ja("閉じる")), stopMode_(!model.padOverlap(slot)),
          overlap_(stopMode_, ja("再生停止"), ja("重ねて再生"), 0.5f)
    {
        // 再生中に同じボタンを押した時（仕様書 2.126）。左が再生停止（今までの動き）
        addAndMakeVisible(overlap_);
        overlap_.setTooltip(ja("再生停止：鳴っている行をもう一度押すと止まります\n重ねて再生：押すたびに頭から鳴らし、前の音も最後まで鳴らします（1 つの行で 8 つまで）"));
        overlap_.onChange = [this] { model_.setPadOverlap(slot_, !stopMode_.load()); };
        overlap_.sync();
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.onClick = [this] { close(); };
        close_.setTooltip(closeTip());
        for (int p = 0; p < PadPlayer::kPads; ++p) {
            auto& row = rows_[static_cast<size_t>(p)];
            row.key = std::make_unique<BoxButton>(juce::String());
            row.clear = std::make_unique<BoxButton>(juce::String::fromUTF8("×"));
            row.chain = std::make_unique<ChainMark>();
            row.key->setFontSize(11.0f);
            row.clear->setFontSize(11.0f);
            addAndMakeVisible(*row.key);
            addChildComponent(*row.clear);
            addChildComponent(*row.chain);
            row.key->onClick = [this, p] { beginCapture(p); };
            row.key->setTooltip(keyTip());
            row.clear->setTooltip(clearKeyTip());
            if (model_.audioBackend().isNotEmpty()) {
                disableControl(*row.key);
                disableControl(*row.clear);
            }
            row.clear->onClick = [this, p] {
                model_.clearPadKey(slot_, p);
                problem_.clear();
                refresh();
            };
        }
        refresh();
    }

    ~PadKeysPanel() override { endCapture(); }

    // ほかのアプリへ移ったらキーを待つのをやめる。全部のホットキーが止まったままにならないように
    void focusLost(FocusChangeType) override
    {
        if (capture_ >= 0) {
            endCapture();
            refresh();
        }
    }

    BoxButton& keyButton(int pad) { return *rows_[static_cast<size_t>(pad)].key; }
    BoxButton& clearButton(int pad) { return *rows_[static_cast<size_t>(pad)].clear; }
    ChainMark& chainMark(int pad) { return *rows_[static_cast<size_t>(pad)].chain; }
    TwoChoice& overlapChoice() { return overlap_; }   // 仕様書 2.126
    KeyCaptureWatch& captureWatch() { return watch_; }
    int capturing() const { return capture_; }
    const juce::String& shownNote() const { return note_; }

    void resized() override
    {
        const int right = panel_.getRight() - kPad;
        close_.setBounds(right - 58, panel_.getY() + 14, 58, 24);
        overlap_.setBounds(panel_.getX() + kControlLeft, panel_.getY() + kDetailTop + 4, right - panel_.getX() - kControlLeft, 22);
        for (int p = 0; p < PadPlayer::kPads; ++p) {
            auto& row = rows_[static_cast<size_t>(p)];
            const int y = panel_.getY() + kTop + kRowHeight * p;
            row.clear->setBounds(right - 26, y + 2, 26, kRowHeight - 4);
            row.key->setBounds(right - 26 - 4 - 180, y + 2, 180, kRowHeight - 4);
            row.chain->setBounds(row.key->getX() - ChainMark::kSize - 2, y + (kRowHeight - ChainMark::kSize) / 2, ChainMark::kSize, ChainMark::kSize);
        }
    }

    // キーは KeyCaptureWatch が受け取る（仕様書 2.101）。入れている間の Esc で小窓を閉じない
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (capture_ < 0)
            return Overlay::keyPressed(key);
        return true;
    }

private:
    struct Row {
        std::unique_ptr<BoxButton> key, clear;
        std::unique_ptr<ChainMark> chain;
    };

    void beginCapture(int pad)
    {
        watch_.onDone = [this](unsigned key) {
            const int at = capture_;
            capture_ = -1;
            problem_ = model_.setPadKey(slot_, at, key);
            refresh();
        };
        watch_.onRefused = [this](const juce::String& reason) {
            capture_ = -1;
            problem_ = reason;
            refresh();
        };
        watch_.onCancelled = [this] {
            capture_ = -1;
            refresh();
        };
        watch_.onChanged = [this] { refresh(); };
        capture_ = pad;
        problem_.clear();
        watch_.start();
        refresh();
        grabKeyboardFocus();
    }

    void endCapture()
    {
        if (capture_ >= 0) {
            capture_ = -1;
            watch_.stop();
        }
    }

    void refresh()
    {
        juce::String taken;
        for (int p = 0; p < PadPlayer::kPads; ++p) {
            auto& row = rows_[static_cast<size_t>(p)];
            const auto view = model_.padView(slot_, p);
            names_[static_cast<size_t>(p)] = view.path.isEmpty() ? ja("音なし") : juce::File(view.path).getFileNameWithoutExtension();
            const bool waiting = capture_ == p;
            row.key->setText(waiting ? (watch_.heldText().isNotEmpty() ? watch_.heldText() : ja("キーを押してください")) : view.key.isNotEmpty() ? view.key : ja("キーなし"));
            row.key->setAccent(waiting);
            row.clear->setVisible(view.key.isNotEmpty() && !waiting);
            row.chain->setLinks(waiting ? juce::String() : view.linked);
            if (taken.isEmpty() && capture_ < 0)
                taken = model_.padKeyProblem(slot_, p);
        }
        warn_ = problem_.isNotEmpty() || taken.isNotEmpty();
        note_ = problem_.isNotEmpty() ? problem_ : taken.isNotEmpty() ? taken : capture_ >= 0 ? KeyCaptureWatch::waitingText() : ja("ほかのアプリを触っている間も効きます。キーはほかのアプリにもそのまま届きます");
        repaint();
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + static_cast<float>(kPad);
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(x, r.getY() + 12.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f - 64.0f, 28.0f), juce::Justification::centredLeft, true);
        // 詳細設定の行の名前（仕様書 2.126）
        g.setFont(uiFont(12.0f));
        fitText(g, ja("再生中に同じボタンを押した時"), juce::Rectangle<float>(x, r.getY() + static_cast<float>(kDetailTop), static_cast<float>(kControlLeft - kPad - 8), static_cast<float>(kDetailRow)), juce::Justification::centredLeft, true);
        // キー設定の見出し
        const float heading = r.getY() + static_cast<float>(kKeysHeading);
        g.setColour(colour::sep);
        g.fillRect(x, heading, r.getWidth() - static_cast<float>(kPad) * 2.0f, 1.0f);
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, keysTitle_, juce::Rectangle<float>(x, heading + 6.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, 26.0f), juce::Justification::centredLeft, true);
        for (int p = 0; p < PadPlayer::kPads; ++p) {
            const float y = r.getY() + static_cast<float>(kTop + kRowHeight * p);
            const auto& name = names_[static_cast<size_t>(p)];
            const float nameRight = static_cast<float>(rows_[static_cast<size_t>(p)].key->getX() - ChainMark::kSize - 2) - 6.0f;
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f, true));
            fitText(g, juce::String(p + 1), juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), y, 22.0f, static_cast<float>(kRowHeight)), juce::Justification::centredLeft, false);
            g.setColour(model_.padRowView(slot_, p).path.isEmpty() ? colour::muted : colour::text);
            g.setFont(uiFont(12.0f));
            fitText(g, name, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad) + 24.0f, y, nameRight - r.getX() - static_cast<float>(kPad) - 24.0f, static_cast<float>(kRowHeight)), juce::Justification::centredLeft, true);
        }
        g.setColour(warn_ ? colour::warnText : colour::muted);
        g.setFont(uiFont(11.0f, warn_));
        fitFittedText(g, note_, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getBottom() - static_cast<float>(kBottom) + 6.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, static_cast<float>(kBottom) - 12.0f).toNearestInt(), juce::Justification::centredLeft, 2, 1.0f);
    }

    MixerModel& model_;
    int slot_;
    juce::String title_, keysTitle_;
    BoxButton close_;
    std::atomic<bool> stopMode_;   // true は再生停止（仕様書 2.126）
    TwoChoice overlap_;
    std::array<Row, PadPlayer::kPads> rows_;
    std::array<juce::String, PadPlayer::kPads> names_;
    juce::String problem_, note_;
    int capture_ = -1;
    bool warn_ = false;
    KeyCaptureWatch watch_{model_};
};

// --- 0〜5 秒を選ぶ横のスライダー（仕様書 2.104）------------------------------------------
// BGM のフェードイン・フェードアウト。0.1 秒きざみ。0 は今までの 0.3 秒の絞り。
// ダブルクリックで初期値（2.136 の 2.0 秒）に戻す。前は 0 に戻していた（最終チェック 1 回目の G4・仕様書 2.148）
class SecondsSlider final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr float kTextWidth = 52.0f;

    SecondsSlider(std::atomic<float>& target, float maxSeconds, float defaultSeconds) : target_(target), max_(maxSeconds), default_(defaultSeconds)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("0 秒は今までどおり 0.3 秒で絞ります。ダブルクリックで ") + valueText(defaultSeconds));
    }

    std::function<void()> onChange;

    float value() const { return target_.load(std::memory_order_relaxed); }
    void setValue(float v)
    {
        v = std::round(juce::jlimit(0.0f, max_, v) * 10.0f) / 10.0f;
        if (v != value()) {
            target_.store(v, std::memory_order_relaxed);
            if (onChange)
                onChange();
        }
        repaint();
    }
    static juce::String valueText(float v) { return juce::String(v, 1) + ja(" 秒"); }

    juce::Rectangle<float> track() const { return getLocalBounds().toFloat().withTrimmedRight(kTextWidth).reduced(7.0f, 0.0f); }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const auto t = track();
        const float cy = r.getCentreY();
        const float x = t.getX() + t.getWidth() * value() / max_;
        // プレミアムスキンパックの溝と塗り（仕様書 2.106）
        const juce::Rectangle<float> area(t.getX(), r.getY(), t.getWidth(), r.getHeight());
        if (!drawSkinRail(g, "sliderTrack", area, false, this)) {
            g.setColour(colour::track);
            g.fillRoundedRectangle(t.getX(), cy - 2.0f, t.getWidth(), 4.0f, 2.0f);
        }
        if (x - t.getX() > 0.5f && !drawSkinRail(g, "sliderFill", area.withRight(x), false, this)) {
            g.setColour(colour::accent);
            g.fillRoundedRectangle(t.getX(), cy - 2.0f, juce::jmax(0.0f, x - t.getX()), 4.0f, 2.0f);
        }
        drawSliderThumb(g, {x - 5.0f, cy - 8.0f, 10.0f, 16.0f}, this);
        g.setColour(colour::text);
        g.setFont(uiFont(11.0f));
        fitText(g, valueText(value()), r.withLeft(r.getRight() - kTextWidth), juce::Justification::centredRight, false);
    }

    void mouseDown(const juce::MouseEvent& e) override { setFromX(static_cast<float>(e.x)); }
    void mouseDrag(const juce::MouseEvent& e) override { setFromX(static_cast<float>(e.x)); }
    void mouseDoubleClick(const juce::MouseEvent&) override { setValue(default_); }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override { setValue(value() + (wheel.deltaY > 0.0f ? 0.1f : -0.1f)); }

    // 試験用：x の位置を押した形
    void setFromX(float x)
    {
        const auto t = track();
        setValue((x - t.getX()) / juce::jmax(1.0f, t.getWidth()) * max_);
    }

private:
    std::atomic<float>& target_;
    float max_;
    float default_;
};

// --- BGM のキー設定の小窓（仕様書 2.63）---------------------------------------------
// 再生・一時停止・前の曲・次の曲と、曲ごとのキー。曲のキーを押すと、その曲を頭から流す。
// 行が多いのでスクロールする。キーの入れ方と断り方は「ホットキー」のタブと同じ

class BgmKeysPanel final : public Overlay {
public:
    static constexpr int kPad = 20;
    static constexpr int kRowHeight = 30;
    // 上に「BGM の詳細設定」の 5 行、その下に「BGM のキー設定」（仕様書 2.104）
    static constexpr int kDetailTop = 50;
    static constexpr int kDetailRow = 30;
    static constexpr int kDetailRows = 5;
    static constexpr int kKeysHeading = kDetailTop + kDetailRow * kDetailRows + 8;
    static constexpr int kTop = kKeysHeading + 36;   // キーの行の枠の上
    static constexpr int kBottom = 44;
    static constexpr int kHeaderHeight = 26;   // 「曲ごと」の見出し
    static constexpr int kWidth = 470;
    static constexpr int kHeight = 720;
    static constexpr int kControlLeft = 196;   // 詳細設定の部品の左（小窓の左から）

    BgmKeysPanel(MixerModel& model, const juce::String& name, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kWidth, juce::jmin(kHeight, area.getHeight() - 24)).withCentre(area.getCentre())), model_(model), content_(*this),
          title_(name + ja(" の詳細設定")), keysTitle_(name + ja(" のキー設定")), close_(ja("閉じる")),
          loop_(model.params().bgmOneLoop, ja("1 曲ループ"), ja("順に"), 0.5f), when_(model.params().bgmAuto, ja("PC の音ミュートで再生"), ja("常に"), 0.7f),
          fadeIn_(model.params().bgmFadeIn, BgmPlayer::kMaxFadeSeconds, BgmPlayer::kDefaultFadeSeconds), fadeOut_(model.params().bgmFadeOut, BgmPlayer::kMaxFadeSeconds, BgmPlayer::kDefaultFadeSeconds),
          crossfade_(model.params().bgmCrossfade)
    {
        // 列から移した 2 つと、フェードとクロスフェード（仕様書 2.104）
        for (auto* c : std::initializer_list<juce::Component*>{&loop_, &when_, &fadeIn_, &fadeOut_, &crossfade_})
            addAndMakeVisible(c);
        close_.setTooltip(closeTip());
        crossfade_.setTooltip(ja("曲を替えたときに、前の曲と次の曲を重ねてつなぎます。曲の終わりで次へ進むときは重ねません"));
        loop_.onChange = [this] { model_.changed(); };
        when_.onChange = [this] { model_.changed(); };
        fadeIn_.onChange = [this] { model_.changed(); };
        fadeOut_.onChange = [this] { model_.changed(); };
        crossfade_.onChange = [this] { model_.changed(); };
        loop_.setTooltip(ja("1 曲ループは今の曲を繰り返します。順には上から順に流して、最後の曲の次は最初に戻ります"));
        // 「常に」の行は説明書 10-5 の言葉（仕様書 2.133）
        when_.setTooltip(ja("PC の音ミュートで再生：PC の音のミュートで流れ始めて、解除すると止まります\n常に：再生ボタンを押すと、PC 音声の状態に関係なく再生し続けます"));
        loop_.sync();
        when_.sync();
        if (!model_.supportsPcAudio())
            disableControl(when_);
        crossfade_.sync();
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.onClick = [this] { close(); };
        addAndMakeVisible(view_);
        view_.setViewedComponent(&content_, false);
        view_.setScrollBarsShown(true, false);
        view_.setScrollBarThickness(8);
        for (int k = 0; k < kBgmKeys; ++k) {
            auto& row = rows_[static_cast<size_t>(k)];
            row.key = std::make_unique<BoxButton>(juce::String());
            row.clear = std::make_unique<BoxButton>(juce::String::fromUTF8("×"));
            row.chain = std::make_unique<ChainMark>();
            row.key->setFontSize(11.0f);
            row.clear->setFontSize(11.0f);
            content_.addAndMakeVisible(*row.key);
            content_.addChildComponent(*row.clear);
            content_.addChildComponent(*row.chain);
            row.key->onClick = [this, k] { beginCapture(k); };
            row.key->setTooltip(keyTip());
            row.clear->setTooltip(clearKeyTip());
            if (model_.audioBackend().isNotEmpty()) {
                disableControl(*row.key);
                disableControl(*row.clear);
            }
            row.clear->onClick = [this, k] {
                model_.clearHotkeyFor(kHotkeyBgm + k);
                problem_.clear();
                refresh();
            };
        }
        refresh();
    }

    ~BgmKeysPanel() override { endCapture(); }

    void focusLost(FocusChangeType) override
    {
        if (capture_ >= 0) {
            endCapture();
            refresh();
        }
    }

    BoxButton& keyButton(int k) { return *rows_[static_cast<size_t>(k)].key; }
    BoxButton& clearButton(int k) { return *rows_[static_cast<size_t>(k)].clear; }
    ChainMark& chainMark(int k) { return *rows_[static_cast<size_t>(k)].chain; }
    TwoChoice& loopChoice() { return loop_; }
    TwoChoice& whenChoice() { return when_; }
    SecondsSlider& fadeInSlider() { return fadeIn_; }
    SecondsSlider& fadeOutSlider() { return fadeOut_; }
    SegSwitch& crossfadeSwitch() { return crossfade_; }
    KeyCaptureWatch& captureWatch() { return watch_; }
    juce::Viewport& view() { return view_; }
    int capturing() const { return capture_; }
    const juce::String& shownNote() const { return note_; }
    const juce::String& rowText(int k) const { return texts_[static_cast<size_t>(k)]; }

    void resized() override
    {
        const int right = panel_.getRight() - kPad;
        close_.setBounds(right - 58, panel_.getY() + 14, 58, 24);
        // 詳細設定の 5 行（仕様書 2.104）
        const int cx = panel_.getX() + kControlLeft;
        const auto rowY = [this](int i) { return panel_.getY() + kDetailTop + kDetailRow * i + 4; };
        loop_.setBounds(cx, rowY(0), 170, 22);
        when_.setBounds(cx, rowY(1), right - cx, 22);
        fadeIn_.setBounds(cx, rowY(2), right - cx, 22);
        fadeOut_.setBounds(cx, rowY(3), right - cx, 22);
        crossfade_.setBounds(cx, rowY(4) + 1, 40, OnOffRow::kHeight);
        view_.setBounds(panel_.getX() + kPad, panel_.getY() + kTop, panel_.getWidth() - kPad * 2, panel_.getHeight() - kTop - kBottom);
        const int width = view_.getWidth() - view_.getScrollBarThickness() - 4;
        content_.setSize(width, rowTop(kBgmKeys));
        for (int k = 0; k < kBgmKeys; ++k) {
            auto& row = rows_[static_cast<size_t>(k)];
            const int y = rowTop(k);
            row.clear->setBounds(width - 26, y + 2, 26, kRowHeight - 4);
            row.key->setBounds(width - 26 - 4 - 180, y + 2, 180, kRowHeight - 4);
            row.chain->setBounds(row.key->getX() - ChainMark::kSize - 2, y + (kRowHeight - ChainMark::kSize) / 2, ChainMark::kSize, ChainMark::kSize);
        }
    }

    // キーは KeyCaptureWatch が受け取る（仕様書 2.101）。入れている間の Esc で小窓を閉じない
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (capture_ < 0)
            return Overlay::keyPressed(key);
        return true;
    }

private:
    struct Row {
        std::unique_ptr<BoxButton> key, clear;
        std::unique_ptr<ChainMark> chain;
    };

    // 行の名前と見出しを描く中身
    class Content final : public juce::Component {
    public:
        explicit Content(BgmKeysPanel& owner) : owner_(owner) {}
        void paint(juce::Graphics& g) override { owner_.paintRows(g); }

    private:
        BgmKeysPanel& owner_;
    };

    // 曲の行の前に見出しを 1 つ入れる
    static int rowTop(int k) { return kRowHeight * k + (k >= kBgmKeySong ? kHeaderHeight : 0); }

    void beginCapture(int k)
    {
        watch_.onDone = [this](unsigned key) {
            const int at = capture_;
            capture_ = -1;
            problem_ = model_.setHotkeyFor(kHotkeyBgm + at, key);
            refresh();
        };
        watch_.onRefused = [this](const juce::String& reason) {
            capture_ = -1;
            problem_ = reason;
            refresh();
        };
        watch_.onCancelled = [this] {
            capture_ = -1;
            refresh();
        };
        watch_.onChanged = [this] { refresh(); };
        capture_ = k;
        problem_.clear();
        watch_.start();
        refresh();
        grabKeyboardFocus();
    }

    void endCapture()
    {
        if (capture_ >= 0) {
            capture_ = -1;
            watch_.stop();
        }
    }

    void refresh()
    {
        const auto keyRows = model_.bgmKeyRows();
        juce::String taken;
        for (int k = 0; k < kBgmKeys; ++k) {
            auto& row = rows_[static_cast<size_t>(k)];
            juce::String key, problem, linked;
            for (const auto& r : keyRows)
                if (r.id == kHotkeyBgm + k) {
                    key = r.key;
                    problem = r.problem;
                    linked = r.linked;
                }
            juce::String text;
            bool empty = false;
            switch (k) {
                case kBgmKeyPlay: text = ja("再生"); break;
                case kBgmKeyPause: text = ja("一時停止"); break;
                case kBgmKeyPrevious: text = ja("前の曲"); break;
                case kBgmKeyNext: text = ja("次の曲"); break;
                default: {
                    const auto path = model_.songView(k - kBgmKeySong).path;
                    empty = path.isEmpty();
                    text = empty ? ja("曲なし") : juce::File(path).getFileNameWithoutExtension();
                    break;
                }
            }
            texts_[static_cast<size_t>(k)] = text;
            empties_[static_cast<size_t>(k)] = empty;
            const bool waiting = capture_ == k;
            row.key->setText(waiting ? (watch_.heldText().isNotEmpty() ? watch_.heldText() : ja("キーを押してください")) : key.isNotEmpty() ? key : ja("キーなし"));
            row.key->setAccent(waiting);
            row.clear->setVisible(key.isNotEmpty() && !waiting);
            row.chain->setLinks(waiting ? juce::String() : linked);
            if (taken.isEmpty() && capture_ < 0 && problem.isNotEmpty())
                taken = ja("「") + (k >= kBgmKeySong ? juce::String(k - kBgmKeySong + 1) + ja(" 曲目") : text) + ja("」のキー：") + problem;
        }
        warn_ = problem_.isNotEmpty() || taken.isNotEmpty();
        note_ = problem_.isNotEmpty() ? problem_ : taken.isNotEmpty() ? taken : capture_ >= 0 ? KeyCaptureWatch::waitingText() : ja("ほかのアプリを触っている間も効きます。キーはほかのアプリにもそのまま届きます");
        content_.repaint();
        repaint();
    }

    void paintRows(juce::Graphics& g)
    {
        const float nameLeft = 26.0f;
        for (int k = 0; k < kBgmKeys; ++k) {
            const float y = static_cast<float>(rowTop(k));
            const float nameRight = static_cast<float>(rows_[static_cast<size_t>(k)].key->getX() - ChainMark::kSize - 2) - 6.0f;
            if (k >= kBgmKeySong) {
                g.setColour(colour::muted);
                g.setFont(uiFont(12.0f, true));
                fitText(g, juce::String(k - kBgmKeySong + 1), juce::Rectangle<float>(0.0f, y, 24.0f, static_cast<float>(kRowHeight)), juce::Justification::centredLeft, false);
            }
            g.setColour(empties_[static_cast<size_t>(k)] ? colour::muted : colour::text);
            g.setFont(uiFont(12.0f, k < kBgmKeySong));
            const float left = k >= kBgmKeySong ? nameLeft : 0.0f;
            fitText(g, texts_[static_cast<size_t>(k)], juce::Rectangle<float>(left, y, nameRight - left, static_cast<float>(kRowHeight)), juce::Justification::centredLeft, true);
        }
        // 「曲ごと」の見出し
        const float headerY = static_cast<float>(kRowHeight * kBgmKeySong);
        g.setColour(colour::sep);
        g.fillRect(0.0f, headerY + 5.0f, static_cast<float>(content_.getWidth()), 1.0f);
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, ja("曲ごと（押すとその曲を頭から流します）"), juce::Rectangle<float>(0.0f, headerY + 7.0f, static_cast<float>(content_.getWidth()), static_cast<float>(kHeaderHeight) - 7.0f), juce::Justification::centredLeft, true);
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + static_cast<float>(kPad);
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(x, r.getY() + 12.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f - 64.0f, 28.0f), juce::Justification::centredLeft, true);
        // 詳細設定の行の名前（仕様書 2.104）
        const char* labels[] = {"流れ方", "流すとき", "フェードイン", "フェードアウト", "曲を替えるときのクロスフェード"};
        g.setFont(uiFont(12.0f));
        for (int i = 0; i < kDetailRows; ++i)
            fitText(g, ja(labels[i]), juce::Rectangle<float>(x, r.getY() + static_cast<float>(kDetailTop + kDetailRow * i), static_cast<float>(kControlLeft - kPad - 8), static_cast<float>(kDetailRow)),
                       juce::Justification::centredLeft, true);
        // 「BGM のキー設定」の見出し
        const float heading = r.getY() + static_cast<float>(kKeysHeading);
        g.setColour(colour::sep);
        g.fillRect(x, heading, r.getWidth() - static_cast<float>(kPad) * 2.0f, 1.0f);
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, keysTitle_, juce::Rectangle<float>(x, heading + 6.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, 26.0f), juce::Justification::centredLeft, true);
        g.setColour(warn_ ? colour::warnText : colour::muted);
        g.setFont(uiFont(11.0f, warn_));
        fitFittedText(g, note_, juce::Rectangle<float>(x, r.getBottom() - static_cast<float>(kBottom) + 6.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, static_cast<float>(kBottom) - 12.0f).toNearestInt(), juce::Justification::centredLeft, 2, 1.0f);
    }

    MixerModel& model_;
    juce::Viewport view_;
    Content content_;
    juce::String title_, keysTitle_;
    BoxButton close_;
    std::array<Row, kBgmKeys> rows_;
    std::array<juce::String, kBgmKeys> texts_;
    std::array<bool, kBgmKeys> empties_{};
    juce::String problem_, note_;
    int capture_ = -1;
    bool warn_ = false;
    TwoChoice loop_, when_;
    SecondsSlider fadeIn_, fadeOut_;
    SegSwitch crossfade_;
    KeyCaptureWatch watch_{model_};
};

// --- PC の音の「アプリ毎の選択」の小窓（仕様書 2.55）--------------------------------

class PcAppsPanel final : public Overlay, private juce::Timer {
public:
    static constexpr int kPad = 20;
    static constexpr int kRowHeight = 40;
    static constexpr int kWidth = 560;
    static constexpr int kHeight = 520;

    PcAppsPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kWidth, juce::jmin(kHeight, area.getHeight() - 24)).withCentre(area.getCentre())), model_(model), close_(ja("閉じる")), mixer_(ja("Windows の音量"))
    {
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.onClick = [this] { close(); };
        addChildComponent(mixer_);
        mixer_.setVisible(model_.audioBackend().isEmpty());
        mixer_.setFontSize(11.0f);
        mixer_.onClick = [this] { model_.openVolumeMixer(); };
        close_.setTooltip(closeTip());
        mixer_.setTooltip(ja("Windows の音量ミキサーを開きます"));
        addAndMakeVisible(all_);
        all_.onClick = [this] {
            model_.setPcAppsOnly(!model_.pcAppsOnly());
            refresh();
        };
        addAndMakeVisible(view_);
        view_.setViewedComponent(&list_, false);
        view_.setScrollBarsShown(true, false);
        view_.setScrollBarThickness(6);
        model_.setPcAppsPanelOpen(true);
        refresh();
        startTimerHz(15);
    }

    ~PcAppsPanel() override
    {
        stopTimer();
        model_.setPcAppsPanelOpen(false);
    }

    void resized() override
    {
        close_.setBounds(panel_.getRight() - kPad - 58, panel_.getY() + 14, 58, 24);
        mixer_.setBounds(close_.getX() - 8 - 112, panel_.getY() + 14, 112, 24);
        all_.setBounds(panel_.getX() + kPad, panel_.getY() + 46, panel_.getWidth() - kPad * 2, 28);
        view_.setBounds(panel_.getX() + kPad, panel_.getY() + 80, panel_.getWidth() - kPad * 2, panel_.getHeight() - 80 - kNoteHeight);
        layoutRows();
    }

    // 試験から見る
    int rowCount() const { return static_cast<int>(rows_.size()); }
    juce::String rowKey(int i) const { return rows_[static_cast<size_t>(i)]->key; }
    bool rowOn(int i) const { return rows_[static_cast<size_t>(i)]->on; }
    bool rowEnabled(int i) const { return rows_[static_cast<size_t>(i)]->isEnabled(); }
    juce::String rowUsedBy(int i) const { return rows_[static_cast<size_t>(i)]->usedBy(); }   // 仕様書 2.114
    bool rowFamilyOfColumn(int i) const { return rows_[static_cast<size_t>(i)]->familyOfColumn(); }   // 仕様書 2.122
    bool rowSliderWorks(int i) const { return rows_[static_cast<size_t>(i)]->slider().isEnabled(); }
    void clickRowCheck(int i) { rows_[static_cast<size_t>(i)]->toggle(); }
    HSlider& rowSlider(int i) { return rows_[static_cast<size_t>(i)]->slider(); }
    juce::String rowDbText(int i) const { return rows_[static_cast<size_t>(i)]->shownDbText(); }   // 最終チェック 1 回目の F6
    juce::Component& rowComponent(int i) { return *rows_[static_cast<size_t>(i)]; }
    void clickAll() { all_.onClick(); }
    BoxButton& mixerButton() { return mixer_; }
    void refreshForTest() { refresh(); }
    const juce::String& shownNote() const { return note_; }

private:
    static constexpr int kNoteHeight = 58;

    // 「全部の音を入れる」の行
    class AllRow final : public juce::Component {
    public:
        std::function<void()> onClick;
        void set(bool on)
        {
            if (on != on_) {
                on_ = on;
                repaint();
            }
        }
        void paint(juce::Graphics& g) override
        {
            const float cy = static_cast<float>(getHeight()) * 0.5f;
            drawCheckBox(g, {0.0f, cy - 8.0f, 16.0f, 16.0f}, on_);
            g.setColour(colour::text);
            g.setFont(uiFont(13.0f, true));
            fitText(g, ja("全部の音を入れる"), juce::Rectangle<float>(24.0f, 0.0f, static_cast<float>(getWidth()) - 24.0f, static_cast<float>(getHeight())), juce::Justification::centredLeft, false);
        }
        void mouseUp(const juce::MouseEvent& e) override
        {
            if (e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()) && onClick)
                onClick();
        }

    private:
        bool on_ = true;
    };

    class Row final : public juce::Component {
    public:
        Row(MixerModel& model, const PcAppView& v) : key(v.key), model_(model), volume_(v.volume != nullptr ? *v.volume : ownVolume_), slider_(volume_)
        {
            addAndMakeVisible(meter_);
            addAndMakeVisible(slider_);
            // 一覧の中なのでホイールはスクロールへ回す。保存は本体が少し待ってから
            slider_.passWheelToParent = true;
            slider_.onChange = [this] {
                model_.pcAppVolumeMoved(key);
                repaint();
            };
            update(v);
        }

        void update(const PcAppView& v)
        {
            on = v.on;
            if (name_ != v.name || running_ != v.running || system_ != v.system || icon_.isNull() != v.icon.isNull() || insideOf_ != v.insideOf || family_ != v.familyOfColumn) {
                name_ = v.name;
                running_ = v.running;
                system_ = v.system;
                icon_ = v.icon;
                insideOf_ = v.insideOf;
                family_ = v.familyOfColumn;
                // 親のアプリの流れに入っている行はスライダーが効かない。親のスライダーで変わる。
                // アプリのトラックの親子の行も PC の音に入らないので効かない（仕様書 2.122）
                const bool sliderWorks = insideOf_.isEmpty() && !family_;
                slider_.setEnabled(sliderWorks);
                slider_.setAlpha(sliderWorks ? 1.0f : 0.35f);
                repaint();
            }
            if (on != shownOn_) {
                shownOn_ = on;
                repaint();
            }
            peak_ = v.peak;
            slider_.syncFromTarget();
        }

        void tick()
        {
            // 下げたのにメーターが動かないと効いていないように見える
            ballistics_.update(peak_ * volume_.load(std::memory_order_relaxed), 1.0f / 15.0f);
            meter_.setValue(ballistics_.levelDb());
            const auto text = dbText();
            if (text != shownDb_) {
                shownDb_ = text;
                repaint();
            }
        }

        void setPeak(float peak) { peak_ = peak; }
        // アプリの列で使っている（仕様書 2.114）。その列の名前
        void setUsedBy(const juce::String& column)
        {
            if (column != usedBy_) {
                usedBy_ = column;
                repaint();
            }
        }
        const juce::String& usedBy() const { return usedBy_; }
        bool familyOfColumn() const { return family_; }
        void toggle()
        {
            if (model_.audioBackend().isNotEmpty() && !model_.pcAppsOnly())
                return;
            on = !on;
            shownOn_ = on;
            model_.setPcAppOn(key, on);
            repaint();
        }
        HSlider& slider() { return slider_; }
        juce::String shownDbText() const { return dbText(); }   // 試験用

        void resized() override
        {
            const int right = getWidth() - kDbWidth;
            slider_.setBounds(right - kSliderWidth, 5, kSliderWidth, 18);
            meter_.setBounds(right - kSliderWidth, 27, kSliderWidth, 5);
        }

        void paint(juce::Graphics& g) override
        {
            const float h = static_cast<float>(getHeight());
            const float cy = h * 0.5f;
            drawCheckBox(g, {0.0f, cy - 8.0f, 16.0f, 16.0f}, on);
            const juce::Rectangle<float> iconArea(24.0f, cy - 11.0f, 22.0f, 22.0f);
            if (icon_.isValid()) {
                g.setColour(juce::Colours::black);
                g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
                g.drawImage(icon_, iconArea, juce::RectanglePlacement::centred);
            } else {
                g.setColour(colour::box);
                g.fillRoundedRectangle(iconArea, 5.0f);
                g.setColour(colour::capEdge);
                g.drawRoundedRectangle(iconArea.reduced(0.5f), 5.0f, 1.0f);
                g.setColour(colour::muted);
                g.setFont(uiFont(11.0f, true));
                fitText(g, system_ ? juce::String("W") : name_.substring(0, 1).toUpperCase(), iconArea, juce::Justification::centred, false);
            }
            const float nameX = iconArea.getRight() + 8.0f;
            const float nameW = static_cast<float>(meter_.getX()) - nameX - 8.0f;
            g.setColour(on && isEnabled() ? colour::text : colour::muted);
            g.setFont(uiFont(12.0f, on));
            if (running_ && insideOf_.isEmpty() && usedBy_.isEmpty() && !family_) {
                fitText(g, name_, juce::Rectangle<float>(nameX, 0.0f, nameW, h), juce::Justification::centredLeft, true);
            } else {
                fitText(g, name_, juce::Rectangle<float>(nameX, cy - 16.0f, nameW, 16.0f), juce::Justification::centredLeft, true);
                g.setColour(colour::muted);
                g.setFont(uiFont(10.0f));
                const auto note = usedBy_.isNotEmpty() ? ja("アプリのトラック（") + usedBy_ + ja("）で使っています")
                                  : !running_       ? ja("起動していません")
                                  : family_         ? ja("アプリのトラックと親子なので PC の音には入りません")
                                                    : insideOf_ + ja(" の音に入っています");
                fitText(g, note, juce::Rectangle<float>(nameX, cy, nameW, 14.0f), juce::Justification::centredLeft, true);
            }
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, dbText(), juce::Rectangle<float>(static_cast<float>(getWidth() - kDbWidth), 3.0f, static_cast<float>(kDbWidth), 22.0f), juce::Justification::centredRight, false);
            g.setColour(colour::sep);
            g.fillRect(0.0f, h - 1.0f, static_cast<float>(getWidth()), 1.0f);
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            if (isEnabled() && e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()))
                toggle();
        }

        void enablementChanged() override
        {
            setAlpha(isEnabled() ? 1.0f : 0.45f);
            repaint();
        }

        juce::String key;
        bool on = false;

    private:
        static constexpr int kSliderWidth = 140;
        static constexpr int kDbWidth = 44;

        juce::String dbText() const
        {
            const float db = slider_.db();
            if (db <= kMinusInfinityDb)
                return ja("−∞ dB");
            // 丸めてから符号を決める。前は 0 dB のすぐ下で「−0.0 dB」、すぐ上で「+0.0 dB」と出た（最終チェック 1 回目の F6）
            return signedGainText(db);
        }

        MixerModel& model_;
        std::atomic<float> ownVolume_{1.0f};   // 本体が置き場を渡さないとき（見本の画面）
        std::atomic<float>& volume_;
        HMeter meter_;
        HSlider slider_;
        MeterBallistics ballistics_;
        juce::String name_, insideOf_, shownDb_, usedBy_;
        juce::Image icon_;
        bool running_ = true, system_ = false, shownOn_ = false, family_ = false;
        float peak_ = 0.0f;
    };

    void timerCallback() override
    {
        // ドラッグの途中で行を作り直すと、つまんでいる部品が消える
        const bool dragging = juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown();
        if (++ticks_ >= 10 && !dragging) {
            ticks_ = 0;
            refresh();
        } else if (ticks_ % 2 == 0) {
            const auto views = model_.pcApps();
            for (const auto& v : views)
                for (auto& row : rows_)
                    if (row->key == v.key)
                        row->setPeak(v.peak);
        }
        for (auto& row : rows_)
            row->tick();
    }

    void refresh()
    {
        const auto views = model_.pcApps();
        bool same = views.size() == rows_.size();
        for (size_t i = 0; same && i < views.size(); ++i)
            same = views[i].key == rows_[i]->key;
        if (!same) {
            rows_.clear();
            for (const auto& v : views) {
                auto row = std::make_unique<Row>(model_, v);
                row->tick();
                list_.addAndMakeVisible(*row);
                rows_.push_back(std::move(row));
            }
            layoutRows();
        } else {
            for (size_t i = 0; i < views.size(); ++i)
                rows_[i]->update(views[i]);
        }
        const bool only = model_.pcAppsOnly();
        all_.set(!only);
        const bool coreAudio = model_.audioBackend().isNotEmpty();
        // アプリの列で使っているアプリは PC の音に入らない（仕様書 2.114）。行を薄くして押せなくする
        std::map<juce::String, juce::String> usedByColumns;
        for (const auto& s : model_.sends())
            if (s.kind == SlotApp)
                if (const auto v = model_.appColumn(s.index); v.key.isNotEmpty())
                    usedByColumns[v.key] = s.name;
        for (auto& row : rows_) {
            const auto found = usedByColumns.find(row->key);
            row->setUsedBy(found != usedByColumns.end() ? found->second : juce::String());
            // アプリのトラックと親子の行も PC の音に入らないので、薄くして押せなくする（仕様書 2.127）
            row->setEnabled((coreAudio || only) && found == usedByColumns.end() && !row->familyOfColumn());
        }
        juce::String note;
        if (!only)
            note = coreAudio ? ja("デスクトップ音声を取り込んでいます。アプリごとのスライダーでミックス内の音量を調整できます")
                             : ja("Windows の音を全部 PC の音に入れています。アプリを選ぶときはチェックを外してください");
        else if (std::none_of(views.begin(), views.end(), [](const PcAppView& v) { return v.on; }))
            note = ja("チェックした音だけが PC の音に入ります。今は何も選んでいないので PC の音は流れません");
        else
            note = ja("チェックした音だけが PC の音に入ります。スライダーは配信の音だけが変わります。自分に聞こえる音は変わりません");
        if (note != note_) {
            note_ = note;
            repaint();
        }
    }

    void layoutRows()
    {
        const int w = juce::jmax(0, view_.getWidth() - view_.getScrollBarThickness() - 4);
        list_.setSize(w, kRowHeight * static_cast<int>(rows_.size()));
        for (size_t i = 0; i < rows_.size(); ++i)
            rows_[i]->setBounds(0, kRowHeight * static_cast<int>(i), w, kRowHeight);
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("音を入れるアプリを選択"), juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getY() + 12.0f, static_cast<float>(mixer_.getX()) - r.getX() - static_cast<float>(kPad) - 8.0f, 28.0f), juce::Justification::centredLeft, true);
        g.setColour(colour::sep);
        g.fillRect(r.getX() + static_cast<float>(kPad), static_cast<float>(view_.getY()) - 2.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, 1.0f);
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitFittedText(g, note_, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getBottom() - static_cast<float>(kNoteHeight) + 8.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, static_cast<float>(kNoteHeight) - 16.0f).toNearestInt(), juce::Justification::centredLeft, 2, 1.0f);
    }

    MixerModel& model_;
    BoxButton close_, mixer_;
    AllRow all_;
    juce::Viewport view_;
    juce::Component list_;
    std::vector<std::unique_ptr<Row>> rows_;
    juce::String note_;
    int ticks_ = 0;
};

// --- VST の一覧 ------------------------------------------------------------------

class PluginPicker final : public Overlay, private juce::ListBoxModel, private juce::TextEditor::Listener, private juce::Timer {
public:
    PluginPicker(MixerModel& model, Column column, const juce::String& columnName, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 380, 520).withCentre(area.getCentre())), model_(model), column_(column), title_(columnName + (model.audioBackend().isEmpty() ? ja(" に VST を追加") : ja(" に VST / AU を追加")))
    {
        filter_.setTextToShowWhenEmpty(ja("名前の最初の文字で絞り込む"), colour::muted);
        filter_.setTooltip(model_.audioBackend().isEmpty() ? ja("VST の名前の最初の文字を打つと、一覧を絞り込みます")
                                                           : ja("名前の最初の文字で絞り込む"));
        filter_.setFont(uiFont(13.0f));
        filter_.setIndents(8, 6);
        filter_.addListener(this);
        addAndMakeVisible(filter_);
        list_.setModel(this);
        list_.setRowHeight(30);
        addAndMakeVisible(list_);
        scanning_ = model_.scanProgress().running;
        reload();
        startTimerHz(3);
    }

    // 選んだ VST を受け取る。読み込みの窓は受け取った側が出す
    std::function<void(const juce::PluginDescription&)> onChoose;

    void resized() override
    {
        filter_.setBounds(panel_.getX() + 18, panel_.getY() + 52, panel_.getWidth() - 36, 30);
        layoutList();
        filter_.grabKeyboardFocus();
    }

    int getNumRows() override { return static_cast<int>(shown_.size()); }
    juce::String rowNameForTest(int row) const { return juce::isPositiveAndBelow(row, static_cast<int>(shown_.size())) ? shown_[static_cast<size_t>(row)].name : juce::String(); }

    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (!juce::isPositiveAndBelow(row, getNumRows()))
            return;
        const auto& d = shown_[static_cast<size_t>(row)];
        if (selected) {
            g.setColour(colour::g2.withAlpha(0.25f));
            g.fillRoundedRectangle(juce::Rectangle<int>(0, 0, width, height).toFloat().reduced(0.0f, 1.0f), 6.0f);
        }
        const auto vendorFont = uiFont(10.5f);
        // 同じ VST が VST3 と両方あることが多いので見分けられるようにする（仕様書 9.2）
        auto vendor = d.manufacturerName;
        if (model_.audioBackend().isNotEmpty()) {
            const auto format = d.pluginFormatName == "VST" ? "VST2" : d.pluginFormatName == "AudioUnit" ? "AU" : d.pluginFormatName;
            vendor = vendor.isEmpty() ? format : format + " / " + vendor;
        } else if (d.pluginFormatName == "VST") {
            vendor = ja("旧形式・") + vendor;
        }
        const float vendorWidth = juce::jmin(rawTextWidth(vendor, vendorFont) + 2.0f, static_cast<float>(width) * 0.4f);
        g.setColour(colour::text);
        g.setFont(uiFont(12.5f, true));
        fitText(g, d.name, juce::Rectangle<float>(8.0f, 0.0f, static_cast<float>(width) - 22.0f - vendorWidth, static_cast<float>(height)), juce::Justification::centredLeft, true);
        g.setColour(colour::muted);
        g.setFont(vendorFont);
        fitText(g, vendor, juce::Rectangle<float>(static_cast<float>(width) - 8.0f - vendorWidth, 0.0f, vendorWidth, static_cast<float>(height)), juce::Justification::centredRight, true);
    }

    void listBoxItemClicked(int row, const juce::MouseEvent&) override { chooseRow(row); }

private:
    void chooseRow(int row)
    {
        if (!juce::isPositiveAndBelow(row, getNumRows()))
            return;
        if (onChoose)
            onChoose(shown_[static_cast<size_t>(row)]);
    }

    static constexpr int kScanStripHeight = 38;

    void layoutList()
    {
        const int top = 90 + (scanning_ ? kScanStripHeight : 0);
        list_.setBounds(panel_.getX() + 18, panel_.getY() + top, panel_.getWidth() - 36, panel_.getHeight() - top - 42);
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + 18.0f, r.getY() + 14.0f, r.getWidth() - 36.0f, 28.0f), juce::Justification::centredLeft, false);
        const auto progress = model_.scanProgress();
        if (progress.running) {
            // 調べている間は、終わった分から選べる
            const juce::Rectangle<float> strip(r.getX() + 18.0f, r.getY() + 88.0f, r.getWidth() - 36.0f, static_cast<float>(kScanStripHeight) - 6.0f);
            auto text = ja("VST を調べています");
            if (progress.total > 0)
                text += " " + juce::String(progress.done) + " / " + juce::String(progress.total);
            // 中の VST が多いファイルは時間が掛かる。何をしているかを出す（仕様書 2.31）
            if (progress.note.isNotEmpty())
                text += ja("・") + progress.note;
            g.setColour(colour::text);
            g.setFont(uiFont(12.0f, true));
            fitText(g, text, strip.withHeight(20.0f), juce::Justification::centredLeft, true);
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitText(g, ja("終わった分から選べます"), strip.withHeight(20.0f), juce::Justification::centredRight, true);
            const auto bar = juce::Rectangle<float>(strip.getX(), strip.getY() + 23.0f, strip.getWidth(), 5.0f);
            g.setColour(colour::track);
            g.fillRoundedRectangle(bar, 2.5f);
            const float fraction = progress.total > 0 ? juce::jlimit(0.0f, 1.0f, static_cast<float>(progress.done) / static_cast<float>(progress.total)) : 0.0f;
            if (fraction > 0.0f) {
                g.setGradientFill(gradient3(bar.getTopLeft(), bar.getTopRight()));
                g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * fraction), 2.5f);
            }
        }
        juce::String status = juce::String(static_cast<int>(all_.size())) + ja(" 本");
        if (progress.excluded > 0)
            status += ja("・外した VST ") + juce::String(progress.excluded) + ja(" 本（理由は設定に出ます）");
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, status, juce::Rectangle<float>(r.getX() + 18.0f, r.getBottom() - 34.0f, r.getWidth() - 36.0f, 20.0f), juce::Justification::centredLeft, true);
    }

    void reload()
    {
        all_ = model_.plugins();
        applyFilter();
    }

    // 調べている間は、増えた分を後ろへ足すだけにする。名前の順に並べ直すと、押そうとした行が動いてしまう
    void appendNew()
    {
        for (const auto& d : model_.plugins()) {
            const bool known = std::any_of(all_.begin(), all_.end(), [&](const auto& a) { return a.fileOrIdentifier == d.fileOrIdentifier && a.name == d.name; });
            if (!known)
                all_.push_back(d);
        }
        applyFilter();
    }

    void applyFilter()
    {
        const auto text = filter_.getText().trim();
        shown_.clear();
        for (const auto& d : all_)
            // 名前の頭が一致するものだけ。大文字と小文字は区別しない（仕様書 2.44）
            if (text.isEmpty() || d.name.startsWithIgnoreCase(text))
                shown_.push_back(d);
        list_.updateContent();
        repaint();
    }

    void textEditorTextChanged(juce::TextEditor&) override { applyFilter(); }
    void textEditorEscapeKeyPressed(juce::TextEditor&) override { close(); }
    void textEditorReturnKeyPressed(juce::TextEditor&) override { chooseRow(0); }

    void timerCallback() override
    {
        const auto progress = model_.scanProgress();
        if (progress.running)
            appendNew();
        else if (scanning_)
            reload();   // 調べ終えたので名前の順に戻す
        if (progress.running != scanning_) {
            scanning_ = progress.running;
            layoutList();
            repaint();
        }
    }

    MixerModel& model_;
    Column column_;
    juce::String title_;
    juce::TextEditor filter_;
    juce::ListBox list_;
    std::vector<juce::PluginDescription> all_, shown_;
    bool scanning_ = false;
};

// --- 配信前の音合わせ（仕様書 2.66）-------------------------------------------------------

class SoundCheckPanel final : public Overlay, private juce::Timer {
public:
    enum class State { Choose, Measuring, Result, Stopped };
    static constexpr double kGiveUpSeconds = 15.0;   // 音のスレッドが動いていないときは、これだけ待って結果を出す

    SoundCheckPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 560, 340).withCentre(area.getCentre())), model_(model), stop_(ja("やめる")), again_(ja("もう一度")), close_(ja("閉じる"))
    {
        static const char* const names[] = {"雑談", "ゲーム", "歌枠", "ASMR"};
        for (int i = 0; i < 4; ++i) {
            genres_[static_cast<size_t>(i)] = std::make_unique<BoxButton>(ja(names[i]));
            genres_[static_cast<size_t>(i)]->onClick = [this, i] { start(static_cast<CheckGenre>(i)); };
            genres_[static_cast<size_t>(i)]->setTooltip(ja("「") + ja(names[i]) + ja("」の目安で音量を測り始めます"));
            addAndMakeVisible(*genres_[static_cast<size_t>(i)]);
        }
        close_.setTooltip(closeTip());
        stop_.setTooltip(ja("測るのをやめます"));
        again_.setTooltip(ja("もう一度測ります"));
        for (auto* b : {&stop_, &again_, &close_})
            addChildComponent(*b);
        stop_.onClick = [this] {
            model_.stopSoundCheck();
            state_ = State::Choose;
            layout();
        };
        again_.onClick = [this] { start(genre_); };
        close_.onClick = [this] { close(); };
        layout();
    }

    ~SoundCheckPanel() override
    {
        stopTimer();
        if (state_ == State::Measuring)
            model_.stopSoundCheck();
    }

    // 試験で使う
    State state() const { return state_; }
    const CheckResult& result() const { return result_; }
    const juce::String& stoppedText() const { return stoppedText_; }
    BoxButton& genreButton(int i) { return *genres_[static_cast<size_t>(i)]; }
    BoxButton& stopButton() { return stop_; }
    BoxButton& againButton() { return again_; }
    BoxButton& closeButton() { return close_; }
    void tickForTest(double wallSeconds) { tick(wallSeconds); }

    void resized() override { layout(); }

private:
    void start(CheckGenre genre)
    {
        if (model_.onBreak())
            return;
        genre_ = genre;
        voiceMuted_ = voiceMutedNow();
        startedAt_ = juce::Time::getMillisecondCounterHiRes() * 0.001;
        live_ = {};
        model_.startSoundCheck();
        state_ = State::Measuring;
        startTimerHz(10);
        layout();
    }

    bool voiceMutedNow()
    {
        const auto& p = model_.params();
        return p.voiceMutes[0].load(std::memory_order_relaxed) || (p.voiceSplit.load(std::memory_order_relaxed) && p.voiceMutes[1].load(std::memory_order_relaxed));
    }

    void timerCallback() override { tick(juce::Time::getMillisecondCounterHiRes() * 0.001 - startedAt_); }

    void tick(double wallSeconds)
    {
        if (state_ != State::Measuring)
            return;
        // 測っている途中で休憩にしたらやめる。ミュートしていたかは 10 秒の間ずっと見る
        if (model_.onBreak()) {
            model_.stopSoundCheck();
            stopTimer();
            state_ = State::Stopped;
            stoppedText_ = ja("全ミュートにしたのでやめました");
            layout();
            return;
        }
        voiceMuted_ = voiceMuted_ || voiceMutedNow();
        const auto v = model_.soundCheck();
        if (v.valid)
            live_ = v;
        if ((v.valid && v.seconds >= SoundCheckRules::kSeconds) || wallSeconds >= kGiveUpSeconds) {
            model_.stopSoundCheck();
            stopTimer();
            result_ = judgeSoundCheck(genre_, live_, voiceMuted_);
            state_ = State::Result;
            layout();
            return;
        }
        repaint();
    }

    void layout()
    {
        const int left = panel_.getX() + 24;
        const bool choosing = state_ == State::Choose || state_ == State::Stopped;
        for (int i = 0; i < 4; ++i) {
            auto& b = *genres_[static_cast<size_t>(i)];
            b.setVisible(choosing);
            b.setAccent(false);
            b.setBounds(left + i * 126, panel_.getY() + 112, 118, 36);
        }
        stop_.setVisible(state_ == State::Measuring);
        again_.setVisible(state_ == State::Result);
        close_.setVisible(state_ != State::Measuring);
        const int bottom = panel_.getBottom() - 50;
        close_.setBounds(panel_.getRight() - 24 - 90, bottom, 90, 30);
        stop_.setBounds(panel_.getRight() - 24 - 90, bottom, 90, 30);
        again_.setBounds(close_.getX() - 8 - 100, bottom, 100, 30);
        repaint();
    }

    static juce::String genreName(CheckGenre g)
    {
        switch (g) {
            case CheckGenre::Talk: return ja("雑談");
            case CheckGenre::Game: return ja("ゲーム");
            case CheckGenre::Singing: return ja("歌枠");
            case CheckGenre::Asmr: return ja("ASMR");
        }
        return {};
    }

    static juce::String lufsOrDash(double v) { return hasLufs(v) ? signedNumber(v) : juce::String::fromUTF8("―"); }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + 24.0f;
        const float w = r.getWidth() - 48.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("配信前の音量テスト"), juce::Rectangle<float>(x, r.getY() + 16.0f, w, 26.0f), juce::Justification::centredLeft, false);
        g.setFont(uiFont(12.0f));
        g.setColour(colour::muted);
        if (state_ == State::Choose || state_ == State::Stopped) {
            const auto text = state_ == State::Stopped ? stoppedText_ : ja("配信と同じように喋りながら、ジャンルを押してください。10 秒測って、配信に流れる音と声の大きさの目安を出します");
            g.setColour(state_ == State::Stopped ? colour::warnText : colour::muted);
            fitFittedText(g, text, juce::Rectangle<float>(x, r.getY() + 50.0f, w, 50.0f).toNearestInt(), juce::Justification::topLeft, 3, 1.0f);
        } else if (state_ == State::Measuring) {
            const double left = juce::jmax(0.0, SoundCheckRules::kSeconds - (live_.valid ? live_.seconds : 0.0));
            fitText(g, genreName(genre_) + ja(" で測っています"), juce::Rectangle<float>(x, r.getY() + 50.0f, w, 20.0f), juce::Justification::centredLeft, false);
            g.setColour(colour::text);
            g.setFont(uiFont(28.0f, true));
            fitText(g, ja("あと ") + juce::String(static_cast<int>(std::ceil(left - 1.0e-6))) + ja(" 秒"), juce::Rectangle<float>(x, r.getY() + 76.0f, w, 40.0f), juce::Justification::centredLeft, false);
            const auto voiceShortInStream = hasLufs(live_.voiceShort) && hasLufs(live_.streamShort) && hasLufs(live_.preShort) ? live_.streamShort + (live_.voiceShort - live_.preShort) : static_cast<double>(live_.voiceShort);
            const auto row = [&](float y, const char* name, double full, double shortTerm) {
                g.setColour(colour::muted);
                g.setFont(uiFont(12.0f));
                fitText(g, ja(name), juce::Rectangle<float>(x, y, 140.0f, 24.0f), juce::Justification::centredLeft, false);
                g.setColour(colour::text);
                g.setFont(uiFont(13.0f, true));
                fitText(g, ja("全体 ") + lufsOrDash(full) + ja("　短期 ") + lufsOrDash(shortTerm) + " LUFS", juce::Rectangle<float>(x + 140.0f, y, w - 140.0f, 24.0f), juce::Justification::centredLeft, false);
            };
            row(r.getY() + 136.0f, "配信に流れる音", live_.streamIntegrated, live_.streamShort);
            row(r.getY() + 166.0f, "声", voiceInStream(live_), voiceShortInStream);
        } else {
            fitText(g, genreName(genre_) + ja(" の結果"), juce::Rectangle<float>(x, r.getY() + 50.0f, w, 20.0f), juce::Justification::centredLeft, false);
            const auto line = [&](float y, const char* name, const CheckLine& l) {
                g.setColour(colour::muted);
                g.setFont(uiFont(12.0f));
                fitText(g, ja(name), juce::Rectangle<float>(x, y, 120.0f, 22.0f), juce::Justification::centredLeft, false);
                g.setColour(colour::text);
                g.setFont(uiFont(12.0f));
                fitFittedText(g, l.value, juce::Rectangle<float>(x + 120.0f, y, w - 120.0f, 22.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
                // 言葉は緑か赤。測れなかったときは注意の色
                g.setColour(l.measured ? (l.green ? colour::lampOn : colour::red) : colour::warnText);
                g.setFont(uiFont(15.0f, true));
                fitFittedText(g, l.verdict, juce::Rectangle<float>(x + 120.0f, y + 22.0f, w - 120.0f, 26.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
            };
            line(r.getY() + 84.0f, "配信に流れる音", result_.stream);
            line(r.getY() + 148.0f, "声", result_.voice);
        }
        // 数字は YouTube のもの。Twitch は広告を配信の大きさに合わせるので当てはまらない（2.66）
        g.setColour(colour::muted);
        g.setFont(uiFont(10.5f));
        fitFittedText(g, ja("YouTube の広告の大きさで見ています。OBS の中で音量やフィルタを変えていると、本当の配信とずれます"),
                         juce::Rectangle<float>(x, r.getBottom() - 92.0f, w, 34.0f).toNearestInt(), juce::Justification::topLeft, 2, 1.0f);
    }

    MixerModel& model_;
    std::array<std::unique_ptr<BoxButton>, 4> genres_;
    BoxButton stop_, again_, close_;
    State state_ = State::Choose;
    CheckGenre genre_ = CheckGenre::Talk;
    CheckResult result_;
    SoundCheckView live_;
    juce::String stoppedText_;
    bool voiceMuted_ = false;
    double startedAt_ = 0.0;
};

// --- アプリの列に入れるアプリを選ぶ小窓（仕様書 2.114）-----------------------------------
// 行は「音を入れるアプリを選択」（2.55）と同じ一覧。システム音は出さない。1 つだけ選ぶ。ほかのアプリの列で使っている行は選べない
class AppPickerPanel final : public Overlay, private juce::Timer {
public:
    static constexpr int kPad = 20;
    static constexpr int kRowHeight = 40;
    static constexpr int kWidth = 460;
    static constexpr int kHeight = 560;
    static constexpr int kTop = 52;

    struct Item {
        juce::String key, name;
        juce::Image icon;
        float peak = 0.0f;
        bool running = true;
        juce::String usedBy;     // ほかのアプリの列の名前。空なら選べる
        bool inPc = false;       // PC の音でチェックしている（アプリ毎の選択）
    };

    AppPickerPanel(MixerModel& model, int slot, const juce::String& columnName, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kWidth, juce::jmin(kHeight, area.getHeight() - 24)).withCentre(area.getCentre())), model_(model), slot_(slot), title_(columnName + ja(" に入れるアプリ")),
          close_(ja("閉じる")), list_(*this)
    {
        addAndMakeVisible(close_);
        close_.setFontSize(11.0f);
        close_.setTooltip(closeTip());
        close_.onClick = [this] { close(); };
        addAndMakeVisible(view_);
        view_.setViewedComponent(&list_, false);
        view_.setScrollBarsShown(true, false);
        view_.setScrollBarThickness(8);
        model_.setPcAppsPanelOpen(true);
        refresh();
        startTimerHz(15);
    }

    ~AppPickerPanel() override
    {
        stopTimer();
        model_.setPcAppsPanelOpen(false);
    }

    // 試験で使う
    const std::vector<Item>& items() const { return items_; }
    juce::String chosenKey() const { return model_.appColumn(slot_).key; }
    // i 番目の行を押す。0 は「選ばない」、1 から items の順
    void clickRow(int i)
    {
        if (i == 0) {
            model_.setAppColumnApp(slot_, {}, {});
        } else if (juce::isPositiveAndBelow(i - 1, static_cast<int>(items_.size()))) {
            const auto& it = items_[static_cast<size_t>(i - 1)];
            if (it.usedBy.isNotEmpty())
                return;
            model_.setAppColumnApp(slot_, it.key, it.name);
        }
        refresh();
    }
    void refreshForTest() { refresh(); }

    // 行を押したとき・離したとき（仕様書 2.146）。一覧は 15 回/秒で読み直すので、押している間に上へ行が増えると、
    // 離したときの位置の行が別のアプリになり、押していないアプリが配信に入った。押した行のアプリを覚えて、離したらそのアプリを選ぶ
    void pressRow(int i)
    {
        pressedRow_ = i;
        pressedKey_ = juce::isPositiveAndBelow(i - 1, static_cast<int>(items_.size())) ? items_[static_cast<size_t>(i - 1)].key : juce::String();
    }
    void releaseRow(int i, bool clicked)
    {
        const int pressed = std::exchange(pressedRow_, -1);
        const auto key = std::exchange(pressedKey_, juce::String());
        if (!clicked)
            return;
        if (pressed <= 0) {
            clickRow(pressed == 0 ? 0 : i);   // 「選ばない」の行。押したのを知らないときは離した行
            return;
        }
        for (size_t k = 0; k < items_.size(); ++k)
            if (items_[k].key == key) {
                clickRow(static_cast<int>(k) + 1);
                return;
            }
        // 押したアプリが一覧から消えた。何も選ばない
    }

    void resized() override
    {
        close_.setBounds(panel_.getRight() - kPad - 58, panel_.getY() + 14, 58, 24);
        view_.setBounds(panel_.getX() + kPad, panel_.getY() + kTop, panel_.getWidth() - kPad * 2, panel_.getHeight() - kTop - 64);
        layoutList();
    }

private:
    class List final : public juce::Component {
    public:
        explicit List(AppPickerPanel& owner) : owner_(owner) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
        void paint(juce::Graphics& g) override { owner_.paintRows(g); }
        void mouseDown(const juce::MouseEvent& e) override { owner_.pressRow(e.y / kRowHeight); }
        void mouseUp(const juce::MouseEvent& e) override { owner_.releaseRow(e.y / kRowHeight, e.mouseWasClicked()); }

    private:
        AppPickerPanel& owner_;
    };

    // 押している間は読み直さない。押した行の下で一覧が動かないように（仕様書 2.146）
    void timerCallback() override
    {
        if (pressedRow_ < 0)
            refresh();
    }

    void refresh()
    {
        // ほかのアプリの列で使っているアプリ
        std::map<juce::String, juce::String> used;
        for (const auto& s : model_.sends())
            if (s.kind == SlotApp && s.index != slot_)
                if (const auto v = model_.appColumn(s.index); v.key.isNotEmpty())
                    used[v.key] = s.name;
        const bool pcOnly = model_.pcAppsOnly();
        std::vector<Item> items;
        for (const auto& v : model_.pcApps()) {
            if (v.system)
                continue;
            Item it;
            it.key = v.key;
            it.name = v.name;
            it.icon = v.icon;
            it.peak = v.peak;
            it.running = v.running;
            // 「PC の音から外して」はデスクトップ音声を直接のときだけ。別の再生先から取るときは外せない（最終チェック 1 回目の G10）
            it.inPc = pcOnly && v.on && model_.okeDirect();
            if (const auto found = used.find(v.key); found != used.end())
                it.usedBy = found->second;
            items.push_back(std::move(it));
        }
        // 選んであって一覧にないアプリ（起動していない）も出す
        const auto chosen = model_.appColumn(slot_);
        if (chosen.key.isNotEmpty() && std::none_of(items.begin(), items.end(), [&](const Item& it) { return it.key == chosen.key; })) {
            Item it;
            it.key = chosen.key;
            it.name = chosen.name;
            it.running = false;
            items.push_back(std::move(it));
        }
        const bool sameRows = items.size() == items_.size() && std::equal(items.begin(), items.end(), items_.begin(), [](const Item& a, const Item& b) { return a.key == b.key; });
        items_ = std::move(items);
        chosenKey_ = chosen.key;
        if (!sameRows)
            layoutList();
        list_.repaint();
    }

    void layoutList()
    {
        const int w = juce::jmax(0, view_.getWidth() - view_.getScrollBarThickness() - 4);
        list_.setSize(w, kRowHeight * (static_cast<int>(items_.size()) + 1));
    }

    void paintRows(juce::Graphics& g)
    {
        const float w = static_cast<float>(list_.getWidth());
        const auto row = [&](int i, const juce::String& name, const juce::Image& icon, bool chosen, const juce::String& note, bool usable, float peak, bool showIcon) {
            const float y = static_cast<float>(i * kRowHeight);
            const float h = static_cast<float>(kRowHeight);
            const float cy = y + h * 0.5f;
            if (chosen) {
                g.setColour(colour::accent.withAlpha(0.14f));
                g.fillRoundedRectangle(juce::Rectangle<float>(0.0f, y + 2.0f, w, h - 4.0f), 6.0f);
            }
            // 選んだ印（丸）
            const juce::Rectangle<float> mark(4.0f, cy - 7.0f, 14.0f, 14.0f);
            g.setColour(usable ? colour::muted : colour::muted.withAlpha(0.4f));
            g.drawEllipse(mark.reduced(0.5f), 1.2f);
            if (chosen) {
                g.setColour(colour::accent);
                g.fillEllipse(mark.reduced(3.5f));
            }
            float nameX = 26.0f;
            if (showIcon) {
                const juce::Rectangle<float> iconArea(26.0f, cy - 11.0f, 22.0f, 22.0f);
                if (icon.isValid()) {
                    g.setOpacity(usable ? 1.0f : 0.45f);
                    g.drawImage(icon, iconArea, juce::RectanglePlacement::centred);
                    g.setOpacity(1.0f);
                } else {
                    g.setColour(colour::box);
                    g.fillRoundedRectangle(iconArea, 5.0f);
                    g.setColour(colour::muted);
                    g.setFont(uiFont(11.0f, true));
                    fitText(g, name.substring(0, 1).toUpperCase(), iconArea, juce::Justification::centred, false);
                }
                nameX = iconArea.getRight() + 8.0f;
            }
            const float nameW = w - nameX - 70.0f;
            g.setColour(usable ? (chosen ? colour::text : colour::text) : colour::muted.withAlpha(0.6f));
            g.setFont(uiFont(12.0f, chosen));
            if (note.isEmpty()) {
                fitText(g, name, juce::Rectangle<float>(nameX, y, nameW, h), juce::Justification::centredLeft, true);
            } else {
                fitText(g, name, juce::Rectangle<float>(nameX, cy - 16.0f, nameW, 16.0f), juce::Justification::centredLeft, true);
                g.setColour(colour::muted);
                g.setFont(uiFont(10.0f));
                fitText(g, note, juce::Rectangle<float>(nameX, cy, w - nameX - 4.0f, 14.0f), juce::Justification::centredLeft, true);
            }
            // 鳴っている大きさ（Windows のセッション）
            if (showIcon && peak > 0.0f) {
                const float meterW = 56.0f;
                const float level = juce::jlimit(0.0f, 1.0f, (gainToDb(peak) + 60.0f) / 60.0f);
                g.setColour(colour::track);
                g.fillRoundedRectangle(juce::Rectangle<float>(w - meterW - 4.0f, cy - 2.0f, meterW, 4.0f), 2.0f);
                g.setColour(colour::lampOn);
                g.fillRoundedRectangle(juce::Rectangle<float>(w - meterW - 4.0f, cy - 2.0f, meterW * level, 4.0f), 2.0f);
            }
            g.setColour(colour::sep);
            g.fillRect(0.0f, y + h - 1.0f, w, 1.0f);
        };
        row(0, ja("選ばない"), {}, chosenKey_.isEmpty(), {}, true, 0.0f, false);
        for (size_t i = 0; i < items_.size(); ++i) {
            const auto& it = items_[i];
            juce::String note;
            if (it.usedBy.isNotEmpty())
                note = it.usedBy + ja(" で使っています");
            else if (!it.running)
                note = ja("起動していません");
            else if (it.inPc && it.key != chosenKey_)
                note = ja("PC の音から外して、このトラックに入れます");
            row(static_cast<int>(i) + 1, it.name, it.icon, it.key == chosenKey_, note, it.usedBy.isEmpty(), it.peak, true);
        }
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getY() + 12.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f - 64.0f, 28.0f), juce::Justification::centredLeft, true);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.5f));
        fitFittedText(g, noteText(), juce::Rectangle<float>(r.getX() + static_cast<float>(kPad), r.getBottom() - 54.0f, r.getWidth() - static_cast<float>(kPad) * 2.0f, 34.0f).toNearestInt(),
                      juce::Justification::topLeft, 2, 1.0f);
    }

public:
    // 下の字。PC の音の流し方で分ける（最終チェック 1 回目の G10。トラックの説明文と同じ）
    juce::String noteText() const
    {
        return model_.okeDirect() ? ja("音を出したことのあるアプリが並びます。選んだアプリの音は PC の音から外れて、このトラックだけに入ります")
                                  : ja("音を出したことのあるアプリが並びます。選んだアプリの音をこのトラックで受け取ります。PC の音の再生先にも出していると二重になります");
    }

private:

    MixerModel& model_;
    int slot_;
    juce::String title_;
    BoxButton close_;
    juce::Viewport view_;
    List list_;
    std::vector<Item> items_;
    juce::String chosenKey_;
    int pressedRow_ = -1;      // 押している行。−1 は押していない（仕様書 2.146）
    juce::String pressedKey_;  // 押した行のアプリ
};

// --- 音量の自動調整の小窓（仕様書 2.113）。配信の音の列の「設定」で開く ------------------------

// 目標ラウドネス（仕様書 2.118。2026-11-18 ゆるいこ「最低保証の音量→目標ラウドネスに再変更して」）。−30〜−10 LUFS・0.5 刻み・ダブルクリックで −18
class LufsSlider final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr float kTextWidth = 84.0f;
    static constexpr float kMin = static_cast<float>(AutoGain::kTargetMin);
    static constexpr float kMax = static_cast<float>(AutoGain::kTargetMax);

    explicit LufsSlider(std::atomic<float>& target) : target_(target)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("目標ラウドネス（−30〜−10 LUFS）。配信の音がこれに近づくように音量を上げ下げします。ダブルクリックで −18 に戻します"));
    }

    std::function<void()> onChange;

    float value() const { return static_cast<float>(AutoGain::clampTarget(target_.load(std::memory_order_relaxed))); }
    void setValue(float v)
    {
        v = std::round(juce::jlimit(kMin, kMax, v) * 2.0f) / 2.0f;
        if (v != target_.load(std::memory_order_relaxed)) {
            target_.store(v, std::memory_order_relaxed);
            if (onChange)
                onChange();
        }
        repaint();
    }
    static juce::String valueText(float v) { return signedNumber(v) + " LUFS"; }

    juce::Rectangle<float> track() const { return getLocalBounds().toFloat().withTrimmedRight(kTextWidth).reduced(7.0f, 0.0f); }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const auto t = track();
        const float cy = r.getCentreY();
        const float x = t.getX() + t.getWidth() * (value() - kMin) / (kMax - kMin);
        const juce::Rectangle<float> area(t.getX(), r.getY(), t.getWidth(), r.getHeight());
        if (!drawSkinRail(g, "sliderTrack", area, false, this)) {
            g.setColour(colour::track);
            g.fillRoundedRectangle(t.getX(), cy - 2.0f, t.getWidth(), 4.0f, 2.0f);
        }
        if (x - t.getX() > 0.5f && !drawSkinRail(g, "sliderFill", area.withRight(x), false, this)) {
            g.setColour(colour::accent);
            g.fillRoundedRectangle(t.getX(), cy - 2.0f, juce::jmax(0.0f, x - t.getX()), 4.0f, 2.0f);
        }
        drawSliderThumb(g, {x - 5.0f, cy - 8.0f, 10.0f, 16.0f}, this);
        g.setColour(colour::text);
        g.setFont(uiFont(11.0f));
        fitText(g, valueText(value()), r.withLeft(r.getRight() - kTextWidth), juce::Justification::centredRight, false);
    }

    void mouseDown(const juce::MouseEvent& e) override { setFromX(static_cast<float>(e.x)); }
    void mouseDrag(const juce::MouseEvent& e) override { setFromX(static_cast<float>(e.x)); }
    void mouseDoubleClick(const juce::MouseEvent&) override { setValue(static_cast<float>(AutoGain::kTargetDefault)); }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override { setValue(value() + (wheel.deltaY > 0.0f ? 0.5f : -0.5f)); }

    // 試験用：x の位置を押した形
    void setFromX(float x)
    {
        const auto t = track();
        setValue(kMin + (x - t.getX()) / juce::jmax(1.0f, t.getWidth()) * (kMax - kMin));
    }

private:
    std::atomic<float>& target_;
};

// 設定の画面と測定の画面を切り替える。測定は 10 秒（音量テストと同じ形）
class AutoGainPanel final : public Overlay, private juce::Timer {
public:
    enum class State { Settings, Measuring };
    static constexpr int kPad = 22;
    static constexpr int kWidth = 500;
    static constexpr int kHeight = 336;
    static constexpr int kControlLeft = 176;          // 部品の左（小窓の左から）
    static constexpr double kGiveUpSeconds = 15.0;    // 音のスレッドが動いていないときは、これだけ待って諦める

    AutoGainPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, kWidth, kHeight).withCentre(area.getCentre())), model_(model), target_(model.params().autoGainTarget), on_(model.params().autoGainOn),
          measure_(ja("最初の音量を測定する")), stop_(ja("やめる")), close_(ja("閉じる"))
    {
        for (auto* c : std::initializer_list<juce::Component*>{&target_, &on_, &measure_, &close_})
            addAndMakeVisible(c);
        addChildComponent(stop_);
        close_.setFontSize(11.0f);
        measure_.setFontSize(11.5f);
        stop_.setFontSize(11.0f);
        // 説明文（仕様書 2.105）
        close_.setTooltip(closeTip());
        on_.setTooltip(ja("ON にすると、配信の音が目標ラウドネスに近づくように音量を上げ下げします。内蔵リミッターが ON のときだけ使えます。音量を上げると、部屋の音などのノイズも一緒に大きくなります"));
        measure_.setTooltip(ja("配信と同じ音を全部流しながら押してください。10 秒測って、ON にしたときの最初の音量を決めます"));
        stop_.setTooltip(ja("測るのをやめます。前の結果のままです"));
        target_.onChange = [this] {
            model_.changed();
            repaint();
        };
        on_.onChange = [this] {
            // ON にしたら LUFS の行の全体を測り直す。前の音が混ざると、調整した結果が全体の値で分からない（2026-11-17 ゆるいこ）
            if (model_.params().autoGainOn.load(std::memory_order_relaxed))
                model_.resetLoudness();
            model_.changed();
            repaint();
        };
        measure_.onClick = [this] { start(); };
        stop_.onClick = [this] { finish(ja("やめました。前の結果のままです"), true); };
        close_.onClick = [this] { close(); };
        on_.sync();
        startTimerHz(10);
        layout();
    }

    ~AutoGainPanel() override
    {
        stopTimer();
        if (state_ == State::Measuring)
            model_.stopAutoGainMeasure();
    }

    // 試験で使う
    State state() const { return state_; }
    const juce::String& message() const { return message_; }
    bool messageIsWarning() const { return warn_; }
    LufsSlider& target() { return target_; }
    SegSwitch& power() { return on_; }
    BoxButton& measureButton() { return measure_; }
    BoxButton& stopButton() { return stop_; }
    BoxButton& closeButton() { return close_; }
    void tickForTest(double wallSeconds) { tick(wallSeconds); }

    // 前回の結果の字
    juce::String resultText() const
    {
        const auto& p = model_.params();
        const double measured = p.autoGainMeasured.load(std::memory_order_relaxed);
        const double start = AutoGain::startDb(p.autoGainTarget.load(std::memory_order_relaxed), measured, p.limiterOn.load(std::memory_order_relaxed));
        if (!AutoGain::hasMeasured(measured))
            return ja("まだ測っていません（") + signedGainText(start) + ja(" から始めます）");
        return ja("前回の結果：") + signedNumber(measured) + ja(" LUFS（") + signedGainText(start) + ja(" から始めます）");
    }

    // ON の間の今の様子。注意の色にするかを warning に返す
    juce::String statusText(bool& warning) const
    {
        warning = false;
        const auto& p = model_.params();
        if (!p.autoGainOn.load(std::memory_order_relaxed))
            return ja("OFF の間は音量を変えません");
        if (!p.limiterOn.load(std::memory_order_relaxed)) {
            warning = true;
            return ja("内蔵リミッターが OFF なので使えません（音量を変えません）");
        }
        const auto a = model_.autoGain();
        if (a.guarding) {
            warning = true;
            return ja("音割れ防止が強く掛かっているので、これ以上は上げません（今 ") + signedGainText(a.db) + ja("）");
        }
        return ja("今 ") + signedGainText(a.db);
    }

    // 目標ラウドネスが YouTube の広告（−19 LUFS）を下回る（2026-11-17 ゆるいこ「-19を下回る場合に、赤字でYouTubeの広告より小さな音です　と出して」）
    bool belowAd() const { return target_.value() < static_cast<float>(SoundCheckRules::kAdLufs) - 1.0e-4f; }
    static juce::String adWarning() { return ja("YouTubeの広告より小さな音です"); }
    juce::Rectangle<int> adWarningArea() const { return {target_.getX() + 7, target_.getBottom() + 1, target_.getWidth() - 7, kAdRoom - 2}; }
    // 下の小さい文。内蔵リミッターが ON でないと使えないことをはっきり書く（2026-11-17 ゆるいこ「推奨ではなく明記して」）
    static juce::String noteText() { return ja("目標ラウドネスより小さいときは上げ、大きいときは下げます。内蔵リミッターが ON のときだけ使えます（OFF の間は音量を変えません）"); }
    static constexpr int kAdRoom = 18;   // 赤字の分。出ていないときも空けておいて、下の行が動かないようにする

    void resized() override { layout(); }

private:
    void start()
    {
        if (model_.onBreak()) {
            message_ = ja("全ミュートの間は測れません");
            warn_ = true;
            repaint();
            return;
        }
        startedAt_ = juce::Time::getMillisecondCounterHiRes() * 0.001;
        live_ = {};
        message_.clear();
        warn_ = false;
        model_.startAutoGainMeasure();
        state_ = State::Measuring;
        layout();
    }

    void finish(const juce::String& text, bool warning)
    {
        model_.stopAutoGainMeasure();
        message_ = text;
        warn_ = warning;
        state_ = State::Settings;
        layout();
    }

    void timerCallback() override { tick(juce::Time::getMillisecondCounterHiRes() * 0.001 - startedAt_); }

    void tick(double wallSeconds)
    {
        if (state_ != State::Measuring) {
            on_.sync();
            // 今の量が動く。字が変わったときだけ、その行だけ描き直す
            bool warning = false;
            const auto text = statusText(warning);
            if (text != shownStatus_) {
                shownStatus_ = text;
                repaint(on_.getRight(), rowY(1), panel_.getRight() - on_.getRight(), 30);
            }
            return;
        }
        if (model_.onBreak()) {
            finish(ja("全ミュートにしたのでやめました。前の結果のままです"), true);
            return;
        }
        const auto v = model_.autoGainMeasure();
        if (v.valid)
            live_ = v;
        const bool done = v.valid && v.seconds >= AutoGain::kMeasureSeconds;
        if (!done && wallSeconds < kGiveUpSeconds) {
            repaint();
            return;
        }
        if (!done) {
            finish(ja("測れませんでした（音が流れていません）。前の結果のままです"), true);
            return;
        }
        if (!AutoGain::hasMeasured(live_.integrated)) {
            finish(ja("音が入っていませんでした。前の結果のままです"), true);
            return;
        }
        model_.setAutoGainMeasured(live_.integrated);
        const auto& p = model_.params();
        const double start = AutoGain::startDb(p.autoGainTarget.load(std::memory_order_relaxed), live_.integrated, p.limiterOn.load(std::memory_order_relaxed));
        finish(ja("測れました：") + signedNumber(live_.integrated) + ja(" LUFS（") + signedGainText(start) + ja(" から始めます）"), false);
    }

    int rowY(int i) const { return panel_.getY() + 58 + i * 40 + (i >= 1 ? kAdRoom : 0); }

    void layout()
    {
        const bool settings = state_ == State::Settings;
        const int cx = panel_.getX() + kControlLeft;
        const int right = panel_.getRight() - kPad;
        target_.setVisible(settings);
        on_.setVisible(settings);
        measure_.setVisible(settings);
        close_.setVisible(settings);
        stop_.setVisible(!settings);
        close_.setBounds(right - 58, panel_.getY() + 14, 58, 24);
        target_.setBounds(cx, rowY(0) + 3, right - cx, 22);
        on_.setBounds(cx, rowY(1) + 3, 40, OnOffRow::kHeight);
        measure_.setBounds(panel_.getX() + kPad, rowY(2) + 2, 168, 28);
        stop_.setBounds(right - 90, panel_.getBottom() - 50, 90, 30);
        repaint();
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + static_cast<float>(kPad);
        const float w = r.getWidth() - static_cast<float>(kPad) * 2.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("音量の自動調整"), juce::Rectangle<float>(x, r.getY() + 14.0f, w - 70.0f, 26.0f), juce::Justification::centredLeft, false);
        if (state_ == State::Measuring) {
            const double left = juce::jmax(0.0, AutoGain::kMeasureSeconds - (live_.valid ? live_.seconds : 0.0));
            g.setColour(colour::text);
            g.setFont(uiFont(15.0f, true));
            fitFittedText(g, ja("配信の音にすべての音を入れてください"), juce::Rectangle<float>(x, r.getY() + 56.0f, w, 24.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
            g.setFont(uiFont(28.0f, true));
            fitText(g, ja("あと ") + juce::String(static_cast<int>(std::ceil(left - 1.0e-6))) + ja(" 秒"), juce::Rectangle<float>(x, r.getY() + 92.0f, w, 40.0f), juce::Justification::centredLeft, false);
            const auto lufs = [](double v) { return hasLufs(v) ? signedNumber(v) : juce::String::fromUTF8("―"); };
            g.setFont(uiFont(13.0f, true));
            fitText(g, ja("短期 ") + lufs(live_.shortTerm) + ja("　全体 ") + lufs(live_.integrated) + " LUFS", juce::Rectangle<float>(x, r.getY() + 146.0f, w, 24.0f), juce::Justification::centredLeft, false);
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitFittedText(g, ja("BGM・ゲーム・声など、配信で流す音を全部流しながら測ってください。配信の音の VST の後で、自動調整を掛ける前の音を測ります"),
                             juce::Rectangle<float>(x, r.getY() + 180.0f, w, 34.0f).toNearestInt(), juce::Justification::topLeft, 2, 1.0f);
            return;
        }
        const auto label = [&](int i, const juce::String& text) {
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            fitText(g, text, juce::Rectangle<float>(x, static_cast<float>(rowY(i)), static_cast<float>(kControlLeft - kPad - 8), 28.0f), juce::Justification::centredLeft, false);
        };
        label(0, ja("目標ラウドネス"));
        if (belowAd()) {
            g.setColour(colour::red);
            g.setFont(uiFont(11.5f, true));
            fitText(g, adWarning(), adWarningArea().toFloat(), juce::Justification::centredLeft, false);
        }
        label(1, ja("音量の自動調整"));
        // ON/OFF の右に今の様子
        {
            bool warning = false;
            const auto text = statusText(warning);
            g.setColour(warning ? colour::warnText : colour::muted);
            g.setFont(uiFont(11.5f, warning));
            const float sx = static_cast<float>(on_.getRight() + 10);
            fitFittedText(g, text, juce::Rectangle<float>(sx, static_cast<float>(rowY(1)), r.getRight() - static_cast<float>(kPad) - sx, 28.0f).toNearestInt(), juce::Justification::centredLeft, 2, 0.8f);
        }
        // 「最初の音量を測定する」の右に前回の結果
        {
            g.setColour(colour::muted);
            g.setFont(uiFont(11.5f));
            const float sx = static_cast<float>(measure_.getRight() + 10);
            fitFittedText(g, resultText(), juce::Rectangle<float>(sx, static_cast<float>(rowY(2)), r.getRight() - static_cast<float>(kPad) - sx, 32.0f).toNearestInt(), juce::Justification::centredLeft, 2, 0.8f);
        }
        // 測り終えた・やめた
        if (message_.isNotEmpty()) {
            g.setColour(warn_ ? colour::warnText : colour::text);
            g.setFont(uiFont(12.0f, true));
            fitFittedText(g, message_, juce::Rectangle<float>(x, static_cast<float>(rowY(3)), w, 26.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.75f);
        }
        // 注意文（ゆるいこ「目立つように書く」）。注意の札と同じ色
        const juce::Rectangle<float> note(x, r.getBottom() - 104.0f, w, 46.0f);
        g.setColour(colour::warnBg);
        g.fillRoundedRectangle(note, 8.0f);
        g.setColour(colour::warnBorder);
        g.drawRoundedRectangle(note.reduced(0.5f), 8.0f, 1.0f);
        g.setColour(colour::warnText);
        g.setFont(uiFont(15.0f, true));
        fitFittedText(g, ja("歌枠やASMRには向きません。OFFを推奨します"), note.reduced(14.0f, 0.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
        g.setColour(colour::muted);
        g.setFont(uiFont(10.5f));
        // ゆるいこの文（2026-11-17）
        fitFittedText(g, noteText(),
                         juce::Rectangle<float>(x, r.getBottom() - 50.0f, w, 34.0f).toNearestInt(), juce::Justification::topLeft, 2, 1.0f);
    }

    MixerModel& model_;
    LufsSlider target_;
    SegSwitch on_;
    BoxButton measure_, stop_, close_;
    State state_ = State::Settings;
    AutoGainMeasureView live_;
    juce::String message_;
    juce::String shownStatus_;
    bool warn_ = false;
    double startedAt_ = 0.0;
};

// --- 設定 -----------------------------------------------------------------------

// 機材の遅延の測定（仕様書 6.6・6.7・2.95）。設定の基本設定と初回の小窓の両方に置く。
// 【測定する】→ 案内と【測定を始める】【やめる】→「測定中です」→ 結果。親の時計で refresh を呼んでもらう
class MeasureControl final : public juce::Component {
public:
    static constexpr int kButtonHeight = 28;

    explicit MeasureControl(MixerModel& model) : model_(model), measure_(ja("測定する")), start_(ja("測定を始める")), cancel_(ja("やめる"))
    {
        for (auto* b : {&measure_, &start_, &cancel_})
            addChildComponent(*b);
        measure_.setTooltip(ja("機材の報告と実際の遅延の差を測ります。押すと手順が出ます"));
        start_.setTooltip(ja("測定を始めます。数秒で終わります"));
        cancel_.setTooltip(ja("測定をやめます"));
        measure_.onClick = [this] { beginConfirm(); };
        start_.onClick = [this] {
            confirming_ = false;
            started_ = true;
            result_.clear();
            model_.startMeasure();
            refresh();
        };
        cancel_.onClick = [this] {
            if (confirming_) {
                confirming_ = false;
                update();
                if (onCancelled)
                    onCancelled();
                return;
            }
            model_.cancelMeasure();
            refresh();
        };
        refresh();
    }

    std::function<void(bool ok)> onFinished;   // 測り終えた。ok は値を使えたか
    std::function<void()> onCancelled;         // 案内のところで【やめる】を押した
    std::function<void()> onBegin;             // 案内を出した
    std::function<void()> onBusyChanged;       // 案内か測定中になった・終わった。親が並べ直す

    // 案内を出して【測定を始める】を待つ
    void beginConfirm()
    {
        if (blocked())
            return;
        confirming_ = true;
        result_.clear();
        update();
        if (onBegin)
            onBegin();
    }

    void setShowStatus(bool show)
    {
        showStatus_ = show;
        update();
    }
    // 案内の頭の 2 行を出すか。初回の小窓は 2 行を上に出しているので、案内には重ねない（仕様書 2.99）
    void setShowIntro(bool show)
    {
        showIntro_ = show;
        update();
    }
    // 何を測るのかの 2 行（仕様書 2.99）。文はゆるいこの文のまま（2026-11-16）
    static juce::String introText()
    {
        return ja("本ミキサーは遅延は自動で調整されますが、その際に参考とする機材の報告が実際と違う場合があります。\n"
                  "この測定は、機材の報告と実際の遅延の誤差を測定するものとなります。");
    }
    void setMeasureLabel(const juce::String& label)
    {
        measure_.setText(label);
        resized();
    }
    bool busy() const { return confirming_ || measuring_; }
    bool blocked() const { return !model_.isMeasuring() && model_.measureBlockedReason().isNotEmpty(); }

    // 小窓を閉じるときなど。測っている途中なら止める（2.95 の検査。閉じても配信が数秒無音のままだった）
    void cancelIfMeasuring()
    {
        confirming_ = false;
        if (model_.isMeasuring())
            model_.cancelMeasure();
        started_ = false;
    }

    void refresh()
    {
        const bool measuring = model_.isMeasuring();
        if (started_ && !measuring) {
            started_ = false;
            measuring_ = false;
            result_ = model_.measureResult();
            const bool ok = model_.lastMeasureOk();
            update();
            if (onFinished)
                onFinished(ok);
            return;
        }
        measuring_ = measuring;
        update();
    }

    // 試験で使う
    BoxButton& measureButton() { return measure_; }
    BoxButton& startButton() { return start_; }
    BoxButton& cancelButton() { return cancel_; }
    const juce::String& note() const { return note_; }

    void resized() override
    {
        measure_.setBounds(0, 0, juce::jmax(110, juce::roundToInt(measure_.preferredWidth())), kButtonHeight);
        start_.setBounds(0, 0, 130, kButtonHeight);
        cancel_.setBounds(start_.isVisible() ? start_.getRight() + 8 : 0, 0, 80, kButtonHeight);
    }

    void paint(juce::Graphics& g) override
    {
        const auto area = getLocalBounds().withTrimmedTop(kButtonHeight + 6);
        g.setColour(warn_ ? colour::warnText : (confirming_ ? colour::text : colour::muted));
        g.setFont(uiFont(11.0f, confirming_ || warn_));
        fitFittedText(g, note_, area, juce::Justification::topLeft, 10, 1.0f);
    }

private:
    juce::String guideText()
    {
        // 直接のときは Windows の既定の再生デバイスからテスト音を流す（6.7）。ASIO のヘッドホンからは出ない（2.95 の検査）
        juce::String where = showIntro_ ? introText() + "\n\n" : juce::String();
        if (model_.okeDirect()) {
            const auto name = model_.defaultOutputName();
            where << ja("テスト音は「") << (name.isNotEmpty() ? name : ja("Windows の既定の再生デバイス")) << ja("」から流します。\n");
        }
        return where + ja("測っている間は配信に音が出ません。\n"
                  "ヘッドホンやイヤホンをマイクのそばに置いてください。\n"
                  "機材のダイレクトモニター（マイクの返し）は下げてください（ハウリングを防ぐため）。\n"
                  "10 秒ほど静かにしてください。\n"
                  "ワイヤレスのイヤホンやヘッドホンは、つなぎ直すたびにずれることがあります。歌うときは有線がおすすめです。");
    }

    void update()
    {
        // 測れないときは理由を出す。「なし」と WASAPI でも、PC の音を Windows から直接聞く形として Windows の再生先へ流して測る（6.7・仕様書 2.129）
        const bool block = blocked();
        if (block)
            confirming_ = false;
        measure_.setVisible(!confirming_ && !measuring_);
        measure_.setEnabled(!block);
        measure_.setAlpha(block ? 0.45f : 1.0f);
        start_.setVisible(confirming_);
        cancel_.setVisible(confirming_ || measuring_);
        warn_ = false;
        if (block) {
            note_ = model_.measureBlockedReason();
            warn_ = true;   // 「なし」でも測れるようになったので、断るのは直してほしいときだけ（仕様書 2.129）
        } else if (confirming_)
            note_ = guideText();
        else if (measuring_)
            note_ = ja("測定中です。静かにしてください");
        else if (result_.isNotEmpty()) {
            note_ = result_;
            warn_ = !model_.lastMeasureOk();
        } else
            note_ = showStatus_ ? model_.measureStatus() : juce::String();
        resized();
        // 描く字と色が変わったときだけ描き直す。設定の小窓の時計が 1 秒に 4 回呼ぶ（最終チェック 1 回目の F2）
        if (const auto key = paintedKey(); key != painted_) {
            painted_ = key;
            repaint();
        }
        // 前に知らせたときと比べる。update の頭で比べると、beginConfirm で先に変えた分を見落とした
        if (const bool nowBusy = busy(); nowBusy != lastBusy_) {
            lastBusy_ = nowBusy;
            if (onBusyChanged)
                onBusyChanged();
        }
    }

    // paint が読むもの
    juce::String paintedKey() const { return note_ + (warn_ ? "\x1f" "w" : "\x1f" "-") + (confirming_ ? "c" : "-"); }

    MixerModel& model_;
    BoxButton measure_, start_, cancel_;
    juce::String note_, result_;
    bool confirming_ = false, measuring_ = false, started_ = false, warn_ = false, showStatus_ = true, showIntro_ = true, lastBusy_ = false;
    juce::String painted_ = "\x01";   // 最後に描いた形。初めは何とも同じにならない字
};

// 押すと開く URL の文字（仕様書 2.138）。下線を付けた本文の色の文字で、乗せると指の形のカーソル
class LinkText final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit LinkText(const juce::String& text) : text_(text) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    std::function<void()> onClick;
    const juce::String& text() const { return text_; }
    static juce::Font font() { return uiFont(12.5f); }
    int idealWidth() const { return juce::roundToInt(std::ceil(textWidth(text_, font()))) + 2; }

    void paint(juce::Graphics& g) override
    {
        g.setColour(isMouseOver() ? colour::muted : colour::text);
        g.setFont(font());
        const auto r = getLocalBounds().toFloat();
        fitText(g, text_, r, juce::Justification::centredLeft, true);
        const float w = juce::jmin(r.getWidth(), static_cast<float>(idealWidth() - 2));
        g.fillRect(0.0f, r.getCentreY() + 8.0f, w, 1.0f);
    }
    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && isEnabled() && onClick)
            onClick();
    }

private:
    juce::String text_;
};

// 設定（仕様書 10.7）。大きくなりすぎないように「基本設定」「ホットキー」「VST」のタブで切り替える（2.29）。
// 0.32 で「音と録音」を足した。ミュート中の知らせ（2.64）・大きさを揃える（2.65）・録音の保存先（2.67）を基本設定に足すと枠から出るため
class SettingsPanel final : public Overlay, private juce::Timer {
public:
    enum Tab { kBasic = 0, kSound = 1, kHotkeys = 2, kVst = 3, kAbout = 4 };
    static constexpr int kTabCount = 5;

    // 制作者について（仕様書 2.94）。文はゆるいこの文のまま（2026-11-14）
    static constexpr const char* kMail = "yuruicovaisravana@gmail.com";
    static constexpr const char* kXUrl = "https://x.com/yuru_creation";
    static constexpr const char* kYouTubeUrl = "https://www.youtube.com/@yuru_creation";
    // 不具合報告（仕様書 2.138）。zip の「不具合報告の連絡について.txt」と同じ招待 URL
    static constexpr const char* kDiscordUrl = "https://discord.gg/dnhRFjDcDf";

    SettingsPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 620, 640).withCentre(area.getCentre())), model_(model),
          closeButton_(ja("閉じる")), details_(ja("詳しい情報を開く")), addFolder_(ja("フォルダを足す")), removeFolder_(ja("フォルダを外す")),
          rescan_(ja("全部を調べ直す")), cancelSingle_(ja("やめる")), closeQuits_(ja("終了する")), closeToTray_(ja("トレイにしまう")),
          startupOff_("OFF"), startupOn_(ja("開く")), translucentOff_("OFF"), translucentOn_("ON"), recordChange_(ja("変える")), recordReset_(ja("最初の場所へ")),
          saveChange_(ja("変える")), saveReset_(ja("最初の場所へ")), alertFlash_(ja("タスクバーを点滅させる（トレイではアイコンに印）")),
          alertChime_(ja("ヘッドホンに知らせの音を鳴らす")), matchLoudness_(ja("大きさを揃える（−14 LUFS）"))
    {
        // 言語（仕様書 2.145）。ボタンはそれぞれの言語の字で書く。選び直しは次の起動から効く。ほかの部品より先に作る（並べる処理がすぐ呼ばれるため）
        for (int i = 0; i < 3; ++i) {
            languageButtons_[static_cast<size_t>(i)] = std::make_unique<BoxButton>(lang::nativeName(static_cast<lang::Lang>(i)));
            languageButtons_[static_cast<size_t>(i)]->setTooltip(ja("この言語で表示します。次の起動から切り替わります"));
            languageButtons_[static_cast<size_t>(i)]->onClick = [this, i] {
                model_.setLanguageChoice(i);
                refresh();
            };
            addChildComponent(*languageButtons_[static_cast<size_t>(i)]);
        }

        static const char* const names[] = {"基本設定", "音と録音", "ホットキー", "VST", "制作者について"};
        for (int i = 0; i < kTabCount; ++i) {
            const auto name = i == kVst && model_.audioBackend().isNotEmpty() ? juce::String("VST / AU") : ja(names[i]);
            tabs_[static_cast<size_t>(i)] = std::make_unique<BoxButton>(name);
            tabs_[static_cast<size_t>(i)]->onClick = [this, i] { showTab(i); };
            tabs_[static_cast<size_t>(i)]->setTooltip(ja("「") + name + ja("」のページを開きます"));
            tabs_[static_cast<size_t>(i)]->setSkinParts("tab", "tabOn");   // プレミアムスキンパック（仕様書 2.106）
            addAndMakeVisible(*tabs_[static_cast<size_t>(i)]);
        }
        // 説明文（仕様書 2.105）
        closeButton_.setTooltip(closeTip());
        details_.setTooltip(ja("遅延・音切れ・読み込んだ VST などの詳しい情報のウィンドウを開きます"));   // 説明書の呼び方（仕様書 2.134）
        addFolder_.setTooltip(ja("VST3 を探すフォルダを足します"));
        removeFolder_.setTooltip(ja("足したフォルダを一覧から外します"));
        rescan_.setTooltip(ja("全部のフォルダの VST を調べ直します。時間が掛かることがあります"));
        cancelSingle_.setTooltip(ja("調べている VST を飛ばします"));
        closeQuits_.setTooltip(ja("ウィンドウの × を押したら Unleashing を終了します"));   // 「窓」は「ウィンドウ」（仕様書 2.140）
        closeToTray_.setTooltip(ja("ウィンドウの × を押したらタスクトレイにしまいます。音は止まりません"));
        startupOff_.setTooltip(ja("Windows を起動しても Unleashing を開きません"));
        startupOn_.setTooltip(ja("Windows を起動したら Unleashing を開きます"));
        translucentOff_.setTooltip(ja("ウィンドウを透かさずに表示します"));
        translucentOn_.setTooltip(ja("Unleashing のウィンドウを透かして、後ろのウィンドウが見えるようにします"));
        recordChange_.setTooltip(ja("録音の一時ファイルを置くフォルダを選びます"));
        recordReset_.setTooltip(ja("録音の一時ファイルの置き場を最初の場所に戻します"));
        saveChange_.setTooltip(ja("録音を保存するフォルダを選びます"));
        saveReset_.setTooltip(ja("録音の保存先を最初の場所に戻します"));
        alertFlash_.setTooltip(ja("ミュートのまま喋っているときに、タスクバーを点滅させて知らせます"));
        alertChime_.setTooltip(ja("ミュートのまま喋っているときに、ヘッドホンに小さな知らせの音を鳴らします"));
        matchLoudness_.setTooltip(ja("BGM と効果音の大きさを −14 LUFS に揃えて鳴らします"));
        copyMail_.setTooltip(ja("メールアドレスを写します"));
        openX_.setTooltip(ja("制作者の X をブラウザで開きます"));
        openYouTube_.setTooltip(ja("制作者の YouTube をブラウザで開きます"));
        openLicenses_.setTooltip(ja("使っている部品のライセンスのフォルダーを開きます"));
        discordLink_.setTooltip(ja("不具合報告の Discord サーバーをブラウザで開きます"));
        copyDiscord_.setTooltip(ja("Discord の招待 URL を写します"));
        rate_.setTooltip(ja("ASIO のサンプルレートを選びます"));
        folders_.setTooltip(ja("VST3 を探すフォルダの一覧です"));
        if (model_.audioBackend().isNotEmpty()) {
            addFolder_.setTooltip(ja("VST2 と VST3 を探すフォルダを追加します"));
            rescan_.setTooltip(ja("VST のフォルダと macOS の登録済みの AU を調べ直します"));
            folders_.setTooltip(ja("VST2 と VST3 を探すフォルダです。AU は macOS に登録されたものを検索します"));
        }
        addAndMakeVisible(closeButton_);
        for (auto* c : std::initializer_list<juce::Component*>{&rate_, &details_, &addFolder_, &removeFolder_, &rescan_, &folders_, &cancelSingle_, &hotkeyView_, &excludedView_})
            addChildComponent(c);
        closeButton_.onClick = [this] { close(); };
        details_.onClick = [this] {
            if (onDetails)
                onDetails();
        };

        // スキン（2.50）。一覧にある分だけボタンが並ぶ。押すとすぐ変わる。最後に「読み込む」（2.69）。
        // 3 段を超えたら決まった高さの欄の中でスクロールする。前は段が増えた分だけ下の行が下がり、4 つ以上読み込むと
        // 「詳しい情報を開く」が機材の遅延の欄に隠れて押せなかった（最終チェック 1 回目の G2）
        addChildComponent(skinView_);
        skinView_.setViewedComponent(&skinGrid_, false);
        skinView_.setScrollBarsShown(true, false);
        skinGrid_.addChildComponent(importSkin_);
        importSkin_.setTooltip(ja("スキンのファイル（.unleashing-skin）かスキンパック（.unleashing-skinpack）を読み込みます。読み込んだスキンは右クリックで外せます"));
        importSkin_.onClick = [this] {
            chooser_ = std::make_unique<juce::FileChooser>(ja("スキンを読み込む"), juce::File(), juce::String("*") + kSkinExtension + ";*" + kSkinPackExtension);
            chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this](const juce::FileChooser& c) {
                if (c.getResult().existsAsFile())
                    importSkinFile(c.getResult(), false);
            });
        };
        rebuildSkinButtons();

        // 録音の一時ファイルの置き場（2.49）
        for (auto* b : {&recordChange_, &recordReset_})
            addChildComponent(*b);
        recordChange_.onClick = [this] {
            chooser_ = std::make_unique<juce::FileChooser>(ja("録音の一時ファイルの置き場を選ぶ"), juce::File(model_.recordingFolder()));
            chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this](const juce::FileChooser& c) {
                if (c.getResult().isDirectory())
                    model_.setRecordingFolder(c.getResult());
                refresh();
            });
        };
        recordReset_.onClick = [this] {
            model_.setRecordingFolder({});
            refresh();
        };

        // 録音の保存先（2.67）。保存の窓とフォルダーのボタンがここを使う
        for (auto* b : {&saveChange_, &saveReset_})
            addChildComponent(*b);
        saveChange_.onClick = [this] {
            chooser_ = std::make_unique<juce::FileChooser>(ja("録音の保存先を選ぶ"), juce::File(model_.recordingSaveFolder()));
            chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this](const juce::FileChooser& c) {
                if (c.getResult().isDirectory())
                    model_.setRecordingSaveFolder(c.getResult());
                refresh();
            });
        };
        saveReset_.onClick = [this] {
            model_.setRecordingSaveFolder({});
            refresh();
        };

        // ミュート中の知らせ（2.64）と大きさを揃える（2.65）
        for (auto* c : {&alertFlash_, &alertChime_, &matchLoudness_})
            addChildComponent(*c);
        alertFlash_.onClick = [this] {
            model_.setMuteAlertFlash(!model_.muteAlertFlash());
            refresh();
        };
        alertChime_.onClick = [this] {
            model_.setMuteAlertChime(!model_.muteAlertChime());
            refresh();
        };
        matchLoudness_.onClick = [this] {
            model_.setMatchLoudness(!model_.matchLoudness());
            refresh();
        };

        // × で閉じたとき（2.37）と Windows の起動時（2.38）
        for (auto* b : {&closeQuits_, &closeToTray_, &startupOff_, &startupOn_, &translucentOff_, &translucentOn_})
            addChildComponent(*b);
        // 半透明化（仕様書 2.108）
        translucentOff_.onClick = [this] {
            model_.setTranslucent(false);
            refresh();
        };
        translucentOn_.onClick = [this] {
            model_.setTranslucent(true);
            refresh();
        };
        closeQuits_.onClick = [this] {
            model_.setTrayOnClose(false);
            refresh();
        };
        closeToTray_.onClick = [this] {
            model_.setTrayOnClose(true);
            refresh();
        };
        startupOff_.onClick = [this] {
            startupRefusal_ = model_.setStartWithWindows(false);
            refresh();
        };
        startupOn_.onClick = [this] {
            startupRefusal_ = model_.setStartWithWindows(true);
            refresh();
        };

        // 制作者について（2.94）。メールは写すだけ（メールのアプリを設定していない PC では mailto が何もしないため）。リンクは文字のボタン
        for (auto* b : {&copyMail_, &openX_, &openYouTube_, &openLicenses_})
            addChildComponent(*b);
        copyMail_.onClick = [this] {
            copyText(kMail);
            mailCopiedAt_ = juce::Time::getMillisecondCounterHiRes() * 0.001;
            repaint();
        };
        openX_.onClick = [this] { openLink(kXUrl); };
        openYouTube_.onClick = [this] { openLink(kYouTubeUrl); };
        openLicenses_.onClick = [this] {
            if (licensesFolder.isDirectory())
                openFolder(licensesFolder);
        };
        // 不具合報告（仕様書 2.138）。URL は押すとブラウザで開く。横の「コピー」で写す
        addChildComponent(discordLink_);
        addChildComponent(copyDiscord_);
        discordLink_.onClick = [this] { openLink(kDiscordUrl); };
        copyDiscord_.onClick = [this] {
            copyText(kDiscordUrl);
            discordCopiedAt_ = juce::Time::getMillisecondCounterHiRes() * 0.001;
            repaint();
        };

        // 機材の遅延の測定（仕様書 2.95）。詳しい情報から基本設定の一番下へ移した
        addChildComponent(measureControl_);
        measureControl_.onBusyChanged = [this] {
            resized();
            repaint();
        };

        rate_.items = [this] { return model_.sampleRates().items; };
        rate_.onSelect = [this](int i) { model_.selectSampleRate(i); };

        static const double scales[] = {0.75, 1.0, 1.25, 1.5};
        for (int i = 0; i < 4; ++i) {
            auto button = std::make_unique<BoxButton>(juce::String(juce::roundToInt(scales[i] * 100.0)) + " %");
            button->setTooltip(ja("ウィンドウの大きさを ") + juce::String(juce::roundToInt(scales[i] * 100.0)) + ja(" % にします"));   // 仕様書 2.140
            const double value = scales[i];
            button->onClick = [this, value] {
                model_.setDisplayScale(value);
                refresh();
            };
            addChildComponent(*button);
            scaleButtons_.push_back(std::move(button));
        }

        addFolder_.onClick = [this] {
            const auto title = model_.audioBackend().isEmpty() ? ja("VST3 のフォルダを選ぶ") : ja("VST のフォルダを選ぶ");
            chooser_ = std::make_unique<juce::FileChooser>(title);
            chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this](const juce::FileChooser& c) {
                if (c.getResult().isDirectory())
                    model_.addVstFolder(c.getResult());
                refresh();
            });
        };
        removeFolder_.onClick = [this] {
            juce::PopupMenu menu;
            const auto list = model_.vstFolders();
            for (int i = 0; i < list.size(); ++i)
                menu.addItem(i + 1, list[i], model_.canRemoveVstFolder(i));
            juce::Component::SafePointer<SettingsPanel> self(this);
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&removeFolder_), [self](int chosen) {
                if (self != nullptr && chosen > 0) {
                    self->model_.removeVstFolder(chosen - 1);
                    self->refresh();
                }
            });
        };
        rescan_.onClick = [this] { model_.rescan(); };
        cancelSingle_.onClick = [this] { model_.cancelRescanOne(); };

        folders_.setMultiLine(true);
        folders_.setReadOnly(true);
        folders_.setCaretVisible(false);
        folders_.setFont(uiFont(11.0f));
        folders_.setScrollbarsShown(true);
        folders_.setColour(juce::TextEditor::backgroundColourId, colour::offRow);
        folders_.setColour(juce::TextEditor::outlineColourId, colour::frame);

        hotkeyView_.setViewedComponent(&hotkeyList_, false);
        hotkeyView_.setScrollBarsShown(true, false);
        excludedView_.setViewedComponent(&excludedList_, false);
        excludedView_.setScrollBarsShown(true, false);

        if (model_.audioBackend().isNotEmpty()) {
            for (auto* c : std::initializer_list<juce::Component*>{tabs_[kHotkeys].get(), &closeToTray_,
                    &startupOff_, &startupOn_, &alertFlash_, &measureControl_})
                disableControl(*c);
            rate_.setTooltip(ja("サンプルレートを選びます"));
        }
        showTab(kBasic);
        startTimerHz(4);
    }

    ~SettingsPanel() override
    {
        endCapture();
        measureControl_.cancelIfMeasuring();   // 2.95 の検査
    }

    std::function<void()> onDetails;
    std::function<void()> onSkinChanged;   // 窓全体を描き直してもらう

    // 制作者について（2.94）。試験では差し替えて、本物のクリップボードとブラウザーに触らない
    std::function<void(const juce::String&)> copyText = [](const juce::String& text) { juce::SystemClipboard::copyTextToClipboard(text); };
    std::function<void(const juce::String&)> openLink = [](const juce::String& url) { juce::URL(url).launchInDefaultBrowser(); };
    std::function<void(const juce::File&)> openFolder = [](const juce::File& folder) { folder.startAsProcess(); };
    juce::File licensesFolder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("licenses");

    // 試験でも使う
    void chooseSkin(int index)
    {
        model_.setSkin(index);
        applySkin(index);
        if (onSkinChanged)
            onSkinChanged();
        refresh();
    }
    int skinButtonCount() const { return static_cast<int>(skinButtons_.size()); }
    BoxButton& skinButton(int i) { return *skinButtons_[static_cast<size_t>(i)]; }
    BoxButton& importSkinButton() { return importSkin_; }
    const juce::String& skinNote() const { return skinNote_; }
    bool skinNoteWarns() const { return skinWarn_; }

    // スキンを読み込む（仕様書 2.69）。同じ名前があれば聞いてから上書きする。試験では ask を false にして聞かない
    void importSkinFile(const juce::File& file, bool overwrite, bool ask = true)
    {
        const auto r = model_.importSkin(file, overwrite);
        if (r.exists) {
            if (!ask) {
                skinNote_ = ja("「") + r.name + ja("」はもう読み込んであります");
                skinWarn_ = true;
                refresh();
                return;
            }
            juce::Component::SafePointer<SettingsPanel> self(this);
            juce::NativeMessageBox::showForOptionsAsync(juce::MessageBoxOptions()
                                                  .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                                  .withTitle(ja("スキンを読み込む"))
                                                  .withMessage(ja("「") + r.name + ja("」というスキンはもう読み込んであります。上書きしますか？"))
                                                  .withButton(ja("上書きする"), 1)
                                                  .withButton(ja("やめる"), 0),
                                              [self, file](int chosen) {
                                                  if (self != nullptr && chosen == 1)
                                                      self->importSkinFile(file, true);
                                              });
            return;
        }
        if (r.error.isNotEmpty()) {
            skinNote_ = r.error;
            skinWarn_ = true;
            refresh();
            return;
        }
        rebuildSkinButtons();
        skinNote_ = ja("「") + r.name + ja("」を読み込みました") + (r.notice.isNotEmpty() ? ja("。") + r.notice : juce::String());
        skinWarn_ = r.notice.isNotEmpty();
        chooseSkin(r.index);
        revealActiveSkin();
    }

    // 読み込んだスキンを外す。試験では聞かずに外す
    void removeSkinNow(int index)
    {
        const auto name = skinName(index);
        if (!model_.removeSkin(index)) {
            // 消せなかったら「外しました」と言わない（最終チェック 1 回目の G3）
            rebuildSkinButtons();
            skinNote_ = ja("「") + name + ja("」を外せませんでした（ファイルを消せません）");
            skinWarn_ = true;
            refresh();
            return;
        }
        rebuildSkinButtons();
        applySkin(model_.skin());
        if (onSkinChanged)
            onSkinChanged();
        skinNote_ = ja("「") + name + ja("」を外しました");
        skinWarn_ = false;
        refresh();
    }
    juce::Rectangle<int> panelBounds() const { return panel_; }

    // 試験で使う
    int currentTab() const { return tab_; }
    BoxButton& tabButton(int i) { return *tabs_[static_cast<size_t>(i)]; }
    int hotkeyRowCount() const { return static_cast<int>(keyRows_.size()); }
    const juce::String& hotkeyRowLabel(int i) const { return keyRows_[static_cast<size_t>(i)]->label; }
    BoxButton& keyButton(int i) { return keyRows_[static_cast<size_t>(i)]->key; }
    BoxButton& clearButton(int i) { return keyRows_[static_cast<size_t>(i)]->clear; }
    ChainMark& chainMark(int i) { return keyRows_[static_cast<size_t>(i)]->chain; }
    int excludedRowCount() const { return static_cast<int>(excludedRows_.size()); }
    BoxButton& rescanOneButton(int i) { return excludedRows_[static_cast<size_t>(i)]->again; }
    BoxButton& cancelSingleButton() { return cancelSingle_; }
    int capturing() const { return capture_; }
    const juce::String& hotkeyNote() const { return hotkeyNote_; }
    const juce::String& singleNote() const { return singleNote_; }
    BoxButton& closeQuitsButton() { return closeQuits_; }
    BoxButton& closeToTrayButton() { return closeToTray_; }
    BoxButton& startupOffButton() { return startupOff_; }
    BoxButton& startupOnButton() { return startupOn_; }
    BoxButton& translucentOffButton() { return translucentOff_; }
    BoxButton& languageButton(int i) { return *languageButtons_[static_cast<size_t>(juce::jlimit(0, 2, i))]; }   // 試験で使う（2.145）
    const juce::String& languageNote() const { return languageNote_; }
    BoxButton& translucentOnButton() { return translucentOn_; }
    BoxButton& saveFolderChangeButton() { return saveChange_; }
    BoxButton& tempFolderChangeButton() { return recordChange_; }
    CheckRow& alertFlashRow() { return alertFlash_; }
    CheckRow& alertChimeRow() { return alertChime_; }
    CheckRow& matchLoudnessRow() { return matchLoudness_; }
    MeasureControl& measureControl() { return measureControl_; }
    BoxButton& copyMailButton() { return copyMail_; }
    BoxButton& xButton() { return openX_; }
    BoxButton& youTubeButton() { return openYouTube_; }
    BoxButton& licensesButton() { return openLicenses_; }
    LinkText& discordLink() { return discordLink_; }
    BoxButton& copyDiscordButton() { return copyDiscord_; }
    bool mailCopiedShown() const { return mailCopiedAt_ >= 0.0 && juce::Time::getMillisecondCounterHiRes() * 0.001 - mailCopiedAt_ < 2.0; }
    bool discordCopiedShown() const { return discordCopiedAt_ >= 0.0 && juce::Time::getMillisecondCounterHiRes() * 0.001 - discordCopiedAt_ < 2.0; }
    juce::Rectangle<int> aboutTextArea() const { return aboutText_; }   // 試験で使う。文と権利表記が描かれる範囲
    void refreshNow() { refresh(); }
    const juce::String& startupText() const { return startupText_; }

    void showTab(int tab)
    {
        endCapture();
        if (tab != kBasic)
            measureControl_.cancelIfMeasuring();   // ほかのタブでは【やめる】を押せないので止める（2.95 の検査）
        tab_ = juce::jlimit(0, kTabCount - 1, tab);
        for (int i = 0; i < kTabCount; ++i)
            tabs_[static_cast<size_t>(i)]->setAccent(i == tab_);
        refresh();
    }

    void resized() override
    {
        const int left = panel_.getX() + 20;
        const int right = panel_.getRight() - 20;
        // 「制作者について」は 7 文字で 110 に収まらないので、右の余りを全部使う（2.94）
        for (int i = 0; i < kTabCount; ++i)
            tabs_[static_cast<size_t>(i)]->setBounds(left + i * 116, panel_.getY() + 50, i == kAbout ? right - (left + i * 116) : 110, 28);
        closeButton_.setBounds(right - 90, panel_.getBottom() - 46, 90, 30);
        const int top = contentTop();
        const int bottom = panel_.getBottom() - 64;

        // 測定の案内と測定中は、基本設定のほかの行を隠して測定に広く使う。スキンを読み込んで行が増えても案内が切れない（2.95 の検査）
        const bool measureFocus = tab_ == kBasic && measureControl_.busy();
        const bool basic = tab_ == kBasic && !measureFocus;
        const bool sound = tab_ == kSound;
        const bool keys = tab_ == kHotkeys;
        const bool vst = tab_ == kVst;
        rate_.setVisible(basic);
        details_.setVisible(basic);
        for (auto* b : {&closeQuits_, &closeToTray_, &startupOff_, &startupOn_, &translucentOff_, &translucentOn_})
            b->setVisible(basic);
        for (auto* b : {&recordChange_, &recordReset_, &saveChange_, &saveReset_})
            b->setVisible(sound);
        for (auto* c : {&alertFlash_, &alertChime_, &matchLoudness_})
            c->setVisible(sound);
        for (auto& b : scaleButtons_)
            b->setVisible(basic);
        for (auto& b : skinButtons_)
            b->setVisible(basic);
        importSkin_.setVisible(basic);
        skinView_.setVisible(basic);
        for (auto& b : languageButtons_)
            b->setVisible(basic);
        hotkeyView_.setVisible(keys);
        for (auto* c : std::initializer_list<juce::Component*>{&folders_, &addFolder_, &removeFolder_, &rescan_, &excludedView_})
            c->setVisible(vst);
        const bool about = tab_ == kAbout;
        for (auto* b : {&copyMail_, &openX_, &openYouTube_, &openLicenses_, &copyDiscord_})
            b->setVisible(about);
        discordLink_.setVisible(about);
        layoutAbout(left, right, top);

        const int valueLeft = left + 140;
        for (size_t i = 0; i < languageButtons_.size(); ++i)
            languageButtons_[i]->setBounds(valueLeft + static_cast<int>(i) * 102, top, 96, 28);
        {
            // スキンのボタンはスクロールの欄の中。3 段までは今までと同じ場所に出る（最終チェック 1 回目の G2）
            const int rowsAll = skinRowCount();
            const bool scroll = rowsAll > kMaxSkinRows;
            const int gridW = kSkinsPerRow * 102 - 6;
            skinGrid_.setSize(gridW, (rowsAll - 1) * kSkinRowStep + 28);
            skinView_.setBounds(valueLeft, top + kLanguageRow, gridW + (scroll ? skinView_.getScrollBarThickness() + 4 : 0), skinRowsExtra() + 28);
            for (size_t i = 0; i <= skinButtons_.size(); ++i) {
                const int n = static_cast<int>(i);
                auto& b = i < skinButtons_.size() ? *skinButtons_[i] : importSkin_;
                b.setBounds(n % kSkinsPerRow * 102, n / kSkinsPerRow * kSkinRowStep, 96, 28);
            }
        }
        // スキンの段が増えた分だけ、下の行をまとめて下げる。読み込んだときの一言の行も取る（2.69）
        const int rows = top + kLanguageRow + skinRowsExtra() + kSkinNoteHeight;
        // 半透明化はスキンの段のすぐ下。サンプルレートから下は 40 下げる（仕様書 2.108）
        translucentOff_.setBounds(valueLeft, rows + 40, 110, 28);
        translucentOn_.setBounds(valueLeft + 116, rows + 40, 130, 28);
        rate_.setBounds(valueLeft, rows + 80, 180, 28);
        int x = valueLeft;
        for (auto& button : scaleButtons_) {
            button->setBounds(x, rows + 120, 70, 28);
            x += 76;
        }
        closeQuits_.setBounds(valueLeft, rows + 160, 110, 28);
        closeToTray_.setBounds(valueLeft + 116, rows + 160, 130, 28);
        startupOff_.setBounds(valueLeft, rows + 200, 110, 28);
        startupOn_.setBounds(valueLeft + 116, rows + 200, 130, 28);
        details_.setBounds(valueLeft, rows + 260, 150, 28);
        measureControl_.setVisible(tab_ == kBasic);
        {
            const int bottomLimit = panel_.getBottom() - 64;
            const int y = measureFocus ? top : juce::jmin(rows + 308, bottomLimit - 60);
            measureY_ = y;
            measureControl_.setBounds(valueLeft, y, right - valueLeft, bottomLimit - y);
        }

        // 音と録音（2.64・2.65・2.67）
        alertFlash_.setBounds(valueLeft, top, right - valueLeft, 28);
        alertChime_.setBounds(valueLeft, top + 30, right - valueLeft, 28);
        matchLoudness_.setBounds(valueLeft, top + 80, right - valueLeft, 28);
        saveChange_.setBounds(valueLeft, top + 150, 80, 28);
        saveReset_.setBounds(valueLeft + 86, top + 150, 110, 28);
        recordChange_.setBounds(valueLeft, top + 216, 80, 28);
        recordReset_.setBounds(valueLeft + 86, top + 216, 110, 28);

        hotkeyView_.setBounds(left, top, right - left, bottom - top - 40);
        layoutKeyRows();

        folders_.setBounds(valueLeft, top, right - valueLeft, 58);
        addFolder_.setBounds(valueLeft, top + 64, 120, 28);
        removeFolder_.setBounds(valueLeft + 128, top + 64, 120, 28);
        rescan_.setBounds(valueLeft + 256, top + 64, juce::jmin(130, right - valueLeft - 256), 28);
        excludedTop_ = top + 108 + 22;
        const int singleH = 34;
        excludedView_.setBounds(left, excludedTop_, right - left, bottom - excludedTop_ - singleH);
        cancelSingle_.setBounds(right - 70, bottom - singleH + 4, 70, 26);
        cancelSingle_.setVisible(vst && single_.running);
        layoutExcludedRows();
    }

    // キーは KeyCaptureWatch が受け取る（仕様書 2.101）。入れている間の Esc で設定を閉じない
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (capture_ < 0)
            return Overlay::keyPressed(key);
        return true;
    }
    KeyCaptureWatch& keyCaptureWatch() { return keyWatch_; }

    // ほかのアプリへ移ったらキーを待つのをやめる。全部のホットキーが止まったままにならないように
    void focusLost(FocusChangeType) override
    {
        if (capture_ >= 0) {
            endCapture();
            refresh();
        }
    }

private:
    // ホットキーの 1 行（仕様書 2.30）
    struct KeyRowView final : public juce::Component {
        KeyRowView() : key(juce::String()), clear(juce::String::fromUTF8("×"))
        {
            key.setFontSize(11.0f);
            clear.setFontSize(11.0f);
            addAndMakeVisible(key);
            addChildComponent(clear);
            addChildComponent(chain);
            setInterceptsMouseClicks(false, true);
        }
        void paint(juce::Graphics& g) override
        {
            const float labelW = static_cast<float>(chain.getX()) - 6.0f;
            g.setColour(colour::text);
            g.setFont(uiFont(12.0f));
            fitText(g, label, juce::Rectangle<float>(0.0f, 0.0f, labelW, problem.isEmpty() ? static_cast<float>(getHeight()) : 20.0f), juce::Justification::centredLeft, true);
            if (problem.isNotEmpty()) {
                g.setColour(colour::warnText);
                g.setFont(uiFont(10.0f, true));
                fitText(g, problem, juce::Rectangle<float>(0.0f, 18.0f, labelW, 14.0f), juce::Justification::centredLeft, true);
            }
        }
        void resized() override
        {
            clear.setBounds(getWidth() - 26 - 4, 4, 26, 26);
            key.setBounds(getWidth() - 26 - 8 - 180, 4, 180, 26);
            chain.setBounds(key.getX() - ChainMark::kSize - 2, 4 + (26 - ChainMark::kSize) / 2, ChainMark::kSize, ChainMark::kSize);
        }
        int id = 0;
        juce::String label, problem;
        BoxButton key, clear;
        ChainMark chain;
    };

    // 一覧から外した VST の 1 行（仕様書 2.31）
    struct ExcludedRowView final : public juce::Component {
        ExcludedRowView() : again(ja("これだけ調べ直す"))
        {
            again.setFontSize(11.0f);
            addAndMakeVisible(again);
        }
        void paint(juce::Graphics& g) override
        {
            const float textW = static_cast<float>(again.getX()) - 8.0f;
            g.setColour(colour::text);
            g.setFont(uiFont(12.0f, true));
            fitText(g, file, juce::Rectangle<float>(0.0f, 3.0f, textW, 18.0f), juce::Justification::centredLeft, true);
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitText(g, reason, juce::Rectangle<float>(0.0f, 21.0f, textW, 16.0f), juce::Justification::centredLeft, true);
            g.setColour(colour::sep);
            g.fillRect(0, getHeight() - 1, getWidth(), 1);
        }
        void resized() override { again.setBounds(getWidth() - 130 - 4, 7, 130, 26); }
        juce::String path, file, reason;
        BoxButton again;
    };

    static constexpr int kKeyRowHeight = 36;
    static constexpr int kExcludedRowHeight = 42;

    int contentTop() const { return panel_.getY() + 96; }

    // スキンのボタンは 1 段に 3 個（2026-11-09 ゆるいこ：5 個目が設定の枠から飛び出していた）
    static constexpr int kSkinsPerRow = 3;
    static constexpr int kSkinRowStep = 34;
    static constexpr int kSkinNoteHeight = 16;
    static constexpr int kLanguageRow = 40;   // 言語の行（仕様書 2.145）。スキンから下はこの分だけ下がる
    static constexpr int kMaxSkinRows = 3;    // スキンの欄に一度に出す段の数。超えたらスクロールする（最終チェック 1 回目の G2）
    int skinRowCount() const
    {
        const int count = static_cast<int>(skinButtons_.size()) + 1;   // 「読み込む」も数える
        return (count + kSkinsPerRow - 1) / kSkinsPerRow;
    }
    int skinRowsExtra() const { return (juce::jmin(skinRowCount(), kMaxSkinRows) - 1) * kSkinRowStep; }

    // スキンのボタンを一覧から作り直す（読み込んだ・外したとき）
    void rebuildSkinButtons()
    {
        for (auto& b : skinButtons_)
            skinGrid_.removeChildComponent(b.get());
        skinButtons_.clear();
        for (int i = 0; i < skinCount(); ++i) {
            auto button = std::make_unique<BoxButton>(skinName(i));
            button->onClick = [this, i] { chooseSkin(i); };
            button->setTooltip(ja("スキンを「") + skinName(i) + ja("」にします"));
            if (const auto* imported = importedSkinAt(i)) {
                button->setTooltip(ja("スキンを「") + skinName(i) + ja("」にします\n") + (imported->author.isNotEmpty() ? ja("作った人：") + imported->author + "\n" : juce::String()) + ja("右クリックで外せます"));
                button->onRightClick = [this, i] { askRemoveSkin(i); };
            }
            skinGrid_.addChildComponent(*button);
            skinButtons_.push_back(std::move(button));
        }
        resized();
    }

    // 使っているスキンのボタンが欄の外なら、見える所までスクロールする。読み込んだスキンはすぐ使うので、読み込んだ後に見える（最終チェック 1 回目の G2）
    void revealActiveSkin()
    {
        if (!juce::isPositiveAndBelow(model_.skin(), static_cast<int>(skinButtons_.size())))
            return;
        const auto r = skinButtons_[static_cast<size_t>(model_.skin())]->getBounds();
        if (!skinView_.getViewArea().contains(r))
            skinView_.setViewPosition(0, juce::jmax(0, r.getBottom() - skinView_.getHeight()));
    }

    void askRemoveSkin(int index)
    {
        juce::PopupMenu menu;
        menu.addItem(1, ja("このスキンを外す"));
        juce::Component::SafePointer<SettingsPanel> self(this);
        const auto name = skinName(index);
        const auto id = skinId(index);   // 確かめは画面の名前でなく ID で（仕様書 2.146）
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(skinButtons_[static_cast<size_t>(index)].get()), [self, index, name, id](int chosen) {
            if (self == nullptr || chosen != 1)
                return;
            juce::NativeMessageBox::showForOptionsAsync(juce::MessageBoxOptions()
                                                  .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                                  .withTitle(ja("スキンを外す"))
                                                  .withMessage(ja("「") + name + ja("」を外しますか？使っていたときはデフォルトに戻ります"))
                                                  .withButton(ja("外す"), 1)
                                                  .withButton(ja("やめる"), 0),
                                              [self, index, id](int answer) {
                                                  // 聞いている間に一覧が変わっていたら外さない
                                                  if (self != nullptr && answer == 1 && skinId(index) == id)
                                                      self->removeSkinNow(index);
                                              });
        });
    }

    void beginCapture(int id)
    {
        keyWatch_.onDone = [this](unsigned key) {
            const int at = capture_;
            capture_ = -1;
            keyRefusal_ = model_.setHotkeyFor(at, key);
            refresh();
        };
        keyWatch_.onRefused = [this](const juce::String& reason) {
            capture_ = -1;
            keyRefusal_ = reason;
            refresh();
        };
        keyWatch_.onCancelled = [this] {
            capture_ = -1;
            refresh();
        };
        keyWatch_.onChanged = [this] { refresh(); };
        capture_ = id;
        keyRefusal_.clear();
        keyWatch_.start();
        refresh();
        grabKeyboardFocus();
    }

    void endCapture()
    {
        if (capture_ >= 0) {
            capture_ = -1;
            keyWatch_.stop();
        }
    }

    void layoutKeyRows()
    {
        const int w = juce::jmax(0, hotkeyView_.getWidth() - hotkeyView_.getScrollBarThickness() - 2);
        hotkeyList_.setSize(w, kKeyRowHeight * static_cast<int>(keyRows_.size()));
        for (size_t i = 0; i < keyRows_.size(); ++i)
            keyRows_[i]->setBounds(0, kKeyRowHeight * static_cast<int>(i), w, kKeyRowHeight);
    }

    void layoutExcludedRows()
    {
        const int w = juce::jmax(0, excludedView_.getWidth() - excludedView_.getScrollBarThickness() - 2);
        excludedList_.setSize(w, kExcludedRowHeight * static_cast<int>(excludedRows_.size()));
        for (size_t i = 0; i < excludedRows_.size(); ++i)
            excludedRows_[i]->setBounds(0, kExcludedRowHeight * static_cast<int>(i), w, kExcludedRowHeight);
    }

    void refreshKeyRows()
    {
        const auto rows = model_.hotkeyRows();
        bool same = rows.size() == keyRows_.size();
        for (size_t i = 0; same && i < rows.size(); ++i)
            same = rows[i].id == keyRows_[i]->id && rows[i].label == keyRows_[i]->label;
        if (!same) {
            keyRows_.clear();
            for (const auto& r : rows) {
                auto view = std::make_unique<KeyRowView>();
                view->id = r.id;
                view->label = r.label;
                const int id = r.id;
                view->key.onClick = [this, id] { beginCapture(id); };
                view->key.setTooltip(keyTip());
                view->clear.setTooltip(clearKeyTip());
                view->clear.onClick = [this, id] {
                    model_.clearHotkeyFor(id);
                    keyRefusal_.clear();
                    refresh();
                };
                hotkeyList_.addAndMakeVisible(*view);
                keyRows_.push_back(std::move(view));
            }
            layoutKeyRows();
        }
        juce::String taken;
        for (size_t i = 0; i < rows.size(); ++i) {
            auto& view = *keyRows_[i];
            const bool waiting = capture_ == rows[i].id;
            view.key.setText(waiting ? (keyWatch_.heldText().isNotEmpty() ? keyWatch_.heldText() : ja("キーを押してください")) : rows[i].key.isNotEmpty() ? rows[i].key : ja("キーなし"));
            view.key.setAccent(waiting);
            view.clear.setVisible(rows[i].key.isNotEmpty() && !waiting);
            view.chain.setLinks(waiting ? juce::String() : rows[i].linked);
            // 行が描く字（理由）が変わったときだけ描き直す（最終チェック 1 回目の F2）
            if (const auto problem = capture_ < 0 ? rows[i].problem : juce::String(); problem != view.problem) {
                view.problem = problem;
                view.repaint();
            }
        }
        hotkeyWarn_ = keyRefusal_.isNotEmpty();
        hotkeyNote_ = keyRefusal_.isNotEmpty() ? keyRefusal_
                    : capture_ >= 0 ? KeyCaptureWatch::waitingText()
                                    : ja("押すたびに切り替わります。ほかのアプリを触っている間も効き、キーはほかのアプリにもそのまま届きます。足したトラックのキーはセーブデータに残ります");
    }

    void refreshExcludedRows()
    {
        const auto list = model_.excludedList();
        bool same = list.size() == excludedRows_.size();
        for (size_t i = 0; same && i < list.size(); ++i)
            same = list[i].path == excludedRows_[i]->path && list[i].reason == excludedRows_[i]->reason;
        if (!same) {
            excludedRows_.clear();
            for (const auto& e : list) {
                auto view = std::make_unique<ExcludedRowView>();
                view->path = e.path;
                view->file = e.file;
                view->reason = e.reason;
                const auto path = e.path;
                view->again.onClick = [this, path] {
                    if (model_.scanProgress().running || model_.singleScan().running)
                        return;
                    model_.rescanOne(path);
                    // 行を作り直すと、今動いている onClick ごと消えることがある。後で更新する（0.31）
                    juce::Component::SafePointer<SettingsPanel> self(this);
                    juce::MessageManager::callAsync([self] {
                        if (self != nullptr)
                            self->refresh();
                    });
                };
                excludedList_.addAndMakeVisible(*view);
                excludedRows_.push_back(std::move(view));
            }
            layoutExcludedRows();
        }
        single_ = model_.singleScan();
        const bool scanning = model_.scanProgress().running;
        singleWarn_ = false;
        if (single_.running) {
            singleNote_ = single_.file + ja(" を調べています（") + juce::String(juce::roundToInt(single_.seconds)) + ja(" 秒");
            if (single_.count > 0)
                singleNote_ += ja("・中の VST ") + juce::String(single_.count) + ja(" 本");
            singleNote_ += ja("）。ウィンドウが出たら答えてください");   // 仕様書 2.140
        } else if (scanning) {
            singleNote_ = ja("全部を調べている間は、1 本ずつは調べられません");
        } else if (single_.result.isNotEmpty()) {
            singleNote_ = single_.file + ja("：") + single_.result;
            singleWarn_ = single_.failed;
        } else {
            singleNote_ = list.empty() ? ja("外した VST はありません") : ja("「これだけ調べ直す」は 1 本だけを、ほかと同時にせず長く待って調べます");
        }
    }

    void refreshStartup()
    {
        const bool startup = model_.startWithWindows();
        startupOff_.setAccent(!startup);
        startupOn_.setAccent(startup);
        const auto note = model_.startupNote();
        startupWarn_ = startupRefusal_.isNotEmpty() || note.isNotEmpty();
        startupText_ = startupRefusal_.isNotEmpty() ? startupRefusal_ : note.isNotEmpty() ? note
                     : startup ? ja("スタートアップのフォルダーにショートカットがあります") : juce::String();
    }

    // 小窓が描く字と場所。変わったときだけ描き直す（最終チェック 1 回目の F2）。部品（ボタン・欄）は自分で描き直す。
    // 小窓はウィンドウ全体の大きさで透けているので、描き直すとウィンドウ全体が描き直しになる。前は 1 秒に 4 回そうしていた
    juce::String paintKey() const
    {
        juce::String key;
        const auto sep = juce::String::charToString(static_cast<juce::juce_wchar>(0x1f));
        key << tab_ << sep << (measureControl_.busy() ? 1 : 0) << sep << measureY_ << sep << skinRowsExtra();
        if (tab_ == kBasic)
            key << sep << languageNote_ << sep << skinNote_ << sep << (skinWarn_ ? 1 : 0) << sep << startupText_ << sep << (startupWarn_ ? 1 : 0) << sep << startupOff_.getBounds().toString();
        else if (tab_ == kSound)
            key << sep << model_.recordingSaveFolder() << sep << model_.recordingFolder() << sep << matchLoudness_.getBounds().toString();
        else if (tab_ == kAbout)
            key << sep << (mailCopiedShown() ? 1 : 0) << sep << (discordCopiedShown() ? 1 : 0) << sep << aboutText_.toString();
        else if (tab_ == kHotkeys)
            key << sep << hotkeyNote_ << sep << (hotkeyWarn_ ? 1 : 0) << sep << hotkeyView_.getBounds().toString();
        else
            key << sep << singleNote_ << sep << (singleWarn_ ? 1 : 0) << sep << excludedTop_ << sep << (cancelSingle_.isVisible() ? 1 : 0) << sep << excludedView_.getBounds().toString();
        return key;
    }

    void refresh()
    {
        measureControl_.refresh();   // 仕様書 2.95
        for (size_t i = 0; i < skinButtons_.size(); ++i)
            skinButtons_[i]->setAccent(static_cast<int>(i) == model_.skin());
        folders_.setColour(juce::TextEditor::backgroundColourId, colour::offRow);
        folders_.setColour(juce::TextEditor::outlineColourId, colour::frame);
        folders_.setColour(juce::TextEditor::textColourId, colour::text);
        // 字の色を塗り直すと毎回描き直しになる。スキンで色が変わったときだけ塗る（最終チェック 1 回目の F2）
        if (colour::text != foldersTextColour_) {
            foldersTextColour_ = colour::text;
            folders_.applyColourToAllText(colour::text, true);
        }
        const auto rates = model_.sampleRates();
        rate_.setText(juce::isPositiveAndBelow(rates.selected, rates.items.size()) ? rates.items[rates.selected] : juce::String());
        if (model_.audioBackend().isNotEmpty()) {
            rate_.setEnabled(!rates.items.isEmpty());
            rate_.setAlpha(rates.items.isEmpty() ? 0.4f : 1.0f);
        }
        static const double scales[] = {0.75, 1.0, 1.25, 1.5};
        for (size_t i = 0; i < scaleButtons_.size(); ++i)
            scaleButtons_[i]->setAccent(std::abs(model_.displayScale() - scales[i]) < 0.01);
        const bool tray = model_.trayOnClose();
        closeQuits_.setAccent(!tray);
        closeToTray_.setAccent(tray);
        alertFlash_.setOn(model_.muteAlertFlash());
        alertChime_.setOn(model_.muteAlertChime());
        matchLoudness_.setOn(model_.matchLoudness());
        // スタートアップのショートカット（ファイル）とタスクマネージャーの無効（レジストリ）は、出している基本設定のタブでだけ読む。
        // タブを開いたときにも読む（showTab）。前はどのタブでも 1 秒に 4 回読んでいた（最終チェック 1 回目の F2）
        if (tab_ == kBasic)
            refreshStartup();
        const bool translucent = model_.translucent();
        translucentOff_.setAccent(!translucent);
        translucentOn_.setAccent(translucent);
        const int chosenLanguage = juce::jlimit(0, 2, model_.languageChoice());
        for (int i = 0; i < 3; ++i)
            languageButtons_[static_cast<size_t>(i)]->setAccent(i == chosenLanguage);
        languageNote_ = chosenLanguage != static_cast<int>(lang::current()) ? lang::restartNote(static_cast<lang::Lang>(chosenLanguage)) : juce::String();

        const auto foldersText = model_.vstFolders().joinIntoString("\n");
        if (folders_.getText() != foldersText)
            folders_.setText(foldersText, false);
        refreshKeyRows();
        refreshExcludedRows();
        resized();
        if (const auto key = paintKey(); key != paintKey_) {
            paintKey_ = key;
            repaint();
        }
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("設定"), juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 14.0f, 200.0f, 28.0f), juce::Justification::centredLeft, false);

        const auto label = [&](float y, const char* text) {
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            fitText(g, ja(text), juce::Rectangle<float>(r.getX() + 20.0f, y, 136.0f, 28.0f), juce::Justification::centredLeft, false);
        };
        const float top = static_cast<float>(contentTop());
        if (tab_ == kBasic && measureControl_.busy()) {
            label(static_cast<float>(measureY_), "機材の遅延");
        } else if (tab_ == kBasic) {
            label(top, "言語");
            if (languageNote_.isNotEmpty()) {
                const auto& last = *languageButtons_.back();
                g.setColour(colour::muted);
                g.setFont(uiFont(11.0f));
                fitText(g, languageNote_, juce::Rectangle<float>(static_cast<float>(last.getRight() + 10), top, r.getRight() - 20.0f - static_cast<float>(last.getRight() + 10), 28.0f), juce::Justification::centredLeft, false);
            }
            label(top + static_cast<float>(kLanguageRow), "スキン");
            // 読み込んだときの一言（2.69）
            if (skinNote_.isNotEmpty()) {
                g.setColour(skinWarn_ ? colour::warnText : colour::muted);
                g.setFont(uiFont(10.5f, skinWarn_));
                fitFittedText(g, skinNote_, juce::Rectangle<int>(juce::roundToInt(r.getX()) + 160, static_cast<int>(top) + kLanguageRow + skinRowsExtra() + 30, juce::roundToInt(r.getWidth()) - 180, kSkinNoteHeight), juce::Justification::centredLeft, 1, 0.7f);
            }
            const float rows = top + static_cast<float>(kLanguageRow + skinRowsExtra()) + static_cast<float>(kSkinNoteHeight);
            label(rows + 40.0f, "半透明化");   // 仕様書 2.108
            label(rows + 80.0f, "サンプルレート");
            label(rows + 120.0f, "表示の大きさ");
            label(rows + 160.0f, "× で閉じたとき");
            label(rows + 200.0f, "Windows の起動時");
            g.setColour(startupWarn_ ? colour::warnText : colour::muted);
            g.setFont(uiFont(11.0f, startupWarn_));
            fitFittedText(g, startupText_, juce::Rectangle<int>(startupOff_.getX(), startupOff_.getBottom() + 4, r.toNearestInt().getRight() - 20 - startupOff_.getX(), 18), juce::Justification::centredLeft, 1, 0.9f);
            label(rows + 260.0f, "詳しい情報");
            label(static_cast<float>(measureY_), "機材の遅延");
        } else if (tab_ == kSound) {
            const int textRight = r.toNearestInt().getRight() - 20;
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            fitFittedText(g, ja("ミュート中に\n声が入ったら"), juce::Rectangle<int>(juce::roundToInt(r.getX() + 20.0f), static_cast<int>(top) + 6, 136, 40), juce::Justification::topLeft, 2, 1.0f);
            label(top + 80.0f, "BGM と効果音");
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitFittedText(g, ja("曲と効果音ごとに大きさを測って揃えます。フェーダーは今までどおり効きます"), juce::Rectangle<int>(matchLoudness_.getX() + 24, matchLoudness_.getBottom(), textRight - matchLoudness_.getX() - 24, 18), juce::Justification::centredLeft, 1, 0.8f);
            label(top + 150.0f, "録音の保存先");
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitFittedText(g, model_.recordingSaveFolder(), juce::Rectangle<int>(saveChange_.getX(), saveChange_.getBottom() + 4, textRight - saveChange_.getX(), 18), juce::Justification::centredLeft, 1, 0.8f);
            label(top + 216.0f, "録音の一時ファイル");
            g.setColour(colour::muted);
            g.setFont(uiFont(10.5f));
            fitText(g, ja("（保存する前の録音）"), juce::Rectangle<float>(r.getX() + 20.0f, top + 238.0f, 136.0f, 16.0f), juce::Justification::centredLeft, false);
            g.setFont(uiFont(11.0f));
            fitFittedText(g, model_.recordingFolder(), juce::Rectangle<int>(recordChange_.getX(), recordChange_.getBottom() + 4, textRight - recordChange_.getX(), 18), juce::Justification::centredLeft, 1, 0.8f);
        } else if (tab_ == kAbout) {
            paintAbout(g);
        } else if (tab_ == kHotkeys) {
            g.setColour(hotkeyWarn_ ? colour::warnText : colour::muted);
            g.setFont(uiFont(11.0f, hotkeyWarn_));
            fitFittedText(g, hotkeyNote_, juce::Rectangle<int>(hotkeyView_.getX(), hotkeyView_.getBottom() + 6, hotkeyView_.getWidth(), 32), juce::Justification::centredLeft, 2, 1.0f);
        } else {
            label(top, "VST のフォルダ");
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            const auto excluded = model_.audioBackend().isEmpty() ? ja("一覧から外した VST") : ja("一覧から外した VST / AU");
            fitText(g, excluded, juce::Rectangle<float>(r.getX() + 20.0f, static_cast<float>(excludedTop_) - 22.0f, 300.0f, 20.0f), juce::Justification::centredLeft, false);
            g.setColour(singleWarn_ ? colour::warnText : colour::muted);
            g.setFont(uiFont(11.0f, singleWarn_));
            const int noteRight = cancelSingle_.isVisible() ? cancelSingle_.getX() - 8 : excludedView_.getRight();
            fitFittedText(g, singleNote_, juce::Rectangle<int>(excludedView_.getX(), excludedView_.getBottom() + 4, noteRight - excludedView_.getX(), 30), juce::Justification::centredLeft, 2, 1.0f);
        }
        // 表記（仕様書 17 章）
        g.setColour(colour::muted);
        g.setFont(uiFont(10.5f));
        auto* app = juce::JUCEApplicationBase::getInstance();
        fitFittedText(g, "Unleashing - Extra Stream Mixer - " + (app != nullptr ? app->getApplicationVersion() : juce::String()) + "\nCreated by Yuruico Vaisravana. ASIO is a registered trademark of Steinberg Media Technologies GmbH.",
                         juce::Rectangle<float>(r.getX() + 20.0f, r.getBottom() - 50.0f, r.getWidth() - 150.0f, 34.0f).toNearestInt(), juce::Justification::centredLeft, 2, 1.0f);
    }

    void timerCallback() override
    {
        if (capture_ < 0)
            refresh();
    }

    // 制作者について（2.94）の並び。文は paintAbout が同じ値で描く
    static constexpr int kAboutLineStep = 24;   // 20 では詰まって読みにくかった（2026-11-15 ゆるいこ）
    static constexpr int kLegalLineStep = 17;
    int aboutMailY_ = 0, aboutLegalY_ = 0, aboutRuleY_ = 0, aboutBugRuleY_ = 0, aboutBugTextY_ = 0;
    juce::Rectangle<int> aboutText_;

    static juce::String mailLine() { return ja("Mail：") + kMail; }

    static juce::StringArray legalLines()
    {
        auto* app = juce::JUCEApplicationBase::getInstance();
        const auto version = app != nullptr ? app->getApplicationVersion() : juce::String();
        return {"Unleashing - Extra Stream Mixer - " + version,
                "Copyright (C) 2026 Yuruico Vaisravana",
                ja("GNU Affero General Public License version 3（AGPLv3）で配っています。無保証です。"),
                ja("ライセンスの本文と使っている部品の一覧は licenses フォルダーにあります。"),
                ja("ソースは Unleashing-") + version + ja("-source.zip にあります。"),
                ja("ASIO と VST は Steinberg Media Technologies GmbH の登録商標です。")};
    }

    static juce::StringArray aboutLines()
    {
        return {ja("制作者：毘沙門天ゆるいこ（Yuruico Vaisravana）"),
                ja("1,500件を超える実績で配信音響を専門に行う音響エンジニア"),   // 「調整」は消した。漢字が 6 文字続いて読みにくい（2026-11-15 ゆるいこ）
                ja("自身も7年以上のVTuber活動歴を持つ"),
                ja("Unleashingを駆使した専門的な配信の音響調整をご希望の場合"),
                ja("下記メールアドレスにご相談ください")};
    }

    void layoutAbout(int left, int right, int top)
    {
        aboutMailY_ = top + 4 + 26 + 4 * kAboutLineStep + 14;
        const int mailW = juce::roundToInt(std::ceil(textWidth(mailLine(), uiFont(12.5f))));
        copyMail_.setBounds(left + mailW + 12, aboutMailY_ - 2, 70, 26);
        openX_.setBounds(left, aboutMailY_ + 36, 80, 28);
        openYouTube_.setBounds(openX_.getRight() + 8, aboutMailY_ + 36, 110, 28);
        aboutRuleY_ = openX_.getBottom() + 18;
        aboutLegalY_ = aboutRuleY_ + 30;
        openLicenses_.setBounds(left, aboutLegalY_ + legalLines().size() * kLegalLineStep + 8, 220, 28);
        // 不具合報告（仕様書 2.138）。権利表記と同じ細い線で区切って、見出し・文・URL と「コピー」
        // 下の帯（版と閉じる）の上に収まるように、権利表記より少し詰める
        aboutBugRuleY_ = openLicenses_.getBottom() + 12;
        aboutBugTextY_ = aboutBugRuleY_ + 28;
        const int urlY = aboutBugTextY_ + 23;
        discordLink_.setBounds(left, urlY, juce::jmin(discordLink_.idealWidth(), right - left - 160), 22);
        copyDiscord_.setBounds(discordLink_.getRight() + 12, urlY - 2, 70, 26);
        aboutText_ = juce::Rectangle<int>(left, top, right - left, copyDiscord_.getBottom() - top);
        const bool found = licensesFolder.isDirectory();
        openLicenses_.setEnabled(found);
        openLicenses_.setAlpha(found ? 1.0f : 0.4f);   // 押せないときは薄く（ほかのボタンと同じ・v0.34 の検査 3 回目）
        openLicenses_.setTooltip(found ? juce::String() : ja("licenses フォルダーが見つかりません（Unleashing.exe の隣にあります）"));
    }

    void paintAbout(juce::Graphics& g)
    {
        const float x = static_cast<float>(aboutText_.getX());
        const float w = static_cast<float>(aboutText_.getWidth());
        float y = static_cast<float>(aboutText_.getY()) + 4.0f;
        const auto lines = aboutLines();
        g.setColour(colour::text);
        g.setFont(uiFont(15.0f, true));
        fitText(g, lines[0], juce::Rectangle<float>(x, y, w, 24.0f), juce::Justification::centredLeft, true);
        y += 26.0f;
        g.setFont(uiFont(12.5f));
        for (int i = 1; i < lines.size(); ++i) {
            fitText(g, lines[i], juce::Rectangle<float>(x, y, w, static_cast<float>(kAboutLineStep)), juce::Justification::centredLeft, true);
            y += static_cast<float>(kAboutLineStep);
        }
        fitText(g, mailLine(), juce::Rectangle<float>(x, static_cast<float>(aboutMailY_), w, 22.0f), juce::Justification::centredLeft, true);
        if (mailCopiedShown()) {
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitText(g, ja("写しました"), juce::Rectangle<float>(static_cast<float>(copyMail_.getRight() + 8), static_cast<float>(aboutMailY_), 100.0f, 22.0f), juce::Justification::centredLeft, false);
        }
        // 権利表記。細い線で上と分けて、小さめの灰色の文字
        g.setColour(colour::sep);
        g.fillRect(x, static_cast<float>(aboutRuleY_), w, 1.0f);
        g.setColour(colour::muted);
        g.setFont(uiFont(12.0f, true));
        fitText(g, ja("権利表記"), juce::Rectangle<float>(x, static_cast<float>(aboutRuleY_) + 6.0f, w, 20.0f), juce::Justification::centredLeft, false);
        g.setFont(uiFont(10.5f));
        float ly = static_cast<float>(aboutLegalY_);
        for (const auto& line : legalLines()) {
            fitText(g, line, juce::Rectangle<float>(x, ly, w, static_cast<float>(kLegalLineStep)), juce::Justification::centredLeft, true);
            ly += static_cast<float>(kLegalLineStep);
        }
        // 不具合報告（仕様書 2.138）。言葉はゆるいこの指定のまま
        g.setColour(colour::sep);
        g.fillRect(x, static_cast<float>(aboutBugRuleY_), w, 1.0f);
        g.setColour(colour::text);
        g.setFont(uiFont(13.0f, true));
        fitText(g, ja("不具合報告について"), juce::Rectangle<float>(x, static_cast<float>(aboutBugRuleY_) + 5.0f, w, 20.0f), juce::Justification::centredLeft, false);
        g.setFont(uiFont(12.5f));
        fitText(g, ja("不具合報告は下記のDiscordサーバーで対応しています"), juce::Rectangle<float>(x, static_cast<float>(aboutBugTextY_), w, 22.0f), juce::Justification::centredLeft, true);
        if (discordCopiedShown()) {
            g.setColour(colour::muted);
            g.setFont(uiFont(11.0f));
            fitText(g, ja("写しました"), juce::Rectangle<float>(static_cast<float>(copyDiscord_.getRight() + 8), static_cast<float>(discordLink_.getY()), 100.0f, 22.0f), juce::Justification::centredLeft, false);
        }
    }

    MixerModel& model_;
    std::array<std::unique_ptr<BoxButton>, kTabCount> tabs_;
    BoxButton copyMail_{ja("コピー")}, openX_{"X"}, openYouTube_{"YouTube"}, openLicenses_{ja("ライセンスのフォルダーを開く")}, copyDiscord_{ja("コピー")};
    LinkText discordLink_{kDiscordUrl};
    double discordCopiedAt_ = -1.0;
    MeasureControl measureControl_{model_};
    int measureY_ = 0;
    double mailCopiedAt_ = -1.0;
    BoxButton closeButton_;
    SelectBox rate_;
    BoxButton details_, addFolder_, removeFolder_, rescan_, cancelSingle_;
    BoxButton closeQuits_, closeToTray_, startupOff_, startupOn_, translucentOff_, translucentOn_, recordChange_, recordReset_, saveChange_, saveReset_;
    std::array<std::unique_ptr<BoxButton>, 3> languageButtons_;   // 言語（仕様書 2.145）
    juce::String languageNote_;
    CheckRow alertFlash_, alertChime_, matchLoudness_;
    juce::Viewport skinView_;      // スキンのボタンの欄（最終チェック 1 回目の G2）
    juce::Component skinGrid_;
    std::vector<std::unique_ptr<BoxButton>> skinButtons_;
    BoxButton importSkin_{ja("読み込む")};
    juce::String skinNote_;
    bool skinWarn_ = false;
    juce::String startupRefusal_, startupText_;
    bool startupWarn_ = false;
    juce::String paintKey_;            // 最後に描いた字と場所（最終チェック 1 回目の F2）
    juce::Colour foldersTextColour_;   // VST のフォルダの欄に塗った字の色
    juce::TextEditor folders_;
    std::vector<std::unique_ptr<BoxButton>> scaleButtons_;
    std::unique_ptr<juce::FileChooser> chooser_;
    juce::Viewport hotkeyView_, excludedView_;
    juce::Component hotkeyList_, excludedList_;
    std::vector<std::unique_ptr<KeyRowView>> keyRows_;
    std::vector<std::unique_ptr<ExcludedRowView>> excludedRows_;
    SingleScan single_;
    juce::String keyRefusal_, hotkeyNote_, singleNote_;
    bool hotkeyWarn_ = false;
    bool singleWarn_ = false;
    int tab_ = kBasic;
    int capture_ = -1;
    int excludedTop_ = 0;
    KeyCaptureWatch keyWatch_{model_};
};

// 初回の小窓（仕様書 2.95）。はじめの設定 → 機材の遅延 → ようこそ。はじめの設定は誰でも要るので飛ばすボタンは置かない。
// Esc や小窓の外を押しても閉じない。最後の【OK】で「見た」と残す
class SetupPanel final : public Overlay, private juce::Timer {
public:
    enum Page { kDevices = 0, kMeasure = 1, kWelcome = 2 };
    enum class Stage { Intro, Measuring, Done, Failed, Skipped };

    SetupPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 600, 480).withCentre(area.getCentre()), false), model_(model), measure_(model),
          next_(ja("次へ")), measureNow_(ja("測定する")), notNow_(ja("今はしない")), ok_(ja("OK"))
    {
        for (auto* c : std::initializer_list<juce::Component*>{&driver_, &input_, &mode_, &endpoint_, &phones_, &next_, &measureNow_, &notNow_, &ok_, &measure_})
            addChildComponent(c);
        // 説明文（仕様書 2.105）
        driver_.setTooltip(ja("使う機材（ASIO のドライバーか USB マイクの接続）を選びます"));   // 一覧には WASAPI も入る（最終チェック 1 回目の G12）
        input_.setTooltip(ja("マイクの入力を選びます"));
        mode_.setTooltip(ja("PC の音をどう取り込むかを選びます"));
        endpoint_.setTooltip(ja("PC の音を取る再生先を選びます"));
        phones_.setTooltip(ja("ヘッドホンの出力を選びます"));
        next_.setTooltip(ja("次のページへ進みます"));
        measureNow_.setTooltip(ja("機材の遅延を今測ります"));
        notNow_.setTooltip(ja("測らずに進みます。あとで設定の「基本設定」から測れます"));
        ok_.setTooltip(ja("はじめの設定を終わります"));
        driver_.items = [this] { auto list = model_.drivers(); for (auto& s : list) s = tr(s); return list; };
        driver_.onSelect = [this](int i) {
            const auto list = model_.drivers();
            if (juce::isPositiveAndBelow(i, list.size()))
                model_.selectDriver(list[i]);
            sync();
        };
        input_.items = [this] {
            model_.refreshDeviceLists();
            return model_.voiceInputs(0).items;
        };
        input_.onSelect = [this](int i) {
            model_.selectVoiceInput(0, i);
            sync();
        };
        mode_.items = [] { return juce::StringArray{ja("デスクトップ音声を直接"), ja("別の再生先から取る")}; };
        mode_.selected = [this] { return model_.okeDirect() ? 0 : 1; };   // 仕様書 2.146
        mode_.onSelect = [this](int i) {
            model_.setOkeDirect(i == 0);
            sync();
        };
        endpoint_.items = [this] {
            model_.refreshOkeInputs();
            return model_.okeInputs().items;
        };
        endpoint_.onSelect = [this](int i) {
            model_.selectOkeInput(i);
            sync();
        };
        phones_.customMenu = [this] {
            model_.refreshDeviceLists();
            const auto choice = model_.headphoneMenu();
            juce::PopupMenu menu;
            for (int i = 0; i < choice.items.size(); ++i)
                menu.addItem(i + 1, choice.items[i], true, i == choice.selected);
            if (choice.items.isEmpty())
                menu.addItem(kNoChoice, ja("選べるものがありません"), false);
            return menu;
        };
        phones_.onCustomChoice = [this](int chosen) {
            if (chosen > 0 && chosen != kNoChoice)
                model_.selectHeadphoneOutput(chosen - 1);
            sync();
        };
        next_.onClick = [this] {
            if (page_ == kDevices && canGoOn())
                showPage(kMeasure);
            else if (page_ == kMeasure && (stage_ == Stage::Done || stage_ == Stage::Skipped))
                showPage(kWelcome);
        };
        measureNow_.onClick = [this] { measure_.beginConfirm(); };
        notNow_.onClick = [this] {
            stage_ = Stage::Skipped;
            layoutPage();
        };
        ok_.onClick = [this] {
            model_.markSetupSeen();
            close();
        };
        measure_.setShowStatus(false);
        measure_.setShowIntro(false);
        measure_.onBegin = [this] {
            stage_ = Stage::Measuring;
            layoutPage();
        };
        measure_.onCancelled = [this] {
            // 測れた後の【もう一度】をやめたら、測れた形に戻す（2.95 の検査）
            stage_ = measuredOk_ ? Stage::Done : Stage::Intro;
            layoutPage();
        };
        measure_.onFinished = [this](bool ok) {
            measuredOk_ = measuredOk_ || ok;
            stage_ = ok ? Stage::Done : Stage::Failed;
            measure_.setMeasureLabel(ja("もう一度"));
            layoutPage();
        };
        next_.setAccent(true);
        ok_.setAccent(true);
        showPage(kDevices);
        startTimerHz(4);
    }

    ~SetupPanel() override { measure_.cancelIfMeasuring(); }   // 2.95 の検査

    void showPage(int page)
    {
        page_ = juce::jlimit(0, 2, page);
        stage_ = Stage::Intro;
        sync();
        layoutPage();
    }

    // 試験で使う
    int page() const { return page_; }
    Stage stage() const { return stage_; }
    BoxButton& nextButton() { return next_; }
    BoxButton& measureNowButton() { return measureNow_; }
    BoxButton& notNowButton() { return notNow_; }
    BoxButton& okButton() { return ok_; }
    MeasureControl& measureControl() { return measure_; }
    SelectBox& driverBox() { return driver_; }
    SelectBox& inputBox() { return input_; }
    SelectBox& modeBox() { return mode_; }
    SelectBox& endpointBox() { return endpoint_; }
    SelectBox& phonesBox() { return phones_; }
    juce::String pageText() const { return pageText_; }
    int measureTextBottom() const { return textBottom_; }
    juce::Rectangle<int> panelBounds() const { return panel_; }
    void refreshForTest() { timerCallback(); }

    // 2 ページ目の上の文（仕様書 2.99）。【測定する】を押す前は何を測るのかの 2 行、押した後は前からの測る理由の文
    static juce::String reasonText() { return ja("機材の報告が実際と異なると音がずれることがあります。ずれをきちんと合わせるには測定が必要です"); }
    juce::String measureText() const
    {
        const bool pressed = stage_ == Stage::Measuring || stage_ == Stage::Done || stage_ == Stage::Failed;
        return pressed ? reasonText() : MeasureControl::introText();
    }
    static juce::Font measureFont() { return uiFont(13.0f); }

    void resized() override { layoutPage(); }

private:
    static constexpr int kNoChoice = 9999;
    static constexpr int kLabelWidth = 150;
    static constexpr int kRowStep = 46;

    // 声の入力は一覧の中のものを選んでいること。保存の番号が今の本数を超えると「選んでください」のまま押せた（2.95 の検査）
    bool canGoOn() { return canGoOn(model_.topInfo(), model_.voiceInputChosen(0)); }
    static bool canGoOn(const TopInfo& info, const SettingsChoice& voice) { return info.driver.isNotEmpty() && juce::isPositiveAndBelow(voice.selected, voice.items.size()); }

    static juce::String chosenText(const SettingsChoice& c)
    {
        return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected] : ja("選んでください");
    }

    void sync()
    {
        if (page_ != kDevices)
            return;
        // 上の帯の情報と声の入力は 1 回だけ読む。前は 1 回の中で topInfo を 3 回・声の一覧を 2 回作っていた（最終チェック 1 回目の F2・F4）
        const auto info = model_.topInfo();
        const auto voice = model_.voiceInputChosen(0);
        const auto driver = info.driver;
        driver_.setText(driver.isNotEmpty() ? tr(driver) : ja("選んでください"));
        input_.setText(chosenText(voice));
        const bool direct = model_.okeDirect();
        mode_.setText(direct ? ja("デスクトップ音声を直接") : ja("別の再生先から取る"));
        if (!direct)
            endpoint_.setText(chosenText(model_.okeInputs()));
        phones_.setText(chosenText(model_.headphoneOutputs()));
        const bool ready = canGoOn(info, voice);
        next_.setEnabled(ready);
        next_.setAlpha(ready ? 1.0f : 0.45f);
        problem_ = info.problem;   // 機材を開けないときの理由を小窓の中にも出す（2.95 の検査）
        // 既定の再生デバイスの名前は 1 秒に 1 回だけ読む
        if (direct && (++nameTicks_ % 4 == 1 || defaultName_.isEmpty()))
            defaultName_ = model_.defaultOutputName();
        if (direct != lastDirect_) {
            lastDirect_ = direct;
            layoutPage();
        }
        // 小窓が描く字が変わったときだけ描き直す。小窓はウィンドウ全体の大きさなので、前は 1 秒に 4 回ウィンドウ全体を描き直していた（最終チェック 1 回目の F2）
        const auto key = problem_ + "\x1f" + defaultName_ + (direct_ ? "\x1f" "d" : "\x1f" "o") + juce::String(endpointY_);
        if (key != paintKey_) {
            paintKey_ = key;
            repaint();
        }
    }

    void timerCallback() override
    {
        if (page_ == kDevices) {
            if (direct_ != model_.okeDirect())
                layoutPage();
            sync();
        } else if (page_ == kMeasure) {
            measure_.refresh();
        }
    }

    void layoutPage()
    {
        const int left = panel_.getX() + 24;
        const int right = panel_.getRight() - 24;
        const int top = panel_.getY() + 64;
        direct_ = model_.okeDirect();
        for (auto* c : std::initializer_list<juce::Component*>{&driver_, &input_, &mode_, &endpoint_, &phones_, &next_, &measureNow_, &notNow_, &ok_, &measure_})
            c->setVisible(false);
        next_.setBounds(right - 120, panel_.getBottom() - 54, 120, 34);
        ok_.setBounds(right - 120, panel_.getBottom() - 54, 120, 34);
        pageText_.clear();
        if (page_ == kDevices) {
            const int valueX = left + kLabelWidth;
            const int valueW = right - valueX;
            int y = top + 30;
            for (auto* box : {&driver_, &input_, &mode_}) {
                box->setVisible(true);
                box->setBounds(valueX, y, valueW, 30);
                y += kRowStep;
            }
            endpointY_ = y;
            endpoint_.setVisible(!direct_);
            endpoint_.setBounds(valueX, y, valueW, 30);
            y += kRowStep;
            phones_.setVisible(true);
            phones_.setBounds(valueX, y, valueW, 30);
            next_.setVisible(true);
        } else if (page_ == kMeasure) {
            // 文の高さに合わせてボタンを下げる（仕様書 2.99）。描くときと同じ折り返しで測る。
            // 押す前と後で文が替わってもボタンが跳ねないように、2 つの文の高いほうに合わせる
            int textHeight = 0;
            for (const auto& text : {MeasureControl::introText(), reasonText()}) {
                juce::GlyphArrangement lines;
                lines.addJustifiedText(measureFont(), text, 0.0f, 0.0f, static_cast<float>(right - left), juce::Justification::topLeft);
                textHeight = juce::jmax(textHeight, juce::roundToInt(lines.getBoundingBox(0, -1, true).getHeight()));
            }
            const int textBottom = top + juce::jmax(64, textHeight + 16);
            textBottom_ = textBottom;
            const bool intro = stage_ == Stage::Intro;
            measureNow_.setVisible(intro);
            // 測れない組み合わせなら押せない。理由は下に出す（2.95 の検査）
            blockedReason_ = intro ? model_.measureBlockedReason() : juce::String();
            measureNow_.setEnabled(blockedReason_.isEmpty());
            measureNow_.setAlpha(blockedReason_.isEmpty() ? 1.0f : 0.45f);
            notNow_.setVisible(intro || stage_ == Stage::Failed);
            measureNow_.setBounds(left, textBottom + 12, 120, 34);
            notNow_.setBounds(intro ? measureNow_.getRight() + 10 : right - 120 - 10 - 120, intro ? textBottom + 12 : panel_.getBottom() - 54, 120, 34);
            const bool showMeasure = stage_ == Stage::Measuring || stage_ == Stage::Done || stage_ == Stage::Failed;
            measure_.setVisible(showMeasure);
            measure_.setBounds(left, textBottom + 12, right - left, panel_.getBottom() - 70 - (textBottom + 12));
            next_.setVisible(stage_ == Stage::Done || stage_ == Stage::Skipped);
            pageText_ = measureText();
            if (stage_ == Stage::Skipped)
                pageText_ << "\n\n" << ja("右上の設定のなかでいつでも測定できます");
        } else {
            ok_.setVisible(true);
            pageText_ = ja("Unleashingへようこそ！これから、あなたの素敵な活動をサポートいたします");
        }
        repaint();
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        const float x = r.getX() + 24.0f;
        const float w = r.getWidth() - 48.0f;
        g.setColour(colour::text);
        g.setFont(uiFont(17.0f, true));
        const char* titles[] = {"はじめの設定", "機材の遅延", "ようこそ"};
        fitText(g, ja(titles[page_]), juce::Rectangle<float>(x, r.getY() + 18.0f, w, 30.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, juce::String(page_ + 1) + " / 3", juce::Rectangle<float>(x, r.getY() + 18.0f, w, 30.0f), juce::Justification::centredRight, false);
        const float top = r.getY() + 64.0f;
        if (page_ == kDevices) {
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            fitText(g, ja("配信で使う機材と、声やオケの通り道を選んでください。あとから画面や設定で変えられます。"), juce::Rectangle<float>(x, top - 4.0f, w, 24.0f), juce::Justification::centredLeft, true);
            const char* labels[] = {"機材（ASIO）", "マイクの入力", "PC の音の流し方", "PC の音の再生先", "ヘッドホンの出力"};
            float y = top + 30.0f;
            for (int i = 0; i < 5; ++i) {
                g.setColour(colour::text);
                g.setFont(uiFont(12.5f));
                fitText(g, ja(labels[i]), juce::Rectangle<float>(x, y, static_cast<float>(kLabelWidth) - 10.0f, 30.0f), juce::Justification::centredLeft, false);
                y += static_cast<float>(kRowStep);
            }
            if (problem_.isNotEmpty()) {
                g.setColour(colour::warnText);
                g.setFont(uiFont(11.5f, true));
                fitFittedText(g, problem_, juce::Rectangle<int>(juce::roundToInt(x), next_.getY() - 4, next_.getX() - juce::roundToInt(x) - 12, 42), juce::Justification::centredLeft, 2, 0.9f);
            }
            if (direct_) {
                const auto& name = defaultName_;
                g.setColour(colour::text);
                g.setFont(uiFont(11.5f));
                fitFittedText(g, ja("今の Windows の既定の再生デバイス：") + (name.isNotEmpty() ? name : ja("分かりません")) + ja("（オケはここから聞こえます）"),
                                 juce::Rectangle<int>(juce::roundToInt(x) + kLabelWidth, endpointY_, juce::roundToInt(w) - kLabelWidth, 32), juce::Justification::centredLeft, 2, 0.9f);
            }
        } else if (page_ == kMeasure) {
            g.setColour(colour::text);
            g.setFont(measureFont());
            const int textX = juce::roundToInt(x);
            const int textTop = juce::roundToInt(top);
            fitFittedText(g, measureText(), juce::Rectangle<int>(textX, textTop, juce::roundToInt(w), textBottom_ - textTop), juce::Justification::topLeft, 12, 1.0f);
            if (blockedReason_.isNotEmpty()) {
                g.setColour(colour::warnText);
                g.setFont(uiFont(11.5f, true));
                fitFittedText(g, blockedReason_ + ja("。【今はしない】で進んで、設定を直してから右上の設定で測れます"), juce::Rectangle<int>(juce::roundToInt(x), measureNow_.getBottom() + 12, juce::roundToInt(w), 40), juce::Justification::topLeft, 2, 1.0f);
            }
            if (stage_ == Stage::Skipped) {
                g.setColour(colour::text);
                g.setFont(uiFont(13.0f, true));
                fitFittedText(g, ja("右上の設定のなかでいつでも測定できます"), juce::Rectangle<int>(juce::roundToInt(x), textBottom_ + 12, juce::roundToInt(w), 40), juce::Justification::topLeft, 2, 1.0f);
            }
        } else {
            g.setColour(colour::text);
            g.setFont(uiFont(20.0f, true));
            fitText(g, ja("Unleashingへようこそ！"), juce::Rectangle<float>(x, top + 80.0f, w, 40.0f), juce::Justification::centred, false);
            g.setFont(uiFont(14.0f));
            fitText(g, ja("これから、あなたの素敵な活動をサポートいたします"), juce::Rectangle<float>(x, top + 130.0f, w, 30.0f), juce::Justification::centred, false);
        }
    }

    MixerModel& model_;
    SelectBox driver_, input_, mode_, endpoint_, phones_;
    MeasureControl measure_;
    BoxButton next_, measureNow_, notNow_, ok_;
    int page_ = kDevices;
    Stage stage_ = Stage::Intro;
    bool direct_ = false, lastDirect_ = false;
    int endpointY_ = 0;
    int textBottom_ = 0;   // 2 ページ目の文の下端。ボタンと「いつでも測定できます」をここから下に置く（2.99）
    juce::String pageText_, problem_, blockedReason_, defaultName_;
    juce::String paintKey_;   // 1 ページ目に描いた字（最終チェック 1 回目の F2）
    int nameTicks_ = 0;
    bool measuredOk_ = false;
};

// --- 詳しい情報（仕様書 10.7）。受講者の相談を受けるときなどに見る。普段は開かなくてよい --------

class DetailsPanel final : public Overlay, private juce::Timer {
public:
    DetailsPanel(MixerModel& model, juce::Rectangle<int> area)
        : Overlay(juce::Rectangle<int>(0, 0, 560, 640).withCentre(area.getCentre())), model_(model),
          closeButton_(ja("閉じる")), trimDown10_(ja("−10")), trimDown_(ja("−1")), trimUp_(ja("＋1")), trimUp10_(ja("＋10")), trimReset_(ja("0 に戻す"))
    {
        for (auto* c : std::initializer_list<juce::Component*>{&closeButton_, &trimDown10_, &trimDown_, &trimUp_, &trimUp10_, &trimReset_, &lines_})
            addAndMakeVisible(c);
        closeButton_.onClick = [this] { close(); };
        // 説明文（仕様書 2.105）
        closeButton_.setTooltip(closeTip());
        trimDown10_.setTooltip(ja("PC の音の微調整を 10 ms 減らします"));
        trimDown_.setTooltip(ja("PC の音の微調整を 1 ms 減らします"));
        trimUp_.setTooltip(ja("PC の音の微調整を 1 ms 増やします"));
        trimUp10_.setTooltip(ja("PC の音の微調整を 10 ms 増やします"));
        trimReset_.setTooltip(ja("PC の音の微調整を 0 ms に戻します"));
        lines_.setTooltip(ja("詳しい情報です。選んでコピーできます"));
        trimDown10_.onClick = [this] { model_.setDirectTrimMs(model_.directTrimMs() - 10.0); refresh(); };
        trimDown_.onClick = [this] { model_.setDirectTrimMs(model_.directTrimMs() - 1.0); refresh(); };
        trimUp_.onClick = [this] { model_.setDirectTrimMs(model_.directTrimMs() + 1.0); refresh(); };
        trimUp10_.onClick = [this] { model_.setDirectTrimMs(model_.directTrimMs() + 10.0); refresh(); };
        trimReset_.onClick = [this] { model_.setDirectTrimMs(0.0); refresh(); };
        lines_.setMultiLine(true);
        lines_.setReadOnly(true);
        lines_.setCaretVisible(false);
        lines_.setFont(uiFont(11.5f));
        lines_.setScrollbarsShown(true);
        lines_.setColour(juce::TextEditor::backgroundColourId, colour::offRow);
        lines_.setColour(juce::TextEditor::outlineColourId, colour::frame);
        refresh();
        startTimerHz(4);
    }

    void resized() override
    {
        const int left = panel_.getX() + 20;
        const int width = panel_.getWidth() - 40;
        int y = panel_.getY() + 48;
        // 機材の遅延の測定は設定の基本設定へ移した（仕様書 2.95）。ここには微調整だけ残す
        const int bottomArea = 114;
        lines_.setBounds(left, y, width, panel_.getHeight() - 48 - bottomArea);
        y = lines_.getBottom() + 12;
        const int buttonX = left + 110;
        trimY_ = y;
        trimDown10_.setBounds(buttonX + 66, y, 44, 28);
        trimDown_.setBounds(buttonX + 114, y, 40, 28);
        trimUp_.setBounds(buttonX + 158, y, 40, 28);
        trimUp10_.setBounds(buttonX + 202, y, 44, 28);
        trimReset_.setBounds(buttonX + 250, y, 80, 28);
        closeButton_.setBounds(panel_.getRight() - 20 - 90, panel_.getBottom() - 42, 90, 30);
    }

private:
    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("詳しい情報"), juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 14.0f, 200.0f, 28.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::muted);
        g.setFont(uiFont(11.0f));
        fitText(g, ja("相談を受けるときなどに見るものです。普段は開かなくて大丈夫です。"), juce::Rectangle<float>(r.getX() + 110.0f, r.getY() + 14.0f, r.getWidth() - 130.0f, 28.0f), juce::Justification::centredRight, true);

        const float x = r.getX() + 20.0f;
        const float textX = x + 110.0f;
        {
            g.setColour(colour::muted);
            g.setFont(uiFont(12.0f));
            fitText(g, ja("PC の音の微調整"), juce::Rectangle<float>(x, static_cast<float>(trimY_), 100.0f, 28.0f), juce::Justification::centredLeft, false);
            g.setColour(colour::text);
            g.setFont(uiFont(12.0f, true));
            fitText(g, juce::String(model_.directTrimMs(), 0) + " ms", juce::Rectangle<float>(textX, static_cast<float>(trimY_), 60.0f, 28.0f), juce::Justification::centredLeft, false);
            g.setColour(colour::muted);
            g.setFont(uiFont(10.0f));
            fitText(g, ja("測っても声とPC の音がずれるときに、PC の音をずらします（−300〜＋300 ms）。"), juce::Rectangle<float>(textX, static_cast<float>(trimY_) + 28.0f, r.getWidth() - 130.0f, 14.0f), juce::Justification::centredLeft, true);
        }
    }

    void refresh()
    {
        juce::String text;
        for (const auto& line : model_.details())
            text << line.label << "    " << line.value << "\n";
        if (lines_.getText() != text) {
            // 数字が変わるたびに一番上へ戻らないように、読んでいる位置を守る
            juce::Viewport* view = nullptr;
            for (auto* child : lines_.getChildren())
                if (auto* found = dynamic_cast<juce::Viewport*>(child))
                    view = found;
            const auto at = view != nullptr ? view->getViewPosition() : juce::Point<int>();
            lines_.setText(text, false);
            if (view != nullptr)
                view->setViewPosition(at);
        }
        // 小窓が描くのは微調整の値だけ。変わったときだけ描き直す（一覧の字は lines_ が自分で描き直す）。
        // 前は 1 秒に 4 回ウィンドウ全体を描き直していた（最終チェック 1 回目の F2）
        const double trim = model_.directTrimMs();
        if (!shownTrimKnown_ || trim != shownTrim_) {
            shownTrimKnown_ = true;
            shownTrim_ = trim;
            repaint();
        }
    }

    void timerCallback() override { refresh(); }

public:
    void refreshForTest() { refresh(); }

private:
    MixerModel& model_;
    BoxButton closeButton_, trimDown10_, trimDown_, trimUp_, trimUp10_, trimReset_;
    juce::TextEditor lines_;
    int trimY_ = 0;
    double shownTrim_ = 0.0;
    bool shownTrimKnown_ = false;
};

// --- 前回が正常に終わらなかったとき ----------------------------------------------

class CrashPanel final : public Overlay {
public:
    // asioName があれば、ASIO を開いて動き出すまでの間に終わったときの案内にする（仕様書 2.21）。そのときの safeMode は「ASIO を開かない」
    CrashPanel(juce::Rectangle<int> area, const juce::String& pluginName, bool inWindow = false, const juce::String& asioName = {})
        : Overlay(juce::Rectangle<int>(0, 0, 480, 210).withCentre(area.getCentre()), false), plugin_(pluginName), inWindow_(inWindow), asio_(pluginName.isEmpty() ? asioName : juce::String()),
          normal_(ja("いつもどおり開く")), safe_(asio_.isNotEmpty() ? ja("ASIO を開かずに開く") : ja("VST を読み込まずに開く"))
    {
        addAndMakeVisible(normal_);
        addAndMakeVisible(safe_);
        normal_.onClick = [this] { if (onChoice) onChoice(false); };
        safe_.onClick = [this] { if (onChoice) onChoice(true); };
    }

    std::function<void(bool safeMode)> onChoice;

    void resized() override
    {
        const int y = panel_.getBottom() - 54;
        safe_.setBounds(panel_.getRight() - 20 - 190, y, 190, 34);
        normal_.setBounds(safe_.getX() - 10 - 150, y, 150, 34);
    }

private:
    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, ja("前回は正常に終了しませんでした"), juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 18.0f, r.getWidth() - 40.0f, 28.0f), juce::Justification::centredLeft, false);
        g.setColour(colour::muted);
        g.setFont(uiFont(12.0f));
        juce::String text = ja("VST を読み込まずに開くと、1 本ずつ戻して原因を探せます。");
        if (plugin_.isNotEmpty())
            text = plugin_ + (inWindow_ ? ja(" のウィンドウを開いている最中に止まりました。") : ja(" を読み込んでいる最中に落ちました。")) + text;
        else if (asio_.isNotEmpty())
            text = ja("ASIO（") + asio_ + ja("）を開いて動き出すまでの間に終わりました。ASIO を開かずに開くと、上の ASIO の欄で別の機材を選び直せます。");
        g.drawMultiLineText(text, juce::roundToInt(r.getX()) + 20, juce::roundToInt(r.getY()) + 76, juce::roundToInt(r.getWidth()) - 40, juce::Justification::left, 4.0f);
    }

    juce::String plugin_;
    bool inWindow_ = false;
    juce::String asio_;
    BoxButton normal_, safe_;
};

// --- セーブデータ（仕様書 11.1）----------------------------------------------------

// 確認。ボタンは右へ順に並び、一番右を強調する。
// 本文が長いときは本文に合わせて縦に伸ばす（ウィンドウの高さまで）。それでも入らなければ「…」で切って、全文は本文に触れたときの説明文で見せる。
// 前は高さが決まっていて、長い本文がボタンに重なった（最終チェック 1 回目の G6）
class ChoicePanel final : public Overlay, public juce::TooltipClient {
public:
    static constexpr int kWidth = 500;
    static constexpr int kMinHeight = 172;   // 本文が短いときは今までと同じ大きさ
    static constexpr int kTextTop = 70;      // 本文の 1 行目の基線（小窓の上から）
    static constexpr int kButtonsRoom = 54;  // 小窓の下からボタンの上まで
    static constexpr int kTextGap = 2;       // 本文の下とボタンの間
    static constexpr int kMargin = 20;       // ウィンドウの上下に残す分

    // accent は目立たせるボタンの番号。負なら一番右
    ChoicePanel(juce::Rectangle<int> area, const juce::String& title, const juce::String& text, const juce::StringArray& labels, int accent = -1)
        : ChoicePanel(title, text, labels, accent, layoutBody(area, text))
    {
    }

    // 切った本文の全文。切っていなければ空
    juce::String bodyTip() const { return cut_ ? text_ : juce::String(); }
    juce::String getTooltip() override { return cut_ && bodyArea().contains(getMouseXYRelative()) ? text_ : juce::String(); }

private:
    struct Body {
        juce::Rectangle<int> panel;
        juce::String shown;
        bool cut = false;
    };

    static juce::Font bodyFont() { return uiFont(12.5f); }
    // 本文の 1 行目の基線から字の下の端まで。描くときと同じ字と幅と行の間で並べる
    static float bodyBottom(const juce::String& s)
    {
        juce::GlyphArrangement lines;
        lines.addJustifiedText(bodyFont(), s, 0.0f, 0.0f, static_cast<float>(kWidth - 40), juce::Justification::left, 4.0f);
        return lines.getBoundingBox(0, -1, true).getBottom();
    }
    static int heightFor(const juce::String& s) { return kTextTop + static_cast<int>(std::ceil(bodyBottom(s))) + kTextGap + kButtonsRoom; }

    static Body layoutBody(juce::Rectangle<int> area, const juce::String& text)
    {
        Body b;
        b.shown = text;
        const int maxHeight = juce::jmax(kMinHeight, area.getHeight() - kMargin * 2);
        int height = juce::jmax(kMinHeight, heightFor(text));
        if (height > maxHeight) {
            // 入る長さを半分ずつ探す。小窓を作るときに 1 回だけ
            const auto dots = juce::String::fromUTF8("…");
            int fits = 0, over = text.length();
            while (over - fits > 1) {
                const int mid = (fits + over) / 2;
                if (heightFor(text.substring(0, mid) + dots) <= maxHeight)
                    fits = mid;
                else
                    over = mid;
            }
            b.shown = text.substring(0, fits).trimEnd() + dots;
            b.cut = true;
            height = maxHeight;
        }
        b.panel = juce::Rectangle<int>(0, 0, kWidth, height).withCentre(area.getCentre());
        return b;
    }

    juce::Rectangle<int> bodyArea() const { return {panel_.getX() + 20, panel_.getY() + kTextTop - 20, panel_.getWidth() - 40, panel_.getHeight() - kTextTop + 20 - kButtonsRoom}; }

    ChoicePanel(const juce::String& title, const juce::String& text, const juce::StringArray& labels, int accent, const Body& body)
        : Overlay(body.panel), title_(title), text_(text), shown_(body.shown), cut_(body.cut)
    {
        if (accent < 0)
            accent = labels.size() - 1;
        for (int i = 0; i < labels.size(); ++i) {
            auto* button = buttons_.add(new BoxButton(labels[i]));
            button->setAccent(i == accent);
            // 説明文（仕様書 2.105）
            button->setTooltip(labels[i] == ja("閉じる") ? closeTip() : ja("「") + labels[i] + ja("」を選びます"));
            button->onClick = [this, i] {
                if (onChoice)
                    onChoice(i);
            };
            addAndMakeVisible(button);
        }
    }

public:
    std::function<void(int)> onChoice;

    // 試験で使う
    const juce::String& text() const { return text_; }
    juce::String buttonText(int i) const { return juce::isPositiveAndBelow(i, buttons_.size()) ? buttons_[i]->text() : juce::String(); }
    const juce::String& title() const { return title_; }
    bool accented(int i) const { return juce::isPositiveAndBelow(i, buttons_.size()) && buttons_[i]->accent(); }
    juce::Rectangle<int> panelBounds() const { return panel_; }
    // 本文を描いたときの下端（窓の中の位置）とボタンの並び（最終チェック 1 回目の G6）
    float textBottomForTest() const { return static_cast<float>(panel_.getY() + kTextTop) + bodyBottom(shown_); }
    juce::Rectangle<int> buttonAreaForTest() const
    {
        juce::Rectangle<int> area;
        for (auto* b : buttons_)
            area = area.isEmpty() ? b->getBounds() : area.getUnion(b->getBounds());
        return area;
    }

    void resized() override
    {
        int right = panel_.getRight() - 20;
        for (int i = buttons_.size(); --i >= 0;) {
            const int w = juce::roundToInt(buttons_[i]->preferredWidth()) + 8;
            buttons_[i]->setBounds(right - w, panel_.getBottom() - kButtonsRoom, w, 34);
            right -= w + 8;
        }
    }

private:
    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 18.0f, r.getWidth() - 40.0f, 28.0f), juce::Justification::centredLeft, true);
        g.setColour(colour::muted);
        g.setFont(bodyFont());
        g.drawMultiLineText(shown_, juce::roundToInt(r.getX()) + 20, juce::roundToInt(r.getY()) + kTextTop, juce::roundToInt(r.getWidth()) - 40, juce::Justification::left, 4.0f);
    }

    juce::String title_, text_, shown_;
    bool cut_ = false;
    juce::OwnedArray<BoxButton> buttons_;
};

// 名前を聞く。同じ名前があれば、上書きしてよいかを聞く
class SaveNamePanel final : public Overlay, private juce::TextEditor::Listener {
public:
    // fileName はファイル名に使う名前か。センドの名前にはファイル名の制限がない
    SaveNamePanel(juce::Rectangle<int> area, const juce::String& title, const juce::String& initial, const juce::StringArray& existing, bool allowOverwrite, bool fileName = true)
        : Overlay(juce::Rectangle<int>(0, 0, 420, 196).withCentre(area.getCentre())), title_(title), existing_(existing), allowOverwrite_(allowOverwrite), fileName_(fileName), cancel_(ja("やめる")), ok_(ja("保存"))
    {
        name_.setFont(uiFont(13.0f));
        name_.setIndents(8, 6);
        name_.setText(initial, false);
        name_.setTextToShowWhenEmpty(ja("例：歌枠"), colour::muted);
        name_.addListener(this);
        name_.setTooltip(ja("保存の名前を打ちます"));
        cancel_.setTooltip(ja("保存せずに閉じます"));
        ok_.setTooltip(ja("この名前で保存します"));
        addAndMakeVisible(name_);
        addAndMakeVisible(cancel_);
        addAndMakeVisible(ok_);
        ok_.setAccent(true);
        cancel_.onClick = [this] { close(); };
        ok_.onClick = [this] { confirm(); };
    }

    static constexpr int kMaxNameLength = 100;

    std::function<void(const juce::String&)> onName;
    const juce::String& title() const { return title_; }

    void resized() override
    {
        name_.setBounds(panel_.getX() + 20, panel_.getY() + 54, panel_.getWidth() - 40, 30);
        ok_.setBounds(panel_.getRight() - 20 - 96, panel_.getBottom() - 54, 96, 34);
        cancel_.setBounds(ok_.getX() - 8 - 80, panel_.getBottom() - 54, 80, 34);
        name_.grabKeyboardFocus();
        name_.selectAll();
    }

    // 試験と画像のための入口
    void setNameForTest(const juce::String& name)
    {
        name_.setText(name, true);
        confirm();
    }

    void confirmForTest() { confirm(); }
    const juce::String& message() const { return message_; }

    // この名前は付けさせない（上書きも断る）。空なら何もしない
    void setBlockedName(const juce::String& name, const juce::String& message)
    {
        blocked_ = name;
        blockedMessage_ = message;
    }

private:
    void textEditorReturnKeyPressed(juce::TextEditor&) override { confirm(); }
    void textEditorEscapeKeyPressed(juce::TextEditor&) override { close(); }
    void textEditorTextChanged(juce::TextEditor&) override { showMessage({}, ja("保存")); }

    void showMessage(const juce::String& message, const juce::String& button)
    {
        message_ = message;
        ok_.setText(button);
        confirmedOverwrite_ = false;
        repaint();
    }

    void confirm()
    {
        const auto name = name_.getText().trim();
        if (name.isEmpty()) {
            showMessage(ja("名前を入れてください"), ja("保存"));
            return;
        }
        if (fileName_ && (name.containsAnyOf("\\/:*?\"<>|") || name.endsWithChar('.'))) {
            showMessage(ja("\\ / : * ? \" < > | と、最後の . は名前に使えません"), ja("保存"));
            return;
        }
        if (fileName_) {
            // Windows が別の意味で使っている名前と、ファイルにできない長さ（0.30 の検査）
            const auto stem = name.upToFirstOccurrenceOf(".", false, false).trim().toUpperCase();
            static const juce::StringArray reserved{"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
            if (reserved.contains(stem)) {
                showMessage(ja("この名前は Windows が使っているので付けられません"), ja("保存"));
                return;
            }
            if (name.length() > kMaxNameLength) {
                showMessage(ja("名前は ") + juce::String(kMaxNameLength) + ja(" 文字までです"), ja("保存"));
                return;
            }
        }
        if (blocked_.isNotEmpty() && name.equalsIgnoreCase(blocked_)) {
            showMessage(blockedMessage_, ja("保存"));
            return;
        }
        if (existing_.contains(name, true) && !confirmedOverwrite_) {
            if (!allowOverwrite_) {
                showMessage(ja("同じ名前があります"), ja("保存"));
                return;
            }
            showMessage(ja("同じ名前があります。もう一度押すと上書きします"), ja("上書きする"));
            confirmedOverwrite_ = true;
            return;
        }
        if (onName)
            onName(name);
    }

    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(16.0f, true));
        fitText(g, title_, juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 16.0f, r.getWidth() - 40.0f, 28.0f), juce::Justification::centredLeft, true);
        if (message_.isNotEmpty()) {
            g.setColour(colour::red);
            g.setFont(uiFont(11.5f));
            fitText(g, message_, juce::Rectangle<float>(r.getX() + 20.0f, r.getY() + 88.0f, r.getWidth() - 40.0f, 20.0f), juce::Justification::centredLeft, true);
        }
    }

    juce::String title_, message_, blocked_, blockedMessage_;
    juce::StringArray existing_;
    bool allowOverwrite_;
    bool fileName_;
    bool confirmedOverwrite_ = false;
    juce::TextEditor name_;
    BoxButton cancel_, ok_;
};

// 読み込みの間に出す（仕様書 10.6）。VST によっては数秒かかり、その間は画面が固まる
class BusyPanel final : public Overlay {
public:
    BusyPanel(juce::Rectangle<int> area, const juce::String& text, const juce::String& note)
        : Overlay(juce::Rectangle<int>(0, 0, 360, 96).withCentre(area.getCentre()), false), text_(text), note_(note)
    {
    }

    const juce::String& text() const { return text_; }

private:
    void paintPanel(juce::Graphics& g, juce::Rectangle<float> r) override
    {
        g.setColour(colour::text);
        g.setFont(uiFont(14.0f, true));
        fitText(g, text_, r.reduced(16.0f, 0.0f).withTrimmedBottom(26.0f).withTrimmedTop(8.0f), juce::Justification::centred, true);
        g.setColour(colour::muted);
        g.setFont(uiFont(11.5f));
        fitText(g, note_, r.reduced(16.0f, 0.0f).withTrimmedTop(50.0f).withTrimmedBottom(12.0f), juce::Justification::centred, true);
    }

    juce::String text_, note_;
};

} // namespace unleashing::ui
