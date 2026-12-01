// 画面の部品（仕様書 10.3・10.4）。見た目は mock.html の値に揃える。
#pragma once

#include <JuceHeader.h>

#include <atomic>
#include <cmath>
#include <functional>
#include <vector>

#include "../../core/Common.h"
#include "Theme.h"

namespace unleashing::ui {

constexpr float kMinusInfinityDb = -120.0f;

// dB と位置の対応。pos は 0 が −∞、1 が +6 dB
class Taper {
public:
    struct Point {
        float db;
        float pos;
    };

    explicit Taper(std::vector<Point> points) : points_(std::move(points)) {}

    float posOf(float db) const
    {
        if (db <= kMinusInfinityDb)
            return 0.0f;
        // dbOf のちょうど逆。逆でないと −48 dB より下で触っただけで値が動いた（0.30 の検査）。これより下はつまみの端
        if (db <= points_.front().db)
            return points_.front().pos * juce::jlimit(0.0f, 1.0f, 1.0f - (points_.front().db - db) / kFallDb);
        for (size_t i = 1; i < points_.size(); ++i)
            if (db <= points_[i].db) {
                const auto& a = points_[i - 1];
                const auto& b = points_[i];
                return a.pos + (b.pos - a.pos) * (db - a.db) / (b.db - a.db);
            }
        return points_.back().pos;
    }

    float dbOf(float pos) const
    {
        if (pos <= 0.0f)
            return kMinusInfinityDb;
        if (pos < points_.front().pos)
            return points_.front().db - kFallDb * (1.0f - pos / points_.front().pos);   // 一番下の少しの間で −∞ へ落とす
        for (size_t i = 1; i < points_.size(); ++i)
            if (pos <= points_[i].pos) {
                const auto& a = points_[i - 1];
                const auto& b = points_[i];
                return a.db + (b.db - a.db) * (pos - a.pos) / (b.pos - a.pos);
            }
        return points_.back().db;
    }

private:
    static constexpr float kFallDb = 12.0f;
    std::vector<Point> points_;
};

// 縦のフェーダーとメーターの目盛り。mock の +6・0・−12・−24・−48 は等間隔に並ぶ
inline const Taper& faderTaper()
{
    // 156 ピクセルのうち、ラベルの中心は上から 6.75 と 149.25
    static const Taper t({{-48.0f, 6.75f / 156.0f}, {-24.0f, 42.375f / 156.0f}, {-12.0f, 78.0f / 156.0f}, {0.0f, 113.625f / 156.0f}, {6.0f, 149.25f / 156.0f}});
    return t;
}

// モニターの横のつまみ。mock の 0 dB が 80 %・−3 dB が 74 %
inline const Taper& sliderTaper()
{
    static const Taper t({{-48.0f, 0.08f}, {-24.0f, 0.30f}, {-12.0f, 0.52f}, {-6.0f, 0.68f}, {0.0f, 0.80f}, {6.0f, 1.0f}});
    return t;
}

inline float gainToDb(float gain)
{
    return gain <= 1e-6f ? kMinusInfinityDb : 20.0f * std::log10(gain);
}

inline float dbToGain(float db)
{
    return db <= kMinusInfinityDb ? 0.0f : std::pow(10.0f, db / 20.0f);
}

// −3.0 のように、見本と同じマイナスの文字で出す
inline juce::String formatDb(float db, bool withUnit = false)
{
    juce::String s;
    if (db <= kMinusInfinityDb + 0.5f)
        s = juce::String::fromUTF8("−∞");
    else {
        const float rounded = std::round(db * 10.0f) / 10.0f;
        s = juce::String(std::abs(rounded), 1);
        if (rounded < 0.0f)
            s = juce::String::fromUTF8("−") + s;
    }
    return withUnit ? s + " dB" : s;
}

// サンプルレートの字。44.1・88.2・176.4・22.05 kHz も小数まで出す（2026-11-08 の検査 3-3）。
// 上の帯・設定・OBS 以外の出力の欄のマイクの一覧で同じ字にする。前は同じ決まりを 2 か所に書いていた（最終チェック 1 回目の F12）
inline juce::String formatSampleRate(double rate)
{
    const int decimals = std::fmod(rate, 1000.0) == 0.0 ? 0 : std::fmod(rate, 100.0) == 0.0 ? 1 : 2;
    return juce::String(rate / 1000.0, decimals) + " kHz";
}

// 打ち込まれた数字を dB にする。読めなければ false
inline bool parseDb(juce::String text, float& db)
{
    text = text.trim().replace(juce::String::fromUTF8("−"), "-").replace("dB", "").replace("db", "").trim();
    if (text.startsWithIgnoreCase("-inf") || text == juce::String::fromUTF8("-∞")) {
        db = kMinusInfinityDb;
        return true;
    }
    if (text.isEmpty() || !text.containsOnly("+-.0123456789"))
        return false;
    db = juce::jlimit(kMinusInfinityDb, 6.0f, text.getFloatValue());
    return true;
}

// 音量を持つ部品の共通の動き（仕様書 10.3）
class GainControl : public juce::Component, public juce::TooltipClient {
public:
    GainControl(std::atomic<float>& target, const Taper& taper, float defaultDb) : target_(target), taper_(taper), defaultDb_(defaultDb)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    // 説明文（仕様書 2.105）。何の量かを 1 行目に、動かし方を 2 行目に出す
    void setHelp(const juce::String& text) { help_ = text; }
    juce::String getTooltip() override
    {
        juce::String tip = help_.isNotEmpty() ? help_ : ja("音量");
        if (locked_)
            return tip + "\n" + ja("ロック中は動かせません。錠を押すと外れます");
        return tip + "\n" + ja("ドラッグで動かします（Shift で細かく）。ホイールで 0.5 dB ずつ。ダブルクリックで ") + formatDb(defaultDb_, true) + ja(" に戻ります");
    }

    std::function<void()> onChange;
    bool passWheelToParent = false;   // 一覧の中の部品。スクロールの途中で値が変わらないように、ホイールは一覧へ回す（仕様書 2.56）

    // ロック中は引く・ダブルクリック・ホイール・打ち込みで値を変えない（仕様書 2.92）
    void setLocked(bool locked)
    {
        if (locked == locked_)
            return;
        locked_ = locked;
        setMouseCursor(locked ? juce::MouseCursor::NormalCursor : juce::MouseCursor::PointingHandCursor);
        repaint();
    }
    bool locked() const { return locked_; }

    float db() const { return gainToDb(target_.load(std::memory_order_relaxed)); }

    void setDb(float db)
    {
        db = juce::jlimit(kMinusInfinityDb, 6.0f, db);
        target_.store(dbToGain(db), std::memory_order_relaxed);
        repaint();
        if (onChange)
            onChange();
    }

    // 保存を読み戻したときなど、外で変わった値に合わせて描き直す
    void syncFromTarget()
    {
        const float now = target_.load(std::memory_order_relaxed);
        if (now != shown_) {
            shown_ = now;
            repaint();
        }
    }

    // 押せなくした（薄くした）スライダーは動かさない。JUCE は押せなくした部品にもマウスを送るので、ここで断る。
    // 前は「全部の音を入れる」の間のアプリの行などで値が動いてセーブデータに入り、後で戻した時にその値で鳴った（最終チェック 1 回目の G1）
    bool frozen() const { return locked_ || !isEnabled(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (!frozen())
            startDragHere(e, 0);
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (frozen())
            return;
        const int distance = dragDistance(e);
        // 押している途中で Shift を変えても値を飛ばさない。今の場所から測り直す（0.30 の検査）
        if (e.mods.isShiftDown() != dragFine_)
            startDragHere(e, distance);
        // 動かしていないなら値を書かない。書くと計算の丸めで値が変わって「＊」が付いた。元の場所へ戻したら元の値にぴったり戻す
        if (distance == dragAnchor_) {
            if (target_.load(std::memory_order_relaxed) != dragStartGain_) {
                target_.store(dragStartGain_, std::memory_order_relaxed);
                repaint();
                if (onChange)
                    onChange();
            }
            return;
        }
        const float scale = dragFine_ ? 0.1f : 1.0f;
        const float delta = static_cast<float>(distance - dragAnchor_) / dragLength() * scale;
        setDb(taper_.dbOf(juce::jlimit(0.0f, 1.0f, dragStart_ + delta)));
    }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (!frozen())
            setDb(defaultDb_);
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (passWheelToParent || frozen()) {
            juce::Component::mouseWheelMove(e, wheel);
            return;
        }
        const float direction = (wheel.deltaY + wheel.deltaX) > 0.0f ? 1.0f : -1.0f;
        const bool atBottom = db() <= kMinusInfinityDb;
        // −∞ で下げても上がらない。−60 dB より下は一度に −∞ へ（つまみで動かせる範囲と同じ。0.30 の検査）
        if (atBottom && direction < 0.0f)
            return;
        const float next = (atBottom ? -60.0f : db()) + direction * 0.5f;
        // 下げるときだけ。−70 dB と打ったあとで上げると −∞ へ下がった（0.31・C2）
        setDb(direction < 0.0f && next < -60.0f ? kMinusInfinityDb : next);
    }

protected:
    virtual int dragDistance(const juce::MouseEvent& e) const = 0;
    virtual float dragLength() const = 0;

    float position() const { return taper_.posOf(db()); }

private:
    void startDragHere(const juce::MouseEvent& e, int distance)
    {
        dragStart_ = taper_.posOf(db());
        dragStartGain_ = target_.load(std::memory_order_relaxed);
        dragAnchor_ = distance;
        dragFine_ = e.mods.isShiftDown();
    }

    std::atomic<float>& target_;
    const Taper& taper_;
    float defaultDb_;
    float dragStart_ = 0.0f;
    float dragStartGain_ = 0.0f;
    int dragAnchor_ = 0;
    bool dragFine_ = false;
    float shown_ = -1.0f;
    bool locked_ = false;
    juce::String help_;
};

// フェーダーのつまみ（スキンで形が変わる）
inline void drawFaderCap(juce::Graphics& g, juce::Rectangle<float> cap, const juce::Component* c = nullptr)
{
    if (drawSkinPartFitted(g, "faderCap", cap, c))   // スキンパック（仕様書 2.105）
        return;
    switch (skinStyle().cap) {
        case SkinStyle::Cap::Classic:
            g.setGradientFill(juce::ColourGradient(colour::capTop, cap.getTopLeft(), colour::capBottom, cap.getBottomLeft(), false));
            g.fillRoundedRectangle(cap, 4.0f);
            g.setColour(colour::capEdge);
            g.drawRoundedRectangle(cap.reduced(0.5f), 4.0f, 1.0f);
            g.setColour(colour::pointer);
            g.fillRect(cap.getX() + 4.0f, cap.getCentreY() - 1.0f, cap.getWidth() - 8.0f, 2.0f);
            break;
        case SkinStyle::Cap::Bar:
            g.setColour(colour::capFill);
            g.fillRoundedRectangle(cap, 4.0f);
            g.setColour(colour::capEdge);
            g.drawRoundedRectangle(cap.reduced(0.5f), 4.0f, 1.0f);
            g.setColour(colour::capLine);
            g.fillRoundedRectangle(cap.getX() + 4.0f, cap.getCentreY() - 1.0f, cap.getWidth() - 8.0f, 2.0f, 1.0f);
            break;
        case SkinStyle::Cap::Heart: {
            const float round = cap.getHeight() * 0.5f;
            g.setColour(colour::capFill);
            g.fillRoundedRectangle(cap, round);
            g.setColour(colour::capEdge);
            g.drawRoundedRectangle(cap.reduced(0.5f), round, 1.0f);
            g.setColour(colour::capLine);
            const float cx = cap.getCentreX();
            const float cy = cap.getCentreY();
            g.fillPath(heartPath({cx - 3.5f, cy - 3.0f, 7.0f, 6.5f}));
            g.fillRect(cap.getX() + 2.5f, cy - 0.5f, 2.5f, 1.0f);
            g.fillRect(cap.getRight() - 5.0f, cy - 0.5f, 2.5f, 1.0f);
            break;
        }
    }
}

// 横のつまみ（モニター）
inline void drawSliderThumb(juce::Graphics& g, juce::Rectangle<float> cap, const juce::Component* c = nullptr)
{
    if (drawSkinPartFitted(g, "thumb", cap, c))   // スキンパック（仕様書 2.105）
        return;
    if (skinStyle().roundThumb) {
        const auto ball = cap.withSizeKeepingCentre(13.0f, 13.0f);
        g.setColour(colour::thumbTop);
        g.fillEllipse(ball);
        g.setColour(colour::thumbBottom);
        g.fillEllipse(ball.reduced(2.0f));
        g.setColour(colour::thumbEdge);
        g.drawEllipse(ball.reduced(0.5f), 1.0f);
        return;
    }
    g.setGradientFill(juce::ColourGradient(colour::thumbTop, cap.getTopLeft(), colour::thumbBottom, cap.getBottomLeft(), false));
    g.fillRoundedRectangle(cap, 4.0f);
    g.setColour(colour::thumbEdge);
    g.drawRoundedRectangle(cap.reduced(0.5f), 4.0f, 1.0f);
}

// チェックボックス（内蔵フィルタの「使う」と同じ形）
inline void drawCheckBox(juce::Graphics& g, juce::Rectangle<float> check, bool on, const juce::Component* c = nullptr)
{
    if (drawSkinPartFitted(g, on ? "checkOn" : "checkOff", check, c))   // プレミアムスキンパック（仕様書 2.106）
        return;
    const float box = check.getWidth();
    if (on) {
        g.setGradientFill(gradient3(check.getBottomLeft(), check.getTopRight()));
        g.fillRoundedRectangle(check, 3.0f);
        juce::Path tick;
        tick.startNewSubPath(check.getX() + box * 0.24f, check.getCentreY() + box * 0.02f);
        tick.lineTo(check.getX() + box * 0.43f, check.getBottom() - box * 0.26f);
        tick.lineTo(check.getRight() - box * 0.22f, check.getY() + box * 0.28f);
        g.setColour(colour::onAccent);
        g.strokePath(tick, juce::PathStrokeType(box * 0.16f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    } else {
        g.setColour(colour::box);
        g.fillRoundedRectangle(check, 3.0f);
        g.setColour(colour::capEdge);
        g.drawRoundedRectangle(check.reduced(0.5f), 3.0f, 1.0f);
    }
}

// 縦のフェーダー。幅に合わせてキャップを描く
class VFader final : public GainControl {
public:
    VFader(std::atomic<float>& target, float defaultDb = 0.0f) : GainControl(target, faderTaper(), defaultDb) {}

    void paint(juce::Graphics& g) override
    {
        const float w = static_cast<float>(getWidth());
        const float h = static_cast<float>(getHeight());
        const juce::Rectangle<float> rail(w * 0.5f - 2.0f, 0.0f, 4.0f, h);
        if (!drawSkinRail(g, "faderRail", {0.0f, 0.0f, w, h}, true, this)) {   // プレミアムスキンパック（仕様書 2.106）
            g.setColour(colour::rail);
            g.fillRoundedRectangle(rail, 2.0f);
            g.setColour(colour::railEdge);
            g.drawRoundedRectangle(rail.reduced(0.5f), 2.0f, 1.0f);
        }

        const float y = (1.0f - position()) * h;
        drawFaderCap(g, {1.0f, juce::jlimit(0.0f, h - 12.0f, y - 6.0f), w - 2.0f, 12.0f}, this);
    }

protected:
    int dragDistance(const juce::MouseEvent& e) const override { return -e.getDistanceFromDragStartY(); }
    float dragLength() const override { return static_cast<float>(getHeight()); }
};

// 横のつまみ（モニター）
class HSlider final : public GainControl {
public:
    HSlider(std::atomic<float>& target, float defaultDb = 0.0f) : GainControl(target, sliderTaper(), defaultDb) {}

    void paint(juce::Graphics& g) override
    {
        const float w = static_cast<float>(getWidth());
        const float cy = static_cast<float>(getHeight()) * 0.5f;
        const juce::Rectangle<float> rail(0.0f, cy - 2.0f, w, 4.0f);
        const float x = position() * w;
        // プレミアムスキンパックの溝とつまみまでの塗り（仕様書 2.106）
        const juce::Rectangle<float> area(0.0f, 0.0f, w, static_cast<float>(getHeight()));
        if (!drawSkinRail(g, "sliderTrack", area, false, this)) {
            g.setColour(colour::track);
            g.fillRoundedRectangle(rail, 2.0f);
            if (skinStyle().gradientRing) {
                g.setColour(colour::frame);
                g.drawRoundedRectangle(rail.reduced(0.5f), 2.0f, 1.0f);
            }
        }
        if (x > 0.5f)
            drawSkinRail(g, "sliderFill", area.withWidth(x), false, this);

        drawSliderThumb(g, {juce::jlimit(0.0f, w - 12.0f, x - 6.0f), cy - 7.0f, 12.0f, 14.0f}, this);
    }

protected:
    int dragDistance(const juce::MouseEvent& e) const override { return e.getDistanceFromDragStartX(); }
    float dragLength() const override { return static_cast<float>(getWidth()); }
};

// センドへ送る量のバー（仕様書 5.6・2.47）。v0.29 までは高さ 10 の細いつまみで、触りにくかった（2026-11-08 ゆるいこ）。
// 太い溝に送る量を色で塗り、つまみはモニターと同じ形にする。どこを持っても動かせる（押しただけでは値が飛ばない）
class SendBar final : public GainControl {
public:
    static constexpr int kHeight = 18;
    static constexpr int kTightHeight = 15;   // センドが多くて縦が足りないとき

    SendBar(std::atomic<float>& target, float defaultDb = kMinusInfinityDb) : GainControl(target, sliderTaper(), defaultDb) {}

    void paint(juce::Graphics& g) override
    {
        const float w = static_cast<float>(getWidth());
        const float h = static_cast<float>(getHeight());
        const float cy = h * 0.5f;
        // スキンでは溝を細めにして、つまみを目立たせる（仕様書 2.50）
        const float railH = skinStyle().gradientRing ? juce::jmax(6.0f, std::round(h * 0.45f)) : juce::jmax(5.0f, std::round(h * 0.34f));
        const juce::Rectangle<float> rail(0.0f, cy - railH * 0.5f, w, railH);
        const float x = juce::jlimit(7.0f, w - 7.0f, position() * w);
        // プレミアムスキンパックの溝・塗り・つまみ（仕様書 2.106）
        const juce::Rectangle<float> area(0.0f, 0.0f, w, h);
        const bool trackArt = drawSkinRail(g, "sliderTrack", area, false, this);
        if (!trackArt) {
            g.setColour(colour::track);
            g.fillRoundedRectangle(rail, railH * 0.5f);
        }
        if (db() > kMinusInfinityDb && !drawSkinRail(g, "sliderFill", area.withWidth(x), false, this)) {
            const auto filled = rail.withRight(x);
            g.setGradientFill(juce::ColourGradient(colour::g1, filled.getTopLeft(), colour::g2, rail.getTopRight(), false));
            g.fillRoundedRectangle(filled, railH * 0.5f);
        }
        if (skinStyle().gradientRing && !trackArt) {
            g.setColour(colour::frame);
            g.drawRoundedRectangle(rail.reduced(0.5f), railH * 0.5f, 1.0f);
        }
        const juce::Rectangle<float> cap(x - 7.0f, 1.0f, 14.0f, h - 2.0f);
        if (drawSkinPartFitted(g, "thumb", cap, this))
            return;
        g.setGradientFill(juce::ColourGradient(colour::thumbTop, cap.getTopLeft(), colour::thumbBottom, cap.getBottomLeft(), false));
        g.fillRoundedRectangle(cap, 4.0f);
        g.setColour(colour::thumbEdge);
        g.drawRoundedRectangle(cap.reduced(0.5f), 4.0f, 1.0f);
        g.setColour(colour::thumbLine);
        g.fillRect(cap.getCentreX() - 1.0f, cap.getY() + 4.0f, 2.0f, cap.getHeight() - 8.0f);
    }

protected:
    int dragDistance(const juce::MouseEvent& e) const override { return e.getDistanceFromDragStartX(); }
    float dragLength() const override { return static_cast<float>(getWidth()); }
};

// パン（仕様書 5.5）。−1 が左端、+1 が右端
class PanSlider final : public juce::Component, public juce::SettableTooltipClient {
public:
    PanSlider(std::atomic<float>& target, float defaultValue) : target_(target), default_(defaultValue)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("パン（左右の位置）。ドラッグで動かします。ダブルクリックで最初の位置に戻ります"));
    }

    std::function<void()> onChange;

    float value() const { return target_.load(std::memory_order_relaxed); }

    // 左端・中央・右端のほかは「左 40」のように出す
    juce::String text() const
    {
        const int amount = juce::roundToInt(value() * 100.0f);
        if (amount == 0)
            return ja("中央");
        if (amount <= -100)
            return ja("左");
        if (amount >= 100)
            return ja("右");
        return (amount < 0 ? ja("左 ") : ja("右 ")) + juce::String(std::abs(amount));
    }

    void set(float value)
    {
        // 真ん中の近くでは吸い付く
        if (std::abs(value) < 0.04f)
            value = 0.0f;
        target_.store(juce::jlimit(-1.0f, 1.0f, value), std::memory_order_relaxed);
        repaint();
        if (onChange)
            onChange();
    }

    void syncFromTarget()
    {
        if (value() != shown_) {
            shown_ = value();
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const float w = static_cast<float>(getWidth());
        const float cy = static_cast<float>(getHeight()) * 0.5f;
        if (!drawSkinRail(g, "sliderTrack", {0.0f, 0.0f, w, static_cast<float>(getHeight())}, false, this)) {   // 仕様書 2.106
            g.setColour(colour::track);
            g.fillRoundedRectangle(0.0f, cy - 1.5f, w, 3.0f, 1.5f);
        }
        g.setColour(colour::capEdge);
        g.fillRect(w * 0.5f - 0.5f, cy - 3.0f, 1.0f, 6.0f);
        const float x = juce::jlimit(5.0f, w - 5.0f, (value() + 1.0f) * 0.5f * w);
        const juce::Rectangle<float> thumb(x - 4.5f, cy - 4.5f, 9.0f, 9.0f);
        if (drawSkinPartFitted(g, "thumb", thumb.expanded(2.0f), this))
            return;
        g.setColour(colour::thumbTop);
        g.fillEllipse(thumb);
        g.setColour(colour::capEdge);
        g.drawEllipse(thumb.reduced(0.5f), 1.0f);
    }

    void mouseDown(const juce::MouseEvent&) override { dragStart_ = value(); }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        const float scale = e.mods.isShiftDown() ? 0.1f : 1.0f;
        set(dragStart_ + 2.0f * static_cast<float>(e.getDistanceFromDragStartX()) / static_cast<float>(getWidth()) * scale);
    }

    void mouseDoubleClick(const juce::MouseEvent&) override { set(default_); }

    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        set(value() + ((wheel.deltaY + wheel.deltaX) > 0.0f ? 0.02f : -0.02f));
    }

private:
    std::atomic<float>& target_;
    float default_;
    float dragStart_ = 0.0f;
    float shown_ = -2.0f;
};

// メーターの動き（仕様書 10.4）：上がるときは即座に、下がるときは 20 dB/秒。0 dBFS 以上は 2 秒残す
class MeterBallistics {
public:
    void update(float peakLinear, float seconds)
    {
        const float db = gainToDb(peakLinear);
        level_ = db >= level_ ? db : std::max(db, level_ - 20.0f * seconds);
        if (level_ < -70.0f)
            level_ = -70.0f;
        if (peakLinear >= 1.0f)
            clipHold_ = 2.0f;
        else
            clipHold_ = std::max(0.0f, clipHold_ - seconds);
    }

    void set(float db, bool clip)
    {
        level_ = db;
        clipHold_ = clip ? 2.0f : 0.0f;
    }

    float levelDb() const { return level_; }
    bool clipping() const { return clipHold_ > 0.0f; }

private:
    float level_ = -70.0f;
    float clipHold_ = 0.0f;
};

// メーターの位置。目盛りの下の −48 dB から −70 dB までの間を少しだけ使い、無音では何も光らせない
inline float meterPosition(float db)
{
    constexpr float floorDb = -70.0f;
    if (db <= floorDb)
        return 0.0f;
    if (db < -48.0f)
        return faderTaper().posOf(-48.0f) * (db - floorDb) / (-48.0f - floorDb);
    return faderTaper().posOf(db);
}

// 縦のメーター（幅 12）。5 ピクセルの点灯と 2 ピクセルの隙間
class VMeter final : public juce::Component {
public:
    VMeter() { setInterceptsMouseClicks(false, false); }

    float position() const { return pos_; }   // 試験用。0〜1

    void setValue(float db, bool clip)
    {
        const float pos = meterPosition(db);
        // 見た目が変わらないときは描かない。ノイズの小さな揺れで 1 本ずつ 1 秒に 30 回描いていた（0.31）
        const int shown = juce::roundToInt(pos * static_cast<float>(getHeight()) * 2.0f);
        if (shown != shown_ || clip != clip_) {
            shown_ = shown;
            pos_ = pos;
            clip_ = clip;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const float h = r.getHeight();
        juce::Path clip;
        clip.addRoundedRectangle(r, 3.0f);
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(clip);
        g.setColour(colour::meterTrack);
        g.fillRect(r);

        const float fill = clip_ ? h : pos_ * h;
        if (fill > 0.0f) {
            const auto bar = r.withTop(h - fill);
            g.setGradientFill(meterGradient(bar.getBottomLeft(), bar.getTopLeft()));
            g.fillRect(bar);
            if (clip_) {
                g.setColour(colour::red);
                g.fillRect(r.withBottom(h * 0.14f));
            }
        }
        // 下から 5 ピクセルごとに白い隙間
        if (const auto& style = skinStyle(); style.segmentedMeters) {
            g.setColour(colour::gapLine);
            for (float y = h - style.meterOn - style.meterGap; y > -style.meterGap; y -= style.meterOn + style.meterGap)
                g.fillRect(0.0f, y, r.getWidth(), style.meterGap);
        }
    }

private:
    float pos_ = 0.0f;
    int shown_ = 0;
    bool clip_ = false;
};

// 横のメーター（高さ 10）
class HMeter final : public juce::Component {
public:
    HMeter() { setInterceptsMouseClicks(false, false); }

    void setValue(float db)
    {
        const float pos = meterPosition(db);
        const int shown = juce::roundToInt(pos * static_cast<float>(getWidth()) * 2.0f);
        if (shown != shown_) {
            shown_ = shown;
            pos_ = pos;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        juce::Path clip;
        clip.addRoundedRectangle(r, 3.0f);
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(clip);
        g.setColour(colour::meterTrack);
        g.fillRect(r);
        const auto bar = r.withWidth(r.getWidth() * pos_);
        if (bar.getWidth() > 0.0f) {
            g.setGradientFill(meterGradient(bar.getTopLeft(), bar.getTopRight()));
            g.fillRect(bar);
        }
        if (skinStyle().segmentedMeters) {
            g.setColour(colour::gapLine);
            for (float x = 5.0f; x < r.getWidth(); x += 7.0f)
                g.fillRect(x, 0.0f, 2.0f, r.getHeight());
        }
    }

private:
    float pos_ = 0.0f;
    int shown_ = 0;
};

// 押すと選択肢が開く入力欄
class SelectBox final : public juce::Component, public juce::SettableTooltipClient {
public:
    SelectBox(float fontSize = 13.0f, float radius = 7.0f) : fontSize_(fontSize), radius_(radius)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    // 開く直前に選択肢を読み直す
    std::function<juce::StringArray()> items;
    std::function<void(int)> onSelect;

    // 区切りや操作の項目が要るときは、items の代わりにこちらで作る
    std::function<juce::PopupMenu()> customMenu;
    std::function<void(int)> onCustomChoice;

    // 今選んでいる項目の番号（仕様書 2.146）。欄の字を一覧より短くしている所（「デスクトップ音声」）でも印が付くように、字ではなく番号で比べる。
    // なければ欄の字と同じ項目に印を付ける
    std::function<int()> selected;
    int tickedIndex(const juce::StringArray& list) const { return selected ? selected() : list.indexOf(text_); }

    void setText(const juce::String& text)
    {
        if (text != text_) {
            text_ = text;
            repaint();
        }
    }
    const juce::String& text() const { return text_; }
    float preferredWidth() const { return textWidth(text_, uiFont(fontSize_)) + 18.0f + 16.0f; }
    void setOnBar(bool onBar) { onBar_ = onBar; }   // 上の帯の中
    // 出せないときの理由を欄の中に出すとき（仕様書 2.62）。文字を警告の色にする
    void setWarn(bool warn)
    {
        if (warn != warn_) {
            warn_ = warn;
            repaint();
        }
    }
    bool warn() const { return warn_; }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        // プレミアムスキンパックの select・barBox（仕様書 2.106）
        const char* part = onBar_ ? "barBox" : "select";
        if (onBar_)
            drawBarBox(g, r, radius_, this);
        else if (!drawSkinPart(g, part, r, this))
            drawWhiteBox(g, r, radius_);
        g.setColour(warn_ ? colour::warnText : skinText(part, colour::text, this));
        g.setFont(uiFont(fontSize_, warn_));
        const float pad = radius_ > 6.0f ? 9.0f : 6.0f;
        fitText(g, text_, r.withTrimmedLeft(pad).withTrimmedRight(pad + 10.0f), juce::Justification::centredLeft, true);
        juce::Path arrow;
        const float ax = r.getRight() - pad - 8.0f;
        const float ay = r.getCentreY() - 2.0f;
        arrow.addTriangle(ax, ay, ax + 8.0f, ay, ax + 4.0f, ay + 5.0f);
        g.setColour(skinText(part, colour::muted, this));
        g.fillPath(arrow);
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        if (customMenu) {
            juce::Component::SafePointer<SelectBox> box(this);
            customMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMinimumWidth(getWidth()), [box](int chosen) {
                if (box != nullptr && chosen > 0 && box->onCustomChoice)
                    box->onCustomChoice(chosen);
            });
            return;
        }
        juce::PopupMenu menu;
        const auto list = items ? items() : juce::StringArray{};
        const int ticked = tickedIndex(list);
        for (int i = 0; i < list.size(); ++i)
            menu.addItem(i + 1, list[i], true, i == ticked);
        if (list.isEmpty())
            menu.addItem(9999, ja("選べるものがありません"), false);
        juce::Component::SafePointer<SelectBox> self(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMinimumWidth(getWidth()), [self](int chosen) {
            if (self != nullptr && chosen > 0 && chosen != 9999 && self->onSelect)
                self->onSelect(chosen - 1);
        });
    }

private:
    juce::String text_;
    float fontSize_;
    float radius_;
    bool onBar_ = false;
    bool warn_ = false;
};

// 白い箱のボタン。ヒントは要るボタンだけが入れる
class BoxButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit BoxButton(const juce::String& text) : text_(text) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    std::function<void()> onClick;
    std::function<void()> onRightClick;   // 読み込んだスキンを外す（仕様書 2.69）など。なければ右クリックは何もしない

    const juce::String& text() const { return text_; }
    // 変わったときだけ描き直す。小窓の時計が同じ値を何度も入れる（最終チェック 1 回目の F2）
    void setText(const juce::String& text)
    {
        if (text == text_)
            return;
        text_ = text;
        repaint();
    }
    void setAccent(bool accent)
    {
        if (accent == accent_)
            return;
        accent_ = accent;
        repaint();
    }
    bool accent() const { return accent_; }
    // 白い箱の代わりに塗る色（音量の自動調整が ON の「設定」・仕様書 2.125）。透明なら白い箱
    void setFill(juce::Colour fill, juce::Colour text)
    {
        if (fill == fill_ && text == fillText_)
            return;
        fill_ = fill;
        fillText_ = text;
        repaint();
    }
    bool filled() const { return !fill_.isTransparent(); }
    void setFontSize(float size)
    {
        fontSize_ = size;
        repaint();
    }
    float preferredWidth() const { return (measureAsName_ ? rawTextWidth(text_, uiFont(fontSize_)) : textWidth(text_, uiFont(fontSize_))) + 22.0f; }
    // 人が付けた名前のボタン（トラックの名前など・仕様書 2.146）。字そのものの幅で大きさを決める。
    // 英語や韓国語の訳と同じ字の名前（「Singing」は「歌枠」の訳）を、日本語の字の幅で測って縮めないように
    void setMeasureAsName(bool asName) { measureAsName_ = asName; }
    void setOnBar(bool onBar) { onBar_ = onBar; }   // 上の帯の中
    // プレミアムスキンパックの部品の名前（仕様書 2.106）。最初は button と buttonOn。タブは tab、センド受取先は chip
    void setSkinParts(const char* off, const char* on)
    {
        offPart_ = off;
        onPart_ = on;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const char* part = accent_ ? onPart_ : onBar_ ? "barBox" : offPart_;
        if (accent_) {
            if (!drawSkinPart(g, part, r, this))
                fillAccent(g, r, 7.0f, false);
            g.setColour(skinText(part, colour::onAccent, this));
        } else if (!fill_.isTransparent()) {
            g.setColour(fill_);
            g.fillRoundedRectangle(r.reduced(0.5f), boxRadius(r, 7.0f));
            g.setColour(fillText_);
        } else {
            if (onBar_)
                drawBarBox(g, r, 7.0f, this);
            else if (!drawSkinPart(g, part, r, this))
                drawWhiteBox(g, r);
            g.setColour(skinText(part, isMouseOver(true) ? colour::addText : colour::text, this));
        }
        g.setFont(uiFont(fontSize_));
        fitText(g, text_, r, juce::Justification::centred, true);
    }

    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    void mouseUp(const juce::MouseEvent& e) override
    {
        // JUCE は押せない部品にもマウスを渡す。薄い「保存」で窓が開いて、保存されないことがあった（0.31・C1）
        if (!isEnabled() || !e.mouseWasClicked() || !getLocalBounds().contains(e.getPosition()))
            return;
        if (e.mods.isPopupMenu()) {
            if (onRightClick)
                onRightClick();
            return;
        }
        if (onClick)
            onClick();
    }

private:
    juce::String text_;
    bool accent_ = false;
    bool onBar_ = false;
    juce::Colour fill_, fillText_;   // 透明なら白い箱（仕様書 2.125）
    float fontSize_ = 13.0f;
    const char* offPart_ = "button";
    const char* onPart_ = "buttonOn";
    bool measureAsName_ = false;
};

// チェックと文字の 1 行（設定の「音と録音」のタブ）。押すと onClick。印は持ち主が setOn で決める
class CheckRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit CheckRow(const juce::String& text) : text_(text) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    std::function<void()> onClick;

    void setOn(bool on)
    {
        if (on != on_) {
            on_ = on;
            repaint();
        }
    }
    bool isOn() const { return on_; }
    const juce::String& text() const { return text_; }

    void paint(juce::Graphics& g) override
    {
        const float cy = static_cast<float>(getHeight()) * 0.5f;
        drawCheckBox(g, {0.0f, cy - 8.0f, 16.0f, 16.0f}, on_, this);
        g.setColour(colour::text);
        g.setFont(uiFont(12.0f));
        fitFittedText(g, text_, juce::Rectangle<int>(24, 0, juce::jmax(0, getWidth() - 24), getHeight()), juce::Justification::centredLeft, 1, 0.85f);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (isEnabled() && e.mouseWasClicked() && getLocalBounds().contains(e.getPosition()) && onClick)
            onClick();
    }

private:
    juce::String text_;
    bool on_ = false;
};

// 押すと数字を打ち込める欄（仕様書 10.3）
// 小さな錠のボタン（仕様書 2.92）。押すたびにロックと解除。ロック中は閉じた錠、解除中は開いた錠
class LockButton final : public juce::Component, public juce::SettableTooltipClient {
public:
    LockButton()
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTooltip(ja("押すと音量を動かせないようにロックする"));
    }

    std::function<void()> onClick;

    void setLocked(bool locked)
    {
        if (locked == locked_)
            return;
        locked_ = locked;
        setTooltip(locked ? ja("ロック中（押すと動かせるようにする）") : ja("押すと音量を動かせないようにロックする"));
        repaint();
    }
    bool locked() const { return locked_; }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat().reduced(2.0f, 1.0f);
        const float bodyH = r.getHeight() * 0.52f;
        const juce::Rectangle<float> body(r.getX() + r.getWidth() * 0.12f, r.getBottom() - bodyH, r.getWidth() * 0.76f, bodyH);
        const auto ink = locked_ ? colour::text : colour::muted;
        g.setColour(ink);
        g.fillRoundedRectangle(body, 1.5f);
        const float radius = body.getWidth() * 0.32f;
        const float cx = body.getCentreX();
        const float arcY = r.getY() + radius + 0.5f;
        juce::Path shackle;
        shackle.startNewSubPath(cx - radius, body.getY());
        shackle.lineTo(cx - radius, arcY);
        shackle.addCentredArc(cx, arcY, radius, radius, 0.0f, -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi, false);
        // 解除中は右の足を上げて開いた形にする
        shackle.lineTo(cx + radius, locked_ ? body.getY() : arcY + radius * 0.3f);
        g.strokePath(shackle, juce::PathStrokeType(1.6f));
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && onClick)
            onClick();
    }

private:
    bool locked_ = false;
};

class ValueBox final : public juce::Component, public juce::TooltipClient, private juce::TextEditor::Listener {
public:
    enum class Style { Boxed, Plain, Small };

    ValueBox(GainControl& control, Style style) : control_(control), style_(style)
    {
        setMouseCursor(juce::MouseCursor::IBeamCursor);
    }

    // 説明文（仕様書 2.105）
    juce::String getTooltip() override
    {
        if (control_.locked())
            return ja("ロック中は打ち込めません");
        return ja("押すと dB の数字を打ち込めます。Enter で決まります");
    }

    // 1 秒に 30 回呼ぶ。値が前と同じなら字を作り直さない（v1.00 の最適化。字は値だけで決まる）
    void refresh()
    {
        const float db = control_.db();
        if (formatted_ && db == lastDb_)
            return;
        formatted_ = true;
        lastDb_ = db;
        const auto text = formatDb(db, style_ == Style::Boxed);
        if (text != shown_) {
            shown_ = text;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        // プレミアムスキンパックの dB の数字の欄（仕様書 2.106）
        if (style_ == Style::Boxed && drawSkinPart(g, "valueBox", r, this)) {
            g.setColour(skinText("valueBox", colour::text, this));
            g.setFont(valueFont(12.0f));
            fitText(g, shown_, r, juce::Justification::centred, false);
            return;
        }
        if (style_ == Style::Boxed) {
            const auto& style = skinStyle();
            if (style.valueBlack) {
                g.setColour(colour::pill);
                g.fillRoundedRectangle(r, 6.0f);
                g.setColour(colour::frame);
                g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
                g.setColour(colour::onOff);
                g.setFont(valueFont(12.0f));
                fitText(g, shown_, r, juce::Justification::centred, false);
                return;
            }
            if (style.valuePill) {
                const auto pill = r.withSizeKeepingCentre(r.getWidth() * 0.68f, r.getHeight());
                g.setColour(colour::pill);
                g.fillRoundedRectangle(pill, pill.getHeight() * 0.5f);
            } else if (!style.monoValues) {
                drawWhiteBox(g, r, 6.0f);
            }
            g.setColour(colour::text);
            g.setFont(valueFont(12.0f));
            fitText(g, shown_, r, juce::Justification::centred, false);
        } else if (style_ == Style::Small) {
            g.setColour(colour::text);
            g.setFont(uiFont(10.0f));
            fitText(g, shown_, r, juce::Justification::centredRight, false);
        } else {
            g.setColour(colour::text);
            g.setFont(uiFont(11.0f, true));
            fitText(g, shown_, r, juce::Justification::centredRight, false);
        }
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked())
            beginEdit();
    }

    void beginEdit()
    {
        if (control_.locked())
            return;   // ロック中は打ち込めない（仕様書 2.92）
        if (!control_.isEnabled() || !isEnabled())
            return;   // 押せなくしたスライダーの数字も打ち込めない（最終チェック 1 回目の G1）
        editor_ = std::make_unique<juce::TextEditor>();
        addAndMakeVisible(*editor_);
        editor_->setBounds(getLocalBounds());
        editor_->setJustification(style_ == Style::Boxed ? juce::Justification::centred : juce::Justification::centredRight);
        editor_->setFont(uiFont(style_ == Style::Boxed ? 12.0f : style_ == Style::Small ? 10.0f : 11.0f, true));
        editor_->setIndents(2, 0);
        editor_->setText(formatDb(control_.db()), false);
        editStart_ = editor_->getText();
        editor_->selectAll();
        editor_->addListener(this);
        editor_->grabKeyboardFocus();
    }

    // 打ち込みの途中でロックされたとき。打った数字は使わずに閉じる（v0.34 の検査 1 回目）
    void cancelEdit() { finish(nullptr); }

private:
    void textEditorReturnKeyPressed(juce::TextEditor& t) override { finish(&t); }
    void textEditorEscapeKeyPressed(juce::TextEditor&) override { finish(nullptr); }
    void textEditorFocusLost(juce::TextEditor& t) override { finish(&t); }

    void finish(juce::TextEditor* source)
    {
        if (editor_ == nullptr)
            return;
        // 数字を変えていなければ値も変えない。丸めた数字で音量が動いて ＊ が付かないように。
        // ロック中も変えない。開いた後でロックされても Enter やフォーカスの移りで値が入った（v0.34 の検査 1 回目・2.92）
        float db = 0.0f;
        if (source != nullptr && !control_.locked() && source->getText() != editStart_ && parseDb(source->getText(), db))
            control_.setDb(db);
        juce::Component::SafePointer<ValueBox> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr) {
                self->editor_.reset();
                self->repaint();
            }
        });
    }

    GainControl& control_;
    Style style_;
    juce::String shown_, editStart_;
    bool formatted_ = false;   // refresh で一度でも字を作ったか
    float lastDb_ = 0.0f;      // そのときの値
    std::unique_ptr<juce::TextEditor> editor_;
};

// 丸いつまみ（仕様書 5.9）。上下のドラッグとホイールで回す。ダブルクリックで最初の値に戻る。数字を押すと打ち込める
class Knob final : public juce::Component, public juce::TooltipClient, private juce::TextEditor::Listener {
public:
    struct Spec {
        juce::String title;
        float min = 0.0f;
        float max = 1.0f;
        float initial = 0.0f;
        bool logarithmic = false;
        std::function<juce::String(float)> text;
        float typedScale = 1.0f;   // 打ち込んだ数字に掛ける値。0〜100 で見せて 0〜1 で持つつまみで使う
        std::atomic<bool>* use = nullptr;   // 名前の左の「使う」のチェック（仕様書 5.9）。空ならチェックを出さない
    };

    Knob(std::atomic<float>& target, Spec spec) : target_(target), spec_(std::move(spec))
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    // 説明文（仕様書 2.105）。help を渡せば 1 行目に出す
    void setHelp(const juce::String& text) { help_ = text; }
    juce::String getTooltip() override
    {
        juce::String tip = help_.isNotEmpty() ? help_ : spec_.title;
        tip << "\n" << ja("上下にドラッグ（Shift で細かく）かホイールで動かします。ダブルクリックで最初の値。数字を押すと打ち込めます");
        return tip;
    }

    std::function<void()> onChange;

    float value() const { return target_.load(std::memory_order_relaxed); }
    const juce::String& title() const { return spec_.title; }
    juce::String shownText() const { return spec_.text(value()); }
    bool hasUse() const { return spec_.use != nullptr; }
    bool used() const { return spec_.use == nullptr || spec_.use->load(std::memory_order_relaxed); }

    // 「使う」を切り替える。値はそのまま残す
    void toggleUse()
    {
        if (spec_.use == nullptr)
            return;
        spec_.use->store(!spec_.use->load(std::memory_order_relaxed), std::memory_order_relaxed);
        repaint();
        if (onChange)
            onChange();
    }

    // 名前の行。チェックがあるつまみでは、ここを押すと切り替わる
    juce::Rectangle<int> titleArea() const { return {0, 0, getWidth(), kTitleHeight}; }

    void set(float value)
    {
        target_.store(juce::jlimit(spec_.min, spec_.max, value), std::memory_order_relaxed);
        repaint();
        if (onChange)
            onChange();
    }

    // 打ち込まれた言葉を値にする。「80 Hz」「2.1:1」「−20 dB」のように単位が付いていてもよい。OFF は 0
    bool setFromText(juce::String text)
    {
        text = text.trim().replace(juce::String::fromUTF8("−"), "-");
        if (text.equalsIgnoreCase("off")) {
            set(0.0f);
            return true;
        }
        const auto number = text.initialSectionContainingOnly("+-.0123456789");
        if (!number.containsAnyOf("0123456789"))
            return false;
        set(number.getFloatValue() * spec_.typedScale);
        return true;
    }

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        g.setFont(uiFont(10.0f, true));
        if (hasUse()) {
            // チェックと名前をひとまとまりにして真ん中に置く
            const float textWidth = juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), spec_.title);
            const float box = static_cast<float>(kCheckSize);
            const float left = (r.getWidth() - (box + 4.0f + textWidth)) * 0.5f;
            const juce::Rectangle<float> check(left, (static_cast<float>(kTitleHeight) - box) * 0.5f, box, box);
            drawCheckBox(g, check, used());
            g.setColour(used() ? colour::text : colour::muted);
            fitText(g, spec_.title, juce::Rectangle<float>(check.getRight() + 4.0f, 0.0f, textWidth + 2.0f, static_cast<float>(kTitleHeight)), juce::Justification::centredLeft, false);
        } else {
            g.setColour(colour::text);
            fitText(g, spec_.title, r.withHeight(static_cast<float>(kTitleHeight)), juce::Justification::centred, false);
        }
        // 「使う」を外したつまみは薄くする。回すことはできて、値は残る
        if (!used())
            g.beginTransparencyLayer(0.4f);

        const auto dial = dialArea().toFloat();
        const float radius = dial.getWidth() * 0.5f - 2.0f;
        const auto c = dial.getCentre();
        constexpr float kStart = -juce::MathConstants<float>::pi * 0.75f;
        constexpr float kSweep = juce::MathConstants<float>::pi * 1.5f;
        const float angle = kStart + kSweep * position();
        juce::Path track;
        track.addCentredArc(c.x, c.y, radius, radius, 0.0f, kStart, kStart + kSweep, true);
        const juce::PathStrokeType stroke(4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        g.setColour(colour::track);
        g.strokePath(track, stroke);
        if (position() > 0.0f) {
            juce::Path lit;
            lit.addCentredArc(c.x, c.y, radius, radius, 0.0f, kStart, angle, true);
            g.setGradientFill(gradient3(dial.getBottomLeft(), dial.getTopRight()));
            g.strokePath(lit, stroke);
        }
        const float capRadius = radius - 6.0f;
        g.setGradientFill(juce::ColourGradient(colour::capTop, c.withY(c.y - capRadius), colour::capBottom, c.withY(c.y + capRadius), false));
        g.fillEllipse(c.x - capRadius, c.y - capRadius, capRadius * 2.0f, capRadius * 2.0f);
        g.setColour(colour::capEdge);
        g.drawEllipse(c.x - capRadius, c.y - capRadius, capRadius * 2.0f, capRadius * 2.0f, 1.0f);
        const juce::Point<float> tip(c.x + std::sin(angle) * (capRadius - 2.0f), c.y - std::cos(angle) * (capRadius - 2.0f));
        const juce::Point<float> base(c.x + std::sin(angle) * capRadius * 0.4f, c.y - std::cos(angle) * capRadius * 0.4f);
        g.setColour(colour::pointer);
        g.drawLine({base, tip}, 2.0f);

        const auto box = valueArea().toFloat();
        drawWhiteBox(g, box, 6.0f);
        g.setColour(colour::text);
        g.setFont(uiFont(11.0f, true));
        fitText(g, shownText(), box, juce::Justification::centred, false);
        if (!used())
            g.endTransparencyLayer();
    }

    void resized() override
    {
        if (editor_ != nullptr)
            editor_->setBounds(valueArea());
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        pressedValue_ = valueArea().contains(e.getPosition());
        pressedTitle_ = hasUse() && titleArea().contains(e.getPosition());
        dragStart_ = position();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (pressedValue_ || pressedTitle_)
            return;
        const float scale = e.mods.isShiftDown() ? 0.1f : 1.0f;
        set(valueAt(juce::jlimit(0.0f, 1.0f, dragStart_ - static_cast<float>(e.getDistanceFromDragStartY()) / kDragPixels * scale)));
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (pressedTitle_ && e.mouseWasClicked() && titleArea().contains(e.getPosition()))
            toggleUse();
        else if (pressedValue_ && e.mouseWasClicked() && valueArea().contains(e.getPosition()))
            beginEdit();
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        // 名前の行のダブルクリックはチェックを 2 回押したことにする。値は戻さない
        if (hasUse() && titleArea().contains(e.getPosition()))
            return;
        if (!valueArea().contains(e.getPosition()))
            set(spec_.initial);
    }

    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        set(valueAt(juce::jlimit(0.0f, 1.0f, position() + ((wheel.deltaY + wheel.deltaX) > 0.0f ? 0.02f : -0.02f))));
    }

    void beginEdit()
    {
        editor_ = std::make_unique<juce::TextEditor>();
        addAndMakeVisible(*editor_);
        editor_->setBounds(valueArea());
        editor_->setJustification(juce::Justification::centred);
        editor_->setFont(uiFont(11.0f, true));
        editor_->setIndents(2, 2);
        editor_->setText(shownText(), false);
        editStart_ = editor_->getText();
        editor_->selectAll();
        editor_->addListener(this);
        editor_->grabKeyboardFocus();
    }

private:
    static constexpr int kTitleHeight = 16;
    static constexpr int kCheckSize = 11;
    static constexpr int kValueHeight = 22;
    static constexpr float kDragPixels = 160.0f;

    juce::Rectangle<int> dialArea() const
    {
        const int size = juce::jmin(getWidth(), getHeight() - kTitleHeight - kValueHeight - 8);
        return {(getWidth() - size) / 2, kTitleHeight + 3, size, size};
    }

    juce::Rectangle<int> valueArea() const { return {4, getHeight() - kValueHeight, getWidth() - 8, kValueHeight}; }

    float position() const
    {
        const float v = juce::jlimit(spec_.min, spec_.max, value());
        if (spec_.logarithmic)
            return std::log(v / spec_.min) / std::log(spec_.max / spec_.min);
        return (v - spec_.min) / (spec_.max - spec_.min);
    }

    float valueAt(float pos) const
    {
        if (spec_.logarithmic)
            return spec_.min * std::pow(spec_.max / spec_.min, pos);
        return spec_.min + (spec_.max - spec_.min) * pos;
    }

    void textEditorReturnKeyPressed(juce::TextEditor& t) override { finish(&t); }
    void textEditorEscapeKeyPressed(juce::TextEditor&) override { finish(nullptr); }
    void textEditorFocusLost(juce::TextEditor& t) override { finish(&t); }

    void finish(juce::TextEditor* source)
    {
        if (editor_ == nullptr)
            return;
        if (source != nullptr && source->getText() != editStart_)
            setFromText(source->getText());
        juce::Component::SafePointer<Knob> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr) {
                self->editor_.reset();
                self->repaint();
            }
        });
    }

    std::atomic<float>& target_;
    Spec spec_;
    float dragStart_ = 0.0f;
    bool pressedValue_ = false;
    bool pressedTitle_ = false;
    juce::String editStart_;
    std::unique_ptr<juce::TextEditor> editor_;
    juce::String help_;   // 説明文の 1 行目（仕様書 2.105）
};

} // namespace unleashing::ui
