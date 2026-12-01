// 画面の部品の試験。実際のマウスは動かさず、部品へ直接イベントを渡す（仕様書 13 章）。音声機器は開かない。
#include "../work_temp.h"
#include <JuceHeader.h>

#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <typeinfo>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include "../../src/app/AppFiles.h"
#include "../../src/app/PcCapture.h"
#include "../../src/app/ui/DemoModel.h"
#include "../../src/app/ui/MainComponent.h"
#include "../../src/app/ui/SnapshotStates.h"

using namespace unleashing;
using namespace unleashing::ui;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("  %s %s %s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.c_str());
    (ok ? g_pass : g_fail) += 1;
}

std::string num(double v, const char* f = "%.3f")
{
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

juce::MouseEvent event(juce::Component& c, juce::Point<int> at, juce::Point<int> down, juce::ModifierKeys mods = {}, int clicks = 1, bool dragged = false)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at.toFloat(), mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, down.toFloat(), now, clicks, dragged);
}

void click(juce::Component& c, juce::Point<int> at)
{
    c.mouseDown(event(c, at, at));
    c.mouseUp(event(c, at, at));
}

void drag(juce::Component& c, juce::Point<int> from, juce::Point<int> to, juce::ModifierKeys mods = {})
{
    c.mouseDown(event(c, from, from, mods));
    c.mouseDrag(event(c, to, from, mods, 1, true));
    c.mouseUp(event(c, to, from, mods, 1, true));
}

void testNumbers()
{
    std::puts("数字");
    check(formatDb(-3.0f) == juce::String::fromUTF8("−3.0"), "見本と同じマイナスで出す", formatDb(-3.0f).toStdString());
    check(formatDb(0.0f, true) == "0.0 dB", "0 dB の表示");
    check(formatDb(kMinusInfinityDb) == juce::String::fromUTF8("−∞"), "無音の表示");
    float db = 0.0f;
    check(parseDb("-6", db) && db == -6.0f, "半角のマイナスを読む");
    check(parseDb(juce::String::fromUTF8("−3.5 dB"), db) && db == -3.5f, "全角のマイナスと単位を読む");
    check(parseDb("+20", db) && db == 6.0f, "上限で止める");
    check(parseDb("-inf", db) && db == kMinusInfinityDb, "無音を打ち込める");
    check(!parseDb("abc", db), "読めない文字は受け付けない");
    bool roundTrip = true;
    for (const float value : {6.0f, 3.0f, 0.0f, -3.0f, -12.0f, -24.0f, -36.0f, -48.0f})
        for (const Taper* taper : {&faderTaper(), &sliderTaper()})
            roundTrip = roundTrip && std::abs(taper->dbOf(taper->posOf(value)) - value) < 0.01f;
    check(roundTrip, "位置と dB を行き来しても変わらない");
    check(std::abs(faderTaper().posOf(0.0f) - 113.625f / 156.0f) < 0.001f, "0 dB は目盛りの 0 の位置");
    check(std::abs(faderTaper().posOf(-48.0f) - 6.75f / 156.0f) < 0.001f, "−48 dB は目盛りの −48 の位置");
    check(gainToDb(0.0f) == kMinusInfinityDb && dbToGain(kMinusInfinityDb) == 0.0f, "−∞ は音量 0");
}

void testControls()
{
    std::puts("音量の部品（仕様書 10.3）");
    std::atomic<float> target{1.0f};
    VFader fader(target);
    fader.setBounds(0, 0, 28, 156);
    int changes = 0;
    fader.onChange = [&] { ++changes; };

    const auto middle = juce::Point<int>(14, 78);
    drag(fader, middle, middle.translated(0, 36));
    const float dropped = gainToDb(target.load());
    check(std::abs(dropped - (-12.0f)) < 0.5f, "下へドラッグすると下がる", num(dropped, "%.2f dB"));
    check(changes > 0, "変わったら知らせる（保存の合図）");

    target.store(1.0f);
    drag(fader, middle, middle.translated(0, 36), juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
    const float fine = gainToDb(target.load());
    check(fine < 0.0f && fine > -2.0f, "Shift を押すと細かく動く", num(fine, "%.2f dB"));

    fader.mouseDoubleClick(event(fader, middle, middle, {}, 2));
    check(std::abs(target.load() - 1.0f) < 1e-5f, "ダブルクリックで 0 dB に戻る");

    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 0.2f;
    fader.mouseWheelMove(event(fader, middle, middle), wheel);
    check(std::abs(gainToDb(target.load()) - 0.5f) < 0.01f, "ホイールで 0.5 dB 上がる", num(gainToDb(target.load())));
    wheel.deltaY = -0.2f;
    fader.mouseWheelMove(event(fader, middle, middle), wheel);
    fader.mouseWheelMove(event(fader, middle, middle), wheel);
    check(std::abs(gainToDb(target.load()) + 0.5f) < 0.01f, "ホイールで 0.5 dB ずつ下がる", num(gainToDb(target.load())));

    // 0.30 の検査：触っただけで値を変えない
    {
        const juce::ModifierKeys shift(juce::ModifierKeys::shiftModifier);
        target.store(dbToGain(-54.0f));
        int before = changes;
        fader.mouseDown(event(fader, middle, middle));
        fader.mouseDrag(event(fader, middle.translated(3, 0), middle, {}, 1, true));
        fader.mouseUp(event(fader, middle.translated(3, 0), middle, {}, 1, true));
        check(target.load() == dbToGain(-54.0f) && changes == before, "−48 dB より下でも、動かさなければ値を変えない", num(gainToDb(target.load())));
        drag(fader, middle, middle.translated(0, 1));
        check(gainToDb(target.load()) < -54.0f, "−48 dB より下で下げると下がる（上がらない）", num(gainToDb(target.load())));
        drag(fader, middle, middle.translated(0, -1));
        check(gainToDb(target.load()) > -60.0f, "−48 dB より下で上げると上がる", num(gainToDb(target.load())));

        // 計算の丸めで「＊」が付かない
        for (const float db : {3.0f, -2.7f, 5.3f}) {
            const float gain = dbToGain(db);
            target.store(gain);
            fader.mouseDown(event(fader, middle, middle));
            fader.mouseDrag(event(fader, middle.translated(2, 0), middle, {}, 1, true));
            const bool same = target.load() == gain;
            fader.mouseDrag(event(fader, middle.translated(0, 20), middle, {}, 1, true));
            const bool moved = target.load() != gain;
            fader.mouseDrag(event(fader, middle, middle, {}, 1, true));
            check(same && moved && target.load() == gain, "動かさなければ値は 1 ビットも変わらない。元の場所へ戻せば元の値", num(db));
            fader.mouseUp(event(fader, middle, middle, {}, 1, true));
        }

        // 動かしている途中で Shift を押しても飛ばない
        target.store(dbToGain(-12.0f));
        fader.mouseDown(event(fader, middle, middle));
        fader.mouseDrag(event(fader, middle.translated(0, -40), middle, {}, 1, true));
        const float dragged = gainToDb(target.load());
        fader.mouseDrag(event(fader, middle.translated(0, -41), middle, shift, 1, true));
        check(std::abs(gainToDb(target.load()) - dragged) < 0.5f, "動かしている途中で Shift を押しても値が飛ばない", num(gainToDb(target.load())));
        fader.mouseDrag(event(fader, middle.translated(0, -51), middle, shift, 1, true));
        const float fineMoved = gainToDb(target.load());
        check(fineMoved > dragged && fineMoved < dragged + 1.0f, "Shift を押した後は細かく動く", num(fineMoved));
        fader.mouseDrag(event(fader, middle.translated(0, -52), middle, {}, 1, true));
        check(std::abs(gainToDb(target.load()) - fineMoved) < 0.5f, "Shift を離しても値が飛ばない", num(gainToDb(target.load())));
        fader.mouseUp(event(fader, middle, middle, {}, 1, true));

        // ホイール
        target.store(0.0f);
        wheel.deltaY = -0.2f;
        fader.mouseWheelMove(event(fader, middle, middle), wheel);
        check(target.load() == 0.0f, "−∞ でホイールを下げても上がらない", num(gainToDb(target.load())));
        wheel.deltaY = 0.2f;
        fader.mouseWheelMove(event(fader, middle, middle), wheel);
        check(std::abs(gainToDb(target.load()) + 59.5f) < 0.01f, "−∞ からホイールを上げると −59.5 dB", num(gainToDb(target.load())));
        wheel.deltaY = -0.2f;
        fader.mouseWheelMove(event(fader, middle, middle), wheel);
        fader.mouseWheelMove(event(fader, middle, middle), wheel);
        check(target.load() == 0.0f, "−60 dB より下へは −∞ へ", num(gainToDb(target.load())));
        target.store(dbToGain(-70.0f));
        wheel.deltaY = 0.2f;
        fader.mouseWheelMove(event(fader, middle, middle), wheel);
        check(std::abs(gainToDb(target.load()) + 69.5f) < 0.01f, "−70 dB からホイールを上げると上がる", num(gainToDb(target.load())));
        target.store(1.0f);
    }

    drag(fader, middle, middle.translated(0, -400));
    check(std::abs(gainToDb(target.load()) - 6.0f) < 0.01f, "上は +6 dB で止まる", num(gainToDb(target.load())));
    drag(fader, middle, middle.translated(0, 400));
    check(target.load() == 0.0f, "一番下で無音になる");

    std::atomic<float> phones{dbToGain(-6.0f)};
    HSlider slider(phones, -6.0f);
    slider.setBounds(0, 0, 80, 16);
    drag(slider, {40, 8}, {60, 8});
    check(gainToDb(phones.load()) > -6.0f, "横のつまみは右で上がる", num(gainToDb(phones.load()), "%.2f dB"));
    slider.mouseDoubleClick(event(slider, {40, 8}, {40, 8}, {}, 2));
    check(std::abs(gainToDb(phones.load()) + 6.0f) < 0.01f, "ヘッドホン全体の初期値は −6 dB");

    std::atomic<float> send{dbToGain(-12.0f)};
    SendBar thin(send);
    thin.setBounds(0, 0, 112, SendBar::kHeight);
    check(SendBar::kHeight >= 18, "センドへ送るバーは触りやすい太さ（仕様書 2.47）");
    drag(thin, {50, 2}, {80, 2});   // 溝の上の端を持っても動く
    check(gainToDb(send.load()) > -12.0f, "センドのつまみは右で上がる", num(gainToDb(send.load()), "%.2f dB"));
    thin.mouseDoubleClick(event(thin, {50, 5}, {50, 5}, {}, 2));
    check(send.load() == 0.0f, "センドのつまみの初期値は −∞");

    std::atomic<float> panValue{-1.0f};
    PanSlider pan(panValue, -1.0f);
    pan.setBounds(0, 0, 112, 10);
    check(pan.text() == ja("左"), "左端の表示", pan.text().toStdString());
    drag(pan, {5, 5}, {61, 5});
    check(panValue.load() == 0.0f && pan.text() == ja("中央"), "真ん中に吸い付く", num(panValue.load()));
    pan.set(0.4f);
    check(pan.text() == ja("右 40"), "途中の表示", pan.text().toStdString());
    pan.set(5.0f);
    check(panValue.load() == 1.0f && pan.text() == ja("右"), "右端で止まる");
    pan.mouseDoubleClick(event(pan, {5, 5}, {5, 5}, {}, 2));
    check(panValue.load() == -1.0f, "ダブルクリックで初期値に戻る");

    // 数字を打ち込む
    target.store(1.0f);
    ValueBox box(fader, ValueBox::Style::Boxed);
    box.setBounds(0, 0, 180, 26);
    box.beginEdit();
    if (auto* editor = dynamic_cast<juce::TextEditor*>(box.getChildComponent(0))) {
        editor->setText("-7.5", false);
        editor->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);   // Return の知らせは後から届く
    check(std::abs(gainToDb(target.load()) + 7.5f) < 0.01f, "数字を打ち込むと反映する", num(gainToDb(target.load())));
}

void testMeters()
{
    std::puts("メーター（仕様書 10.4）");
    MeterBallistics m;
    m.update(1.0f / 2.0f, 1.0f / 30.0f);
    check(std::abs(m.levelDb() - gainToDb(0.5f)) < 0.01f, "上がるときは即座", num(m.levelDb()));
    const float before = m.levelDb();
    for (int i = 0; i < 30; ++i)
        m.update(0.0f, 1.0f / 30.0f);
    check(std::abs((before - m.levelDb()) - 20.0f) < 0.1f, "下がるときは 20 dB/秒", num(before - m.levelDb()));
    check(!m.clipping(), "0 dBFS 未満では赤くしない");
    m.update(1.2f, 1.0f / 30.0f);
    check(m.clipping(), "0 dBFS 以上で赤くする");
    for (int i = 0; i < 59; ++i)
        m.update(0.0f, 1.0f / 30.0f);
    check(m.clipping(), "2 秒の間は赤を残す");
    for (int i = 0; i < 2; ++i)
        m.update(0.0f, 1.0f / 30.0f);
    check(!m.clipping(), "2 秒で消える");
}

// 行の操作を覚える窓口
class RecordingModel final : public DemoModel {
public:
    RecordingModel() : DemoModel(false) {}

    std::vector<SlotView> slots(Column col) override
    {
        if (col == Column::Oke && !okeRows.empty())
            return okeRows;
        if (col == Column::Oke && okeEmpty)
            return {};
        return DemoModel::slots(col);
    }
    void toggleSlot(Column, int i) override { log.add("toggle " + juce::String(i)); }
    void removeSlot(Column, int i) override { log.add("remove " + juce::String(i)); }
    void moveSlot(Column, int from, int to) override { log.add("move " + juce::String(from) + " " + juce::String(to)); }
    // 内蔵フィルタも数えた行の並べ替え（仕様書 2.19）
    void moveRow(Column, int from, int to) override { log.add("row " + juce::String(from) + " " + juce::String(to)); }
    void openSlot(Column, int i) override { log.add("open " + juce::String(i)); }
    void resumeSlot(Column, int i) override { log.add("resume " + juce::String(i)); }
    void changed() override { ++changedCount; }
    void selectHeadphoneOutput(int i) override { log.add("phones " + juce::String(i)); }
    std::vector<juce::PluginDescription> plugins() override
    {
        std::vector<juce::PluginDescription> out;
        for (const char* name : {"Stream Expander", "Stream De-Esser", "Awakening"}) {
            juce::PluginDescription d;
            d.name = name;
            d.manufacturerName = "Yuruico";
            out.push_back(d);
        }
        if (extraPlugin.isNotEmpty()) {
            juce::PluginDescription d;
            d.name = extraPlugin;
            out.push_back(d);
        }
        // 本物と同じく名前の順で返す
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name.compareIgnoreCase(b.name) < 0; });
        return out;
    }
    void addPlugin(Column, const juce::PluginDescription& d) override { log.add("add " + d.name); }
    bool slotKeyNeedsReload(Column, int, int) override { return keyNeedsReload; }
    juce::String selectSlotKey(Column, int row, int choice) override
    {
        log.add("key " + juce::String(row) + " " + juce::String(choice));
        return keyError;
    }
    bool keyNeedsReload = false;
    juce::String keyError;

    juce::String extraPlugin;
    bool okeEmpty = false;
    std::vector<SlotView> okeRows;
    juce::StringArray log;
    int changedCount = 0;
};

template <class T>
void findAll(juce::Component& c, std::vector<T*>& out)
{
    for (auto* child : c.getChildren()) {
        if (auto* found = dynamic_cast<T*>(child))
            out.push_back(found);
        findAll(*child, out);
    }
}

template <class T>
T* findFirst(juce::Component& c)
{
    std::vector<T*> all;
    findAll(c, all);
    return all.empty() ? nullptr : all.front();
}

void testMain()
{
    std::puts("画面全体");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    check(main.getHeight() == 734, "高さは 734 で固定", std::to_string(main.getHeight()));
    // 見本のふだんの形。声 1 本・センド 2 本・＋ センド・マスター・モニター
    check(main.getWidth() == 984, "幅は見本と同じ 984（2.98 で PC の音と配信の音を 128 の 2 本にして 8 広くなった）", std::to_string(main.getWidth()));

    auto& voice = main.voiceStrip(0);
    auto& list = voice.slots();
    check(list.rowCount() == 4, "見本と同じ 4 行", std::to_string(list.rowCount()));

    // 行の操作
    std::vector<SlotRow*> rows;
    findAll(list, rows);
    check(rows.size() == 4, "行の部品がある");
    if (rows.size() == 4) {
        auto& row = *rows[1];
        click(row, {12, 12});
        // × は外す前に確かめる（最終チェック 1 回目の G5・仕様書 2.148）。「いいえ」なら外さない
        click(row, {row.getWidth() - 10, 12});
        {
            const auto vstName = model.slots(Column::Voice)[1].name;
            auto* ask = dynamic_cast<ChoicePanel*>(main.overlay());
            check(ask != nullptr && !model.log.contains("remove 1") && ask->title() == ja("「") + vstName + ja("」を外しますか？") && ask->text() == ja("中の設定も消えます。元に戻せません。")
                      && ask->buttonText(MainComponent::kRemoveYes) == ja("はい") && ask->buttonText(MainComponent::kRemoveNo) == ja("いいえ"),
                  "VST の × は外す前に「はい／いいえ」で確かめる", model.log.joinIntoString(",").toStdString() + (ask != nullptr ? " / " + ask->title().toStdString() : std::string(" / no ask")));
            if (ask != nullptr)
                ask->onChoice(MainComponent::kRemoveNo);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(!model.log.contains("remove 1") && main.overlay() == nullptr, "「いいえ」なら外さない");
            click(row, {row.getWidth() - 10, 12});
            if (auto* again = dynamic_cast<ChoicePanel*>(main.overlay()))
                again->onChoice(MainComponent::kRemoveYes);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        }
        click(row, {60, 12});
        check(model.log.joinIntoString(",") == "toggle 1,remove 1,open 1", "丸で ON/OFF・× で外す（「はい」の後）・名前で窓を開く", model.log.joinIntoString(",").toStdString());
        model.log.clear();
        rows[0]->mouseDown(event(*rows[0], {60, 12}, {60, 12}));
        rows[0]->mouseDrag(event(*rows[0], {60, 12 + 56}, {60, 12}, {}, 1, true));
        rows[0]->mouseUp(event(*rows[0], {60, 12 + 56}, {60, 12}, {}, 1, true));
        // 内蔵フィルタが一番上の行なので、1 本目の VST は 1 行目（仕様書 2.19）
        check(model.log.joinIntoString(",") == "row 1 3", "ドラッグで順番を変える", model.log.joinIntoString(",").toStdString());

        // 内蔵フィルタは VST の欄の中の 1 行（仕様書 2.19）
        auto& fx = voice.fx();
        check(fx.isVisible() && fx.getParentComponent() != &voice, "内蔵フィルタの行は VST の欄の中にある");
        check(fx.getBottom() <= rows[0]->getY() && fx.getHeight() == StripFxRow::kHeight, "最初は一番上", std::to_string(fx.getY()) + " " + std::to_string(rows[0]->getY()));
        check(fx.power().isVisible() && fx.settings().isVisible() && fx.power().getRight() <= fx.settings().getX() && fx.settings().getRight() <= fx.getWidth(), "ON/OFF と「設定」が行の中に収まる");
        model.log.clear();
        fx.mouseDown(event(fx, {20, 10}, {20, 10}));
        fx.mouseDrag(event(fx, {20, 10 + 60}, {20, 10}, {}, 1, true));
        fx.mouseUp(event(fx, {20, 10 + 60}, {20, 10}, {}, 1, true));
        check(model.log.joinIntoString(",") == "row 0 2", "内蔵フィルタをドラッグで VST の間へ動かす", model.log.joinIntoString(",").toStdString());
        check(fx.getY() < rows[0]->getY(), "離したら元の場所に戻して、本体の答えを待つ");
        model.demoFilterAt[static_cast<size_t>(Column::Voice)] = 2;
        list.refresh();
        check(rows[1]->getBottom() <= fx.getY() && fx.getBottom() <= rows[2]->getY(), "本体の位置に合わせて VST の間に出す", std::to_string(fx.getY()));
        model.log.clear();
        rows[3]->mouseDown(event(*rows[3], {60, 12}, {60, 12}));
        rows[3]->mouseDrag(event(*rows[3], {60, 12 - 200}, {60, 12}, {}, 1, true));
        rows[3]->mouseUp(event(*rows[3], {60, 12 - 200}, {60, 12}, {}, 1, true));
        check(model.log.joinIntoString(",") == "row 4 0", "内蔵フィルタより下の VST は 1 つずれた番号で動かす", model.log.joinIntoString(",").toStdString());
        model.demoFilterAt[static_cast<size_t>(Column::Voice)] = 0;
        list.refresh();
        check(fx.getBottom() <= rows[0]->getY(), "一番上に戻せる");
        model.log.clear();

        // サイドチェイン（仕様書 9.5）
        check(rows[0]->keyBox() == nullptr, "入力のない VST には SC の欄を出さない");
        check(rows[3]->keyBox() != nullptr && rows[3]->getHeight() == SlotRow::kTallHeight, "入力のある VST にだけ SC の欄を出す");
        if (auto* key = rows[3]->keyBox()) {
            model.log.clear();
            check(key->text() == ja("なし"), "選んでいる音を出す", key->text().toStdString());
            check(key->items != nullptr && key->items().size() >= 3, "選べる音の一覧がある");
            key->onSelect(2);
            check(model.log.joinIntoString(",") == "key 3 2", "選ぶと本体へ伝わる", model.log.joinIntoString(",").toStdString());
            check(main.overlay() == nullptr, "読み込み直しが要らなければ窓を出さない");
            model.keyError = ja("使えません");
            key->onSelect(1);
            check(dynamic_cast<ChoicePanel*>(main.overlay()) != nullptr, "失敗したら知らせる");
            model.keyError.clear();
            if (auto* notice = dynamic_cast<ChoicePanel*>(main.overlay()))
                notice->onChoice(0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            model.keyNeedsReload = true;
            model.log.clear();
            key->onSelect(2);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(dynamic_cast<BusyPanel*>(main.overlay()) != nullptr && model.log.isEmpty(), "読み込み直すときは窓を出してから");
            juce::MessageManager::getInstance()->runDispatchLoopUntil(160);
            check(model.log.joinIntoString(",") == "key 3 2" && main.overlay() == nullptr, "窓が閉じて伝わる", model.log.joinIntoString(",").toStdString());
            model.keyNeedsReload = false;
        }
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);

    // 状態ごとの行
    SlotView failed, off, notLoaded, isolated, blocked, mono;
    failed.name = "A";
    failed.state = SlotView::State::Failed;
    failed.message = ja("読み込めませんでした");
    off.name = "B";
    off.state = SlotView::State::Off;
    notLoaded.name = "C";
    notLoaded.state = SlotView::State::NotLoaded;
    isolated.name = "D";
    isolated.state = SlotView::State::Isolated;
    isolated.message = ja("音の異常で止めました");
    blocked.name = "E";
    blocked.state = SlotView::State::RateBlocked;
    blocked.message = ja("このレートでは使えません");
    mono.name = "F";
    mono.mono = true;
    model.okeRows = {failed, off, notLoaded, isolated, blocked, mono, failed, off, notLoaded};
    auto& oke = main.master().okeSlots();
    oke.refresh();
    check(oke.rowCount() == 9, "行が増えても一覧の中で並ぶ（仕様書 9.1）", std::to_string(oke.rowCount()));
    rows.clear();
    findAll(oke, rows);
    if (rows.size() == 9) {
        model.log.clear();
        click(*rows[3], {rows[3]->getWidth() - 30, 12});
        check(model.log.joinIntoString(",") == "resume 3", "「再開」を押せる", model.log.joinIntoString(",").toStdString());
        check(rows[0]->getHeight() == SlotRow::kTallHeight && rows[1]->getHeight() == SlotRow::kTopHeight, "理由のある行は 2 段になる");
        check(rows[0]->getTooltip().contains("A") && rows[0]->getTooltip().contains(ja("読み込めませんでした")), "カーソルで全部の名前と理由を読める");
    }
    const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
    check(image.isValid(), "どの状態の行でも描ける");
    model.okeRows.clear();
    oke.refresh();

    // 配信ミュート
    auto& p = model.params();
    p.voiceMute.store(false);
    click(voice.mute(), voice.mute().getLocalBounds().getCentre());
    check(p.voiceMute.load(), "配信ミュートのボタンで切り替わる");
    click(voice.mute(), voice.mute().getLocalBounds().getCentre());
    check(!p.voiceMute.load(), "もう一度押すと戻る");

    // マイクのミュートを 3 つに分ける（仕様書 2.115）
    {
        auto& m = voice.mute();
        const auto at = [&](VoiceMuteSide side) { return side == VoiceMuteSide::Both ? m.bigArea().getCentre() : m.smallArea(side == VoiceMuteSide::Other).getCentre(); };
        const auto mutes = [&] { return std::to_string(p.voiceMutes[0].load()) + "/" + std::to_string(p.voiceMutesOther[0].load()); };
        const auto tag = [&] {
            main.infoBar().update();
            return main.infoBar().muteKindForTest();
        };
        check(m.getHeight() == 42 && m.bigArea().getHeight() == 23 && m.smallArea(false).getHeight() == 17 && m.smallArea(false).getRight() < m.smallArea(true).getX(),
              "今のミュートと同じ高さの中に、上の大きいボタンと下の左右 2 つ");
        p.extraActive.store(false);
        m.sync();
        click(m, at(VoiceMuteSide::Stream));
        click(m, at(VoiceMuteSide::Other));
        check(!p.voiceMutes[0].load() && !p.voiceMutesOther[0].load(), "OBS 以外の出力がないときは下の 2 つは押しても効かない", mutes());
        check(m.tooltipFor(VoiceMuteSide::Stream).contains(ja("OBS 以外の出力がない")), "触れると理由が出る");
        p.extraActive.store(true);
        p.extraVoiceOnly.store(false);
        m.sync();
        click(m, at(VoiceMuteSide::Other));
        check(!p.voiceMutesOther[0].load() && m.tooltipFor(VoiceMuteSide::Other).contains(ja("「配信の音」")), "OBS 以外の出力が「配信の音」のときも押せない（理由が出る）");
        click(m, at(VoiceMuteSide::Both));
        check(p.voiceMutes[0].load() && p.voiceMutesOther[0].load() && tag() == 1, "上の「ミュート」は両方をミュートして、札は「ミュート中」", mutes());
        click(m, at(VoiceMuteSide::Both));
        check(!p.voiceMutes[0].load() && !p.voiceMutesOther[0].load() && tag() == 0, "もう一度で両方戻る");
        p.extraVoiceOnly.store(true);
        m.sync();
        click(m, at(VoiceMuteSide::Stream));
        check(p.voiceMutes[0].load() && !p.voiceMutesOther[0].load() && tag() == 2, "「配信だけ」は配信の側だけ。札は「配信だけミュート中」", mutes());
        check(InfoBar::muteTagText(2) == ja("配信だけミュート中") && InfoBar::muteTagText(3) == ja("配信以外をミュート中"), "札の言葉");
        check(!voiceMuteState(p, 0).both, "片方だけのときは、喋っているときの知らせの相手にしない（どこかへ出ている）");
        click(m, at(VoiceMuteSide::Other));
        check(p.voiceMutes[0].load() && p.voiceMutesOther[0].load() && tag() == 1 && voiceMuteState(p, 0).both, "下の 2 つとも押すと両方（上も赤）", mutes());
        click(m, at(VoiceMuteSide::Both));
        check(!p.voiceMutes[0].load() && !p.voiceMutesOther[0].load(), "両方のとき上を押すと両方戻る", mutes());
        click(m, at(VoiceMuteSide::Other));
        check(!p.voiceMutes[0].load() && p.voiceMutesOther[0].load() && tag() == 3, "「配信以外」は配信以外の側だけ。札は「配信以外をミュート中」", mutes());
        click(m, at(VoiceMuteSide::Both));
        check(p.voiceMutes[0].load() && p.voiceMutesOther[0].load(), "片方だけのとき上を押すと両方ミュート", mutes());
        main.refreshNow(0.0f);
        const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        check(image.isValid(), "3 つのミュートを描ける");
        check(m.tooltipFor(VoiceMuteSide::Both).contains(ja("配信にも配信以外")), "上のボタンの説明文");
        click(m, at(VoiceMuteSide::Both));
        // キーと同じ動き（左右別なら両方の列を揃える）
        p.voiceSplit.store(true);
        p.voiceMutes[1].store(true);
        pressVoiceMuteAll(p, VoiceMuteSide::Stream);
        check(p.voiceMutes[0].load() && p.voiceMutes[1].load() && !p.voiceMutesOther[0].load() && !p.voiceMutesOther[1].load(), "キーの「配信だけ」は左右別なら 2 本ともの配信の側を揃える", mutes());
        pressVoiceMuteAll(p, VoiceMuteSide::Stream);
        check(!p.voiceMutes[0].load() && !p.voiceMutes[1].load(), "もう一度で 2 本とも戻る");
        p.extraVoiceOnly.store(false);
        check(!pressVoiceMuteAll(p, VoiceMuteSide::Other) && !p.voiceMutesOther[0].load(), "分けて使えないときは下のキーは効かない");
        check(pressVoiceMuteAll(p, VoiceMuteSide::Both) && p.voiceMutes[0].load() && p.voiceMutesOther[0].load() && p.voiceMutes[1].load(), "上のキーはいつでも効く（両方）");
        pressVoiceMuteAll(p, VoiceMuteSide::Both);
        p.voiceSplit.store(false);
        p.voiceMutes[1].store(false);
        p.voiceMutesOther[1].store(false);
        p.extraActive.store(false);
        m.sync();
    }
    click(main.master().okeMute(), main.master().okeMute().getLocalBounds().getCentre());
    check(p.okeMute.load(), "PC の音の配信ミュートも切り替わる");
    p.okeMute.store(false);

    // センドのミュート（仕様書 5.6）
    {
        auto& strip = main.sendStrip(0);
        auto& mute = strip.mute();
        check(mute.isVisible() && main.sendStrip(1).mute().isVisible(), "センドのトラックにミュートがある");
        check(mute.getHeight() == voice.mute().getHeight() && mute.getBottom() == voice.mute().getBottom(), "声の配信ミュートと高さが揃う");
        click(mute, mute.getLocalBounds().getCentre());
        check(p.sendMutes[0].load() && !p.sendMutes[1].load(), "押したセンドだけがミュートになる");
        check(!p.voiceMute.load() && !p.okeMute.load(), "ほかのミュートは変わらない");
        main.refreshNow(0.0f);
        const auto muted = main.createComponentSnapshot(mute.getBoundsInParent().translated(strip.getScreenX() - main.getScreenX(), 0), true, 1.0f);
        check(muted.isValid(), "ミュート中の形を描ける");
        click(mute, mute.getLocalBounds().getCentre());
        check(!p.sendMutes[0].load(), "もう一度押すと戻る");

        std::vector<FoldButton*> folds;
        findAll(strip, folds);
        if (!folds.empty()) {
            click(*folds.front(), {9, 9});
            // 畳んでも小さなミュートを出す。押せば効く（2.23）
            check(strip.folded() && mute.isVisible() && mute.getWidth() < 50 && mute.getBottom() <= strip.getHeight(), "畳むと小さなミュートが下に出る", std::to_string(mute.getWidth()));
            click(mute, mute.getLocalBounds().getCentre());
            check(p.sendMutes[0].load(), "畳んだまま小さなミュートを押せる");
            click(mute, mute.getLocalBounds().getCentre());
            check(!p.sendMutes[0].load(), "もう一度押すと戻る（畳んだまま）");
            p.sendMutes[0].store(true);
            main.refreshNow(0.0f);
            check(p.sendMutes[0].load(), "畳んでいてもミュートは効いたまま");
            p.sendMutes[0].store(false);
            click(*folds.front(), {9, 9});
            check(mute.isVisible(), "戻すと出る");
        }
    }

    // マスターのリミッター（仕様書 5.8）
    {
        auto& sw = main.master().limiter();
        check(sw.isVisible() && p.limiterOn.load(), "リミッターのスイッチがあって、最初は ON");
        check(sw.getY() >= main.master().masterSlots().getBottom(), "配信の音の VST の行の下に置く");
        check(main.master().okeSlots().getRight() <= main.master().masterSlots().getX() && main.master().eq().getY() == sw.getY(), "左が PC の音で右が配信の音。内蔵 EQ と同じ高さ（仕様書 2.98）");
        check(main.master().okeSlots().getHeight() >= 28 && main.master().masterSlots().getHeight() >= 28, "どちらの VST の行も残る");
        click(sw, {5, 5});
        check(!p.limiterOn.load(), "OFF にできる");
        click(sw, {sw.getWidth() - 5, 5});
        check(p.limiterOn.load(), "ON に戻せる");
    }

    // 別の出力（仕様書 8.4）
    {
        auto& box = main.monitor().extraOutput();
        check(box.isVisible() && box.shownName().isEmpty(), "OBS の箱があって、最初は別の出力なし");
        check(box.getY() > main.monitor().recorder().getBottom() && box.getBottom() <= main.monitor().getHeight() - 20 && box.getWidth() == main.monitor().recorder().getWidth(),
              "箱はモニターのいちばん下で、幅いっぱい（仕様書 2.98）", std::to_string(box.getY()) + " " + std::to_string(box.getWidth()));
        const auto menu = box.buildMenu();
        int items = 0;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            if (it.getItem().itemID != 0)
                ++items;
        check(items == 7, "出力先 3 つ・Windows のマイク 2 つ・送る音 2 つを選べる（仕様書 2.71・2.86）", std::to_string(items));
        // Windows のマイクとして送る（仕様書 8.5）。選ぶと確かめの窓を出し、すぐにはつながない
        box.choose(OutputBox::kFirstMic + 1);
        main.refreshNow(0.0f);
        auto* caution = dynamic_cast<ChoicePanel*>(main.overlay());
        check(caution != nullptr && model.micSelected < 0, "マイクを選ぶと注意文を出し、まだつながない");
        if (caution != nullptr && caution->onChoice)
            caution->onChoice(1);   // つなぐ
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        auto* lowRate = dynamic_cast<ChoicePanel*>(main.overlay());
        check(lowRate != nullptr && lowRate != caution && model.micSelected < 0, "16 kHz の録音デバイスは、つなぐ前に警告を出す");
        if (lowRate != nullptr && lowRate->onChoice)
            lowRate->onChoice(1);   // このままつなぐ
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micSelected == 1 && model.micAttached == 1, "警告のあとに「このままつなぐ」でつなぐ", std::to_string(model.micSelected));
        box.choose(OutputBox::kFirstMic + 0);
        main.refreshNow(0.0f);
        caution = dynamic_cast<ChoicePanel*>(main.overlay());
        if (caution != nullptr && caution->onChoice)
            caution->onChoice(1);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micSelected == 0, "48 kHz の録音デバイスは警告なしでつなぐ", std::to_string(model.micSelected));
        box.choose(OutputBox::kDetachMic);
        main.refreshNow(0.0f);
        auto* detach = dynamic_cast<ChoicePanel*>(main.overlay());
        if (detach != nullptr && detach->onChoice)
            detach->onChoice(1);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micAttached < 0, "「このデバイスから外す」は確かめてから外す");
        main.refreshNow(0.0f);
        box.choose(OutputBox::kFirstOutput + 1);
        main.refreshNow(0.0f);
        check(box.shownName() == "CABLE Input" && p.extraActive.load(), "出力先を選ぶと箱に名前が出る", box.shownName().toStdString());
        check(box.getTooltip().contains("CABLE Input"), "カーソルで全部の名前を読める");
        box.choose(OutputBox::kSendVoice);
        check(p.extraVoiceOnly.load() && box.getTooltip().contains(ja("（声だけ）")), "声だけを選べる");
        {
            // 送る音は 2 つ（「声と入力の列」は仕様書 2.86 でやめた）で、今の選択に印が付く
            auto menu = box.buildMenu();
            juce::StringArray names;
            int ticked = -1;
            for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
                const auto& item = it.getItem();
                if (item.itemID == OutputBox::kSendMaster || item.itemID == OutputBox::kSendVoice) {
                    names.add(item.text);
                    if (item.isTicked)
                        ticked = item.itemID;
                }
            }
            check(names.joinIntoString("/") == ja("配信の音/声だけ") && ticked == OutputBox::kSendVoice, "送る音は 2 つで今の選択に印（2.86）", names.joinIntoString("/").toStdString());
            bool oldItem = false;
            for (juce::PopupMenu::MenuItemIterator it(menu, true); it.next();)
                oldItem = oldItem || it.getItem().text.contains(ja("声と入力のトラック"));
            check(!oldItem, "メニューに「声と入力のトラック」がない（2.86）");
        }
        box.choose(OutputBox::kSendMaster);
        check(!p.extraVoiceOnly.load(), "配信の音に戻せる");
        model.extraProblemText = ja("見つかりません");
        box.update();
        check(box.shownProblem() == ja("見つかりません") && box.getTooltip().contains(ja("見つかりません")), "出力先の異常を箱で読める");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "異常の形を描ける");
        model.extraProblemText.clear();
        box.choose(OutputBox::kFirstOutput);
        check(box.shownName().isEmpty() && !p.extraActive.load(), "「なし」で止める");
    }

    // ジュークボックス（仕様書 5.7）
    {
        const int before = main.getWidth();
        const auto jukeboxCount = [&] {
            int count = 0;
            for (const auto& s : model.sends())
                count += s.kind == SlotJukebox ? 1 : 0;
            return count;
        };
        check(jukeboxCount() == 0, "最初はジュークボックスがない");
        main.addSlot(SlotJukebox);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotJukebox)
                slot = s.index;
        check(slot >= 0 && main.getWidth() == before + kStripWidth + 8, "足すとトラックが増える", std::to_string(main.getWidth()));
        auto& strip = main.jukeboxStrip(slot);
        check(strip.isVisible() && !main.sendStrip(slot).isVisible() && !main.padStrip(slot).isVisible(), "ジュークボックスのトラックだけが出る");
        check(strip.name() == "BGM", "名前は「BGM」で番号を付けない（仕様書 2.48）", strip.name().toStdString());
        main.addSlot(SlotJukebox);
        check(jukeboxCount() == 1, "2 本目は足せない");
        check(!strip.slots().isVisible(), "VST の欄はない");
        check(strip.eq().isVisible() && p.bgmEqOn.load(), "内蔵 EQ があって最初は ON");
        check(!p.bgmAuto.load() && !p.bgmOneLoop.load() && p.bgmFadeIn.load() == 2.0f && p.bgmFadeOut.load() == 2.0f && p.bgmCrossfade.load(),
              "最初は順に・常に・フェード 2 秒ずつ・クロスフェード ON（仕様書 2.136）");

        // 残った高さの分だけ見えて、20 曲までスクロールする（仕様書 2.62 で 8 行から短くなった）
        const int songStep = SongRow::kHeight + 2;
        check(strip.visibleListHeight() >= 5 * songStep && strip.visibleListHeight() < 11 * songStep && strip.contentHeight() == kJukeboxSongs * songStep, "5 行以上見えて 20 行ある",
              std::to_string(strip.visibleListHeight()));
        check(strip.eq().getBottom() <= strip.fader().getY() - 20, "部品がフェーダーに重ならない", std::to_string(strip.eq().getBottom()) + " / " + std::to_string(strip.fader().getY()));
        // ポン出しとジュークボックスの内蔵 EQ は同じ高さ（2026-11-06 ゆるいこ）
        main.addSlot(SlotPad);
        {
            int padSlot = -1;
            for (const auto& s : model.sends())
                if (s.kind == SlotPad)
                    padSlot = s.index;
            check(main.padStrip(padSlot).eq().getY() == strip.eq().getY(), "ポン出しの内蔵 EQ と高さが揃う", std::to_string(main.padStrip(padSlot).eq().getY()) + " / " + std::to_string(strip.eq().getY()));
            model.removeSend(padSlot);
            main.refreshNow(0.0f);
        }

        // 曲がなければボタンは効かない
        click(strip.play(), strip.play().getLocalBounds().getCentre());
        check(p.bgmTransport.load() == BgmPlayer::Stopped && !strip.play().lit(), "曲がなければ再生を押しても流れない");
        click(strip.pause(), strip.pause().getLocalBounds().getCentre());
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "曲がなければ一時停止を押しても変わらない");

        // 空の行を押すと選ぶ。ファイルの窓は開かないように置き換えて確かめる
        int chosen = -1;
        const auto keepChooser = strip.onChooseSong;
        strip.onChooseSong = [&](int row) { chosen = row; };
        click(strip.row(3), strip.row(3).getLocalBounds().getCentre());
        check(chosen == 3 && p.bgmTransport.load() == BgmPlayer::Stopped, "空の行を押すと選ぶ。流れない");

        // 何曲でも落とせる。音でないファイルは無視する
        check(strip.row(1).isInterestedInFileDrag({"C:\\x\\a.FLAC", "C:\\x\\b.txt"}) && !strip.row(1).isInterestedInFileDrag({"C:\\x\\b.txt"}), "音のファイルが入っていれば受け取る");
        strip.row(1).filesDropped({"C:\\x\\a b.wav", "C:\\x\\c.txt", "C:\\x\\b.flac"}, 0, 0);
        check(model.songView(1).path == "C:\\x\\a b.wav" && model.songView(2).path == "C:\\x\\b.flac" && model.songView(3).path.isEmpty(), "落とすと下へ順に入る");
        model.setSong(3, "C:\\x\\z.mp3");
        strip.row(2).filesDropped({"C:\\x\\d.wav", "C:\\x\\e.wav"}, 0, 0);
        check(model.songView(2).path == "C:\\x\\d.wav" && model.songView(3).path == "C:\\x\\z.mp3" && model.songView(4).path == "C:\\x\\e.wav", "落とした行は入れ替わって、残りは空いている行へ入る");
        model.addSongs(19, {"C:\\x\\f.wav", "C:\\x\\g.wav"});
        check(model.songView(19).path == "C:\\x\\f.wav", "入らない分は捨てる");
        model.setSong(19, {});
        main.refreshNow(0.0f);
        check(strip.row(1).shownName() == "a b", "ファイル名を出す", strip.row(1).shownName().toStdString());
        check(strip.row(1).getTooltip().contains("C:\\x"), "カーソルで全部の場所を読める");

        // 曲の行を押すと飛んで流す
        click(strip.row(4), strip.row(4).getLocalBounds().getCentre());
        main.refreshNow(0.0f);
        check(model.songCurrent == 4 && p.bgmTransport.load() == BgmPlayer::Playing && strip.row(4).view().playing, "曲の行を押すとその曲を流す");
        check(strip.play().lit() && !strip.pause().lit(), "再生が光る");
        click(strip.pause(), strip.pause().getLocalBounds().getCentre());
        main.refreshNow(0.0f);
        check(p.bgmTransport.load() == BgmPlayer::Paused && strip.pause().lit() && !strip.play().lit() && strip.row(4).view().current && !strip.row(4).view().playing, "一時停止が光る");
        click(strip.play(), strip.play().getLocalBounds().getCentre());
        main.refreshNow(0.0f);
        check(p.bgmTransport.load() == BgmPlayer::Playing, "再生で流れる");
        click(strip.next(), strip.next().getLocalBounds().getCentre());
        check(model.nextPressed == 1, "次を押せる");
        click(strip.previous(), strip.previous().getLocalBounds().getCentre());
        check(model.previousPressed == 1, "前を押せる");

        // × で外す。流さない
        const int currentBefore = model.songCurrent;
        click(strip.row(3), {strip.row(3).getWidth() - 5, 5});
        main.refreshNow(0.0f);
        check(model.songView(3).path.isEmpty() && model.songCurrent == currentBefore && chosen == 3, "× で外す。選ぶ窓は開かない");

        // 使えない曲
        model.songProblems[1] = ja("見つかりません");
        main.refreshNow(0.0f);
        check(strip.row(1).getTooltip().contains(ja("見つかりません")), "曲が使えないときは理由を読める");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "曲が使えない形を描ける");
        click(strip.row(1), strip.row(1).getLocalBounds().getCentre());
        check(chosen == 1, "使えない曲の行を押すと選び直せる");
        model.songProblems[1].clear();
        strip.onChooseSong = keepChooser;

        // 流れ方といつ流すかは「設定」の小窓（仕様書 2.104）
        check(strip.keys().text() == ja("設定"), "ボタンの名前は「設定」", strip.keys().text().toStdString());
        click(strip.keys(), strip.keys().getLocalBounds().getCentre());
        if (auto* bgmPanel = dynamic_cast<BgmKeysPanel*>(main.overlay())) {
            auto& mode = bgmPanel->loopChoice();
            click(mode, {3, 5});
            check(p.bgmOneLoop.load(), "1 曲ループを選べる");
            click(mode, {mode.getWidth() - 3, 5});
            check(!p.bgmOneLoop.load(), "順にを選べる");
            auto& when = bgmPanel->whenChoice();
            click(when, {when.getWidth() - 3, 5});
            check(!p.bgmAuto.load(), "常にを選べる");
            click(when, {3, 5});
            check(p.bgmAuto.load(), "ミュートで自動を選べる");
            bgmPanel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        } else {
            check(false, "「設定」で BGM の設定の小窓が開く");
        }

        // 内蔵 EQ
        auto& eq = strip.eq().power();
        click(eq, {3, 5});
        check(!p.bgmEqOn.load(), "内蔵 EQ を切れる");
        click(eq, {eq.getWidth() - 3, 5});
        check(p.bgmEqOn.load(), "内蔵 EQ を入れられる");

        // 音量とミュート
        strip.fader().setDb(-20.0f);
        check(std::abs(p.bgmGain.load() - dbToGain(-20.0f)) < 1e-5f, "フェーダーが音量に効く");
        strip.fader().mouseDoubleClick(event(strip.fader(), {5, 5}, {5, 5}, {}, 2));
        check(std::abs(gainToDb(p.bgmGain.load()) + 12.0f) < 0.01f, "ダブルクリックで −12 dB に戻る");
        click(strip.mute(), strip.mute().getLocalBounds().getCentre());
        check(p.bgmMute.load() && !p.sendMutes[static_cast<size_t>(slot)].load(), "ミュートを押せる");
        click(strip.mute(), strip.mute().getLocalBounds().getCentre());
        check(!p.bgmMute.load(), "ミュートを解除できる");

        // モニターの行
        auto& row = main.monitor().button(BgmOut);
        check(row.isVisible() && p.monitorOn[BgmOut].load(), "モニターの「追加」に行があって、最初から点灯している");
        check(!main.monitor().button(sendReturnPoint(slot)).isVisible(), "トラックの番号の行は出さない");

        // 畳む
        model.setFolded(foldIdOfSend(slot), true);
        main.refreshNow(0.0f);
        check(strip.folded() && !strip.play().isVisible() && !strip.keys().isVisible() && !strip.eq().isVisible(), "畳むと部品が隠れる");
        model.setFolded(foldIdOfSend(slot), false);
        main.refreshNow(0.0f);
        check(strip.play().isVisible() && strip.row(1).isVisible(), "戻すと部品が出る");

        // × は毎回確かめる（仕様書 2.117）。曲が入っていればそれも書く
        main.requestRemoveSend(slot);
        auto* confirm = dynamic_cast<ChoicePanel*>(main.overlay());
        check(confirm != nullptr && jukeboxCount() == 1 && confirm->title() == ja("「BGM」を消しますか？") && confirm->text().contains(ja("入れた曲の一覧も消えます")) &&
                  confirm->buttonText(MainComponent::kRemoveYes) == ja("はい") && confirm->buttonText(MainComponent::kRemoveNo) == ja("いいえ") && confirm->accented(MainComponent::kRemoveYes),
              "曲が入っていれば確かめる（はい / いいえ）", confirm != nullptr ? confirm->title().toStdString() + " / " + confirm->text().toStdString() : std::string());
        if (confirm != nullptr)
            confirm->onChoice(MainComponent::kRemoveNo);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(jukeboxCount() == 1 && main.overlay() == nullptr, "「いいえ」なら消さない");
        for (int r = 0; r < kJukeboxSongs; ++r)
            model.setSong(r, {});
        main.requestRemoveSend(slot);
        confirm = dynamic_cast<ChoicePanel*>(main.overlay());
        check(confirm != nullptr && jukeboxCount() == 1 && confirm->text() == ja("元に戻せません。"), "空のジュークボックスも確かめる", confirm != nullptr ? confirm->text().toStdString() : std::string());
        if (confirm != nullptr)
            confirm->onChoice(MainComponent::kRemoveYes);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(jukeboxCount() == 0 && !strip.isVisible() && main.getWidth() == before, "「はい」で消える。窓の幅が戻る", std::to_string(main.getWidth()));
        p.bgmTransport.store(BgmPlayer::Stopped);
        model.songCurrent = -1;
    }

    // 大きさ（仕様書 10.1）
    for (const double scale : {0.75, 1.0, 1.25, 1.5}) {
        RecordingModel m;
        MainComponent inner(m);
        ScaledContent content2(inner);
        content2.setDisplayScale(scale);
        check(content2.getWidth() == juce::roundToInt(inner.getWidth() * scale) && content2.getHeight() == juce::roundToInt(734 * scale), juce::String(scale * 100.0, 0).toStdString() + " % の窓の大きさ", std::to_string(content2.getWidth()) + "x" + std::to_string(content2.getHeight()));
    }

    // ヘッドホンの出力はメインの画面で選ぶ
    {
        auto& box = main.monitor().output();
        model.log.clear();
        box.onCustomChoice(2);   // 一覧の 2 つ目（いちばん上は「なし」・仕様書 2.77）。番号は 1 から
        check(model.log.joinIntoString(",") == "phones 1", "モニターの中で選ぶと本体へ伝わる", model.log.joinIntoString(",").toStdString());
        check(box.getBottom() < main.monitor().getHeight() - 20, "作者の表示に重ならない", std::to_string(box.getBottom()));
    }

    // 畳む（仕様書 10.1）
    {
        const int before = main.getWidth();
        std::vector<FoldButton*> folds;
        findAll(voice, folds);
        check(!folds.empty(), "声のトラックに畳むボタンがある");
        int notified = 0;
        main.onWidthChanged = [&] { ++notified; };
        if (!folds.empty()) {
            click(*folds.front(), {9, 9});
            check(voice.folded() && voice.getWidth() == kFoldedWidth, "畳むと細い帯になる", std::to_string(voice.getWidth()));
            check(main.getWidth() == before - (kStripWidth - kFoldedWidth), "窓の幅が縮む", std::to_string(main.getWidth()));
            check(notified == 1, "外の窓へ知らせる");
            check(!voice.slots().isVisible() && voice.mute().isVisible() && voice.mute().getWidth() < 50, "畳むと名前とメーターと小さなミュートだけになる（2.23）");
            click(*folds.front(), {9, 9});
            check(!voice.folded() && main.getWidth() == before, "戻せる");
        }
        main.onWidthChanged = nullptr;
    }

    // センド（仕様書 5.6）
    {
        const int before = main.getWidth();
        auto& add = main.addSendButton();
        check(add.isVisible(), "「＋ 追加」がある");
        main.addSlot(SlotSend);
        check(model.sends().size() == 3 && main.sendStrip(2).isVisible(), "押すとセンドが増える");
        check(main.getWidth() == before + kStripWidth + 8, "窓の幅が増える", std::to_string(main.getWidth()));
        check(voice.sendSlider(2)->isVisible(), "声のトラックに送る量のつまみが増える");
        check(main.monitor().button(sendReturnPoint(2)).isVisible(), "モニターの行も増える");
        main.addSlot(SlotSend);
        check(model.sends().size() == 4 && add.isVisible(), "4 本でもまだ足せる（v0.24 で 6 本まで）");
        {
            // センド 4 本と注意書きでも、モニターの行がヘッドホン全体に重ならない
            main.monitor().resized();
            check(main.monitor().rowsView().getBottom() <= main.monitor().recorder().getY() && main.monitor().button(MasterOut).getBottom() <= main.monitor().rowsView().getViewedComponent()->getHeight(),
                  "モニターの行が 4 本でも録音機に重ならず、スクロールで届く（仕様書 2.98）", std::to_string(main.monitor().button(MasterOut).getBottom()));
            check(main.monitor().button(VoicePost).getY() - main.monitor().button(VoicePre).getY() == 34, "4 本までは行の間を詰めない");
        }
        main.addSlot(SlotSend);
        main.addSlot(SlotSend);
        check(model.sends().size() == 6 && !add.isVisible(), "6 本で「＋ 追加」が消える");
        main.addSlot(SlotSend);
        check(model.sends().size() == 6, "7 本目は足せない");
        check(main.sendStrip(5).isVisible() && voice.sendSlider(5)->isVisible() && main.monitor().button(sendReturnPoint(5)).isVisible(), "6 本目のトラック・送る量・モニターの行が出る");
        {
            main.monitor().resized();
            check(main.monitor().rowsView().getBottom() <= main.monitor().recorder().getY() && main.monitor().button(MasterOut).getBottom() <= main.monitor().rowsView().getViewedComponent()->getHeight(),
                  "モニターの行が 6 本でも録音機に重ならず、スクロールで届く（仕様書 2.98）", std::to_string(main.monitor().button(MasterOut).getBottom()));
            check(main.monitor().button(sendReturnPoint(5)).getBottom() <= main.monitor().button(OkePre).getY(), "6 本目の行がほかの行に重ならない");
            check(voice.reverb().getY() >= voice.slots().getBottom() && voice.slots().getHeight() >= kMinListHeight, "センド 6 本でも声の VST の行が残る", std::to_string(voice.slots().getHeight()));
            check(voice.sendSlider(5)->getBottom() <= voice.reverbLineY() && voice.reverbLineY() < voice.reverb().getY(), "6 本の送る量が内蔵リバーブの上の線より上（内蔵リバーブと内蔵リミッターは一番下・仕様書 2.112）");
        }
        model.removeSend(5);
        model.removeSend(4);
        main.refreshNow(0.0f);
        check(model.sends().size() == 4, "6 本から 4 本に戻せる");

        // 名前を変える
        auto& third = main.sendStrip(2);
        third.mouseDoubleClick(event(third, {40, 15}, {40, 15}, {}, 2));   // 名前は ■ の右（仕様書 2.40）
        auto* name = dynamic_cast<SaveNamePanel*>(main.overlay());
        check(name != nullptr, "名前をダブルクリックすると変えられる");
        if (name != nullptr)
            name->setNameForTest("a/b");
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        main.refreshNow(0.0f);
        check(third.name() == "a/b" && main.overlay() == nullptr, "ファイル名の制限はない", third.name().toStdString());

        // VST のないセンドも × で確かめてから消す。× は畳むボタンの左（仕様書 2.105・2.117）
        const auto x3 = third.removeAreaForTest().getCentre();
        third.mouseDown(event(third, x3, x3));
        third.mouseUp(event(third, x3, x3));
        auto* emptyAsk = dynamic_cast<ChoicePanel*>(main.overlay());
        check(emptyAsk != nullptr && model.sends().size() == 4 && emptyAsk->title() == ja("「") + third.name() + ja("」を消しますか？") && emptyAsk->text() == ja("元に戻せません。"),
              "VST のないセンドも × で確かめる", emptyAsk != nullptr ? emptyAsk->title().toStdString() + " / " + emptyAsk->text().toStdString() : std::string());
        if (emptyAsk != nullptr)
            emptyAsk->onChoice(MainComponent::kRemoveYes);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(model.sends().size() == 3 && !third.isVisible() && add.isVisible(), "「はい」で消える");

        // VST が入っているセンドはそれも書く
        auto& first = main.sendStrip(0);
        const auto x1 = first.removeAreaForTest().getCentre();
        first.mouseDown(event(first, x1, x1));
        first.mouseUp(event(first, x1, x1));
        auto* confirm = dynamic_cast<ChoicePanel*>(main.overlay());
        check(confirm != nullptr && model.sends().size() == 3 && confirm->text().contains(ja("中の VST も消えます")), "VST が入っていれば確かめる");
        if (confirm != nullptr)
            confirm->onChoice(MainComponent::kRemoveNo);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(model.sends().size() == 3, "「いいえ」なら消さない");

        // 元に戻す
        model.removeSend(3);
        main.refreshNow(0.0f);
        check(main.getWidth() == before, "外すと窓の幅が戻る", std::to_string(main.getWidth()));
    }

    // 「＋ 追加」のメニュー（仕様書 5.10）。本物のメニューは開かない
    {
        auto menu = AddSendButton::buildMenu(false);
        std::vector<juce::String> names;
        std::vector<int> ids;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
            names.push_back(it.getItem().text);
            ids.push_back(it.getItem().itemID);
        }
        // 出力の列はやめた。入力は「別の入力」（仕様書 2.80）
        check(names.size() == 5 && names[0] == ja("センド") && names[1] == ja("別の入力") && names[2] == ja("効果音") && names[3] == "BGM" && names[4] == ja("アプリ"), "追加のメニューはセンド・別の入力・効果音・BGM・アプリ（2.88・2.114）", names.size() > 2 ? names[2].toStdString() : std::string());
        check(ids[0] == SlotSend + 1 && ids[1] == SlotInput + 1 && ids[2] == SlotPad + 1 && ids[3] == SlotJukebox + 1 && ids[4] == SlotApp + 1, "メニューの番号が種類と合う");
        auto second = AddSendButton::buildMenu(true);
        bool enabled = true;
        for (juce::PopupMenu::MenuItemIterator it(second); it.next();)
            if (it.getItem().itemID == SlotJukebox + 1)
                enabled = it.getItem().isEnabled;
        check(!enabled, "ジュークボックスがあれば 2 本目は選べない");
    }

    // 入力の列（仕様書 5.10）
    {
        const int before = main.getWidth();
        const auto slotOf = [&](int kind) {
            for (const auto& s : model.sends())
                if (s.kind == kind)
                    return s.index;
            return -1;
        };
        main.addSlot(SlotInput);
        const int slot = slotOf(SlotInput);
        check(slot >= 0 && main.getWidth() == before + kStripWidth + 8, "入力を足すとトラックが増える", std::to_string(main.getWidth()));
        auto& strip = main.inputStrip(slot);
        check(strip.isVisible() && !main.sendStrip(slot).isVisible() && !main.padStrip(slot).isVisible(), "足した種類のトラックだけが出る");
        check(strip.name() == ja("別の入力 1"), "名前は種類ごとに数える", strip.name().toStdString());
        check(strip.input().isVisible() && strip.fx().isVisible() && strip.mute().isVisible(), "入力の欄・チャンネルストリップ・配信ミュートがある");
        // 内蔵フィルタは VST の欄の中の 1 行（仕様書 2.19）
        check(strip.slots().isParentOf(&strip.fx()) && strip.slots().filterRowIndex() == 0, "入力のトラックの内蔵フィルタも VST の欄の中にあって、最初は一番上");
        check(!voice.sendSlider(slot)->isVisible(), "声から入力のトラックへは送らない");
        check(!strip.sendShown(0) && !strip.sendShown(slot), "センドの側で選ぶまで、入力のトラックに送る行は出ない（仕様書 2.28）");
        {
            // センドの送る元のボタン（仕様書 2.28）
            auto& send = main.sendStrip(0);
            int chip = -1;
            for (int i = 0; i < send.sourceCount(); ++i)
                if (send.sourceOf(i) == slot)
                    chip = i;
            check(send.sourceCount() >= 2 && send.sourceOf(0) == -1 && send.sourceOn(0) && chip > 0 && !send.sourceOn(chip), "センドのトラックに「声」と入力のトラックのボタンが出る。最初は声だけ ON");
            check(send.sourceButton(0).isVisible() && send.sourceButton(0).getY() >= send.slots().getBottom(), "ボタンは VST の欄より下（仕様書 2.105）");
            if (chip > 0) {
                click(send.sourceButton(chip), send.sourceButton(chip).getLocalBounds().getCentre());
                main.refreshNow(0.0f);
            }
            check(chip > 0 && send.sourceOn(chip) && strip.sendShown(0) && !strip.sendShown(slot), "入力のボタンを押すと入力のトラックに送る行が出る。自分へは送らない");
            click(send.sourceButton(0), send.sourceButton(0).getLocalBounds().getCentre());
            main.refreshNow(0.0f);
            check(!send.sourceOn(0) && !voice.sendSlider(0)->isVisible() && !send.noSourceShown(), "声を OFF にすると声のトラックの行が消える");
            if (chip > 0) {
                click(send.sourceButton(chip), send.sourceButton(chip).getLocalBounds().getCentre());
                main.refreshNow(0.0f);
            }
            check(send.noSourceShown() && !strip.sendShown(0), "送る元が全部 OFF なら「センド受取先がありません」と出す（仕様書 2.105）");
            click(send.sourceButton(0), send.sourceButton(0).getLocalBounds().getCentre());
            if (chip > 0)
                click(send.sourceButton(chip), send.sourceButton(chip).getLocalBounds().getCentre());
            main.refreshNow(0.0f);
            check(voice.sendSlider(0)->isVisible() && strip.sendShown(0) && !send.noSourceShown(), "ON に戻すと両方のトラックに行が戻る");
        }
        check(main.monitor().button(sendReturnPoint(slot)).isVisible(), "モニターの行が出る");
        strip.sendSlider(0)->setDb(-6.0f);
        check(std::abs(gainToDb(p.inputSendAmount[static_cast<size_t>(slot)][0].load()) + 6.0f) < 0.01f, "送る量が届く");
        strip.sendSlider(0)->setDb(kMinusInfinityDb);
        strip.input().onSelect(3);
        main.refreshNow(0.0f);
        check(strip.input().text() == ja("IN 1 + IN 2（ステレオ）"), "選んだ入力が出る", strip.input().text().toStdString());
        {
            // 並ぶのは「なし」・ASIO の入力・Windows の入力デバイス（仕様書 2.80・2.142）。Windows の再生先（出力デバイスの音）は並べない
            const auto items = strip.input().items();
            bool renders = false;
            for (const auto& t : items)
                renders = renders || t.contains(ja("再生先")) || t.contains("CABLE Input");
            check(items.size() == 6 && items[0] == ja("なし") && items[4].contains("USB Capture") && !renders, "別の入力は「なし」・ASIO の入力・Windows の入力デバイス（2.142）",
                  items.joinIntoString(" / ").toStdString());
        }
        {
            const auto fxArea = strip.getLocalArea(&strip.fx(), strip.fx().getLocalBounds());
            check(strip.input().getBottom() <= strip.slots().getY() && strip.slots().getBounds().contains(fxArea), "入力の欄の下に VST の欄があって、内蔵フィルタの行が欄の中に収まる",
                  std::to_string(fxArea.getY()) + " / " + std::to_string(strip.slots().getY()));
        }
        click(strip.mute(), strip.mute().getLocalBounds().getCentre());
        check(p.sendMutes[static_cast<size_t>(slot)].load(), "配信ミュートを押せる");
        click(strip.mute(), strip.mute().getLocalBounds().getCentre());
        strip.mouseDoubleClick(event(strip, {40, 15}, {40, 15}, {}, 2));
        auto* name = dynamic_cast<SaveNamePanel*>(main.overlay());
        check(name != nullptr, "入力のトラックの名前を変えられる");
        if (name != nullptr)
            name->setNameForTest(ja("相手の声"));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        main.refreshNow(0.0f);
        check(strip.name() == ja("相手の声") && main.overlay() == nullptr, "変えた名前が出る", strip.name().toStdString());

        // 別の入力は ASIO の入力だけなので、送る元にしたセンドの行はいつも出す（仕様書 2.80）
        main.refreshNow(0.0f);
        check(strip.sendShown(0), "送る元にしたセンドの行が出る");

        // 畳む
        model.setFolded(foldIdOfSend(slot), true);
        main.refreshNow(0.0f);
        check(strip.folded() && !strip.input().isVisible() && !strip.slots().isVisible(), "畳むと入力のトラックの部品が隠れる。内蔵フィルタは VST の欄ごと隠れる");
        model.setFolded(foldIdOfSend(slot), false);
        main.refreshNow(0.0f);
        check(strip.input().isVisible() && strip.fx().isVisible() && strip.sendSlider(0)->isVisible(), "戻すと部品が出る");

        // センド 5 本と入力の列で 6 本。入力の列にも送る行が 5 本並んで、VST の行が残る（v0.24）
        {
            std::vector<int> had;
            for (const auto& s : model.sends())
                had.push_back(s.index);
            while (static_cast<int>(model.sends().size()) < kMaxSends)
                model.addSend();
            // 入力の列から送るのは、センドの側で選んだものだけ（仕様書 2.28）
            for (const auto& s : model.sends())
                if (s.kind == SlotSend)
                    model.setSendSource(s.index, slot, true);
            main.refreshNow(0.0f);
            int echoes = 0;
            for (const auto& s : model.sends())
                if (s.kind == SlotSend && strip.sendShown(s.index))
                    ++echoes;
            check(echoes == 5, "入力のトラックにセンド 5 本の行が出る", std::to_string(echoes));
            check(strip.trim().getY() >= strip.slots().getBottom() && strip.slots().getHeight() >= kMinListHeight, "入力のトラックの VST の行が残る", std::to_string(strip.slots().getHeight()));
            check(strip.fx().getBottom() <= strip.slots().getY(), "チャンネルストリップが VST の行に重ならない");
            check(strip.fader().getHeight() >= kMinFaderHeight && strip.fader().getY() - 26 >= strip.sendSlider(0)->getBottom(), "送る量がフェーダーに重ならない", std::to_string(strip.fader().getHeight()));
            for (const auto& s : model.sends())
                if (std::find(had.begin(), had.end(), s.index) == had.end())
                    model.removeSend(s.index);
            main.refreshNow(0.0f);
            check(strip.fader().getHeight() == kFaderHeight, "減らすと入力のトラックのフェーダーが戻る");
        }

        // ポン出しの列
        main.addSlot(SlotPad);
        const int padSlot = slotOf(SlotPad);
        auto& pads = main.padStrip(padSlot);
        check(padSlot >= 0 && pads.isVisible() && !main.sendStrip(padSlot).isVisible(), "ポン出しを足すとトラックが増える");
        check(pads.name() == ja("効果音 1"), "効果音の名前も種類ごとに数える（2.88）", pads.name().toStdString());
        check(!voice.sendSlider(padSlot)->isVisible() && !strip.sendShown(padSlot), "ポン出しのトラックへは送らない");
        int chosen = -1;
        const auto keep = pads.onChoosePad;
        pads.onChoosePad = [&](int pad) { chosen = pad; };
        auto& row = pads.row(2);
        click(row, row.getLocalBounds().getCentre());
        check(chosen == 2 && !model.padView(padSlot, 2).playing, "空の行を押すと音を選ぶ");
        pads.onChoosePad = keep;
        check(pads.row(0).getBottom() < pads.row(1).getY() && pads.row(PadPlayer::kPads - 1).getBottom() < pads.keys().getY() && pads.keys().getBottom() <= pads.eq().getY(), "11 行とキー設定と内蔵 EQ が並ぶ");
        check(!pads.slots().isVisible(), "ポン出しに VST の欄はない");
        check(pads.eq().getBottom() <= pads.fader().getY() - 20, "内蔵 EQ がフェーダーに重ならない", std::to_string(pads.eq().getBottom()));
        check(p.slotEqOn[static_cast<size_t>(padSlot)].load(), "ポン出しの内蔵 EQ は最初から ON");
        click(pads.eq().power(), {3, 5});
        check(!p.slotEqOn[static_cast<size_t>(padSlot)].load(), "ポン出しの内蔵 EQ を切れる");
        click(pads.eq().power(), {pads.eq().power().getWidth() - 3, 5});
        check(p.slotEqOn[static_cast<size_t>(padSlot)].load(), "ポン出しの内蔵 EQ を入れられる");
        model.setPadFile(padSlot, 2, "C:\\Sounds\\applause.wav");
        main.refreshNow(0.0f);
        check(row.shownName() == "applause", "ファイル名が行に出る", row.shownName().toStdString());
        check(row.isInterestedInFileDrag({"C:\\a.wav"}) && !row.isInterestedInFileDrag({"C:\\a.txt"}), "音のファイルだけ落とせる");
        click(row, row.getLocalBounds().getCentre());
        check(row.view().playing && model.padPlaying == 2, "音のある行を押すと鳴る");
        click(row, row.getLocalBounds().getCentre());
        main.refreshNow(0.0f);
        check(model.padPlaying == -1 && !row.view().playing, "もう一度押すと止まる");

        // キー設定の小窓（仕様書 5.10）
        {
            click(pads.keys(), pads.keys().getLocalBounds().getCentre());
            auto* panel = dynamic_cast<PadKeysPanel*>(main.overlay());
            check(panel != nullptr, "キー設定を押すと小窓が出る");
            if (panel != nullptr) {
                check(PadPlayer::kPads == 11 && main.getLocalBounds().contains(panel->keyButton(PadPlayer::kPads - 1).getBounds()) && panel->keyButton(PadPlayer::kPads - 1).getRight() <= panel->clearButton(PadPlayer::kPads - 1).getX(),
                      "11 行とも窓の中に収まる（仕様書 2.110）");
                // 効果音の詳細設定：再生中に同じボタンを押した時（仕様書 2.126）
                {
                    auto& choice = panel->overlapChoice();
                    const int slot = padSlot;
                    check(choice.isVisible() && choice.getBottom() < panel->keyButton(0).getY() && model.padOverlap(slot), "詳細設定はキーの行の上。最初は重ねて再生（仕様書 2.137）");
                    click(choice, {choice.getWidth() / 4, choice.getHeight() / 2});
                    check(!model.padOverlap(slot), "左（再生停止）を押すと再生停止");
                    click(choice, {choice.getWidth() * 3 / 4, choice.getHeight() / 2});
                    check(model.padOverlap(slot), "右（重ねて再生）を押すと戻る");
                }
                check(panel->keyButton(0).isVisible() && !panel->clearButton(0).isVisible(), "キーがなければ × は出ない");
                check(panel->keyButton(2).text() == ja("キーなし"), "最初はキーなし", panel->keyButton(2).text().toStdString());
                click(panel->keyButton(2), panel->keyButton(2).getLocalBounds().getCentre());
                check(panel->capturing() == 2 && panel->keyButton(2).text() == ja("キーを押してください") && model.hotkeysPaused && model.captureBegins > 0, "押すとキーを待つ。その間はホットキーを止める");
                check(panel->shownNote() == KeyCaptureWatch::waitingText(), "入れている間の言葉（仕様書 2.101）", panel->shownNote().toStdString());
                panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                check(panel->capturing() == 2 && main.overlay() == panel, "入れている間は keyPressed の Esc で閉じない（キーは本体のフックが受け取る）");
                model.demoKeys({vk::escape});
                panel->captureWatch().pollForTest();
                check(panel->capturing() < 0 && !model.hotkeysPaused && main.overlay() == panel && panel->keyButton(2).text() == ja("キーなし"), "Esc だけを押して離すとやめる。小窓は閉じない");
                // 文字のキーだけの 3 つの組（仕様書 2.101）
                click(panel->keyButton(2), panel->keyButton(2).getLocalBounds().getCentre());
                model.demoKey('X', true);
                panel->captureWatch().pollForTest();
                check(panel->keyButton(2).text() == "X", "押しているキーをボタンに出す", panel->keyButton(2).text().toStdString());
                model.demoKey('L', true);
                model.demoKey('T', true);
                model.demoKey('X', false);
                model.demoKey('L', false);
                panel->captureWatch().pollForTest();
                check(panel->capturing() == 2 && panel->keyButton(2).text() == "X + L + T", "全部離すまでは決まらない", panel->keyButton(2).text().toStdString());
                model.demoKey('T', false);
                panel->captureWatch().pollForTest();
                check(!model.hotkeysPaused && model.padKeys[2] == "X + L + T" && panel->keyButton(2).text() == "X + L + T", "X + L + T が入る（仕様書 2.101）", panel->keyButton(2).text().toStdString());
                check(panel->clearButton(2).isVisible(), "キーがあれば × が出る");
                main.refreshNow(0.0f);
                check(pads.row(2).view().key == "X + L + T" && pads.row(2).getTooltip().contains("X + L + T"), "トラックの行の説明にもキーが出る");
                // 4 つは入れない
                click(panel->keyButton(3), panel->keyButton(3).getLocalBounds().getCentre());
                model.demoKeys({'A', 'B', 'C', 'D'});
                panel->captureWatch().pollForTest();
                check(panel->shownNote() == KeyCaptureWatch::tooManyText() && model.padKeys[3].isEmpty() && !model.hotkeysPaused, "4 つ押したら「キーは 3 つまでです」と出して入れない", panel->shownNote().toStdString());
                // 同じキーも断らず、鎖のマークを出す（2026-11-16 ゆるいこ）
                click(panel->keyButton(3), panel->keyButton(3).getLocalBounds().getCentre());
                model.demoKeys({'X', 'L', 'T'});
                panel->captureWatch().pollForTest();
                check(model.padKeys[3] == "X + L + T" && !panel->shownNote().contains(ja("同じ")) && panel->shownNote().contains(ja("そのまま届きます")), "同じキーでも断らない・警告も出さない", panel->shownNote().toStdString());
                check(panel->chainMark(2).isVisible() && panel->chainMark(3).isVisible() && panel->chainMark(3).getTooltip().contains(ja("一緒に動きます")) && !panel->chainMark(0).isVisible(),
                      "被っている行に鎖のマーク。触れると一緒に動く行を出す", panel->chainMark(3).getTooltip().toStdString());
                check(panel->chainMark(3).getRight() <= panel->keyButton(3).getX() && panel->chainMark(3).getY() >= panel->keyButton(3).getY() - 2, "鎖のマークはキーのボタンの左");
                // フックを始められないときだけ言葉を出す
                model.padKeyTaken = ja("キーを受け取る仕組みを始められませんでした");
                click(panel->keyButton(4), panel->keyButton(4).getLocalBounds().getCentre());
                model.demoKeys({vk::escape});
                panel->captureWatch().pollForTest();
                check(panel->shownNote().contains(ja("キーを受け取る仕組み")), "キーを受け取れなければ小窓に出す", panel->shownNote().toStdString());
                model.padKeyTaken.clear();
                click(panel->clearButton(2), panel->clearButton(2).getLocalBounds().getCentre());
                check(model.padKeys[2].isEmpty() && !panel->clearButton(2).isVisible(), "× でキーを外せる");
                check(!panel->chainMark(3).isVisible(), "被りがなくなれば鎖のマークは消える");
                click(panel->keyButton(5), panel->keyButton(5).getLocalBounds().getCentre());
                check(model.hotkeysPaused, "試験の前提：キーを待っている");
                panel->onClose();
                juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
                check(main.overlay() == nullptr && !model.hotkeysPaused, "待っている間に閉じてもホットキーは戻る");
            }
        }
        click(row, {row.getWidth() - 5, 5});
        check(model.padPlaying == -1 && model.padView(padSlot, 2).path.isEmpty(), "× で音を外せる。鳴らさない");
        row.filesDropped({"C:\\Sounds\\chime.wav"}, 0, 0);
        check(model.padView(padSlot, 2).path == "C:\\Sounds\\chime.wav", "落とすと音が入る");

        // 音が入っていれば確かめる。空でも確かめる（仕様書 2.117）
        const auto removeWith = [&](int target, int choice) {
            main.requestRemoveSend(target);
            auto* ask = dynamic_cast<ChoicePanel*>(main.overlay());
            const juce::String text = ask != nullptr ? ask->text() : juce::String();
            if (ask != nullptr)
                ask->onChoice(choice);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            return text;
        };
        const auto padText = removeWith(padSlot, MainComponent::kRemoveNo);
        check(padText.contains(ja("入れた効果音も消えます")) && slotOf(SlotPad) >= 0, "音が入っていれば外すときに確かめる", padText.toStdString());
        model.setPadFile(padSlot, 2, {});
        const auto emptyPadText = removeWith(padSlot, MainComponent::kRemoveYes);
        check(emptyPadText == ja("元に戻せません。") && slotOf(SlotPad) < 0 && !pads.isVisible(), "空のポン出しも確かめてから消す", emptyPadText.toStdString());
        removeWith(slot, MainComponent::kRemoveYes);
        check(slotOf(SlotInput) < 0 && !strip.isVisible() && main.getWidth() == before, "入力のトラックを消すと窓の幅が戻る", std::to_string(main.getWidth()));
    }

    // 上の段：保存の隣に音量テストと休憩（仕様書 10.11・2.98）。時計と今の曲の名前はやめた
    {
        auto& info = main.infoBar();
        check(info.isVisible() && info.getRight() <= main.getWidth() && info.getX() >= main.saveBar().getRight() && info.getX() - main.saveBar().getRight() <= 8, "セーブデータの右に収まり、保存のすぐ隣から始まる");
        main.refreshNow(0.0f);
        check(info.soundCheckButton().getX() == 0 && info.breakButton().getX() > info.soundCheckButton().getRight() && info.breakButton().getX() - info.soundCheckButton().getRight() <= 8,
              "保存｜音量テスト｜休憩の順に並ぶ（仕様書 2.98）", std::to_string(info.soundCheckButton().getX()) + " " + std::to_string(info.breakButton().getX()));

        // 休憩：全部の列（声・入力の列・センド・ポン出し・BGM・PC の音）をまとめてミュートして、もう一度で元の状態へ（仕様書 2.46）
        main.addSlot(SlotInput);
        main.addSlot(SlotPad);
        main.addSlot(SlotJukebox);
        int input = -1, pad = -1, breakBgm = -1;
        bool firstIsSend = false;
        for (const auto& s : model.sends()) {
            if (s.kind == SlotInput)
                input = s.index;
            if (s.kind == SlotPad)
                pad = s.index;
            if (s.kind == SlotJukebox)
                breakBgm = s.index;
            if (s.index == 0 && s.kind == SlotSend)
                firstIsSend = true;
        }
        check(input >= 0 && pad >= 0 && breakBgm >= 0 && firstIsSend, "試験の前提：センドと入力とポン出しと BGM がある");
        const auto inputIndex = static_cast<size_t>(input);
        const auto padIndex = static_cast<size_t>(pad);
        auto& button = info.breakButton();
        click(button, button.getLocalBounds().getCentre());
        check(model.onBreak() && p.onBreak.load(), "押すと休憩になる");
        check(p.voiceMutes[0].load() && p.okeMute.load() && p.sendMutes[inputIndex].load(), "声と PC の音と入力のトラックがミュートになる");
        check(p.voiceMutesOther[0].load(), "声は配信以外の側もミュートになる（仕様書 2.115）");
        check(p.sendMutes[0].load(), "センドもミュートになる");
        check(p.sendMutes[padIndex].load(), "ポン出しもミュートになる");
        check(p.bgmMute.load(), "BGM もミュートになる");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "休憩中の形を描ける");
        click(button, button.getLocalBounds().getCentre());
        check(!model.onBreak() && !p.onBreak.load() && !p.voiceMutes[0].load() && !p.okeMute.load() && !p.sendMutes[inputIndex].load(), "もう一度押すと元に戻る");
        check(!p.voiceMutesOther[0].load(), "配信以外の側も元に戻る（仕様書 2.115）");
        check(!p.sendMutes[0].load() && !p.sendMutes[padIndex].load() && !p.bgmMute.load(), "センドとポン出しと BGM も元に戻る");

        // 押す前にミュートしていたものはミュートのまま戻る
        p.okeMute.store(true);
        p.sendMutes[inputIndex].store(true);
        p.sendMutes[0].store(true);
        p.bgmMute.store(true);
        model.setBreak(true);
        check(model.mutesToKeep().bgm && !model.mutesToKeep().sends[padIndex], "休憩中の保存は押す前のミュートを残す");
        model.setBreak(false);
        check(p.okeMute.load() && p.sendMutes[inputIndex].load() && p.sendMutes[0].load() && p.bgmMute.load() && !p.voiceMutes[0].load() && !p.sendMutes[padIndex].load(),
              "押す前にミュートしていたものはそのまま");
        p.okeMute.store(false);
        p.sendMutes[inputIndex].store(false);
        p.sendMutes[0].store(false);
        p.bgmMute.store(false);
        model.removeSend(input);
        model.removeSend(pad);
        model.removeSend(breakBgm);
        main.refreshNow(0.0f);

        // 休憩中に足した列もミュートになる。戻すと鳴る
        model.setBreak(true);
        main.addSlot(SlotInput);
        int late = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotInput)
                late = s.index;
        main.refreshNow(0.0f);
        check(late >= 0 && p.sendMutes[static_cast<size_t>(late)].load(), "休憩中に足したトラックもミュートになる");
        model.setBreak(false);
        check(!p.sendMutes[static_cast<size_t>(late)].load(), "戻すと足したトラックも鳴る");
        model.removeSend(late);
        main.refreshNow(0.0f);

        // 休憩中に BGM の列がなくなっても、ミュートは戻すまで解かない（0.30 の検査）
        const auto addBgmColumn = [&] {
            main.addSlot(SlotJukebox);
            main.refreshNow(0.0f);
            for (const auto& s : model.sends())
                if (s.kind == SlotJukebox)
                    return s.index;
            return -1;
        };
        int bgmColumn = addBgmColumn();
        model.setBreak(true);
        main.refreshNow(0.0f);
        model.removeSend(bgmColumn);
        main.refreshNow(0.0f);
        check(p.bgmMute.load(), "休憩中に BGM のトラックを外してもミュートを解かない（止めるときの絞りが漏れない）");
        p.bgmMute.store(false);   // 本体が外した列のミュートを解くのと同じ
        bgmColumn = addBgmColumn();
        check(p.bgmMute.load(), "外した BGM のトラックをまた足すとミュートになる");
        model.setBreak(false);
        check(!p.bgmMute.load(), "戻すと押す前の状態");
        // 押す前にミュートしていれば、列を外して足し直してもミュートのまま
        p.bgmMute.store(true);
        model.setBreak(true);
        main.refreshNow(0.0f);
        model.removeSend(bgmColumn);
        main.refreshNow(0.0f);
        bgmColumn = addBgmColumn();
        model.setBreak(false);
        check(p.bgmMute.load(), "休憩中に BGM のトラックが消えても、押す前のミュートを失わない");
        p.bgmMute.store(false);
        model.removeSend(bgmColumn);
        main.refreshNow(0.0f);

        // セーブデータの切り替えで増える列は、切り替える前に絞っておく
        model.setBreak(true);
        main.refreshNow(0.0f);
        model.keepBreakBeforeSwitch();
        bool allQuiet = true;
        for (const auto& m : p.sendMutes)
            allQuiet = allQuiet && m.load();
        check(allQuiet, "切り替えの前に全部の置き場を絞る");
        main.refreshNow(0.0f);
        model.setBreak(false);
        bool allBack = true;
        for (const auto& m : p.sendMutes)
            allBack = allBack && !m.load();
        check(allBack, "戻すと全部の置き場が押す前の状態");

        // 休憩中に「1 つ／左右別」を変えても、押す前のミュートを守る（仕様書 5.5）
        p.voiceMutes[0].store(true);
        model.setBreak(true);
        model.setVoiceSplit(true);
        model.setBreak(false);
        check(p.voiceMutes[0].load() && p.voiceMutes[1].load(), "ミュートのまま左右別にすると、戻しても両方ミュート");
        p.voiceMutes[0].store(false);
        p.voiceMutes[1].store(true);
        model.setBreak(true);
        model.setVoiceSplit(false);
        model.setBreak(false);
        check(p.voiceMutes[0].load() && !p.voiceMutes[1].load(), "右だけミュートで 1 つに戻すと、戻してもミュート");
        p.voiceMutes[0].store(false);
        main.refreshNow(0.0f);
        main.refreshNow(0.0f);

        // 今の曲の名前はやめた（仕様書 2.98）
    }

    // 足した列の並べ替え（仕様書 10.1）
    {
        auto& first = main.sendStrip(0);
        auto& second = main.sendStrip(1);
        check(first.getX() < second.getX(), "最初は足した順に並ぶ");
        const int firstX = first.getX();
        const auto indexes = [&] {
            std::vector<int> out;
            for (const auto& s : model.sends())
                out.push_back(s.index);
            return out;
        };
        // 名前を持って右へ動かす
        const juce::Point<int> grab(20, 15);
        first.mouseDown(event(first, grab, grab));
        first.mouseDrag(event(first, grab + juce::Point<int>(kStripWidth + 8, 0), grab));
        check(first.getX() > firstX, "持ち上げたトラックがマウスに付いていく", std::to_string(first.getX()));
        check(second.getX() == firstX, "隣のトラックが隙間へ動く", std::to_string(second.getX()));
        first.mouseUp(event(first, grab + juce::Point<int>(kStripWidth + 8, 0), grab));
        main.refreshNow(0.0f);
        check(indexes() == std::vector<int>({1, 0}), "離すと並びが変わる");
        check(second.getX() < first.getX(), "トラックの並びが変わる", std::to_string(second.getX()) + " / " + std::to_string(first.getX()));
        check(main.monitor().button(sendReturnPoint(1)).getY() < main.monitor().button(sendReturnPoint(0)).getY(), "モニターの行も同じ順になる");
        check(voice.sendSlider(1)->getY() < voice.sendSlider(0)->getY(), "声のセンドの行も同じ順になる");
        // 少し動かしただけでは変わらない
        second.mouseDown(event(second, grab, grab));
        second.mouseDrag(event(second, grab + juce::Point<int>(3, 0), grab));
        second.mouseUp(event(second, grab + juce::Point<int>(3, 0), grab));
        check(indexes() == std::vector<int>({1, 0}), "少し動かしただけでは変わらない");
        // フェーダーのあたりを動かしても持ち上げない
        const juce::Point<int> low(20, 300);
        const int before = first.getX();
        first.mouseDown(event(first, low, low));
        first.mouseDrag(event(first, low + juce::Point<int>(-100, 0), low));
        check(first.getX() == before, "名前のあたり以外では持ち上げない");
        first.mouseUp(event(first, low + juce::Point<int>(-100, 0), low));
        // 戻す
        model.moveSlotColumn(0, 0);
        main.refreshNow(0.0f);
        check(indexes() == std::vector<int>({0, 1}) && first.getX() < second.getX(), "元の順に戻せる");
    }

    // 内蔵リバーブと内蔵リミッターのボタン（仕様書 5.11・5.12）
    {
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        auto& reverbRow = voice.reverb();
        check(reverbRow.isVisible() && !fx.reverbOn.load() && fx.reverbAmount.load() == kReverbStartAmount, "内蔵リバーブは最初は OFF で強さ 60（仕様書 2.97）");
        const auto filterSize = voice.fx().power().getBounds().withZeroOrigin();
        check(reverbRow.power().getBounds().withZeroOrigin() == filterSize && voice.limiter().power().getBounds().withZeroOrigin() == filterSize, "声のトラックの内蔵リバーブと内蔵リミッターのボタンは内蔵フィルタのボタンと同じ大きさ", std::to_string(reverbRow.power().getWidth()) + " x " + std::to_string(reverbRow.power().getHeight()));
        check(voice.sendSlider(0)->getY() >= voice.slots().getBottom() && voice.sendSlider(0)->getBottom() <= reverbRow.getY() && reverbRow.getBottom() <= voice.limiter().getY(), "VST の行の下に、センド・内蔵リバーブ・内蔵リミッターの順に並ぶ（仕様書 2.112）");
        // センドがあっても、送る量は足した列と同じ「音量」の帯の上に並ぶ（2026-11-15 ゆるいこ）
        {
            int lowest = 0;
            for (int i = 0; i < kMaxSends; ++i)
                if (auto* bar = voice.sendSlider(i); bar != nullptr && bar->isVisible())
                    lowest = std::max(lowest, bar->getBottom());
            check(voice.volumeBandShown() && lowest > 0 && lowest <= voice.fader().getY() - 26, "センドがあっても声の下の行は「音量」の帯の上に積む", std::to_string(lowest) + " / " + std::to_string(voice.fader().getY()));
        }
        click(reverbRow.power(), reverbRow.power().getLocalBounds().getCentre());
        check(fx.reverbOn.load(), "ボタンで ON にできる");
        click(reverbRow.power(), reverbRow.power().getLocalBounds().getCentre());
        check(!fx.reverbOn.load(), "もう一度押すと OFF");
        auto& limit = voice.limiter().power();
        check(limit.isVisible() && fx.limiterOn.load(), "声のトラックに内蔵リミッターがあって最初は ON（仕様書 2.97）");
        click(limit, limit.getLocalBounds().getCentre());
        check(!fx.limiterOn.load(), "内蔵リミッターを OFF にできる");
        click(limit, limit.getLocalBounds().getCentre());
        check(fx.limiterOn.load(), "もう一度押すと ON に戻る");

        // 全部入りの形でも VST の行が残る
        model.addSend();
        model.addSend();
        model.stereoInput = true;
        model.setVoiceSplit(true);
        main.refreshNow(0.0f);
        check(voice.reverb().getY() >= voice.slots().getBottom() && voice.slots().getHeight() >= 30, "センド 4 本と左右別でも重ならない", std::to_string(voice.slots().getHeight()) + " / " + std::to_string(voice.reverb().getY()) + " / " + std::to_string(voice.slots().getBottom()));
        // 4 本と左右別は前の版でも VST の欄が下の隙間に 2 ピクセル食い込んでいた。その分と、センドへ送るバーを太くした分（2.47）と、
        // センドへ送るの上下の線と隙間（2.112 で 9）だけ短くなる
        check(voice.fader().getHeight() >= kFaderHeight - 21, "センド 4 本と左右別ではフェーダーは少しだけ短くなる", std::to_string(voice.fader().getHeight()));
        check(voice.upperLineY() >= 0 && voice.slots().getBottom() <= voice.upperLineY() - 3, "VST の欄が上の線（センドへ送るの上・2.112）に食い込まない",
              std::to_string(voice.slots().getBottom()) + " / " + std::to_string(voice.upperLineY()));
        // 6 本と左右別。VST の行を残して、フェーダーだけを短くする。VST の欄はセンドへ送るの上の線と字にかぶらない
        // （v1.00 の検査 3 回目。2.112 の隙間の分だけ欄が線と字に 7 かぶっていた。横のスクロールバーで列が低い形も見る）
        model.addSend();
        model.addSend();
        main.refreshNow(0.0f);
        for (const int width : {4000, 900}) {
            main.setMaxWidth(width);
            for (int i = 0; i < 4; ++i)
                main.refreshNow(0.0f);
            const std::string suffix = width == 900 ? "（横のスクロールバーあり）" : "";
            check(voice.upperLineY() >= 0 && voice.slots().getBottom() <= voice.upperLineY() - 1 && voice.slots().getHeight() >= kMinListHeight,
                  "センド 6 本と左右別でも VST の欄が上の線と字にかぶらない" + suffix,
                  std::to_string(voice.slots().getHeight()) + " / " + std::to_string(voice.slots().getBottom()) + " / " + std::to_string(voice.upperLineY()) + " / " + std::to_string(voice.getHeight()));
        }
        main.setMaxWidth(4000);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        check(voice.fader().getHeight() < kFaderHeight && voice.fader().getHeight() >= kMinFaderHeight, "足りない分だけフェーダーを短くする", std::to_string(voice.fader().getHeight()));
        check(voice.sendSlider(5)->getBottom() <= voice.pan().getY() && voice.pan().getBottom() <= voice.reverbLineY() && voice.limiter().getBottom() <= voice.fader().getY(), "送る量・パン・内蔵リバーブ・内蔵リミッター・フェーダーが重ならない（仕様書 2.112）");
        check(main.sendStrip(4).fader().getHeight() == kFaderHeight, "センドのトラックのフェーダーはそのまま");
        model.removeSend(5);
        model.removeSend(4);
        model.setVoiceSplit(false);
        model.stereoInput = false;
        model.removeSend(3);
        model.removeSend(2);
        main.refreshNow(0.0f);
        check(voice.fader().getHeight() == kFaderHeight, "センドを減らすとフェーダーの長さが戻る");

        // 入力の列
        main.addSlot(SlotInput);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotInput)
                slot = s.index;
        auto& strip = main.inputStrip(slot);
        // 内蔵リバーブの行は「ずれ調整」の行になった（仕様書 2.142）
        check(strip.trim().isVisible() && strip.trim().getY() >= strip.slots().getBottom(), "入力のトラックには内蔵リバーブの代わりにずれ調整がある（2.142）");
        check(strip.limiter().isVisible() && strip.limiter().getY() >= strip.trim().getBottom(), "入力のトラックにも内蔵リミッターがある");
        const auto inputFilterSize = strip.fx().power().getBounds().withZeroOrigin();
        check(strip.limiter().power().getBounds().withZeroOrigin() == inputFilterSize, "入力のトラックのボタンも内蔵フィルタのボタンと同じ大きさ");
        check(strip.trim().settings().getBounds().withZeroOrigin() == voice.reverb().settings().getBounds().withZeroOrigin() &&
                  strip.trim().getWidth() - strip.trim().settings().getRight() == voice.reverb().getWidth() - voice.reverb().settings().getRight() && strip.trim().getHeight() == voice.reverb().getHeight(),
              "ずれ調整の「設定」は内蔵リバーブの「設定」と同じ大きさと位置（2.142）", strip.trim().settings().getBounds().toString().toStdString());
        check(strip.trim().shownValue() == "0 ms", "ずれ調整の最初の値は 0 ms（2.142）", strip.trim().shownValue().toStdString());
        check(strip.trim().getTooltip().contains(ja("ずれ調整")) && strip.trim().settings().getTooltip().isNotEmpty(), "ずれ調整の行と「設定」に説明文（2.105）");
        click(strip.trim().settings(), strip.trim().settings().getLocalBounds().getCentre());
        auto* trimPanel = main.trimPanel();
        check(trimPanel != nullptr && trimPanel->title() == strip.name() + ja(" のずれ調整"), "「設定」でずれ調整の設定ウィンドウが開く（2.142）");
        if (trimPanel != nullptr) {
            const int before = model.slotTrimMs(slot);
            click(trimPanel->up10(), trimPanel->up10().getLocalBounds().getCentre());
            click(trimPanel->up10(), trimPanel->up10().getLocalBounds().getCentre());
            click(trimPanel->down(), trimPanel->down().getLocalBounds().getCentre());
            check(model.slotTrimMs(slot) == before + 19, "＋10・＋10・−1 で 19 ms（2.142）", std::to_string(model.slotTrimMs(slot)));
            strip.trim().sync();
            check(strip.trim().shownValue() == "+19 ms", "トラックの行に「+19 ms」と出る", strip.trim().shownValue().toStdString());
            for (int i = 0; i < 40; ++i)
                click(trimPanel->down10(), trimPanel->down10().getLocalBounds().getCentre());
            check(model.slotTrimMs(slot) == -300, "−300 ms で止まる（2.142）", std::to_string(model.slotTrimMs(slot)));
            strip.trim().sync();
            check(strip.trim().shownValue() == ja("−300 ms"), "負の値は「−300 ms」", strip.trim().shownValue().toStdString());
            click(trimPanel->reset(), trimPanel->reset().getLocalBounds().getCentre());
            check(model.slotTrimMs(slot) == 0, "「0 に戻す」で 0 ms");
            for (auto* b : {&trimPanel->down10(), &trimPanel->down(), &trimPanel->up(), &trimPanel->up10(), &trimPanel->reset(), &trimPanel->closeButton()})
                check(b->getTooltip().isNotEmpty() && b->getWidth() > 0, "ずれ調整のボタンに説明文（2.105）", b->text().toStdString());
            click(trimPanel->closeButton(), trimPanel->closeButton().getLocalBounds().getCentre());
        }
        strip.trim().sync();
        model.setFolded(foldIdOfSend(slot), true);
        main.refreshNow(0.0f);
        check(!strip.trim().isVisible() && !strip.limiter().isVisible(), "畳むとボタンも隠れる");
        model.setFolded(foldIdOfSend(slot), false);
        model.removeSend(slot);
        main.refreshNow(0.0f);
    }

    // チャンネルストリップの小窓（仕様書 5.9）
    {
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        check(voice.fx().isVisible() && voice.fx().getBottom() <= voice.slots().getY(), "声のトラックに ON/OFF と設定がある");
        check(voice.fx().getHeight() == StripFxRow::kHeight && voice.fx().power().getBottom() <= voice.fx().getHeight(), "説明の文字はなく、行はボタンの高さだけ（2.34）");
        check(!fx.on.load(), "最初は OFF");
        auto& power = voice.fx().power();
        click(power, {power.getWidth() - 3, 5});
        check(fx.on.load(), "ON にできる");
        click(power, {3, 5});
        check(!fx.on.load(), "OFF にできる");
        auto& open = voice.fx().settings();
        click(open, open.getLocalBounds().getCentre());
        auto* panel = dynamic_cast<ChannelStripPanel*>(main.overlay());
        check(panel != nullptr && panel->knobCount() == 5, "設定を押すとつまみが 5 つ出る（リバーブは別の小窓へ・2.23）");
        if (panel != nullptr) {
            bool even = true;
            for (int i = 1; i < panel->knobCount(); ++i)
                even = even && panel->knob(i).getY() == panel->knob(0).getY() && panel->knob(i).getX() - panel->knob(i - 1).getX() == panel->knob(0).getWidth();
            check(even, "つまみが均等に横に並ぶ");
            check(main.getLocalBounds().contains(panel->knob(0).getBounds()) && main.getLocalBounds().contains(panel->knob(4).getBounds()), "窓の中に収まる");
            check(panel->knob(0).title() == ja("ハイパス") && panel->knob(1).title() == ja("エキスパンダー") && panel->knob(2).title() == ja("コンプレッサー") && panel->knob(3).title() == ja("ゲイン") && panel->knob(4).title() == ja("ディエッサー"), "つまみの名前");

            // リバーブ以外の 5 つに「使う」のチェック（v0.25）
            bool fiveHaveUse = true;
            for (int i = 0; i < 5; ++i)
                fiveHaveUse = fiveHaveUse && panel->knob(i).hasUse() && panel->knob(i).used();
            check(fiveHaveUse, "5 つにチェックがあって最初は全部使う");
            {
                auto& comp = panel->knob(2);
                const auto title = comp.titleArea().getCentre();
                const int beforeChanges = model.changedCount;
                click(comp, title);
                check(!fx.compOn.load() && !comp.used() && fx.highPassOn.load() && fx.gainOn.load(), "名前を押すとその部分だけ外れる");
                check(model.changedCount > beforeChanges, "外すと変更として数える（＊と保存）");
                comp.set(40.0f);
                check(fx.compReduction.load() == 40.0f, "外していても回せて値は残る");
                drag(comp, title, title.translated(0, -40));
                check(fx.compReduction.load() == 40.0f, "名前の行をドラッグしても値は動かない");
                comp.mouseDoubleClick(event(comp, title, title, {}, 2));
                check(fx.compReduction.load() == 40.0f, "名前の行のダブルクリックで値は戻らない");
                click(comp, title);
                check(fx.compOn.load() && comp.used(), "もう一度押すと使う");
                comp.set(0.0f);
                auto& deEssKnob = panel->knob(4);
                deEssKnob.toggleUse();
                check(!fx.deEssOn.load(), "ディエッサーも外せる");
                deEssKnob.toggleUse();
            }

            auto& hp = panel->knob(0);
            check(hp.shownText() == "80 Hz", "ハイパスの最初は 80 Hz", hp.shownText().toStdString());
            check(hp.setFromText("120 Hz") && fx.highPassHz.load() == 120.0f && hp.shownText() == "120 Hz", "数字を打ち込める");
            check(hp.setFromText("off") && fx.highPassHz.load() == 0.0f && hp.shownText() == "OFF", "0 は OFF");
            check(hp.setFromText("999") && fx.highPassHz.load() == 150.0f, "150 Hz より上にはならない");
            check(!hp.setFromText("abc") && fx.highPassHz.load() == 150.0f, "読めない言葉では変わらない");
            hp.set(75.0f);
            const auto centre = hp.getLocalBounds().getCentre();
            drag(hp, centre, centre.translated(0, -16));
            check(std::abs(fx.highPassHz.load() - 90.0f) < 0.5f, "上へドラッグで上がる", std::to_string(fx.highPassHz.load()));
            hp.mouseDoubleClick(event(hp, centre, centre, {}, 2));
            check(fx.highPassHz.load() == 80.0f, "ダブルクリックで最初の値に戻る", std::to_string(fx.highPassHz.load()));
            hp.mouseWheelMove(event(hp, centre, centre), {0.0f, 1.0f, false, false, false});
            check(fx.highPassHz.load() > 80.0f, "ホイールで動く");
            hp.set(80.0f);

            auto& ratio = panel->knob(1);
            check(ratio.shownText() == "2.1:1", "エキスパンダーの最初は 2.1:1", ratio.shownText().toStdString());
            check(ratio.setFromText("4:1") && fx.expanderRatio.load() == 4.0f && ratio.shownText() == "4.0:1", "強さを打ち込める");
            check(ratio.setFromText("0.5") && fx.expanderRatio.load() == 1.0f, "1:1 より下にはならない");
            ratio.set(2.1f);

            auto& reduction = panel->knob(2);
            check(reduction.setFromText("50") && fx.compReduction.load() == 50.0f && reduction.shownText() == "50", "コンプレッサーを打ち込める");
            reduction.set(0.0f);

            auto& gain = panel->knob(3);
            check(gain.setFromText("6 dB") && fx.compGainDb.load() == 6.0f && gain.shownText() == "6.0 dB", "ゲインを打ち込める", gain.shownText().toStdString());
            check(gain.setFromText("99") && fx.compGainDb.load() == 30.0f, "ゲインは 30 dB まで");
            gain.set(0.0f);

            auto& deEss = panel->knob(4);
            check(deEss.setFromText(ja("−30 dB")) && fx.deEssThresholdDb.load() == -30.0f && deEss.shownText() == ja("−30.0 dB"), "ディエッサーを打ち込める", deEss.shownText().toStdString());
            deEss.set(-20.0f);

            hp.beginEdit();
            std::vector<juce::TextEditor*> editors;
            findAll(hp, editors);
            check(editors.size() == 1, "数字を押すと打ち込む欄が開く");
            if (!editors.empty())
                editors[0]->setText("100");
            check(main.overlay() == panel, "打ち込む欄を開いても小窓は開いたまま");
            hp.grabKeyboardFocus();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            // 小窓が閉じていたら、つまみはもう消えている。消えた物をさわらない（最終チェックの ASan で見つかった試験の誤り）
            const bool stillOpen = main.overlay() == panel;
            check(stillOpen, "打ち込んだ後にほかへ移っても小窓は開いたまま");
            if (stillOpen) {
                hp.set(80.0f);
                panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            }
            check(main.overlay() == nullptr, "Esc で閉じる");
        }

        // 内蔵リバーブの強さと長さは、内蔵リバーブの行の「設定」で開く小窓（2.23）
        auto& reverbOpen = voice.reverb().settings();
        check(reverbOpen.isVisible(), "内蔵リバーブの行に設定がある");
        click(reverbOpen, reverbOpen.getLocalBounds().getCentre());
        auto* reverbPanel = dynamic_cast<ReverbPanel*>(main.overlay());
        check(reverbPanel != nullptr && reverbPanel->knobCount() == 2, "設定を押すと強さと長さの小窓が出る");
        if (reverbPanel != nullptr) {
            check(reverbPanel->knob(0).title() == ja("強さ") && reverbPanel->knob(1).title() == ja("長さ"), "小窓のつまみの名前");
            check(main.getLocalBounds().contains(reverbPanel->knob(1).getBounds()), "小窓が窓の中に収まる");
            auto& reverbStrength = reverbPanel->knob(0);
            check(reverbStrength.shownText() == "60", "内蔵リバーブの強さの最初は 60（仕様書 2.97）", reverbStrength.shownText().toStdString());
            check(reverbStrength.setFromText("60") && std::abs(fx.reverbAmount.load() - 0.6f) < 1e-6f && reverbStrength.shownText() == "60", "強さを 0〜100 で打ち込める", reverbStrength.shownText().toStdString());
            check(!fx.reverbOn.load(), "強さを動かしても ON にならない");
            check(reverbStrength.setFromText("200") && fx.reverbAmount.load() == 1.0f && reverbStrength.shownText() == "100", "強さは 100 まで");
            {
                const auto dial = reverbStrength.getLocalBounds().getCentre();
                reverbStrength.mouseDoubleClick(event(reverbStrength, dial, dial, {}, 2));
                check(fx.reverbAmount.load() == kReverbStartAmount && reverbStrength.shownText() == "60", "強さのつまみをダブルクリックすると初期値の 60 に戻る（仕様書 2.97）", reverbStrength.shownText().toStdString());
            }
            reverbStrength.set(kReverbStartAmount);

            auto& reverbLength = reverbPanel->knob(1);
            check(reverbLength.shownText() == ja("1.5 秒"), "内蔵リバーブの長さの最初は 1.5 秒", reverbLength.shownText().toStdString());
            check(reverbLength.setFromText(ja("2.5 秒")) && fx.reverbSeconds.load() == 2.5f, "内蔵リバーブの長さを打ち込める");
            check(reverbLength.setFromText("9") && fx.reverbSeconds.load() == 3.0f && reverbLength.setFromText("0") && fx.reverbSeconds.load() == 0.5f, "長さは 0.5〜3 秒");
            reverbLength.set(1.5f);

            reverbPanel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(main.overlay() == nullptr, "内蔵リバーブの小窓も Esc で閉じる");
        }
    }

    // 声の左右別（仕様書 5.5）
    {
        const int before = main.getWidth();
        check(!voice.splitSwitch().isVisible(), "入力が 1 本なら「1 つ／左右別」を出さない");
        check(!voice.meterRight().isVisible(), "入力が 1 本なら音量バーは 1 本");
        model.stereoInput = true;
        main.refreshNow(0.0f);
        check(voice.splitSwitch().isVisible() && !main.voiceStrip(1).isVisible(), "入力が 2 本なら選べる");
        // 「1 つ」でステレオの入力なら音量バーが左右 2 本（仕様書 2.87）
        for (int i = 0; i < 8; ++i)
            main.refreshNow(0.05f);
        {
            auto& left = voice.meter();
            auto& right = voice.meterRight();
            check(right.isVisible() && right.getX() == left.getRight() + 3 && right.getY() == left.getY() && right.getHeight() == left.getHeight(), "「1 つ」でステレオなら音量バーが左右 2 本（2.87）", std::to_string(left.getRight()) + " / " + std::to_string(right.getX()));
            check(left.getX() > voice.fader().getRight() && right.getRight() <= voice.getWidth() - kStripPad, "2 本目もトラックの中に収まる", std::to_string(right.getRight()) + " / " + std::to_string(voice.getWidth()));
            check(left.position() > right.position() && right.position() > 0.0f, "左右で別の大きさが出る", num(left.position()) + " / " + num(right.position()));
        }
        auto& sw = voice.splitSwitch();
        click(sw, {sw.getWidth() - 5, 5});
        check(model.voiceSplit() && main.voiceStrip(1).isVisible(), "「左右別」でトラックが 2 本になる");
        check(!voice.meterRight().isVisible() && !main.voiceStrip(1).meterRight().isVisible(), "左右別ではトラックごとに音量バーは 1 本（2.87）");
        check(main.getWidth() == before + kStripWidth + 8, "窓の幅が増える", std::to_string(main.getWidth()));
        check(voice.pan().isVisible() && main.voiceStrip(1).pan().isVisible(), "パンが出る");
        // 右に VST があるので確かめる
        click(sw, {5, 5});
        auto* confirm = dynamic_cast<ChoicePanel*>(main.overlay());
        check(confirm != nullptr && model.voiceSplit(), "「1 つ」へ戻すときは確かめる");
        if (confirm != nullptr)
            confirm->onChoice(1);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(!model.voiceSplit() && !main.voiceStrip(1).isVisible() && main.getWidth() == before, "「1 つ」へ戻せる");
        check(!voice.pan().isVisible(), "「1 つ」にパンはない");
        check(voice.meterRight().isVisible(), "「1 つ」へ戻すと音量バーは左右 2 本に戻る");
        // 畳んでも左右 2 本
        model.setFolded(foldIdOfVoice(0), true);
        main.refreshNow(0.0f);
        {
            auto& folded = main.voiceStrip(0);
            check(folded.folded() && folded.meter().isVisible() && folded.meterRight().isVisible() && folded.meter().getX() >= 0 && folded.meterRight().getRight() <= folded.getWidth() && folded.meterRight().getX() > folded.meter().getRight(), "畳んでもステレオなら 2 本", std::to_string(folded.meter().getX()) + " / " + std::to_string(folded.meterRight().getRight()) + " / " + std::to_string(folded.getWidth()));
        }
        model.setFolded(foldIdOfVoice(0), false);
        model.stereoInput = false;
        main.refreshNow(0.0f);
        check(!voice.meterRight().isVisible(), "入力を 1 本に戻すと音量バーも 1 本");
    }

    // PC の音の流し方（仕様書 7.5）
    {
        auto& mode = main.master().mode();
        auto& endpoint = main.master().endpoint();
        check(endpoint.isVisible() && mode.text() == ja("別の再生先から取る"), "ふだんは再生先を選ぶ欄がある");
        auto& okeButton = main.monitor().button(OkePost);
        check(!okeButton.blocked() && p.monitorOn[OkePost].load(), "ふだんはPC の音のボタンを押せる");
        mode.onSelect(0);
        main.refreshNow(0.0f);
        check(model.okeDirect() && mode.text() == ja("デスクトップ音声"), "デスクトップ音声を直接を選べる。欄の中は「デスクトップ音声」（仕様書 2.98）", mode.text().toStdString());
        check(!endpoint.isVisible(), "再生先を選ぶ欄が消える");
        check(okeButton.blocked() && main.monitor().button(OkePre).blocked() && main.monitor().button(MasterOut).blocked(), "二重になる 3 つが押せなくなる");
        check(!main.monitor().button(VoicePre).blocked() && !main.monitor().button(ReverbReturn).blocked(), "声とセンドの戻りは押せる");
        check(!main.monitor().button(BgmOut).blocked(), "BGM は Windows の再生先を通らないので押せる");
        click(okeButton, okeButton.getLocalBounds().getCentre());
        check(p.monitorOn[OkePost].load(), "押しても状態は変わらない");
        mode.onSelect(1);
        main.refreshNow(0.0f);
        check(!okeButton.blocked() && p.monitorOn[OkePost].load() && endpoint.isVisible(), "流し方を戻すと元に戻る");
    }

    // WASAPI で動かすときの上の帯（仕様書 2.36）
    {
        TopBar bar(model);
        bar.setSize(1400, 52);
        TopInfo info;
        info.driver = ja("USB マイクの接続（WASAPI）");
        info.wasapi = true;
        bar.update(info);
        check(bar.kindShown() == "WASAPI" && bar.panelButton().text() == ja("サウンド設定"), "WASAPI のときは「WASAPI」と出し、ボタンは Windows のサウンド設定になる");
        info.driver = "Yamaha Steinberg USB ASIO";
        info.wasapi = false;
        bar.update(info);
        check(bar.kindShown() == "ASIO" && bar.panelButton().text() == ja("ASIO 設定"), "ASIO に戻すと「ASIO」と「ASIO 設定」に戻る");
        // OBS のランプは v1.00 から配信の音の列に出す（仕様書 2.103）。上の帯には理由も問題の言葉も出さない（2.98）
        info.problem = ja("試しの問題");
        bar.update(info);
        (void) bar.createComponentSnapshot(bar.getLocalBounds(), false, 1.0f);
        check(bar.tooltipAt({5, 5}).isEmpty() && bar.tooltipAt({bar.getWidth() - 150, bar.getHeight() / 2}).isEmpty(), "上の帯には OBS の理由も問題の言葉も出さない",
              bar.tooltipAt({bar.getWidth() - 150, bar.getHeight() / 2}).toStdString());
        check(TopBar::versionText() == "v" + juce::String(kAppVersion) && juce::String(kAppVersion) == "1.00", "上の帯に出すバージョンは本体のバージョン（v1.00・仕様書 2.103）", TopBar::versionText().toStdString());
        check(bar.versionAreaForTest().getRight() > static_cast<float>(bar.getWidth()) - 160.0f && bar.versionAreaForTest().getRight() < static_cast<float>(bar.getWidth()) - 14.0f,
              "バージョンの表記は「設定」の左隣（仕様書 2.104）", std::to_string(bar.versionAreaForTest().getRight()) + " / " + std::to_string(bar.getWidth()));
    }

    // 設定のタブ（仕様書 2.29）・ホットキー（2.30）・外した VST（2.31）
    {
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr && settings->currentTab() == SettingsPanel::kBasic, "設定は「基本設定」のタブで開く");
        if (settings != nullptr) {
            settings->tabButton(SettingsPanel::kHotkeys).onClick();
            check(settings->currentTab() == SettingsPanel::kHotkeys && settings->hotkeyRowCount() >= 3, "「ホットキー」のタブに切り替わる");
            check(settings->hotkeyRowLabel(0) == ja("マイクのミュート（両方）") && settings->hotkeyRowLabel(1) == ja("マイクのミュート（配信だけ）") && settings->hotkeyRowLabel(2) == ja("マイクのミュート（配信以外）") &&
                      settings->hotkeyRowLabel(3) == ja("PC の音のミュート") && settings->hotkeyRowLabel(4) == ja("マイクの内蔵リバーブ"),
                  "最初からあるトラックのミュート（マイクは 3 つ・仕様書 2.115）と声の内蔵リバーブの行がある");
            int slotRows = 0;
            for (int i = 5; i < settings->hotkeyRowCount(); ++i)
                if (settings->hotkeyRowLabel(i).endsWith(ja("」のミュート")))
                    ++slotRows;
            check(slotRows == static_cast<int>(model.sends().size()), "足したトラックごとにミュートの行がある", std::to_string(slotRows));
            int monitorRows = 0;
            for (int i = 0; i < settings->hotkeyRowCount(); ++i)
                if (settings->hotkeyRowLabel(i).startsWith(ja("モニター：")))
                    ++monitorRows;
            check(monitorRows == 5 + static_cast<int>(model.sends().size()), "モニターのボタンの行が全部ある（仕様書 2.52）", std::to_string(monitorRows));
            settings->keyButton(3).onClick();
            check(settings->capturing() == kHotkeyOkeMute && model.hotkeysPaused && settings->keyButton(3).text() == ja("キーを押してください"), "押すとキーを待つ。その間はホットキーを止める");
            settings->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            check(settings->capturing() == kHotkeyOkeMute && main.overlay() == settings, "入れている間は keyPressed の Esc で設定を閉じない");
            model.demoKeys({'M'});
            settings->keyCaptureWatch().pollForTest();
            check(settings->capturing() < 0 && !model.hotkeysPaused && model.hotkeys[kHotkeyOkeMute] == "M" && settings->keyButton(3).text() == "M",
                  "文字のキーだけでも入る（仕様書 2.101）", settings->keyButton(3).text().toStdString());
            check(settings->clearButton(3).isVisible(), "入れたキーは × で外せる");
            settings->keyButton(4).onClick();
            model.demoKeys({vk::rcontrol});
            settings->keyCaptureWatch().pollForTest();
            check(model.hotkeys[kHotkeyVoiceReverb] == "Ctrl", "Ctrl だけでも入る。右の Ctrl も「Ctrl」", model.hotkeys[kHotkeyVoiceReverb].toStdString());
            // 同じキーを入れても断らない。被っている行に鎖のマーク（2026-11-16 ゆるいこ）
            settings->keyButton(4).onClick();
            model.demoKeys({'M'});
            settings->keyCaptureWatch().pollForTest();
            check(model.hotkeys[kHotkeyVoiceReverb] == "M" && settings->hotkeyNote().contains(ja("そのまま届きます")), "同じキーでも断らない・警告も出さない", settings->hotkeyNote().toStdString());
            check(settings->chainMark(3).isVisible() && settings->chainMark(4).isVisible() && settings->chainMark(3).getTooltip().contains(ja("一緒に動きます")) && !settings->chainMark(0).isVisible(),
                  "被っている行に鎖のマーク。被っていない行には出さない", settings->chainMark(3).getTooltip().toStdString());
            settings->clearButton(3).onClick();
            check(model.hotkeys.count(kHotkeyOkeMute) == 0 && settings->keyButton(3).text() == ja("キーなし") && !settings->chainMark(4).isVisible(), "× でキーが外れ、鎖のマークも消える");
            settings->clearButton(4).onClick();
            // 4 つは入れない
            settings->keyButton(4).onClick();
            model.demoKeys({'A', 'B', 'C', 'D'});
            settings->keyCaptureWatch().pollForTest();
            check(settings->hotkeyNote() == KeyCaptureWatch::tooManyText() && model.hotkeys.count(kHotkeyVoiceReverb) == 0, "4 つ押したら入れない", settings->hotkeyNote().toStdString());

            model.excluded = {{"C:\\VST3\\WaveShell1-VST3 17.1_x64.vst3", "WaveShell1-VST3 17.1_x64.vst3", ja("時間が掛かりすぎました")}};
            settings->tabButton(SettingsPanel::kVst).onClick();
            check(settings->currentTab() == SettingsPanel::kVst && settings->excludedRowCount() == 1, "「VST」のタブに外した VST が 1 本ずつの行で並ぶ");
            settings->rescanOneButton(0).onClick();
            check(model.rescannedPath.endsWith("WaveShell1-VST3 17.1_x64.vst3"), "「これだけ調べ直す」でその 1 本を調べ直す");
            settings->tabButton(SettingsPanel::kVst).onClick();
            check(settings->singleNote().contains(ja("を調べています")) && settings->cancelSingleButton().isVisible(), "調べている様子と「やめる」を出す", settings->singleNote().toStdString());
            settings->cancelSingleButton().onClick();
            settings->tabButton(SettingsPanel::kVst).onClick();
            check(settings->singleNote().contains(ja("やめました")) && !settings->cancelSingleButton().isVisible(), "やめると結果を出す", settings->singleNote().toStdString());
            model.excluded.clear();
            settings->tabButton(SettingsPanel::kBasic).onClick();
            settings->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        }
    }

    // 詳しい情報（仕様書 10.7）
    {
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr, "設定を開ける");
        if (settings != nullptr && settings->onDetails)
            settings->onDetails();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        check(dynamic_cast<DetailsPanel*>(main.overlay()) != nullptr, "設定から詳しい情報を開ける");
        auto* editor = main.overlay() != nullptr ? findFirst<juce::TextEditor>(*main.overlay()) : nullptr;
        check(editor != nullptr && editor->getText().contains(ja("負荷")), "数字はここに出す");
        // 微調整はどちらの流し方でも出す。−10・−1・＋1・＋10（2.22）
        const auto pressTrim = [&](int width, int nth) {
            std::vector<BoxButton*> buttons;
            if (main.overlay() != nullptr)
                findAll(*main.overlay(), buttons);
            int seen = 0;
            for (auto* b : buttons)
                if (b->isVisible() && b->getWidth() == width && b->getX() > 0 && b->onClick && seen++ == nth) {
                    b->onClick();
                    return;
                }
        };
        pressTrim(44, 1);   // ＋10
        check(model.directTrimMs() == 10.0, "別の再生先から取るときも微調整を変えられる（＋10）", num(model.directTrimMs()));
        model.setDirectTrimMs(0.0);
        model.setOkeDirect(true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
        pressTrim(40, 0);   // −1
        check(model.directTrimMs() == -1.0, "直接流すときも微調整を変えられる（−1）", num(model.directTrimMs()));
        model.setOkeDirect(false);
        model.setDirectTrimMs(0.0);
        main.refreshNow(0.0f);
    }

    // VST の一覧
    main.showPicker(Column::Voice);
    if (auto* picker = dynamic_cast<PluginPicker*>(main.overlay())) {
        check(picker->getNumRows() == 3, "VST の一覧に全部出る", std::to_string(picker->getNumRows()));
        juce::TextEditor* filter = nullptr;
        for (auto* child : picker->getChildren())
            if (auto* t = dynamic_cast<juce::TextEditor*>(child))
                filter = t;
        if (filter != nullptr) {
            filter->setText("stream", true);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(picker->getNumRows() == 2, "名前の頭で絞り込める（大文字と小文字を区別しない）", std::to_string(picker->getNumRows()));
            filter->setText("STREAM E", true);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(picker->getNumRows() == 1, "続けて打つと 1 本に絞れる", std::to_string(picker->getNumRows()));
            filter->setText("ess", true);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(picker->getNumRows() == 0, "名前の途中に含まれるだけのものは出さない（仕様書 2.44）", std::to_string(picker->getNumRows()));
            filter->setText("yuruico", true);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(picker->getNumRows() == 0, "作者名では絞り込まない", std::to_string(picker->getNumRows()));
            filter->setText("awak", true);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            model.log.clear();
            filter->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
            juce::MessageManager::getInstance()->runDispatchLoopUntil(160);
            check(model.log.joinIntoString(",") == "add Awakening", "Return で先頭を足せる", model.log.joinIntoString(",").toStdString());
        }
    }

    // 実際の操作と同じ順で足す：「＋ VST」を押して、一覧の行を押す
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
        // PC の音の列は VST が 1 本もない形もある。最初に使うときは全部の列がこの状態になる。
        // 空の列でボタンが動かない不具合があった（2026-11-05 ゆるいこの指摘）
        model.okeEmpty = true;
        main.master().okeSlots().refresh();
        auto* add = findFirst<AddButton>(main.master().okeSlots());
        check(add != nullptr && add->isVisible(), "VST がないトラックにも「＋ VST」がある");
        if (add != nullptr)
            click(*add, add->getLocalBounds().getCentre());
        auto* picker = dynamic_cast<PluginPicker*>(main.overlay());
        check(picker != nullptr, "VST がないトラックでも押すと一覧が開く");
        if (picker != nullptr) {
            juce::ListBox* listBox = nullptr;
            for (auto* child : picker->getChildren())
                if (auto* l = dynamic_cast<juce::ListBox*>(child))
                    listBox = l;
            // 2 行目（1 行 30 ピクセル）。getComponentForRowNumber は自作の行にしか使えない
            auto* row = listBox != nullptr ? listBox->getComponentAt(listBox->getWidth() / 2, 45) : nullptr;
            check(row != nullptr && row != listBox, "一覧に行の部品がある", row != nullptr ? row->getName().toStdString() + " " + std::to_string(row->getHeight()) : std::string("なし"));
            model.log.clear();
            if (row != nullptr)
                click(*row, row->getLocalBounds().getCentre());
            // 窓が描かれるまで待ってから読み込む
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            auto* busy = dynamic_cast<BusyPanel*>(main.overlay());
            check(busy != nullptr && busy->text().contains("Stream De-Esser"), "読み込みの間は「読み込み中」の窓を出す", busy != nullptr ? busy->text().toStdString() : std::string());
            check(model.log.isEmpty(), "窓を出してから読み込む");
            juce::MessageManager::getInstance()->runDispatchLoopUntil(160);
            check(model.log.joinIntoString(",") == "add Stream De-Esser", "一覧の行を押すと足せる", model.log.joinIntoString(",").toStdString());
            check(main.overlay() == nullptr, "読み終えると窓が閉じる");
        }
        model.okeEmpty = false;
    }

    // VST を調べている間
    {
        model.scanDemo = {true, 12, 207, 0};
        main.refreshNow(0.0f);
        main.showPicker(Column::Voice);
        auto* picker = dynamic_cast<PluginPicker*>(main.overlay());
        check(picker != nullptr && picker->getNumRows() == 3, "調べている間も一覧を開ける");
        if (picker != nullptr) {
            const auto first = picker->rowNameForTest(0);
            model.extraPlugin = "AAA";
            juce::MessageManager::getInstance()->runDispatchLoopUntil(450);
            check(picker->getNumRows() == 4 && picker->rowNameForTest(0) == first && picker->rowNameForTest(3) == "AAA", "増えた分は後ろへ足して、押そうとした行を動かさない", picker->rowNameForTest(0).toStdString());
            model.scanDemo = {};
            juce::MessageManager::getInstance()->runDispatchLoopUntil(450);
            check(picker->getNumRows() == 4 && picker->rowNameForTest(0) == "AAA", "調べ終えると名前の順に戻す", picker->rowNameForTest(0).toStdString());
        }
        model.extraPlugin.clear();
        main.showSettings();
    }

    // 重ねる画面
    main.showSettings();
    check(main.overlay() != nullptr, "設定を開ける");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    main.showPicker(Column::Master);
    check(main.overlay() != nullptr, "VST の一覧を開ける");
    bool chosen = false;
    bool safe = false;
    main.showCrashPanel("Example", [&](bool s) {
        chosen = true;
        safe = s;
    });
    if (auto* panel = dynamic_cast<CrashPanel*>(main.overlay())) {
        panel->onChoice(true);
        check(chosen && safe, "「VST を読み込まずに開く」を選べる");
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
}

// セーブデータの画面の流れ（仕様書 10.9・11.1）。中身は VST の試験で確かめる
void testSaves()
{
    std::puts("セーブデータの画面");
    const auto settle = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil(160); };
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& bar = main.saveBar();
    check(bar.shownName() == ja("歌枠"), "開いている名前を出す", bar.shownName().toStdString());

    model.saveInfo.modified = true;
    bar.update();
    check(bar.shownName() == ja("歌枠 ＊"), "変更があると ＊ を付ける", bar.shownName().toStdString());

    click(bar.saveButton(), bar.saveButton().getLocalBounds().getCentre());
    check(!model.saveInfo.modified && main.overlay() == nullptr && bar.shownName() == ja("歌枠"), "保存は確認を出さずに上書きする");

    // 変更がなければ確認を出さない
    main.requestSwitch(ja("雑談"));
    check(dynamic_cast<ChoicePanel*>(main.overlay()) == nullptr, "変更がなければ確認を出さない");
    settle();
    check(model.saveInfo.current == ja("雑談") && main.overlay() == nullptr, "切り替わって、切り替え中の表示が消える", model.saveInfo.current.toStdString());

    // やめる
    model.saveInfo.modified = true;
    main.requestSwitch(ja("歌枠"));
    auto* choice = dynamic_cast<ChoicePanel*>(main.overlay());
    check(choice != nullptr, "変更があれば確認を出す");
    if (choice != nullptr)
        choice->onChoice(0);
    settle();
    check(model.saveInfo.current == ja("雑談") && model.saveInfo.modified && main.overlay() == nullptr, "やめると何も変わらない");

    // 保存せず切り替える
    main.requestSwitch(ja("歌枠"));
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(1);
    settle();
    check(model.saveInfo.current == ja("歌枠") && main.overlay() == nullptr, "保存せず切り替える");

    // 保存して切り替える。保存に失敗したら切り替えない
    model.saveInfo.modified = true;
    model.savesWork = false;
    main.requestSwitch(ja("雑談"));
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(2);
    settle();
    check(model.saveInfo.current == ja("歌枠") && dynamic_cast<ChoicePanel*>(main.overlay()) != nullptr, "保存に失敗したら切り替えずに知らせる");
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(0);
    settle();
    model.savesWork = true;
    main.requestSwitch(ja("雑談"));
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(2);
    settle();
    check(model.saveInfo.current == ja("雑談") && !model.saveInfo.modified, "保存して切り替える");

    // 読めないセーブデータ
    model.savesWork = false;
    main.requestSwitch(ja("歌枠"));
    settle();
    check(model.saveInfo.current == ja("雑談") && dynamic_cast<ChoicePanel*>(main.overlay()) != nullptr, "読めなければ今の音のまま知らせる");
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(0);
    settle();
    model.savesWork = true;

    // 名前を聞く
    model.saveInfo.current.clear();
    model.saveInfo.modified = false;
    bar.update();
    check(bar.shownName() == ja("名前なし"), "何も開いていなければ「名前なし」");
    click(bar.saveButton(), bar.saveButton().getLocalBounds().getCentre());
    auto* name = dynamic_cast<SaveNamePanel*>(main.overlay());
    check(name != nullptr, "何も開いていなければ「保存」で名前を聞く");
    if (name != nullptr) {
        check(name->title() == ja("名前を付けて保存"), "何も開いていなければ見出しは「名前を付けて保存」", name->title().toStdString());
        name->setNameForTest("  ");
        check(name->message().isNotEmpty(), "空の名前は受けない");
        name->setNameForTest("a/b");
        check(name->message().isNotEmpty(), "ファイル名に使えない文字は受けない");
        name->setNameForTest("a.");
        check(name->message().isNotEmpty(), "最後の . は受けない");
        for (const auto* reserved : {"con", "NUL", "com1", "Lpt9.old"}) {
            name->setNameForTest(reserved);
            check(name->message().isNotEmpty() && model.saveInfo.current.isEmpty(), "Windows が使っている名前は受けない", reserved);
        }
        name->setNameForTest(juce::String::repeatedString("a", SaveNamePanel::kMaxNameLength + 1));
        check(name->message().isNotEmpty() && model.saveInfo.current.isEmpty(), "長すぎる名前は受けない");
        name->setNameForTest(ja("歌枠"));
        check(name->message().isNotEmpty() && model.saveInfo.current.isEmpty(), "同じ名前は上書きしてよいかを聞く");
        name->confirmForTest();
        check(model.saveInfo.current == ja("歌枠"), "もう一度押すと上書きする");
    }
    settle();
    check(main.overlay() == nullptr, "保存すると名前の画面が閉じる");

    // 複製する（仕様書 2.51）。今の状態を別の名前で残して、それを開く
    main.showSaveName();
    if (auto* n = dynamic_cast<SaveNamePanel*>(main.overlay())) {
        check(n->title() == ja("「歌枠」を複製する"), "開いているものがあれば見出しは「複製する」", n->title().toStdString());
        n->setNameForTest(ja("歌枠2"));
        check(model.saveInfo.current == ja("歌枠2"), "複製すると新しい名前のものを開く");
    }
    settle();
    main.showSaveName();
    if (auto* n = dynamic_cast<SaveNamePanel*>(main.overlay())) {
        n->setNameForTest(ja("歌枠"));
        n->confirmForTest();
    }
    settle();

    // これから入れるバックアップの名前では保存させない。入れた瞬間に上書きされて今の状態が消えた（検査・2026-11-12）
    main.showSaveName({}, "Backup");
    if (auto* n = dynamic_cast<SaveNamePanel*>(main.overlay())) {
        n->setNameForTest("backup");
        check(n->message().isNotEmpty() && model.saveInfo.current == ja("歌枠"), "これから入れるバックアップと同じ名前では保存しない（大文字と小文字も同じに見る）", n->message().toStdString());
        n->confirmForTest();
        check(model.saveInfo.current == ja("歌枠"), "もう一度押しても上書きしない");
        n->setNameForTest(ja("歌枠"));
        n->confirmForTest();
    }
    settle();

    // 名前を変える。同じ名前には変えられない
    main.showRename();
    if (auto* n = dynamic_cast<SaveNamePanel*>(main.overlay())) {
        n->setNameForTest(ja("雑談"));
        check(n->message().isNotEmpty() && model.saveInfo.current == ja("歌枠"), "別のものと同じ名前には変えられない");
        n->setNameForTest(ja("本番"));
        check(model.saveInfo.current == ja("本番"), "名前を変える");
    }
    settle();

    // 削除
    main.showDeleteConfirm();
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(0);
    settle();
    check(model.saveInfo.current == ja("本番"), "やめると削除しない");
    main.showDeleteConfirm();
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(1);
    settle();
    bar.update();
    check(model.saveInfo.current.isEmpty() && bar.shownName() == ja("名前なし ＊"), "削除すると「名前なし ＊」になる", bar.shownName().toStdString());

    // 今開いているセーブデータへバックアップを上書きするときは、同じ名前へは保存させない。
    // 「保存して切り替える」で保存した直後にバックアップで上書きされて、変更が消えた（v0.34 の検査 2 回目）
    model.saveInfo.current = ja("雑談");
    model.saveInfo.modified = true;
    bool installed = false;
    main.requestSwitch(ja("雑談"), [&] {
        installed = true;
        return true;
    });
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay())) {
        check(c->buttonText(2) == ja("名前を付けて保存") && c->text().contains(ja("別の名前")), "今開いているものへ上書きするときは「名前を付けて保存」", c->buttonText(2).toStdString());
        c->onChoice(2);
    } else {
        check(false, "試験の前提：確かめが出る");
    }
    settle();
    auto* asName = dynamic_cast<SaveNamePanel*>(main.overlay());
    check(asName != nullptr && !installed && model.saveInfo.current == ja("雑談"), "同じ名前へは保存せずに名前を聞く");
    if (asName != nullptr) {
        asName->setNameForTest(ja("雑談"));
        check(asName->message().isNotEmpty() && !installed, "入れるバックアップと同じ名前では保存しない", asName->message().toStdString());
        asName->setNameForTest(ja("雑談の控え"));
    }
    settle();
    check(installed && model.saveInfo.current == ja("雑談"), "別の名前で残してからバックアップを入れて切り替える", model.saveInfo.current.toStdString());
    // 名前のない状態から切り替えるときも、切り替える先の名前では保存させない（v0.34 の検査 3 回目）
    model.saveInfo.current.clear();
    model.saveInfo.modified = true;
    main.requestSwitch(ja("歌枠"));
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay()))
        c->onChoice(2);
    settle();
    if (auto* n = dynamic_cast<SaveNamePanel*>(main.overlay())) {
        n->setNameForTest(ja("歌枠"));
        check(n->message().isNotEmpty() && model.saveInfo.current.isEmpty(), "切り替える先と同じ名前では保存しない", n->message().toStdString());
        n->setNameForTest(ja("歌枠の前"));
    } else {
        check(false, "試験の前提：名前を聞く");
    }
    settle();
    check(model.saveInfo.current == ja("歌枠"), "別の名前で残してから切り替える", model.saveInfo.current.toStdString());
    // 別のセーブデータへ入れるときは今までどおり「保存して切り替える」
    model.saveInfo.modified = true;
    main.requestSwitch(ja("雑談"), [] { return true; });   // 今開いているのは「歌枠」
    if (auto* c = dynamic_cast<ChoicePanel*>(main.overlay())) {
        check(c->buttonText(2) == ja("保存して切り替える"), "別のものへ入れるときは「保存して切り替える」のまま", c->buttonText(2).toStdString());
        c->onChoice(0);
    }
    settle();
}

void testFiles()
{
    std::puts("保存のファイル");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-files");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto target = folder.getChildFile("target.xml");
    const auto temp = folder.getChildFile("temp.xml");
    target.replaceWithText("old");
    temp.replaceWithText("new");
    check(replaceFileWith(temp, target) && target.loadFileAsString() == "new" && !temp.existsAsFile(), "新しい中身に置き換わる");

    // 他のプログラムが一瞬開いていても置き換える。実機ではこれで設定が保存されていなかった
    temp.replaceWithText("second");
    HANDLE locked = CreateFileW(target.getFullPathName().toWideCharPointer(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    check(locked != INVALID_HANDLE_VALUE, "試験の前提：他のプログラムがファイルを開いている");
    std::thread unlock([locked] {
        Sleep(60);
        CloseHandle(locked);
    });
    const bool waited = replaceFileWith(temp, target);
    unlock.join();
    check(waited && target.loadFileAsString() == "second", "一瞬開かれていても置き換わる");

    // 開かれたままなら失敗を返し、古い中身と一時ファイルが残る
    temp.replaceWithText("third");
    HANDLE held = CreateFileW(target.getFullPathName().toWideCharPointer(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    const bool failed = !replaceFileWith(temp, target);
    CloseHandle(held);
    check(failed && target.loadFileAsString() == "second" && temp.existsAsFile(), "置き換えられなければ失敗を返して古い中身を残す");

    AppLog::instance().open(folder.getChildFile("app.log"));
    AppLog::instance().write("hello");
    AppLog::instance().open(folder.getChildFile("other.log"));
    check(folder.getChildFile("app.log").loadFileAsString().contains("hello"), "動作の記録が残る");
    folder.deleteRecursively();

    // パッケージのアプリから起動すると %APPDATA% が振り向けられて、JUCE の置き換えが必ず失敗し、1 回に 0.5 秒かかった（実機）。
    // 同じ場所で確かめる。前回の一時ファイルが残っていても保存できて、画面を止めない
    const auto roaming = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("unleashing-test-files");
    roaming.deleteRecursively();
    roaming.createDirectory();
    const auto saved = roaming.getChildFile("session.xml");
    const auto leftover = roaming.getChildFile("session.xml.tmp");
    writeTextFile(saved, "old");
    // 振り向けられた場所ではコピーになるので 1 回 80 ms ほどかかる。JUCE の置き換えの失敗は 1 回 500 ms 以上（毎回起きる）。
    // 同じ形を 3 回測って一番短い値で比べる。前は 1 回だけ測っていて、録画やほかの作る処理でディスクが重い間は 400 ms に近づいた
    // （ふだん 42〜67 ms・重い間に 386 ms）。失敗は毎回起きるので、一番短い値でも見つけられる（最終チェック 1 回目の H13）
    bool savedOk = true;
    double savedMs = 1.0e9;
    std::string rounds;
    for (int round = 0; round < 3; ++round) {
        writeTextFile(leftover, "stale");   // 前回の一時ファイルが残っている形で毎回測る
        const double started = PcCapture::qpcSeconds();
        const bool first = writeTextAtomically(saved, "new1");
        const bool second = writeTextAtomically(saved, "new2");
        const double ms = (PcCapture::qpcSeconds() - started) * 1000.0;
        savedOk = savedOk && first && second && saved.loadFileAsString() == "new2" && !leftover.existsAsFile();
        savedMs = std::min(savedMs, ms);
        rounds += num(static_cast<float>(ms), round == 0 ? "%.1f" : " / %.1f");
    }
    check(savedOk, "%APPDATA% で何度でも保存できる");
    check(savedMs < 400.0, "保存で画面を止めない（2 回で 400 ms 未満・3 回測って一番短い値）", num(static_cast<float>(savedMs), "%.1f ms") + "（" + rounds + " ms）");

    const auto flag = roaming.getChildFile("running.flag");
    check(writeTextFile(flag, "a long first text") && writeTextFile(flag, "b") && flag.loadFileAsString() == "b", "印のファイルを上書きできて前の中身が残らない");

    // 前の版が残した一時ファイルを片付ける。ほかのファイルは消さない
    for (const char* name : {"session.tmp.xml", "settings.tmp.xml", "session.tmp_temp98579664.xml", ".running_temp12.flag", "catalog.xml.tmp"})
        writeTextFile(roaming.getChildFile(name), "x");
    removeOldTempFiles(roaming);
    const auto kept = roaming.findChildFiles(juce::File::findFiles, false);
    juce::StringArray names;
    for (const auto& f : kept)
        names.add(f.getFileName());
    names.sort(true);
    check(names.joinIntoString(" ") == "running.flag session.xml", "残った一時ファイルだけを片付ける", names.joinIntoString(" ").toStdString());
    roaming.deleteRecursively();
}

// 本物の WASAPI で確かめる。音は出さず、再生先の音を読むだけ
void testCapture()
{
    std::puts("PC の音の取得（仕様書 7.4）");
    const auto endpoints = PcCapture::listEndpoints();
    check(!endpoints.empty(), "Windows の再生先の一覧が読める", std::to_string(endpoints.size()) + " 個");
    if (endpoints.empty())
        return;

    PcInput input;
    PcCapture capture;
    capture.start(input);
    check(capture.status() == PcCapture::Status::NotSelected, "選ぶまでは何もしない");

    // 音のスレッドの代わり
    std::atomic<bool> stop{false};
    std::atomic<long long> pulls{0};
    std::atomic<long long> skipped{0};
    std::thread audio([&] {
        std::vector<float> l(2048), r(2048);
        while (!stop.load()) {
            if (capture.beginPull()) {
                input.pull(l.data(), r.data(), 256, PcCapture::qpcSeconds());
                capture.endPull();
                ++pulls;
            } else {
                ++skipped;
            }
            Sleep(2);
        }
    });

    const auto waitFor = [&](PcCapture::Status wanted, int ms) {
        for (int waited = 0; waited < ms; waited += 20) {
            if (capture.status() == wanted)
                return true;
            Sleep(20);
        }
        return capture.status() == wanted;
    };

    capture.setOutputFormat(48000.0, 256);
    capture.setEndpoint(endpoints.front().id);
    check(waitFor(PcCapture::Status::Connected, 2000), "再生先につながる", endpoints.front().name.toStdString());

    // 動いたまま形式を変えても壊れない
    long long before = pulls.load();
    for (const auto& [rate, block] : std::vector<std::pair<double, int>>{{44100.0, 128}, {96000.0, 512}, {48000.0, 256}, {48000.0, 1024}}) {
        capture.setOutputFormat(rate, block);
        Sleep(150);
    }
    check(waitFor(PcCapture::Status::Connected, 2000) && pulls.load() > before, "動いたまま形式を変えられる", "読んだ回数 " + std::to_string(pulls.load() - before));
    Sleep(100);
    before = pulls.load();
    Sleep(100);
    check(pulls.load() > before, "形式を変えた後も読める");

    // 同じ形式なら開き直さない
    const auto connectedBefore = capture.status();
    capture.setOutputFormat(48000.0, 1024);
    before = skipped.load();
    Sleep(100);
    check(connectedBefore == PcCapture::Status::Connected && skipped.load() == before, "同じ形式なら取得をやり直さない");

    // 消えた再生先は見つからないと出し、別の再生先へ移らない
    capture.setEndpoint("{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}");
    check(waitFor(PcCapture::Status::Missing, 2000), "再生先がなければ「見つかりません」");
    check(capture.endpoint().contains("00000000-0000"), "勝手に別の再生先へ移らない");
    capture.setEndpoint(endpoints.front().id);
    check(waitFor(PcCapture::Status::Connected, 3000), "戻ればつなぎ直す");

    capture.setEndpoint({});
    check(waitFor(PcCapture::Status::NotSelected, 2000), "選ぶのをやめられる");

    // デスクトップ音声を直接（仕様書 7.5・6.7）。Windows の既定の再生先へつなぐ
    capture.setDirect(true);
    check(waitFor(PcCapture::Status::Connected, 3000), "既定の再生先につながる", capture.connectedName().toStdString());
    before = pulls.load();
    Sleep(100);
    check(pulls.load() > before, "つないでいる間も受け取りを止めない");
    capture.setDirect(false);
    capture.setEndpoint(endpoints.front().id);
    check(waitFor(PcCapture::Status::Connected, 3000), "流し方を戻せる");
    capture.setEndpoint({});

    stop.store(true);
    audio.join();
    capture.stop();
    check(true, "止めるときに固まらない");
}

} // namespace

// × で閉じたときと Windows の起動時（仕様書 2.37・2.38）
void testTraySettings()
{
    std::puts("× でトレイにしまう・Windows の起動時に開く（仕様書 2.37・2.38）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    main.showSettings();
    auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
    check(settings != nullptr, "設定を開く");
    if (settings == nullptr)
        return;
    auto& quits = settings->closeQuitsButton();
    auto& tray = settings->closeToTrayButton();
    auto& off = settings->startupOffButton();
    auto& on = settings->startupOnButton();
    check(quits.isVisible() && tray.isVisible() && off.isVisible() && on.isVisible(), "「基本設定」に 2 つの欄がある");
    check(quits.accent() && !tray.accent() && off.accent() && !on.accent(), "最初はどちらも切（× で終わる・起動時に開かない）");
    tray.onClick();
    check(model.trayOn && tray.accent() && !quits.accent(), "「トレイにしまう」を選べる");
    quits.onClick();
    check(!model.trayOn && quits.accent(), "「終了する」に戻せる");
    on.onClick();
    check(model.startupOn && on.accent() && settings->startupText().contains(ja("ショートカット")), "「開く」でスタートアップに入る", settings->startupText().toStdString());
    model.startupDisabled = true;
    settings->refreshNow();
    check(settings->startupText() == ja("タスクマネージャーで無効になっています"), "タスクマネージャーで無効にしたら欄に出す");
    model.startupDisabled = false;
    off.onClick();
    check(!model.startupOn && off.accent() && settings->startupText().isEmpty(), "「OFF」で外す");
    check(off.text() == "OFF" && on.text() == ja("開く"), "ボタンは「OFF」と「開く」（説明書 15-4 と 17-2・仕様書 2.133）", off.text().toStdString());
    model.startupRefusal = ja("スタートアップに登録できませんでした");
    on.onClick();
    check(!model.startupOn && off.accent() && settings->startupText() == model.startupRefusal, "できなかったら理由を出す");
    check(tray.getX() > quits.getRight() && on.getX() > off.getRight() && off.getY() >= quits.getBottom() + 8, "ボタンが重ならない");
    settings->tabButton(SettingsPanel::kVst).onClick();
    check(!quits.isVisible() && !on.isVisible(), "ほかのタブでは出さない");
}

// 設定の「制作者について」（仕様書 2.94）。本物のクリップボードとブラウザーには触らない
void testAboutTab()
{
    std::puts("設定の「制作者について」（仕様書 2.94）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    main.showSettings();
    auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
    check(settings != nullptr, "設定を開く");
    if (settings == nullptr)
        return;
    juce::StringArray copied, opened;
    juce::File folderOpened;
    settings->copyText = [&](const juce::String& t) { copied.add(t); };
    settings->openLink = [&](const juce::String& u) { opened.add(u); };
    settings->openFolder = [&](const juce::File& f) { folderOpened = f; };
    auto& tab = settings->tabButton(SettingsPanel::kAbout);
    auto& vstTab = settings->tabButton(SettingsPanel::kVst);
    check(tab.text() == ja("制作者について") && tab.getX() > vstTab.getRight() && tab.getRight() <= settings->panelBounds().getRight() - 20, "タブは「VST」の右", std::to_string(tab.getX()) + " " + std::to_string(tab.getRight()));
    check(tab.getWidth() >= tab.preferredWidth(), "タブの名前が欠けない", std::to_string(tab.getWidth()) + " / " + std::to_string(tab.preferredWidth()));
    check(!settings->copyMailButton().isVisible() && !settings->xButton().isVisible(), "ほかのタブでは出さない");
    tab.onClick();
    check(settings->currentTab() == SettingsPanel::kAbout && tab.accent(), "タブを開ける");
    auto& copy = settings->copyMailButton();
    auto& x = settings->xButton();
    auto& yt = settings->youTubeButton();
    auto& lic = settings->licensesButton();
    check(copy.isVisible() && x.isVisible() && yt.isVisible() && lic.isVisible(), "コピーと X と YouTube とライセンスのボタンが出る");
    check(x.text() == "X" && yt.text() == "YouTube" && copy.text() == ja("コピー"), "ボタンは文字（ロゴは使わない）");
    copy.onClick();
    check(copied.size() == 1 && copied[0] == "yuruicovaisravana@gmail.com" && settings->mailCopiedShown(), "コピーでメールアドレスを写して「写しました」を出す", copied.joinIntoString(",").toStdString());
    x.onClick();
    yt.onClick();
    check(opened.size() == 2 && opened[0] == "https://x.com/yuru_creation" && opened[1] == "https://www.youtube.com/@yuru_creation", "X と YouTube のページを開く", opened.joinIntoString(",").toStdString());
    // licenses フォルダーがなければ押せない。あれば開く
    const auto missing = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-no-licenses");
    missing.deleteRecursively();
    settings->licensesFolder = missing;
    settings->refreshNow();
    check(!lic.isEnabled(), "licenses フォルダーがなければ押せない");
    missing.createDirectory();
    settings->refreshNow();
    lic.onClick();
    check(lic.isEnabled() && folderOpened == missing, "licenses フォルダーを開く");
    missing.deleteRecursively();
    // 並び：ボタンが重ならず、全部が下の帯（版と閉じる）より上に収まる
    const auto area = settings->aboutTextArea();
    check(copy.getY() > area.getY() + 100 && x.getY() > copy.getBottom() && yt.getX() > x.getRight() && lic.getY() > x.getBottom() + 100, "上から文・メール・リンク・権利表記の順", std::to_string(copy.getY()) + " " + std::to_string(x.getY()) + " " + std::to_string(lic.getY()));
    check(area.getBottom() <= settings->panelBounds().getBottom() - 64 && copy.getRight() <= area.getRight(), "下の帯と重ならない", std::to_string(area.getBottom()) + " / " + std::to_string(settings->panelBounds().getBottom() - 64));
    // 不具合報告（仕様書 2.138）。ライセンスのボタンの下。URL は押すと開き、横の「コピー」で写す
    {
        auto& link = settings->discordLink();
        auto& copyUrl = settings->copyDiscordButton();
        const juce::String url = "https://discord.gg/dnhRFjDcDf";
        check(link.isVisible() && copyUrl.isVisible() && link.text() == url && copyUrl.text() == ja("コピー"), "Discord の URL とコピーのボタンが出る", link.text().toStdString());
        check(link.getY() > lic.getBottom() + 40 && copyUrl.getX() > link.getRight() && link.getWidth() >= link.idealWidth() && area.contains(copyUrl.getBounds()),
              "ライセンスのボタンの下に見出しと文と URL。URL は欠けずにコピーは右", std::to_string(link.getY()) + " " + std::to_string(lic.getBottom()) + " " + std::to_string(link.getWidth()));
        check(link.getMouseCursor() == juce::MouseCursor(juce::MouseCursor::PointingHandCursor) && link.getTooltip().contains("Discord") && copyUrl.getTooltip().isNotEmpty(), "URL は指の形のカーソルで説明文がある");
        opened.clear();
        copied.clear();
        click(link, {5, 5});
        check(opened.size() == 1 && opened[0] == url, "URL を押すとブラウザで開く", opened.joinIntoString(",").toStdString());
        copyUrl.onClick();
        check(copied.size() == 1 && copied[0] == url && settings->discordCopiedShown(), "コピーで URL を写して「写しました」を出す", copied.joinIntoString(",").toStdString());
    }
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "描ける");
    settings->tabButton(SettingsPanel::kBasic).onClick();
    check(!copy.isVisible() && !lic.isVisible() && !settings->discordLink().isVisible() && !settings->copyDiscordButton().isVisible() && settings->closeQuitsButton().isVisible(), "ほかのタブへ移ると消える");
}

// 列の色（仕様書 2.40）
void testTrackColours()
{
    std::puts("トラックの色（仕様書 2.40）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& voice = main.voiceStrip(0);
    auto& send = main.sendStrip(0);
    auto& oke = main.master().okeSwatch();
    for (auto* sw : {&voice.swatch(), &send.swatch(), &oke}) {
        check(sw->isVisible() && sw->getX() >= 0 && sw->getX() < 12 && sw->getY() >= 6 && sw->getBottom() <= 28, "名前の前に ■ がある", std::to_string(sw->getX()) + "," + std::to_string(sw->getY()));
        check(sw->colourIndex() == -1, "最初は「色なし」");
    }
    // 名前は ■ の分だけ右へ寄る。名前を押して名前を変える動きは今までどおり
    check(send.swatch().getRight() <= kStripPad + kNameShift + 2 && voice.swatch().getRight() <= kStripPad + kNameShift + 2, "■ は名前と重ならない", std::to_string(send.swatch().getRight()));
    voice.swatch().choose(7);
    send.swatch().choose(0);
    oke.choose(4);
    check(model.trackColour(foldIdOfVoice(0)) == 7 && model.trackColour(foldIdOfSend(0)) == 0 && model.trackColour(kOkeColourId) == 4, "選んだ色をトラックごとに残す");
    check(voice.swatch().colourIndex() == 7 && send.swatch().colourIndex() == 0 && oke.colourIndex() == 4, "選ぶとすぐ ■ が変わる");
    // トラックの上の端の帯（仕様書 2.141）。■ と同じ色
    const auto topPixel = [](juce::Component& c, int x) { return c.createComponentSnapshot(c.getLocalBounds(), true, 1.0f).getPixelAt(x, 1); };
    {
        const auto v = topPixel(voice, voice.getWidth() / 2), s = topPixel(send, send.getWidth() / 2), o = topPixel(main.master(), oke.getX() + 30);
        check(v.getARGB() == trackColour(7).getARGB() && s.getARGB() == trackColour(0).getARGB() && o.getARGB() == trackColour(4).getARGB(),
              "トラックの上の端に ■ と同じ色の帯（仕様書 2.141）", v.toDisplayString(true).toStdString() + " " + s.toDisplayString(true).toStdString() + " " + o.toDisplayString(true).toStdString());
        const auto below = topPixel(voice, voice.getWidth() / 2 + 0);
        (void)below;
        const auto inside = voice.createComponentSnapshot(voice.getLocalBounds(), true, 1.0f).getPixelAt(voice.getWidth() / 2, 5);
        check(inside.getARGB() != trackColour(7).getARGB(), "帯は上の端だけ（太さ 3）");
    }
    // 外から変わったら（セーブデータの切り替えなど）追いつく
    model.colours[static_cast<size_t>(foldIdOfVoice(0))] = 2;
    main.refreshNow(0.0f);
    for (int i = 0; i < 6; ++i)
        main.refreshNow(0.05f);
    check(voice.swatch().colourIndex() == 2, "セーブデータを切り替えると ■ も変わる");
    voice.swatch().choose(-1);
    check(model.trackColour(foldIdOfVoice(0)) == -1, "「色なし」に戻せる");
    check(topPixel(voice, voice.getWidth() / 2).getARGB() == colour::swatchNone.getARGB(), "「色なし」の帯は ■ と同じ「色なし」の色（仕様書 2.141）");
    check(trackColour(0) != trackColour(1) && trackColourName(11) == ja("茶") && trackColourName(-1) == ja("色なし"), "12 色の名前と色");
    // 畳んでも ■ は縦の名前の上に残る
    model.setFolded(foldIdOfSend(0), true);
    main.refreshNow(0.0f);
    for (int i = 0; i < 6; ++i)
        main.refreshNow(0.05f);
    auto& folded = main.sendStrip(0);
    check(folded.folded() && folded.swatch().isVisible() && folded.swatch().getY() >= 28 && folded.swatch().getRight() <= folded.getWidth(), "畳んだトラックでも ■ が見える", std::to_string(folded.swatch().getY()));
}

// 配信に流す音の色の ■ とフェーダーのロック（仕様書 2.91・2.92）
void testMasterLock()
{
    std::puts("配信に流す音の ■ とロック（仕様書 2.91・2.92）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& master = main.master();
    auto& sw = master.masterSwatch();
    auto& lock = master.masterLock();
    auto& fader = master.masterFader();
    auto& value = master.masterValue();
    auto& p = model.params();

    // ■ は「配信の音」の名前の前。PC の音の ■ と同じ高さで右の列（仕様書 2.98）
    check(sw.isVisible() && sw.getY() == master.okeSwatch().getY() && sw.getX() > master.okeSwatch().getRight() && sw.colourIndex() == -1, "配信の音の名前の前に ■ がある（2.91・2.98）", std::to_string(sw.getX()) + "," + std::to_string(sw.getY()));
    sw.choose(5);
    check(model.trackColour(kMasterColourId) == 5 && model.trackColour(kOkeColourId) == -1 && sw.colourIndex() == 5, "配信に流す音の色は PC の音と別に残る");
    model.colours[static_cast<size_t>(kMasterColourId)] = 3;
    for (int i = 0; i < 6; ++i)
        main.refreshNow(0.05f);
    check(sw.colourIndex() == 3, "セーブデータを切り替えると ■ も変わる");

    // 錠はフェーダーの上の「音量」の帯の右端（仕様書 2.98）
    check(lock.isVisible() && lock.locked() && fader.locked() && model.masterLocked(), "最初はロックしている（2.92・2026-11-14 ゆるいこ）");
    // ここから下は解除した形から確かめる
    click(lock, {7, 8});
    check(!model.masterLocked() && !lock.locked() && !fader.locked(), "押すと解除する");
    check(lock.getBottom() <= fader.getY() && lock.getRight() <= master.getWidth() - kStripPad && lock.getY() > master.limiter().getBottom(), "錠はフェーダーの上の帯の右端で内蔵リミッターと重ならない", std::to_string(lock.getX()) + " " + std::to_string(lock.getY()));
    p.masterFader.store(1.0f);
    fader.syncFromTarget();
    click(lock, {7, 8});
    check(model.masterLocked() && lock.locked() && fader.locked(), "押すとロックする");
    check(p.masterFader.load() == 1.0f, "ロックしても値は変わらない");
    const auto middle = juce::Point<int>(fader.getWidth() / 2, fader.getHeight() / 2);
    drag(fader, middle, middle.translated(0, 40));
    check(p.masterFader.load() == 1.0f, "ロック中は引いても動かない", num(gainToDb(p.masterFader.load())));
    p.masterFader.store(0.5f);
    fader.syncFromTarget();
    fader.mouseDoubleClick(event(fader, middle, middle, {}, 2));
    check(p.masterFader.load() == 0.5f, "ロック中はダブルクリックでも動かない");
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 0.5f;
    fader.mouseWheelMove(event(fader, middle, middle), wheel);
    check(p.masterFader.load() == 0.5f, "ロック中はホイールでも動かない");
    click(value, {5, 5});
    check(value.getNumChildComponents() == 0, "ロック中は数字を打ち込めない");
    // 打ち込みを開いたままロックしても、打った数字は入らない（v0.34 の検査 1 回目）
    click(lock, {7, 8});
    p.masterFader.store(1.0f);
    fader.syncFromTarget();
    value.beginEdit();
    if (auto* ed = dynamic_cast<juce::TextEditor*>(value.getChildComponent(0))) {
        ed->setText("-6", false);
        click(lock, {7, 8});
        check(fader.locked(), "試験の前提：打ち込みの途中でロックした");
        ed->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(30);   // Enter は後から届く（v0.34 の検査 2 回目）
        check(p.masterFader.load() == 1.0f, "打ち込みの途中でロックすると Enter でも値は入らない", num(gainToDb(p.masterFader.load())));
        check(value.getNumChildComponents() == 0, "ロックすると開いていた打ち込みは閉じる");
    } else {
        check(false, "試験の前提：打ち込みが開く");
    }
    // 欄を閉じる前にロックが入った形（閉じる側の確かめだけで止める）。v0.34 の検査 2 回目
    click(lock, {7, 8});
    p.masterFader.store(1.0f);
    fader.syncFromTarget();
    value.beginEdit();
    if (auto* ed = dynamic_cast<juce::TextEditor*>(value.getChildComponent(0))) {
        ed->setText("-6", false);
        model.setMasterLocked(true);
        fader.setLocked(true);   // 錠の部品を通さない
        ed->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
        check(p.masterFader.load() == 1.0f, "ロックした後に欄を閉じても値は入らない", num(gainToDb(p.masterFader.load())));
        main.refreshNow(0.05f);
    } else {
        check(false, "試験の前提：打ち込みが開く（2 回目）");
    }
    p.masterFader.store(0.5f);
    fader.syncFromTarget();
    click(lock, {7, 8});
    check(!model.masterLocked() && !lock.locked() && !fader.locked(), "もう一度押すと解除");
    fader.mouseDoubleClick(event(fader, middle, middle, {}, 2));
    check(p.masterFader.load() == 1.0f, "解除すると動かせる（ダブルクリックで 0 dB）");
    drag(fader, middle, middle.translated(0, 40));
    check(p.masterFader.load() < 1.0f, "解除すると引いて動かせる");
    p.masterFader.store(1.0f);

    // 外から変わったら（セーブデータの切り替え）追いつく
    model.setMasterLocked(true);
    main.refreshNow(0.05f);
    check(lock.locked() && fader.locked(), "セーブデータでロックが変わると錠も変わる");
    model.setMasterLocked(false);
    main.refreshNow(0.05f);
    check(!lock.locked() && !fader.locked(), "解除も追いつく");
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "錠と ■ を描ける");
}

// 初回の小窓と、機材の遅延の測定（仕様書 2.95）
void testSetupAndMeasure()
{
    std::puts("初回の小窓と機材の遅延の測定（仕様書 2.95）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    const auto settle = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil(40); };

    // 設定の基本設定の一番下に「機材の遅延」
    {
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr, "設定を開く");
        if (settings != nullptr) {
            auto& mc = settings->measureControl();
            check(mc.isVisible() && mc.getY() > settings->closeQuitsButton().getBottom() && mc.getBottom() <= settings->panelBounds().getBottom() - 64,
                  "基本設定の一番下に測定の行がある", std::to_string(mc.getY()) + " " + std::to_string(mc.getBottom()));
            check(mc.measureButton().isVisible() && mc.note() == ja("まだ測っていません（機材の報告で揃えています）"), "【測定する】と今の状態が出る", mc.note().toStdString());
            click(mc.measureButton(), {5, 5});
            check(mc.startButton().isVisible() && mc.cancelButton().isVisible() && mc.note().contains(ja("マイクのそばに置いてください")) && mc.note().contains(ja("ダイレクトモニター")) && mc.note().contains(ja("ワイヤレス")),
                  "押すと案内と【測定を始める】【やめる】", mc.note().toStdString());
            // 何を測るのかの 2 行を頭に置き、1 行空けて今の案内を続ける（仕様書 2.99）
            check(MeasureControl::introText().contains(ja("機材の報告と実際の遅延の誤差を測定する")) && mc.note().startsWith(MeasureControl::introText() + "\n\n" + ja("測っている間は配信に音が出ません")),
                  "案内の頭に 2 行・1 行空けて今の案内（2.99）", mc.note().toStdString());
            {
                juce::GlyphArrangement ga;
                ga.addJustifiedText(uiFont(11.0f, true), mc.note(), 0.0f, 0.0f, static_cast<float>(mc.getWidth()), juce::Justification::topLeft);
                const int need = MeasureControl::kButtonHeight + 6 + juce::roundToInt(ga.getBoundingBox(0, -1, true).getHeight());
                check(need <= mc.getHeight(), "2 行を足しても案内が測定の枠に収まる（2.99）", std::to_string(need) + " / " + std::to_string(mc.getHeight()));
            }
            check(!settings->closeQuitsButton().isVisible() && mc.getY() < settings->closeQuitsButton().getY(), "案内の間はほかの行を隠して上から広く使う（2.95 の検査）", std::to_string(mc.getY()));
            check(!mc.note().contains(ja("テスト音は")), "別の再生先から取るときは、テスト音の出どころの行は出さない");
            model.direct = true;
            click(mc.cancelButton(), {5, 5});
            check(settings->closeQuitsButton().isVisible(), "【やめる】で元の並びに戻る");
            click(mc.measureButton(), {5, 5});
            check(mc.note().contains(ja("テスト音は「Analog (3+4) (RME Babyface Pro)」から流します")), "直接のときはテスト音の出どころを出す（2.95 の検査）", mc.note().toStdString());
            check(mc.note().startsWith(MeasureControl::introText() + "\n\n" + ja("テスト音は「")), "直接のときはテスト音の行が 2 行の後に来る（2.99）", mc.note().toStdString());
            click(mc.cancelButton(), {5, 5});
            model.direct = false;
            click(mc.measureButton(), {5, 5});
            check(model.measureStarts == 0, "案内の間はまだ測らない");
            click(mc.startButton(), {5, 5});
            check(model.measureStarts == 1 && mc.note().contains(ja("測定中")) && mc.cancelButton().isVisible() && !mc.startButton().isVisible(), "【測定を始める】で測る");
            model.measuringDemo = false;
            model.measureOkDemo = true;
            model.measureResultDemo = ja("PC の音から声まで 12.3 ms でした。この値で揃えます");
            settings->refreshNow();
            check(mc.note() == model.measureResultDemo && mc.measureButton().isVisible(), "終わると結果を出す", mc.note().toStdString());
            settings->tabButton(SettingsPanel::kVst).onClick();
            check(!mc.isVisible(), "ほかのタブでは出さない");
            // 測っている途中でタブを替える・閉じると止める（2.95 の検査）
            settings->tabButton(SettingsPanel::kBasic).onClick();
            click(mc.measureButton(), {5, 5});
            click(mc.startButton(), {5, 5});
            check(model.isMeasuring(), "試験の前提：測っている");
            settings->tabButton(SettingsPanel::kVst).onClick();
            check(!model.isMeasuring(), "測っている途中でタブを替えると止める");
            settings->tabButton(SettingsPanel::kBasic).onClick();
            click(mc.measureButton(), {5, 5});
            click(mc.startButton(), {5, 5});
            settings->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            settle();
            check(!model.isMeasuring(), "測っている途中で閉じると止める");
            model.measureResultDemo.clear();
        }
        // 詳しい情報には【測定する】はない。微調整は残る
        main.showDetails();
        auto* details = dynamic_cast<DetailsPanel*>(main.overlay());
        bool hasMeasure = false;
        if (details != nullptr)
            for (auto* c : details->getChildren())
                if (auto* b = dynamic_cast<BoxButton*>(c))
                    hasMeasure = hasMeasure || b->text() == ja("測定する");
        check(details != nullptr && !hasMeasure, "詳しい情報から【測定する】を外した");
        if (details != nullptr)
            details->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        settle();
    }

    // 初回の小窓
    model.setupNeededDemo = true;
    main.showSetupIfNeeded();
    auto* setup = dynamic_cast<SetupPanel*>(main.overlay());
    check(setup != nullptr && setup->page() == SetupPanel::kDevices, "出すべきときは初回の小窓を出す");
    if (setup == nullptr)
        return;
    check(setup->driverBox().isVisible() && setup->inputBox().isVisible() && setup->modeBox().isVisible() && setup->phonesBox().isVisible(), "1 ページ目に機材・声の入力・PC の音・ヘッドホンの欄");
    check(setup->nextButton().isVisible() && setup->nextButton().text() == ja("次へ"), "1 ページ目のボタンは【次へ】");
    bool skip = false;
    for (auto* c : setup->getChildren())
        if (auto* b = dynamic_cast<BoxButton*>(c))
            skip = skip || (b->isVisible() && b->text() == ja("あとで"));
    check(!skip, "飛ばすボタンはない");
    setup->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    settle();
    check(main.overlay() == setup, "Esc でも閉じない");
    // 直接なら再生先の欄の代わりに既定の再生デバイスを出す
    model.direct = true;
    setup->refreshForTest();
    check(!setup->endpointBox().isVisible(), "直接のときは再生先の欄を出さない");
    model.direct = false;
    setup->refreshForTest();
    check(setup->endpointBox().isVisible(), "別の再生先から取るときは再生先の欄を出す");
    // 2 ページ目
    // 測れないとき（本体はヘッドホンの出力を選ぶ前に断る。「なし」は 2.129 から測れる）
    model.measureBlockedDemo = ja("ヘッドホンの出力を選んでから測ってください");
    setup->nextButton().onClick();
    check(setup->page() == SetupPanel::kMeasure && !setup->measureNowButton().isEnabled() && setup->notNowButton().isVisible(), "測れない組み合わせなら【測定する】を押せず【今はしない】で進める（2.95 の検査）");
    model.measureBlockedDemo.clear();
    setup->showPage(SetupPanel::kMeasure);
    check(setup->page() == SetupPanel::kMeasure && setup->pageText() == MeasureControl::introText(), "【次へ】で 2 ページ目。押す前は何を測るのかの 2 行だけ（2.99）", setup->pageText().toStdString());
    check(setup->measureNowButton().isVisible() && setup->notNowButton().isVisible() && !setup->nextButton().isVisible(), "【測定する】【今はしない】を選ばせる");
    // ボタンは文の下（仕様書 2.99）
    check(!setup->pageText().contains(SetupPanel::reasonText()), "押す前は前からの測る理由の文を出さない（2.99）", setup->pageText().toStdString());
    {
        juce::GlyphArrangement ga;
        const auto panel = setup->panelBounds();
        ga.addJustifiedText(uiFont(13.0f), MeasureControl::introText(), 0.0f, 0.0f, static_cast<float>(panel.getWidth() - 48), juce::Justification::topLeft);
        const int textBottom = panel.getY() + 64 + juce::roundToInt(ga.getBoundingBox(0, -1, true).getHeight());
        check(setup->measureNowButton().getY() >= textBottom + 8 && setup->notNowButton().getY() == setup->measureNowButton().getY() && setup->measureTextBottom() >= textBottom,
              "【測定する】【今はしない】が文の下にある（2.99）", std::to_string(setup->measureNowButton().getY()) + " / " + std::to_string(textBottom));
    }
    setup->notNowButton().onClick();
    check(setup->pageText().contains(ja("右上の設定のなかでいつでも測定できます")) && setup->nextButton().isVisible(), "【今はしない】で設定の場所を出して【次へ】");
    check(setup->pageText().startsWith(MeasureControl::introText()) && !setup->pageText().contains(SetupPanel::reasonText()), "【今はしない】の後も上は 2 行のまま（2.99）", setup->pageText().toStdString());
    // 測定する形も確かめる
    setup->showPage(SetupPanel::kMeasure);
    setup->measureNowButton().onClick();
    auto& mc = setup->measureControl();
    check(setup->stage() == SetupPanel::Stage::Measuring && mc.isVisible() && mc.startButton().isVisible() && !setup->measureNowButton().isVisible(), "【測定する】で小窓の中で測定の案内");
    check(setup->pageText() == SetupPanel::reasonText() && !mc.note().contains(MeasureControl::introText()) && mc.note().startsWith(ja("測っている間は配信に音が出ません")) && mc.getY() > setup->measureTextBottom(),
          "【測定する】を押すと上の文が前からの測る理由に替わり、案内には 2 行を重ねない（2.99）", setup->pageText().toStdString() + " / " + mc.note().toStdString());
    {
        juce::GlyphArrangement ga;
        ga.addJustifiedText(uiFont(11.0f, true), mc.note(), 0.0f, 0.0f, static_cast<float>(mc.getWidth()), juce::Justification::topLeft);
        const int need = MeasureControl::kButtonHeight + 6 + juce::roundToInt(ga.getBoundingBox(0, -1, true).getHeight());
        check(need <= mc.getHeight(), "初回の小窓の案内が枠に収まる（2.99）", std::to_string(need) + " / " + std::to_string(mc.getHeight()));
    }
    click(mc.startButton(), {5, 5});
    model.measuringDemo = false;
    model.measureOkDemo = false;
    model.measureResultDemo = ja("マイクにテスト音が届きませんでした。ヘッドホンやイヤホンをもっとマイクに近づけて、もう一度試してください。何も変えていません");
    setup->refreshForTest();
    check(setup->stage() == SetupPanel::Stage::Failed && mc.measureButton().text() == ja("もう一度") && setup->notNowButton().isVisible() && !setup->nextButton().isVisible(), "届かなければ【もう一度】【今はしない】");
    click(mc.measureButton(), {5, 5});
    click(mc.startButton(), {5, 5});
    model.measuringDemo = false;
    model.measureOkDemo = true;
    model.measureResultDemo = ja("PC の音から声まで 12.3 ms でした。この値で揃えます");
    setup->refreshForTest();
    check(setup->stage() == SetupPanel::Stage::Done && setup->nextButton().isVisible() && mc.note() == model.measureResultDemo, "測れたら結果と【次へ】");
    click(mc.measureButton(), {5, 5});
    click(mc.cancelButton(), {5, 5});
    check(setup->stage() == SetupPanel::Stage::Done && setup->nextButton().isVisible(), "測れた後の【もう一度】を【やめる】と、測れた形に戻る（2.95 の検査）");
    // 3 ページ目
    setup->nextButton().onClick();
    check(setup->page() == SetupPanel::kWelcome && setup->okButton().isVisible() && setup->pageText() == ja("Unleashingへようこそ！これから、あなたの素敵な活動をサポートいたします"), "【次へ】でようこそ");
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "描ける");
    setup->okButton().onClick();
    settle();
    check(main.overlay() == nullptr && model.setupSeenCount == 1 && !model.needsSetup(), "【OK】で閉じて、見たと残す");
    main.showSetupIfNeeded();
    check(main.overlay() == nullptr, "一度見たら出さない");
}

// LUFS の表示（仕様書 2.42）
// ホットキーのキーの組（仕様書 2.101）
void testKeyChords()
{
    std::puts("ホットキーのキーの組（仕様書 2.101）");
    const auto old = chordOf(vk::modControl | vk::modAlt, 'M');
    check(chordName(old) == "Ctrl + Alt + M", "0.34 までの Mods と 1 つのキーを読む", chordName(old).toStdString());
    const auto four = chordOf(vk::modControl | vk::modAlt | vk::modShift, vk::f1 + 4);
    check(four.count == 4 && chordName(four) == "Ctrl + Alt + Shift + F5", "0.34 までの 4 つの組も読む", chordName(four).toStdString());
    const unsigned xlt = packKeys({'X', 'L', 'T'});
    check(xlt == ('X' | ('L' << 8) | ('T' << 16)) && chordName(chordOf(0, xlt)) == "X + L + T", "3 つのキーを 1 バイトずつ詰める。名前は入れた順");
    check(chordName(chordOf(0, packKeys({'M', vk::rcontrol}))) == "Ctrl + M", "Ctrl などを先に出す。右の Ctrl も Ctrl", chordName(chordOf(0, packKeys({'M', vk::rcontrol}))).toStdString());
    check(chordName(chordOf(0, packKeys({vk::numpad0 + 7, vk::space}))) == "Num 7 + Space" && chordName(chordOf(0, packKeys({vk::lwin, vk::rshift}))) == "Shift + Win", "テンキー・Space・Win の名前");
    check(validKeyCode('M') && validKeyCode(xlt) && !validKeyCode(0) && !validKeyCode(-5) && !validKeyCode(1LL << 24) && !validKeyCode('M' << 8) && !validKeyCode('M' | ('T' << 16)),
          "読み込むのは 1〜3 つで間に 0 のないものだけ");
    check(sameChord(chordOf(vk::modControl, 'M'), chordOf(0, packKeys({vk::control, 'M'}))), "前のバージョンの Ctrl + M と新しく入れた Ctrl + M は同じ組");
    check(chordsLinked(chordOf(0, 'X'), chordOf(0, xlt)) && chordsLinked(chordOf(0, xlt), chordOf(0, xlt)) && !chordsLinked(chordOf(0, 'Y'), chordOf(0, xlt))
              && !chordsLinked(chordOf(0, packKeys({'X', 'Y'})), chordOf(0, xlt)) && !chordsLinked(chordOf(0, 0), chordOf(0, 0)),
          "鎖のマークは同じ組か、片方がもう片方に入っている組");

    ChordMatcher m;
    m.setBindings({chordOf(0, 'X'), chordOf(0, xlt), chordOf(0, 'M'), chordOf(vk::modControl, 'M'), chordOf(0, 'M')});
    check(m.press('X') == std::vector<int>{0}, "X で X の働き");
    check(m.press('L').empty(), "X + L ではまだそろわない");
    check(m.press('T') == std::vector<int>{1}, "T でそろって X + L + T の働き（X の働きは X を押したときに動いている）");
    check(m.press('T').empty(), "押し続けても繰り返さない");
    for (const unsigned k : {'X', 'L', 'T'})
        m.release(k);
    m.press('T');
    m.press('L');
    check(m.press('X') == std::vector<int>({0, 1}), "押す順番は問わない。X を最後に押すと X と X + L + T の両方");
    for (const unsigned k : {'X', 'L', 'T'})
        m.release(k);
    check(m.press('M') == std::vector<int>({2, 4}), "同じキーの 2 つの働きは両方動く（ミュートとセンドミュートが同じなら両方）");
    m.release('M');
    m.press(vk::lcontrol);
    check(m.press('M') == std::vector<int>({2, 3, 4}), "Ctrl + M では M の働きも動く（重なる組は両方動く）");
    m.release(vk::rcontrol);
    m.release('M');
    check(!m.isHeld(vk::control), "左右の Ctrl は 1 つとして離す");
    m.press('M');
    const auto nothingDown = [](unsigned) { return false; };
    check(m.press('M', nothingDown) == std::vector<int>({2, 4}), "離しの知らせが消えても、Windows に聞き直して次の押し下げで動く");
    m.clearHeld();

    // マイクのミュートの 3 つの間だけは大きい組だけ動く（仕様書 2.123）。押しの瞬間のキーの状態で決める
    {
        using Do = MicMuteGate::Do;
        const auto both = chordOf(vk::modControl | vk::modAlt, 'M');                    // Ctrl + Alt + M
        const auto stream = chordOf(vk::modControl | vk::modAlt | vk::modShift, 'M');   // Ctrl + Alt + Shift + M
        const auto heldOf = [](const KeyChord& c) {
            std::bitset<256> h;
            for (int i = 0; i < c.count; ++i)
                h.set(c.keys[static_cast<size_t>(i)]);
            return h;
        };
        // 3 つ目と 4 つ目はその押しの番号（キーを押すたびに 1 つ増える）と押したキー
        MicMuteGate g;
        // 一緒にそろった：届いた順が小さい組→大きい組なら戻してから大きい組、逆なら小さい組を動かさない
        check(g.press(both, heldOf(stream), 1, 'M') == Do::Run && g.press(stream, heldOf(stream), 1, 'M') == Do::RestoreThenRun, "一緒にそろうと小さい組を戻して大きい組だけ（小さい組が先に届く）");
        MicMuteGate g2;
        check(g2.press(stream, heldOf(stream), 1, 'M') == Do::Run && g2.press(both, heldOf(stream), 1, 'M') == Do::Skip, "一緒にそろうと大きい組だけ（大きい組が先に届く）");
        // 先に小さい組がそろって動き、離さないまま大きい組がそろった（X と X + L + T）
        MicMuteGate g3;
        const auto x = chordOf(0, 'X');
        check(g3.press(x, heldOf(x), 1, 'X') == Do::Run && g3.press(chordOf(0, xlt), heldOf(chordOf(0, xlt)), 3, 'T') == Do::RestoreThenRun, "先に動いた小さい組は、大きい組がそろったときに戻す");
        // Ctrl + Alt + M を押したまま Shift を足した（大きい組は Shift の押しでそろう）
        MicMuteGate g3b;
        check(g3b.press(both, heldOf(both), 3, 'M') == Do::Run && g3b.press(stream, heldOf(stream), 4, vk::shift) == Do::RestoreThenRun, "小さい組を押したままキーを足すと、小さい組を戻して大きい組だけ");
        // 小さい組のキーを離してからなら、大きい組はそのまま動く
        MicMuteGate g4;
        check(g4.press(x, heldOf(x), 1, 'X') == Do::Run, "試験の前提：X");
        std::bitset<256> lt;
        lt.set('L');
        lt.set('T');
        check(g4.press(chordOf(0, packKeys({'L', 'T'})), lt, 3, 'T') == Do::Run, "前の組のキーを離していれば比べない");
        // 同じ組を 2 つに入れたときは 2.101 のまま両方動く。押し直しも毎回動く
        MicMuteGate g5;
        check(g5.press(both, heldOf(both), 1, 'M') == Do::Run && g5.press(both, heldOf(both), 1, 'M') == Do::Run && g5.press(both, heldOf(both), 2, 'M') == Do::Run, "数が同じ組は両方動く");
        // 大きい組の後に Shift と M を離して M だけ押し直すと、小さい組は動く
        MicMuteGate g6;
        g6.press(stream, heldOf(stream), 1, 'M');
        check(g6.press(both, heldOf(both), 2, 'M') == Do::Run, "大きい組のキーを離した後の小さい組は動く");
        // 重ならない組は比べない
        MicMuteGate g7;
        g7.press(both, heldOf(both), 1, 'M');
        check(g7.press(chordOf(0, 'Q'), heldOf(both) | heldOf(chordOf(0, 'Q')), 2, 'Q') == Do::Run, "重ならない組は両方動く");
        // 前の押しで小さい組だけを押して離した後、Ctrl + Alt + Shift を先に押してから M で 2 つが一緒にそろった。
        // 前の押しの控えに戻してはいけない（検査の指摘）。大きい組が先に届いても小さい組が先に届いても、大きい組だけが効く
        MicMuteGate g8;
        check(g8.press(both, heldOf(both), 1, 'M') == Do::Run, "試験の前提：前の押しで小さい組が動いた");
        check(g8.press(stream, heldOf(stream), 5, 'M') == Do::Run && g8.press(both, heldOf(stream), 5, 'M') == Do::Skip, "前の押しで動いた組は、M の押し直しで大きい組と一緒にそろっても戻さない（大きい組が先に届く）");
        MicMuteGate g9;
        g9.press(both, heldOf(both), 1, 'M');
        check(g9.press(both, heldOf(stream), 5, 'M') == Do::Run && g9.press(stream, heldOf(stream), 5, 'M') == Do::RestoreThenRun, "前の押しで動いた組は、M の押し直しで大きい組と一緒にそろったときはこの押しの分だけ戻す（小さい組が先に届く）");
        // フックを通らずに呼んだ（試験や画面から）ときはキーの状態が空なので、いつも動く
        MicMuteGate g10;
        check(g10.press(both, {}, 0, 0) == Do::Run && g10.press(stream, {}, 0, 0) == Do::Run, "キーの状態がないときは比べない");
    }

    ChordCapture c;
    c.begin();
    c.key('X', true);
    c.key('L', true);
    c.key('X', false);
    check(c.phase == ChordCapture::Holding, "全部離すまで決まらない");
    c.key('L', false);
    check(c.phase == ChordCapture::Done && chordName(c.chord) == "X + L", "全部離したら決まる");
    c.begin();
    for (const unsigned k : {'A', 'B', 'C', 'D'})
        c.key(k, true);
    for (const unsigned k : {'A', 'B', 'C', 'D'})
        c.key(k, false);
    check(c.phase == ChordCapture::TooMany, "4 つ押したら入れない");
    c.begin();
    c.key(vk::escape, true);
    c.key(vk::escape, false);
    check(c.phase == ChordCapture::Cancelled, "Esc だけはやめる");
    c.begin();
    c.key(vk::control, true);
    c.key(vk::escape, true);
    c.key(vk::escape, false);
    c.key(vk::control, false);
    check(c.phase == ChordCapture::Done && chordName(c.chord) == "Ctrl + Esc", "Esc を組に入れるのはよい", chordName(c.chord).toStdString());
    c.begin();
    c.key('Q', false);
    check(c.phase == ChordCapture::Waiting, "入れ始める前から押していたキーの離しは数えない");
    c.begin();
    c.key(vk::rshift, true);
    c.key(vk::lshift, true);
    c.key(vk::rshift, false);
    check(c.phase == ChordCapture::Done && chordName(c.chord) == "Shift", "左右の Shift は 1 つのキー", chordName(c.chord).toStdString());
}

// 列の中の細い線と BGM の「キー設定」の高さ（仕様書 2.102）
void testLines2102()
{
    std::puts("トラックの中の細い線と BGM のキー設定の高さ（仕様書 2.102）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    main.addSlot(SlotInput);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, jukeSlot = -1, inSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
        if (s.kind == SlotInput)
            inSlot = s.index;
    }
    check(padSlot >= 0 && jukeSlot >= 0 && inSlot >= 0, "試験の前提：効果音・BGM・別の入力のトラックがある");
    if (padSlot < 0 || jukeSlot < 0 || inSlot < 0)
        return;
    auto& pad = main.padStrip(padSlot);
    auto& juke = main.jukeboxStrip(jukeSlot);
    auto& in = main.inputStrip(inSlot);
    auto& m = main.master();
    check(pad.keys().getY() == juke.keys().getY(), "BGM の「キー設定」は効果音の「キー設定」と同じ高さ", std::to_string(pad.keys().getY()) + " / " + std::to_string(juke.keys().getY()));
    // 「設定」の下の線は 2.105 でやめた。上の線だけ（testV100c）
    check(pad.midLineY() < 0 && juke.midLineY() < 0 && pad.topLineY() == juke.topLineY(), "効果音と BGM の線は 1 本で同じ高さ（仕様書 2.105）");
    check(juke.keys().getY() >= juke.play().getBottom() + 3 && juke.visibleListHeight() >= 5 * (SongRow::kHeight + 2), "BGM の上の部品と設定が重ならない。曲の一覧は 5 行以上見える",
          std::to_string(juke.visibleListHeight()));
    check(in.midLineY() == in.trim().getY() - 5 && in.slots().getBottom() <= in.midLineY() - 6, "別の入力：VST の欄とずれ調整の間に線（声のトラックの内蔵リバーブと同じ）",
          std::to_string(in.slots().getBottom()) + " / " + std::to_string(in.midLineY()) + " / " + std::to_string(in.trim().getY()));
    check(m.masterVstLineY() == m.loudnessReset().getY() - 5 && m.masterSlots().getBottom() <= m.masterVstLineY() - 6, "配信の音：VST の欄と LUFS（ラウドネスの行）の間に線",
          std::to_string(m.masterSlots().getBottom()) + " / " + std::to_string(m.masterVstLineY()) + " / " + std::to_string(m.loudness().getY()));
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "描ける");
}

// 別の入力に Windows の入力デバイスとずれ調整（仕様書 2.142）
void testInput2142()
{
    std::puts("別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotInput);
    int slot = -1;
    for (const auto& s : model.sends())
        if (s.kind == SlotInput)
            slot = s.index;
    check(slot >= 0, "試験の前提：別の入力がある");
    if (slot < 0)
        return;
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    auto& in = main.inputStrip(slot);
    // 一覧：見出し「Windows の入力デバイス」の下に Windows の名前のまま
    check(in.input().customMenu != nullptr, "別の入力の欄は見出しのある一覧で開く");
    if (in.input().customMenu) {
        auto menu = in.input().customMenu();
        juce::StringArray names;
        int headerAt = -1, separators = 0, index = 0;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
            const auto& item = it.getItem();
            if (item.isSectionHeader)
                headerAt = index;
            else if (item.isSeparator)
                ++separators;
            else
                names.add(item.text);
            ++index;
        }
        check(names.size() == 6 && names[0] == ja("なし") && names[4].contains("USB Capture"), "なし・ASIO の入力・Windows の入力デバイスが並ぶ", names.joinIntoString(" | ").toStdString());
        check(headerAt >= 0 && separators == 1, "Windows の入力デバイスの前に区切りの線と見出し", std::to_string(headerAt));
        if (auto* header = [&]() -> const juce::PopupMenu::Item* { for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) if (it.getItem().isSectionHeader) return &it.getItem(); return nullptr; }())
            check(header->text == ja("Windows の入力デバイス"), "見出しの字は「Windows の入力デバイス」", header->text.toStdString());
        in.input().onCustomChoice(5);   // 5 番目の項目（1 から）＝ 1 つ目の Windows の入力デバイス
        check(model.slotInputSelected == 4, "Windows の入力デバイスを選べる", std::to_string(model.slotInputSelected));
    }
    in.syncInput();
    check(in.input().text().contains("USB Capture") && !in.input().warn(), "選んだ名前が欄に出る", in.input().text().toStdString());
    // 抜けたとき・ループになるとき：欄に理由を警告の色で。名前はヒントへ
    model.demoSlotInputProblem = ja("見つかりません");
    in.syncInput();
    check(in.input().text() == ja("見つかりません") && in.input().warn() && in.input().getTooltip().contains("USB Capture"), "見つからないときは欄に「見つかりません」・名前はヒント",
          in.input().getTooltip().toStdString());
    model.demoSlotInputProblem = ja("ループになるので受け取りません");
    in.syncInput();
    check(in.input().text() == ja("ループになるので受け取りません") && in.input().warn(), "ループになるときは理由を出す");
    model.demoSlotInputProblem.clear();
    in.syncInput();
    check(!in.input().warn(), "理由がなくなれば普通の字に戻る");
    // ホットキーの一覧に別の入力の内蔵リバーブを出さない
    bool reverbRow = false;
    for (const auto& row : model.hotkeyRows())
        if (row.label.contains(ja("内蔵リバーブ")) && row.label != ja("マイクの内蔵リバーブ"))
            reverbRow = true;
    check(!reverbRow, "ホットキーの一覧に別の入力の内蔵リバーブがない（2.142）");
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "描ける");
}

// v1.00：OBS のランプ・PC の音のアプリの選択・上の帯の版（仕様書 2.103）
void testV100()
{
    std::puts("v1.00：OBS のランプ・PC の音のアプリの選択・上の帯のバージョン（仕様書 2.103）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotInput);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    auto& m = main.master();
    auto& lamp = m.obsLamp();
    check(lamp.isVisible() && lamp.getY() == m.mode().getY() && lamp.getX() >= m.masterSlots().getX() && lamp.getRight() <= m.masterSlots().getRight(),
          "OBS のランプは配信の音の名前の下（PC の音の流し方の欄と同じ高さ）", std::to_string(lamp.getY()) + " / " + std::to_string(m.mode().getY()));
    check(m.masterSlots().getY() == m.okeSlots().getY() && m.okeSlots().getY() == m.mode().getBottom() + 6, "「＋ VST」は PC の音と配信の音で同じ高さ。流し方の欄のすぐ下から",
          std::to_string(m.masterSlots().getY()) + " / " + std::to_string(m.okeSlots().getY()));
    auto info = model.topInfo();
    MeterPeaks peaks{};
    info.obsConnected = true;
    m.tick(0.0f, peaks, info, false);
    check(lamp.connected() && lamp.text() == ja("OBS 接続中") && lamp.getTooltip().isEmpty(), "つながっていれば「OBS 接続中」で、理由は出さない");
    info.obsConnected = false;
    m.tick(0.0f, peaks, info, false);
    check(!lamp.connected() && lamp.text() == ja("OBS 未接続") && lamp.getTooltip().contains(ja("OBS が開いていないか")), "未接続なら「OBS 未接続」で、触れると理由を出す", lamp.getTooltip().toStdString());
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "未接続の形も描ける");

    // PC の音：再生先の欄と「音を入れるアプリを選択」は内蔵 EQ のすぐ上、線の下
    int inSlot = -1;
    for (const auto& s : model.sends())
        if (s.kind == SlotInput)
            inSlot = s.index;
    check(inSlot >= 0, "試験の前提：別の入力のトラックがある");
    if (inSlot >= 0)
        check(m.okeLineY() == main.inputStrip(inSlot).midLineY(), "PC の音の線は別の入力の内蔵リバーブの上の線と同じ高さ",
              std::to_string(m.okeLineY()) + " / " + std::to_string(main.inputStrip(inSlot).midLineY()));
    check(m.endpoint().isVisible() && m.endpoint().getY() == m.okeLineY() + 5 && m.endpoint().getBottom() <= m.eq().getY() - 3 && m.okeSlots().getBottom() <= m.okeLineY() - 6,
          "再生先の欄は線の下で内蔵 EQ のすぐ上。VST の欄は線の 6 上まで", std::to_string(m.endpoint().getY()) + "-" + std::to_string(m.endpoint().getBottom()) + " / " + std::to_string(m.eq().getY()));
    model.setOkeDirect(true);
    main.refreshNow(0.0f);
    check(m.apps().isVisible() && !m.endpoint().isVisible() && m.apps().getBounds() == m.endpoint().getBounds() && m.okeSlots().getY() == m.masterSlots().getY(),
          "直接のときは同じ場所に「音を入れるアプリを選択」。「＋ VST」の高さは変わらない");
    model.setOkeDirect(false);
    main.refreshNow(0.0f);

    // 畳んだ配信の音の列にはランプを出さない
    click(m.masterFold(), {9, 9});
    check(model.isFolded(kMasterFoldId) && !lamp.isVisible(), "畳んだ配信の音のトラックにはランプを出さない");
    click(m.masterFold(), {9, 9});
    check(!model.isFolded(kMasterFoldId) && lamp.isVisible(), "戻すとランプが出る");
    for (int skin = 0; skin < builtInSkinCount(); ++skin) {
        applySkin(skin);
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "全部のスキンで描ける");
    }
    applySkin(skinIndexOf("default"));
}

// v1.00 の 2 回目（仕様書 2.104）
void testV100b()
{
    std::puts("v1.00 の 2 回目：設定のボタン・BGM の詳細設定・ラウドネス・マイクほか（仕様書 2.104）");
    RecordingModel model;
    MainComponent main(model);
    auto& p = model.params();
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, jukeSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
    }
    check(padSlot >= 0 && jukeSlot >= 0, "試験の前提：効果音と BGM のトラックがある");
    if (padSlot < 0 || jukeSlot < 0)
        return;
    auto& pad = main.padStrip(padSlot);
    auto& juke = main.jukeboxStrip(jukeSlot);
    check(pad.keys().text() == ja("設定") && juke.keys().text() == ja("設定"), "効果音と BGM のボタンは「設定」");
    check(pad.topLineY() > pad.row(PadPlayer::kPads - 1).getBottom() && pad.topLineY() < pad.keys().getY() && pad.keys().getBottom() < pad.eq().getY(),
          "効果音：11 行目・線・設定・内蔵 EQ の順（仕様書 2.105・2.110）", std::to_string(pad.row(PadPlayer::kPads - 1).getBottom()) + " / " + std::to_string(pad.topLineY()) + " / " + std::to_string(pad.keys().getY()));
    check(juke.keys().getY() == pad.keys().getY() && juke.topLineY() == pad.topLineY() && juke.topLineY() > juke.play().getBottom(), "BGM：設定と上の線は効果音と同じ高さ。線の上に前と次のボタン");
    bool anyChoice = false;
    for (auto* c : juke.getChildren())
        anyChoice = anyChoice || (dynamic_cast<TwoChoice*>(c) != nullptr && c->isVisible());
    check(!anyChoice, "BGM のトラックには「1 曲ループ／順に」と「PC の音ミュートで再生／常に」を出さない");

    // BGM の設定の小窓
    click(juke.keys(), juke.keys().getLocalBounds().getCentre());
    auto* panel = dynamic_cast<BgmKeysPanel*>(main.overlay());
    check(panel != nullptr, "「設定」で BGM の設定の小窓が開く");
    if (panel != nullptr) {
        check(panel->loopChoice().isVisible() && panel->whenChoice().isVisible() && panel->fadeInSlider().isVisible() && panel->fadeOutSlider().isVisible() && panel->crossfadeSwitch().isVisible(),
              "詳細設定の 5 行がある");
        check(panel->crossfadeSwitch().getBottom() < panel->view().getY() && panel->loopChoice().getY() < panel->whenChoice().getY() && panel->whenChoice().getY() < panel->fadeInSlider().getY(),
              "詳細設定はキー設定の上");
        auto& in = panel->fadeInSlider();
        in.setFromX(in.track().getRight() + 20.0f);
        check(std::abs(p.bgmFadeIn.load() - 5.0f) < 1e-6f, "フェードインは 5 秒まで", std::to_string(p.bgmFadeIn.load()));
        in.setFromX(in.track().getX() + in.track().getWidth() * 0.31f);
        check(std::abs(p.bgmFadeIn.load() - 1.6f) < 1e-6f, "0.1 秒きざみ", std::to_string(p.bgmFadeIn.load()));
        in.mouseDoubleClick(event(in, {5, 5}, {5, 5}, {}, 2));
        // ダブルクリックは初期値の 2.0 秒（仕様書 2.136・10.3。最終チェック 1 回目の G4・仕様書 2.148）
        check(p.bgmFadeIn.load() == BgmPlayer::kDefaultFadeSeconds && BgmPlayer::kDefaultFadeSeconds == 2.0f && in.getTooltip().contains(ja("0.3 秒")) && in.getTooltip().contains(ja("ダブルクリックで 2.0 秒")),
              "ダブルクリックで初期値の 2.0 秒に戻る。0 秒は今までの 0.3 秒の絞り", std::to_string(p.bgmFadeIn.load()) + " / " + in.getTooltip().toStdString());
        auto& out = panel->fadeOutSlider();
        out.setFromX(out.track().getX() + out.track().getWidth() * 0.5f);
        check(std::abs(p.bgmFadeOut.load() - 2.5f) < 1e-6f && SecondsSlider::valueText(2.5f) == ja("2.5 秒"), "フェードアウトを選べる", std::to_string(p.bgmFadeOut.load()));
        out.setFromX(out.track().getX());
        out.mouseDoubleClick(event(out, {5, 5}, {5, 5}, {}, 2));
        check(p.bgmFadeOut.load() == BgmPlayer::kDefaultFadeSeconds && out.getTooltip().contains(ja("ダブルクリックで 2.0 秒")), "フェードアウトもダブルクリックで 2.0 秒に戻る", std::to_string(p.bgmFadeOut.load()));
        out.setFromX(out.track().getX() + out.track().getWidth() * 0.5f);
        auto& cross = panel->crossfadeSwitch();
        check(p.bgmCrossfade.load(), "クロスフェードは最初は ON（仕様書 2.136）");
        click(cross, {3, 5});
        check(!p.bgmCrossfade.load(), "クロスフェードを切れる");
        click(cross, {cross.getWidth() - 3, 5});
        check(p.bgmCrossfade.load(), "クロスフェードを入れられる");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "BGM の設定の小窓を描ける");
        panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    }

    // ラウドネスの行・マイク・アプリの選択
    auto& m = main.master();
    check(m.loudnessReset().getBottom() <= m.loudness().getY() && m.loudnessReset().getY() >= m.masterSlots().getBottom(), "「ラウドネス」と「リセット」の行は短期・全体の上");
    check(main.voiceStrip(0).shownNameForTest() == ja("マイク"), "声のトラックの名前は「マイク」", main.voiceStrip(0).shownNameForTest().toStdString());
    model.setOkeDirect(true);
    main.refreshNow(0.0f);
    check(m.apps().isVisible() && m.apps().accent(), "「音を入れるアプリを選択」は全部の音を入れているときも点いた色");
    model.setOkeDirect(false);
    main.refreshNow(0.0f);
    for (int skin = 0; skin < builtInSkinCount(); ++skin) {
        applySkin(skin);
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "全部のスキンで描ける");
    }
    applySkin(skinIndexOf("default"));
}

// --- スキンパック（仕様書 2.105）----------------------------------------------------

// 角の丸い板の画像。9 分割の見本に使う。Graphics を閉じてから返す
static void paintPlate(juce::Image& image, float round, juce::Colour fill, juce::Colour edge, juce::Colour shine)
{
    const int w = image.getWidth(), h = image.getHeight();
    juce::Graphics g(image);
    const auto r = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)).reduced(0.5f);
    g.setGradientFill(juce::ColourGradient(fill.brighter(0.08f), r.getTopLeft(), fill.darker(0.06f), r.getBottomLeft(), false));
    g.fillRoundedRectangle(r, round);
    if (!shine.isTransparent()) {
        g.setColour(shine);
        g.fillRoundedRectangle(r.withHeight(r.getHeight() * 0.45f).reduced(2.0f, 1.5f), round * 0.7f);
    }
    g.setColour(edge);
    g.drawRoundedRectangle(r, round, 1.0f);
}

static juce::Image packPlate(int w, int h, float round, juce::Colour fill, juce::Colour edge, juce::Colour shine = {})
{
    juce::Image image(juce::Image::ARGB, w, h, true);
    paintPlate(image, round, fill, edge, shine);
    return image;
}

static juce::MemoryBlock pngBytes(const juce::Image& image)
{
    juce::MemoryOutputStream out;
    juce::PNGImageFormat png;
    png.writeImageToStream(image, out);
    return out.getMemoryBlock();
}

struct PackEntry {
    juce::String name;
    juce::MemoryBlock data;
};

static bool writeZip(const juce::File& out, const std::vector<PackEntry>& entries)
{
    juce::ZipFile::Builder builder;
    for (const auto& e : entries)
        builder.addEntry(new juce::MemoryInputStream(e.data, true), 9, e.name, juce::Time::getCurrentTime());
    out.deleteFile();
    juce::FileOutputStream stream(out);
    return stream.openedOk() && builder.writeToStream(stream, nullptr) && (stream.flush(), stream.getStatus().wasOk());
}

static juce::MemoryBlock textBytes(const juce::String& text)
{
    juce::MemoryBlock data;
    data.append(text.toRawUTF8(), text.getNumBytesAsUTF8());
    return data;
}

// 見本のスキンパック（仕様書 2.105）。12 か所の画像を全部入れる。色はデフォルトのまま（読みやすさの確かめは色で行う）
static std::vector<PackEntry> samplePackEntries(const juce::String& prefix = {})
{
    const juce::Colour mint(0xFFE4F4EE), mintEdge(0xFF9CCFBF), deep(0xFF5DB59C), white(0xFFFFFFFF);
    std::vector<PackEntry> e;
    // 窓の地：やわらかい斜めのグラデーションと水玉
    // 描いた中身は Graphics を閉じたときに画像へ入る（Windows の描き方）。閉じてから PNG にする
    {
        juce::Image image(juce::Image::RGB, 960, 600, true);
        {
            juce::Graphics g(image);
            g.setGradientFill(juce::ColourGradient(juce::Colour(0xFFF3FBF8), 0.0f, 0.0f, juce::Colour(0xFFD6ECEA), 960.0f, 600.0f, false));
            g.fillAll();
            g.setColour(juce::Colour(0x40FFFFFF));
            for (int y = 0; y < 600; y += 40)
                for (int x = (y / 40) % 2 * 20; x < 960; x += 40)
                    g.fillEllipse(static_cast<float>(x), static_cast<float>(y), 8.0f, 8.0f);
        }
        e.push_back({prefix + "images/window.png", pngBytes(image)});
    }
    e.push_back({prefix + "images/topBar.png", pngBytes(packPlate(48, 32, 12.0f, juce::Colour(0xFFF8FDFB), mintEdge, juce::Colour(0x55FFFFFF)))});
    e.push_back({prefix + "images/column.png", pngBytes(packPlate(48, 48, 14.0f, juce::Colour(0xFFFBFEFD), mintEdge))});
    e.push_back({prefix + "images/popup.png", pngBytes(packPlate(48, 48, 14.0f, white, mintEdge))});
    e.push_back({prefix + "images/box.png", pngBytes(packPlate(24, 24, 7.0f, white, juce::Colour(0xFFB9DDD1)))});
    e.push_back({prefix + "images/boxOn.png", pngBytes(packPlate(24, 24, 7.0f, juce::Colour(0xFF8FD4BE), deep, juce::Colour(0x44FFFFFF)))});
    e.push_back({prefix + "images/mute.png", pngBytes(packPlate(32, 32, 9.0f, white, juce::Colour(0xFFB9DDD1)))});
    e.push_back({prefix + "images/muteOn.png", pngBytes(packPlate(32, 32, 9.0f, juce::Colour(0xFFE0505A), juce::Colour(0xFFB23A43), juce::Colour(0x33FFFFFF)))});
    e.push_back({prefix + "images/switchOn.png", pngBytes(packPlate(24, 20, 6.0f, juce::Colour(0xFF3E8E78), juce::Colour(0xFF2F6E5D)))});
    e.push_back({prefix + "images/switchOff.png", pngBytes(packPlate(24, 20, 6.0f, mint, mintEdge))});
    {
        juce::Image cap(juce::Image::ARGB, 48, 24, true);
        {
            juce::Graphics g(cap);
            g.setColour(juce::Colour(0xFFFFFFFF));
            g.fillRoundedRectangle(1.0f, 1.0f, 46.0f, 22.0f, 8.0f);
            g.setColour(deep);
            g.drawRoundedRectangle(1.0f, 1.0f, 46.0f, 22.0f, 8.0f, 2.0f);
            g.fillRoundedRectangle(10.0f, 11.0f, 28.0f, 2.0f, 1.0f);
        }
        e.push_back({prefix + "images/faderCap.png", pngBytes(cap)});
    }
    {
        juce::Image thumb(juce::Image::ARGB, 26, 26, true);
        {
            juce::Graphics g(thumb);
            g.setColour(white);
            g.fillEllipse(1.0f, 1.0f, 24.0f, 24.0f);
            g.setColour(deep);
            g.drawEllipse(1.5f, 1.5f, 23.0f, 23.0f, 2.0f);
        }
        e.push_back({prefix + "images/thumb.png", pngBytes(thumb)});
    }
    const juce::String json = juce::String::fromUTF8(R"({
  "format": "unleashing-skin",
  "version": "1.00",
  "name": "サンプルパック",
  "author": "Unleashing",
  "base": "default",
  "colors": { "accent": "#5DB59C", "m1": "#8FD4BE", "m2": "#7CCAB2", "m3": "#5DB59C" },
  "images": {
    "window":    { "file": "images/window.png", "mode": "cover" },
    "topBar":    { "file": "images/topBar.png", "slice": [12, 12, 12, 12] },
    "column":    { "file": "images/column.png", "slice": [14, 14, 14, 14] },
    "popup":     { "file": "images/popup.png", "slice": [14, 14, 14, 14] },
    "box":       { "file": "images/box.png", "slice": [7, 7, 7, 7] },
    "boxOn":     { "file": "images/boxOn.png", "slice": [7, 7, 7, 7] },
    "mute":      { "file": "images/mute.png", "slice": [9, 9, 9, 9] },
    "muteOn":    { "file": "images/muteOn.png", "slice": [9, 9, 9, 9] },
    "switchOn":  { "file": "images/switchOn.png", "slice": [6, 6, 6, 6] },
    "switchOff": { "file": "images/switchOff.png", "slice": [6, 6, 6, 6] },
    "faderCap":  "images/faderCap.png",
    "thumb":     "images/thumb.png"
  }
}
)");
    e.push_back({prefix + "skin.json", textBytes(json)});
    return e;
}

void testSkinPack()
{
    std::puts("スキンパック（仕様書 2.105）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-skinpack-test");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto skins = folder.getChildFile("skins");
    importedSkins().clear();

    // 見本：12 か所が全部読める
    const auto sample = folder.getChildFile("sample" + juce::String(kSkinPackExtension));
    check(writeZip(sample, samplePackEntries()), "試験の前提：見本のパックを書ける");
    juce::StringArray skipped;
    auto r = parseSkinPack(sample, skipped);
    check(r.ok && r.skin.images.size() == 12 && skipped.isEmpty() && r.unknown.isEmpty(), "見本のパックは 12 か所の画像を全部読む", (r.error + " " + juce::String(static_cast<int>(r.skin.images.size())) + " " + r.unknown.joinIntoString(",")).toStdString());
    check(r.ok && r.skin.name == ja("サンプルパック") && r.skin.images["box"].slice[0] == 7 && r.skin.images["window"].mode == SkinImage::Mode::Cover && r.skin.images["faderCap"].slice[0] == 0,
          "名前・9 分割・窓の描き方を読む");

    // フォルダごと固めたパックも読める
    const auto nested = folder.getChildFile("nested" + juce::String(kSkinPackExtension));
    writeZip(nested, samplePackEntries("mint/"));
    skipped.clear();
    r = parseSkinPack(nested, skipped);
    check(r.ok && r.skin.images.size() == 12, "フォルダごと固めたパックも読める", r.error.toStdString());

    // v1.00 の検査 1 回目
    {
        // 区切りが「\」の zip（Windows の PowerShell 5.1 の Compress-Archive）でも画像を見つける。フォルダごと固めた形も
        for (const juce::String prefix : {juce::String(), juce::String("mint/")}) {
            auto entries = samplePackEntries(prefix);
            for (auto& e : entries)
                e.name = e.name.replaceCharacter('/', '\\');
            const auto backslash = folder.getChildFile("backslash" + juce::String(kSkinPackExtension));
            writeZip(backslash, entries);
            skipped.clear();
            r = parseSkinPack(backslash, skipped);
            check(r.ok && r.skin.images.size() == 12 && skipped.isEmpty(), ("区切りが「\\」の zip でも 12 か所の画像を読む" + prefix).toStdString(),
                  (r.error + " " + juce::String(static_cast<int>(r.skin.images.size())) + " " + skipped.joinIntoString(",")).toStdString());
        }
        // BOM の付いた skin.json も読む
        {
            auto entries = samplePackEntries();
            for (auto& e : entries)
                if (e.name == "skin.json") {
                    juce::MemoryBlock withBom("\xEF\xBB\xBF", 3);
                    withBom.append(e.data.getData(), e.data.getSize());
                    e.data = withBom;
                }
            const auto bom = folder.getChildFile("bom" + juce::String(kSkinPackExtension));
            writeZip(bom, entries);
            skipped.clear();
            r = parseSkinPack(bom, skipped);
            check(r.ok && r.skin.images.size() == 12 && r.skin.name == ja("サンプルパック"), "BOM の付いた skin.json も読む", r.error.toStdString());
        }
        // 同じ画像をいくつの部品で使っても、読んで広げるのは 1 回。広げた大きさも 1 回だけ数える（2048 × 2048 を 9 か所で 144 MB 分）
        {
            juce::Image big(juce::Image::ARGB, 2048, 2048, true);
            big.clear(big.getBounds(), juce::Colour(0xFF203040));
            const char* keys[] = {"window", "topBar", "column", "popup", "box", "boxOn", "mute", "muteOn", "switchOn"};
            juce::String json = "{\"name\": \"shared\", \"base\": \"default\", \"images\": {";
            for (size_t k = 0; k < std::size(keys); ++k)
                json << (k == 0 ? "" : ", ") << "\"" << keys[k] << "\": \"images/big.png\"";
            json << "}}";
            const auto shared = folder.getChildFile("shared" + juce::String(kSkinPackExtension));
            writeZip(shared, {{"skin.json", textBytes(json)}, {"images/big.png", pngBytes(big)}});
            skipped.clear();
            r = parseSkinPack(shared, skipped);
            bool sameImage = r.ok && r.skin.images.size() == std::size(keys);
            if (sameImage)
                for (const char* k : keys)
                    sameImage = sameImage && r.skin.images[k].image == r.skin.images["window"].image;
            check(sameImage && skipped.isEmpty(), "同じ画像を 9 か所で使っても 1 回だけ数えて読む（絵は共有する）", r.error.toStdString());
        }
        // skin.json は 1 MB まで
        {
            auto entries = samplePackEntries();
            for (auto& e : entries)
                if (e.name == "skin.json")
                    e.data = textBytes(e.data.toString().replaceSection(e.data.toString().indexOfChar('{'), 1, "{\"pad\": \"" + juce::String::repeatedString("x", 1100 * 1024) + "\", "));
            const auto huge = folder.getChildFile("huge-json" + juce::String(kSkinPackExtension));
            writeZip(huge, entries);
            skipped.clear();
            r = parseSkinPack(huge, skipped);
            check(!r.ok && r.error.contains("1 MB"), "skin.json が 1 MB を超えるパックは断る", r.error.toStdString());
        }
        // 目次の「元の大きさ」を 0 にした項目で、広げた量の上限をすり抜けない（最終チェック 1 回目の D3）
        {
            auto entries = samplePackEntries();
            juce::MemoryBlock zeros(40 * 1024 * 1024, true);
            for (int i = 0; i < 4; ++i)
                entries.push_back({"images/zero" + juce::String(i) + ".png", zeros});
            for (auto& e : entries)
                if (e.name == "skin.json")
                    e.data = textBytes(e.data.toString().replace("\"thumb\":     \"images/thumb.png\"",
                                                                 "\"thumb\": \"images/zero0.png\", \"mute\": \"images/zero1.png\", \"lampOn\": \"images/zero2.png\", \"lampOff\": \"images/zero3.png\""));
            const auto lying = folder.getChildFile("zero-size" + juce::String(kSkinPackExtension));
            writeZip(lying, entries);
            juce::MemoryBlock bytes;
            lying.loadFileAsData(bytes);
            auto* b = static_cast<juce::uint8*>(bytes.getData());
            for (size_t at = 0; at + 46 <= bytes.getSize(); ++at)
                if (b[at] == 'P' && b[at + 1] == 'K' && b[at + 2] == 1 && b[at + 3] == 2) {
                    const int nameLen = b[at + 28] | (b[at + 29] << 8);
                    if (juce::String::fromUTF8(reinterpret_cast<const char*>(b + at + 46), nameLen).startsWith("images/zero"))
                        std::memset(b + at + 24, 0, 4);   // 中央の目次の元の大きさ
                }
            lying.replaceWithData(bytes.getData(), bytes.getSize());
            skipped.clear();
            const double started = juce::Time::getMillisecondCounterHiRes();
            r = parseSkinPack(lying, skipped);
            const double ms = juce::Time::getMillisecondCounterHiRes() - started;
            check(!r.ok || ms < 300.0, "目次の大きさが 0 の項目で 40 MB の上限をすり抜けない", std::to_string(ms) + " ms・" + skipped.joinIntoString(",").toStdString());
        }
        // 読めない飾りを何百書いても、見るのは 256 個まで。知らせに並べる名前は 20 個まで
        {
            auto entries = samplePackEntries();
            juce::String decor = "\"decor\": [";
            for (int i = 0; i < 1000; ++i)
                decor << (i == 0 ? "" : ", ") << "0";
            decor << "], ";
            for (auto& e : entries)
                if (e.name == "skin.json")
                    e.data = textBytes(e.data.toString().replaceSection(e.data.toString().indexOfChar('{'), 1, "{" + decor));
            const auto many = folder.getChildFile("many-decor" + juce::String(kSkinPackExtension));
            writeZip(many, entries);
            skipped.clear();
            r = parseSkinPack(many, skipped);
            check(r.ok && r.skin.decor.empty() && r.unknown.size() <= kMaxSkinDecorTries + 1 && r.unknown.size() >= kMaxSkinDecorTries, "読めない飾りは 256 個まで見て止める",
                  std::to_string(r.unknown.size()));
            const auto list = skinNoticeList(r.unknown);
            check(list.contains(ja("ほか ")) && list.length() < 400, "知らせに並べる名前は 20 個まで（ほか n 個）", list.toStdString());
        }
    }

    // 読めない画像は飛ばす。知らない名前は知らない項目にする
    {
        auto entries = samplePackEntries();
        for (auto& e : entries)
            if (e.name == "images/box.png")
                e.data = textBytes("not a png");
        juce::Image wide(juce::Image::ARGB, kMaxSkinImageSide + 1, 2, true);
        entries.push_back({"images/wide.png", pngBytes(wide)});
        for (auto& e : entries)
            if (e.name == "skin.json")
                e.data = textBytes(e.data.toString().replace("\"thumb\":     \"images/thumb.png\"", "\"thumb\": \"images/wide.png\", \"sparkle\": \"images/thumb.png\", \"mute\": \"images/none.png\""));
        const auto broken = folder.getChildFile("broken" + juce::String(kSkinPackExtension));
        writeZip(broken, entries);
        skipped.clear();
        r = parseSkinPack(broken, skipped);
        check(r.ok && skipped.contains("box") && skipped.contains("thumb") && r.skin.images.count("box") == 0 && r.skin.images.count("thumb") == 0 && r.skin.images.count("switchOn") == 1,
              "読めない画像・大きすぎる画像は飛ばして、ほかは読む", skipped.joinIntoString(",").toStdString());
        check(r.unknown.contains("images.sparkle"), "知らない部品の名前は知らない項目", r.unknown.joinIntoString(",").toStdString());
        check(skippedImagesText(skipped).contains(ja("読めなかった画像を飛ばしました")), "飛ばした画像を知らせる言葉", skippedImagesText(skipped).toStdString());
        const auto imported = importSkinInto(skins, broken, false);
        check(imported.error.isEmpty() && imported.notice.contains(ja("読めなかった画像を飛ばしました")) && imported.notice.contains("box"), "読み込むときに飛ばした画像を知らせる", imported.notice.toStdString());
        removeImportedSkin(skins, imported.index);
    }
    // skin.json のないパック・大きすぎるパック・色が読めないパックは断る
    {
        auto entries = samplePackEntries();
        entries.pop_back();
        const auto noJson = folder.getChildFile("nojson" + juce::String(kSkinPackExtension));
        writeZip(noJson, entries);
        skipped.clear();
        r = parseSkinPack(noJson, skipped);
        check(!r.ok && r.error.contains("skin.json"), "skin.json のないパックは断る", r.error.toStdString());
        const auto huge = folder.getChildFile("huge" + juce::String(kSkinPackExtension));
        {
            juce::FileOutputStream out(huge);
            juce::MemoryBlock block(1024 * 1024, true);
            for (int i = 0; i < 41; ++i)
                out.write(block.getData(), block.getSize());
        }
        r = parseSkinPack(huge, skipped);
        check(!r.ok && r.error.contains("40 MB"), "40 MB より大きいパックは断る（2.106 で 20 MB から上げた）", r.error.toStdString());
        check(importSkinInto(skins, huge, false).error.contains("40 MB"), "読み込むときも断る");
        auto bad = samplePackEntries();
        bad.back().data = textBytes(juce::String::fromUTF8("{ \"name\": \"読めない\", \"colors\": { \"text\": \"#FFFFFF\", \"top\": \"#FFFFFF\" } }"));
        const auto unreadable = folder.getChildFile("unreadable" + juce::String(kSkinPackExtension));
        writeZip(unreadable, bad);
        r = parseSkinPack(unreadable, skipped);
        check(!r.ok && r.error.contains(ja("明るさの差")), "読みやすさの確かめは色で行う", r.error.toStdString());
    }

    // 読み込んで当てる。画像で描き、デフォルトに戻すと画像は消える
    auto imported = importSkinInto(skins, sample, false);
    check(imported.error.isEmpty() && isImportedSkin(imported.index) && skins.getChildFile(ja("サンプルパック") + kSkinPackExtension).existsAsFile(), "設定のフォルダの skins に写して並べる",
          imported.error.toStdString());
    applySkin(imported.index);
    check(skinPart("box") != nullptr && skinPart("window") != nullptr && skinPart("thumb") != nullptr, "当てると 12 か所の画像を使う");
    {
        // 9 分割：角・辺・真ん中を別々に塗った画像を広げて、真ん中の色が広がるかを見る
        juce::Image grid(juce::Image::ARGB, 9, 9, true);
        {
            juce::Graphics g(grid);
            g.fillAll(juce::Colours::red);
            g.setColour(juce::Colours::blue);
            g.fillRect(3, 3, 3, 3);
        }
        SkinImage part;
        part.image = grid;
        part.slice[0] = part.slice[1] = part.slice[2] = part.slice[3] = 3;
        juce::Image out(juce::Image::ARGB, 60, 40, true);
        {
            juce::Graphics g(out);
            drawNineSlice(g, part, {0.0f, 0.0f, 60.0f, 40.0f});
        }
        const auto centre = out.getPixelAt(30, 20);
        const auto corner = out.getPixelAt(1, 1);
        check(centre.getBlue() > 200 && centre.getRed() < 40 && corner.getRed() > 200 && corner.getBlue() < 40, "9 分割：角はそのまま、真ん中は伸ばす",
              centre.toDisplayString(true).toStdString() + " / " + corner.toDisplayString(true).toStdString());
        // 小数の倍率（125 % など）でも 9 分割の境目に線を出さない（仕様書 2.149）。9 つを別々に伸ばすと、境目が画素の途中に来て
        // 隣どうしの縁が半透明になり、背景が細い線に透けた。塗りつぶした板を白の上に描き、内側（縁から 3 画素より内）がどこも板の色かを見る
        for (const float scale : {0.75f, 1.0f, 1.25f, 1.5f, 2.0f}) {
            int bad = 0;
            std::string where;
            for (const int width : {53, 112, 129})
                for (const int x : {7, 8}) {
                    SkinImage plain;
                    plain.image = juce::Image(juce::Image::ARGB, 20, 20, true);
                    plain.image.clear(plain.image.getBounds(), juce::Colour(0xffaa4477));
                    plain.image2x = juce::Image(juce::Image::ARGB, 40, 40, true);
                    plain.image2x.clear(plain.image2x.getBounds(), juce::Colour(0xff224477));
                    plain.slice[0] = plain.slice[1] = plain.slice[2] = plain.slice[3] = 4;
                    juce::Image seam(juce::Image::ARGB, 400, 200, true);
                    {
                        juce::Graphics g(seam);
                        g.fillAll(juce::Colours::white);
                        g.addTransform(juce::AffineTransform::scale(scale));
                        drawNineSlice(g, plain, {static_cast<float>(x), 9.0f, static_cast<float>(width), 37.0f});
                    }
                    const auto expected = scale >= 1.5f ? juce::Colour(0xff224477) : juce::Colour(0xffaa4477);   // 1.5 以上は 2 倍の絵
                    int here = 0;
                    for (int py = juce::roundToInt(9.0f * scale) + 3; py < juce::roundToInt(46.0f * scale) - 3; ++py)
                        for (int px = juce::roundToInt(static_cast<float>(x) * scale) + 3; px < juce::roundToInt(static_cast<float>(x + width) * scale) - 3; ++px)
                            if (seam.getPixelAt(px, py) != expected)
                                ++here;
                    if (here > 0)
                        where += " 幅" + std::to_string(width) + "・位置" + std::to_string(x) + "：" + std::to_string(here);
                    bad += here;
                }
            check(bad == 0, "9 分割：倍率 " + std::to_string(juce::roundToInt(scale * 100.0f)) + " % でも内側に背景が透けた線が出ない（2.149）",
                  "透けた画素 " + std::to_string(bad) + where);
        }
        // 角の透明は残す。スキンを替えたら、前のスキンの絵で合成した控えを使わない（2.149）
        for (const float scale : {0.75f, 1.25f, 1.5f}) {
            const auto roundPart = [](juce::Colour colour) {
                SkinImage p;
                p.image = juce::Image(juce::Image::ARGB, 20, 20, true);
                {
                    juce::Graphics g(p.image);
                    g.setColour(colour);
                    g.fillRoundedRectangle(0.0f, 0.0f, 20.0f, 20.0f, 7.0f);
                }
                p.slice[0] = p.slice[1] = p.slice[2] = p.slice[3] = 8;
                return p;
            };
            const auto drawn = [scale](const SkinImage& p) {
                juce::Image out(juce::Image::ARGB, 300, 200, true);
                juce::Graphics g(out);
                g.addTransform(juce::AffineTransform::scale(scale));
                drawNineSlice(g, p, {8.0f, 8.0f, 100.0f, 60.0f});
                return out;
            };
            const auto first = drawn(roundPart(juce::Colours::purple));
            ++skinGeneration();
            const auto second = drawn(roundPart(juce::Colours::orange));
            const auto cornerAt = [scale](const juce::Image& im) { return im.getPixelAt(juce::roundToInt(8.0f * scale), juce::roundToInt(8.0f * scale)); };
            const auto middleAt = [scale](const juce::Image& im) { return im.getPixelAt(juce::roundToInt(40.0f * scale), juce::roundToInt(30.0f * scale)); };
            check(cornerAt(first).getAlpha() == 0 && middleAt(first) == juce::Colours::purple && cornerAt(second).getAlpha() == 0 && middleAt(second) == juce::Colours::orange,
                  "9 分割：倍率 " + std::to_string(juce::roundToInt(scale * 100.0f)) + " % で角の透明が残り、スキンを替えると新しい絵で描く（2.149）",
                  middleAt(first).toDisplayString(true).toStdString() + " / " + middleAt(second).toDisplayString(true).toStdString());
        }
        // 箱は box の画像で描く
        juce::Image box(juce::Image::ARGB, 40, 24, true);
        {
            juce::Graphics g(box);
            drawWhiteBox(g, {0.0f, 0.0f, 40.0f, 24.0f});
        }
        check(box.getPixelAt(20, 12).getAlpha() > 200, "箱は box の画像で描く");
    }
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "スキンパックで画面を描ける");
    main.showSettings();
    check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "スキンパックで小窓を描ける");
    applySkin(skinIndexOf("default"));
    check(skinPart("box") == nullptr && skinImages().empty(), "組み込みのスキンに戻すと画像は使わない（今までどおり）");

    // 次の起動：設定のフォルダから読み直す
    importedSkins().clear();
    loadImportedSkins(skins);
    const int again = skinIndexOf("file:" + ja("サンプルパック"));
    check(isImportedSkin(again) && importedSkinAt(again)->images.size() == 12, "次の起動で設定のフォルダのパックを読む");
    // 同じ名前の色だけのスキンをパックで上書きすると、古いファイルは消える
    {
        const auto plain = folder.getChildFile("plain" + juce::String(kSkinExtension));
        plain.replaceWithText(juce::String::fromUTF8("{ \"name\": \"上書き\", \"base\": \"default\" }"));
        const auto first = importSkinInto(skins, plain, false);
        auto entries = samplePackEntries();
        entries.back().data = textBytes(entries.back().data.toString().replace(ja("サンプルパック"), ja("上書き")));
        const auto pack = folder.getChildFile("over" + juce::String(kSkinPackExtension));
        writeZip(pack, entries);
        check(first.error.isEmpty() && importSkinInto(skins, pack, false).exists, "同じ名前なら上書きしてよいかを聞く");
        const auto second = importSkinInto(skins, pack, true);
        check(second.error.isEmpty() && !skins.getChildFile(ja("上書き") + kSkinExtension).existsAsFile() && skins.getChildFile(ja("上書き") + kSkinPackExtension).existsAsFile() && !importedSkinAt(second.index)->images.empty(),
              "色だけのスキンをパックで上書きすると、写しはパックだけになる", second.error.toStdString());
        removeImportedSkin(skins, second.index);
    }
    check(removeImportedSkin(skins, skinIndexOf("file:" + ja("サンプルパック"))) && !skins.getChildFile(ja("サンプルパック") + kSkinPackExtension).existsAsFile(), "外すと写しを消す");
    check(isSkinFileName("a.unleashing-skinpack") && isSkinFileName("A.UNLEASHING-SKIN") && !isSkinFileName("a.zip"), "窓へ落とせるファイルの名前");
    importedSkins().clear();
    applySkin(skinIndexOf("default"));
    folder.deleteRecursively();
}

// --- プレミアムスキンパック（仕様書 2.106）-------------------------------------------

// 角を落とした枠の形
static juce::Path chamferPath(juce::Rectangle<float> r, float cut)
{
    juce::Path p;
    p.startNewSubPath(r.getX() + cut, r.getY());
    p.lineTo(r.getRight() - cut, r.getY());
    p.lineTo(r.getRight(), r.getY() + cut);
    p.lineTo(r.getRight(), r.getBottom() - cut);
    p.lineTo(r.getRight() - cut, r.getBottom());
    p.lineTo(r.getX() + cut, r.getBottom());
    p.lineTo(r.getX(), r.getBottom() - cut);
    p.lineTo(r.getX(), r.getY() + cut);
    p.closeSubPath();
    return p;
}

// 光る線（太い薄い線を重ねてから細い線）
static void glowStroke(juce::Graphics& g, const juce::Path& p, juce::Colour c, float width, float spread)
{
    for (int i = 4; i >= 1; --i) {
        g.setColour(c.withAlpha(0.07f * static_cast<float>(5 - i)));
        g.strokePath(p, juce::PathStrokeType(width + spread * static_cast<float>(i) * 0.5f, juce::PathStrokeType::mitered));
    }
    g.setColour(c);
    g.strokePath(p, juce::PathStrokeType(width, juce::PathStrokeType::mitered));
}

// 倍率 k で描いた絵。1 倍と 2 倍を同じ描き方で作る
static juce::Image drawnImage(int w, int h, float k, const std::function<void(juce::Graphics&)>& paint)
{
    juce::Image image(juce::Image::ARGB, juce::roundToInt(static_cast<float>(w) * k), juce::roundToInt(static_cast<float>(h) * k), true);
    {
        juce::Graphics g(image);
        g.addTransform(juce::AffineTransform::scale(k));
        paint(g);
    }
    return image;
}

namespace neon {
const juce::Colour purple(0xFF8A5CFF), purpleDim(0xFF5E44A8), lime(0xFFC6F432), limeDeep(0xFF9BC41A), ink(0xFF16121F), white(0xFFF2EEFF);
const juce::Colour panelTop(0xFF261646), panelBottom(0xFF170D2C), dark(0xFF1D1236), darker(0xFF120A22);
}

// 角を落とした光る枠（上の帯・列・小窓）。外側 g px は光のはみ出しの分
static void neonFrame(juce::Graphics& g, float w, float h, float glow, float cut, juce::Colour edge)
{
    const auto r = juce::Rectangle<float>(glow, glow, w - glow * 2.0f, h - glow * 2.0f);
    const auto path = chamferPath(r, cut);
    glowStroke(g, path, edge.withAlpha(0.9f), 1.0f, glow);
    g.setGradientFill(juce::ColourGradient(neon::panelTop, r.getTopLeft(), neon::panelBottom, r.getBottomLeft(), false));
    g.fillPath(path);
    g.setColour(edge);
    g.strokePath(path, juce::PathStrokeType(1.4f, juce::PathStrokeType::mitered));
    g.setColour(juce::Colours::white.withAlpha(0.06f));
    g.strokePath(chamferPath(r.reduced(3.0f), cut - 1.5f), juce::PathStrokeType(1.0f));
}

static void neonButton(juce::Graphics& g, float w, float h, bool on, float round, juce::Colour edge)
{
    const auto r = juce::Rectangle<float>(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    if (on) {
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFFDDFF6A), r.getTopLeft(), neon::limeDeep, r.getBottomLeft(), false));
        g.fillRoundedRectangle(r, round);
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        g.fillRoundedRectangle(r.withHeight(r.getHeight() * 0.42f).reduced(2.0f, 1.0f), round * 0.6f);
        g.setColour(juce::Colour(0xFFEFFFB0));
        g.drawRoundedRectangle(r, round, 1.0f);
    } else {
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFF2E1D52), r.getTopLeft(), juce::Colour(0xFF1A1030), r.getBottomLeft(), false));
        g.fillRoundedRectangle(r, round);
        g.setColour(juce::Colours::white.withAlpha(0.07f));
        g.fillRoundedRectangle(r.withHeight(r.getHeight() * 0.45f).reduced(2.0f, 1.0f), round * 0.6f);
        g.setColour(edge);
        g.drawRoundedRectangle(r, round, 1.0f);
    }
}

static juce::String neonJson()
{
    return juce::String::fromUTF8(R"({
  "format": "unleashing-skin",
  "version": "1.00",
  "name": "ネオン",
  "author": "Unleashing",
  "base": "dark",
  "colors": {
    "outside": "#0B0616", "window": "#120A22", "top": "#241544", "bottom": "#170D2C", "frame": "#6B4BC7", "sep": "#3A2A66",
    "text": "#F2EEFF", "muted": "#BCAEE8", "accent": "#C6F432", "onAccent": "#16121F", "m1": "#DDFF6A", "m2": "#C6F432", "m3": "#9BC41A",
    "g1": "#C6F432", "g2": "#9BC41A", "g3": "#8A5CFF", "box": "#24163F", "boxEdge": "#5E44A8", "buttonEdge": "#7A5CC8",
    "off": "#C6F432", "onOff": "#16121F", "monitorOn": "#C6F432", "monitorOnText": "#16121F", "addBg": "#C6F432", "addText": "#16121F",
    "popup": "#1E1236", "barTop": "#1E1236", "barBottom": "#170D2B", "barEdge": "#8A5CFF", "lampOn": "#7CFF4F",
    "meter1": "#C6F432", "meter2": "#DDFF6A", "meter3": "#FF5A6E", "track": "#3A2A60", "rail": "#3A2A60", "scroll": "#5E44A8"
  },
  "images": {
    "window":       { "file": "images/window.png", "mode": "cover" },
    "topBar":       { "file": "images/frame.png", "file2x": "images/frame@2x.png", "slice": [24, 24, 24, 24], "outset": [8, 8, 8, 8] },
    "column":       { "file": "images/frame.png", "file2x": "images/frame@2x.png", "slice": [24, 24, 24, 24], "outset": [8, 8, 8, 8] },
    "column.monitor": { "file": "images/frameLime.png", "file2x": "images/frameLime@2x.png", "slice": [24, 24, 24, 24], "outset": [8, 8, 8, 8] },
    "popup":        { "file": "images/frame.png", "file2x": "images/frame@2x.png", "slice": [24, 24, 24, 24], "outset": [8, 8, 8, 8] },
    "menu":         { "file": "images/menu.png", "slice": [8, 8, 8, 8] },
    "box":          { "file": "images/button.png", "file2x": "images/button@2x.png", "slice": [8, 8, 8, 8] },
    "boxOn":        { "file": "images/buttonOn.png", "file2x": "images/buttonOn@2x.png", "slice": [8, 8, 8, 8], "text": "#16121F" },
    "button.hover": { "file": "images/buttonHover.png", "file2x": "images/buttonHover@2x.png", "slice": [8, 8, 8, 8] },
    "button.down":  { "file": "images/buttonDown.png", "slice": [8, 8, 8, 8] },
    "barBox":       { "file": "images/barBox.png", "file2x": "images/barBox@2x.png", "slice": [8, 8, 8, 8] },
    "select":       { "file": "images/select.png", "file2x": "images/select@2x.png", "slice": [8, 8, 8, 8] },
    "valueBox":     { "file": "images/valueBox.png", "file2x": "images/valueBox@2x.png", "slice": [8, 8, 8, 8], "text": "#F2EEFF" },
    "addVst":       { "file": "images/buttonOn.png", "file2x": "images/buttonOn@2x.png", "slice": [8, 8, 8, 8], "text": "#16121F" },
    "addColumn":    { "file": "images/addColumn.png", "slice": [14, 14, 14, 14], "text": "#C6F432" },
    "vstRow":       { "file": "images/row.png", "file2x": "images/row@2x.png", "slice": [8, 8, 8, 8] },
    "filterRow":    { "file": "images/filterRow.png", "slice": [8, 8, 8, 8] },
    "padRowOn":     { "file": "images/buttonOn.png", "slice": [8, 8, 8, 8], "text": "#16121F" },
    "songRowOn":    { "file": "images/buttonOn.png", "slice": [8, 8, 8, 8], "text": "#16121F" },
    "mute":         { "file": "images/mute.png", "file2x": "images/mute@2x.png", "slice": [10, 10, 10, 10] },
    "mute.hover":   { "file": "images/muteHover.png", "slice": [10, 10, 10, 10] },
    "muteOn":       { "file": "images/muteOn.png", "file2x": "images/muteOn@2x.png", "slice": [10, 10, 10, 10], "text": "#FFFFFF" },
    "switchOn":     { "file": "images/switchOn.png", "slice": [7, 7, 7, 7], "text": "#16121F" },
    "switchOff":    { "file": "images/switchOff.png", "slice": [7, 7, 7, 7] },
    "monitorOn":    { "file": "images/buttonOn.png", "file2x": "images/buttonOn@2x.png", "slice": [8, 8, 8, 8], "text": "#16121F" },
    "monitorOff":   { "file": "images/button.png", "file2x": "images/button@2x.png", "slice": [8, 8, 8, 8] },
    "monitorBlocked": { "file": "images/blocked.png", "slice": [9, 9, 9, 9], "text": "#BCAEE8" },
    "faderRail":    { "file": "images/faderRail.png", "slice": [0, 10, 0, 10] },
    "faderCap":     { "file": "images/faderCap.png", "file2x": "images/faderCap@2x.png" },
    "sliderTrack":  { "file": "images/sliderTrack.png", "slice": [3, 0, 3, 0] },
    "sliderFill":   { "file": "images/sliderFill.png", "slice": [3, 0, 3, 0] },
    "thumb":        { "file": "images/thumb.png", "file2x": "images/thumb@2x.png" },
    "lampOn":       "images/lampOn.png",
    "lampOff":      "images/lampOff.png",
    "checkOn":      "images/checkOn.png",
    "checkOff":     "images/checkOff.png"
  },
  "decor": [
    { "file": "images/hex.png", "on": "topBar", "anchor": "center", "x": 170, "y": 0, "opacity": 0.85 },
    { "file": "images/stripes.png", "on": "topBar", "anchor": "center", "x": 300, "y": -10 },
    { "file": "images/chevron.png", "on": "column.send", "anchor": "right", "x": -6, "y": -80, "opacity": 0.9 },
    { "file": "images/chevron.png", "on": "column.input", "anchor": "right", "x": -6, "y": -60, "opacity": 0.9 },
    { "file": "images/chevron.png", "on": "column.master", "anchor": "right", "x": -6, "y": -110, "opacity": 0.9 },
    { "file": "images/hatch.png", "on": "column", "anchor": "bottomLeft", "x": 4, "y": -260, "opacity": 0.7 },
    { "file": "images/hatch.png", "on": "popup", "anchor": "topRight", "x": -20, "y": 14, "opacity": 0.6 }
  ]
}
)");
}

// ネオンの見本パック（仕様書 2.106）。暗い紫の地・紫の光の縁・黄緑の光・六角形・斜めの線・角を落とした枠
static std::vector<PackEntry> neonPackEntries()
{
    using namespace neon;
    std::vector<PackEntry> e;
    const auto add = [&](const char* name, const juce::Image& image) { e.push_back({juce::String("images/") + name, pngBytes(image)}); };
    const auto both = [&](const char* name, int w, int h, const std::function<void(juce::Graphics&)>& paint) {
        add((juce::String(name) + ".png").toRawUTF8(), drawnImage(w, h, 1.0f, paint));
        add((juce::String(name) + "@2x.png").toRawUTF8(), drawnImage(w, h, 2.0f, paint));
    };
    // 窓の地：六角形の網・紫の光の筋・黄緑の斜めの線
    add("window.png", drawnImage(1920, 1080, 1.0f, [](juce::Graphics& g) {
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFF1C0F36), 960.0f, 420.0f, juce::Colour(0xFF090511), 0.0f, 1080.0f, true));
        g.fillAll();
        const float side = 26.0f;
        const float hexH = side * std::sqrt(3.0f);
        g.setColour(juce::Colour(0x1A9A7CFF));
        for (int row = 0; row < 26; ++row)
            for (int col = 0; col < 50; ++col) {
                const float cx = static_cast<float>(col) * side * 1.5f;
                const float cy = static_cast<float>(row) * hexH + (col % 2 == 1 ? hexH * 0.5f : 0.0f);
                juce::Path hex;
                for (int i = 0; i < 6; ++i) {
                    const float a = juce::MathConstants<float>::pi / 3.0f * static_cast<float>(i);
                    const float x = cx + side * std::cos(a), y = cy + side * std::sin(a);
                    if (i == 0)
                        hex.startNewSubPath(x, y);
                    else
                        hex.lineTo(x, y);
                }
                hex.closeSubPath();
                g.strokePath(hex, juce::PathStrokeType(1.0f));
            }
        for (int i = 0; i < 7; ++i) {
            juce::Path streak;
            const float y = 60.0f + static_cast<float>(i) * 150.0f;
            streak.startNewSubPath(-50.0f, y + 120.0f);
            streak.lineTo(2000.0f, y - 140.0f);
            glowStroke(g, streak, (i % 3 == 0 ? lime : purple).withAlpha(i % 3 == 0 ? 0.25f : 0.35f), 1.0f, 10.0f);
        }
    }));
    both("frame", 72, 72, [](juce::Graphics& g) { neonFrame(g, 72.0f, 72.0f, 8.0f, 11.0f, purple); });
    both("frameLime", 72, 72, [](juce::Graphics& g) { neonFrame(g, 72.0f, 72.0f, 8.0f, 11.0f, limeDeep); });
    add("menu.png", drawnImage(32, 32, 1.0f, [](juce::Graphics& g) {
        g.setColour(dark);
        g.fillRoundedRectangle(0.5f, 0.5f, 31.0f, 31.0f, 6.0f);
        g.setColour(purple);
        g.drawRoundedRectangle(0.5f, 0.5f, 31.0f, 31.0f, 6.0f, 1.0f);
    }));
    both("button", 32, 24, [](juce::Graphics& g) { neonButton(g, 32.0f, 24.0f, false, 6.0f, juce::Colour(0xFF7A5CC8)); });
    both("buttonHover", 32, 24, [](juce::Graphics& g) { neonButton(g, 32.0f, 24.0f, false, 6.0f, juce::Colour(0xFFC9B6FF)); });
    add("buttonDown.png", drawnImage(32, 24, 1.0f, [](juce::Graphics& g) { neonButton(g, 32.0f, 24.0f, false, 6.0f, lime); }));
    both("buttonOn", 32, 24, [](juce::Graphics& g) { neonButton(g, 32.0f, 24.0f, true, 6.0f, lime); });
    both("barBox", 32, 24, [](juce::Graphics& g) { neonButton(g, 32.0f, 24.0f, false, 6.0f, juce::Colour(0xFF9C7CFF)); });
    both("select", 32, 24, [](juce::Graphics& g) {
        g.setColour(darker);
        g.fillRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f);
        g.setColour(juce::Colour(0xFF7A5CC8));
        g.drawRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f, 1.0f);
    });
    both("valueBox", 32, 24, [](juce::Graphics& g) {
        g.setColour(juce::Colour(0xFF0C0716));
        g.fillRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f);
        g.setColour(lime.withAlpha(0.85f));
        g.drawRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f, 1.2f);
    });
    add("addColumn.png", drawnImage(40, 120, 1.0f, [](juce::Graphics& g) {
        juce::Path outline;
        outline.addRoundedRectangle(1.0f, 1.0f, 38.0f, 118.0f, 10.0f);
        juce::Path dashed;
        const float dashes[] = {5.0f, 4.0f};
        juce::PathStrokeType(1.4f).createDashedStroke(dashed, outline, dashes, 2);
        g.setColour(lime.withAlpha(0.9f));
        g.fillPath(dashed);
    }));
    both("row", 32, 24, [](juce::Graphics& g) {
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFF2A1A4C), 0.0f, 0.0f, juce::Colour(0xFF1F1339), 0.0f, 24.0f, false));
        g.fillRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 7.0f);
        g.setColour(purpleDim);
        g.drawRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 7.0f, 1.0f);
    });
    add("filterRow.png", drawnImage(32, 24, 1.0f, [](juce::Graphics& g) {
        g.setColour(juce::Colour(0xFF1A1030));
        g.fillRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f);
        g.setColour(lime.withAlpha(0.45f));
        g.drawRoundedRectangle(0.5f, 0.5f, 31.0f, 23.0f, 6.0f, 1.0f);
    }));
    both("mute", 48, 42, [](juce::Graphics& g) { neonButton(g, 48.0f, 42.0f, false, 9.0f, juce::Colour(0xFF8C76D6)); });
    add("muteHover.png", drawnImage(48, 42, 1.0f, [](juce::Graphics& g) { neonButton(g, 48.0f, 42.0f, false, 9.0f, juce::Colour(0xFFC9B6FF)); }));
    both("muteOn", 48, 42, [](juce::Graphics& g) {
        const auto r = juce::Rectangle<float>(0.5f, 0.5f, 47.0f, 41.0f);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFFFF5A6E), r.getTopLeft(), juce::Colour(0xFFB8243A), r.getBottomLeft(), false));
        g.fillRoundedRectangle(r, 9.0f);
        g.setColour(juce::Colour(0xFFFFB3BE));
        g.drawRoundedRectangle(r, 9.0f, 1.0f);
    });
    add("switchOn.png", drawnImage(27, 21, 1.0f, [](juce::Graphics& g) { neonButton(g, 27.0f, 21.0f, true, 6.0f, lime); }));
    add("switchOff.png", drawnImage(27, 21, 1.0f, [](juce::Graphics& g) { neonButton(g, 27.0f, 21.0f, false, 6.0f, purpleDim); }));
    add("blocked.png", drawnImage(32, 24, 1.0f, [](juce::Graphics& g) {
        juce::Path outline;
        outline.addRoundedRectangle(1.0f, 1.0f, 30.0f, 22.0f, 7.0f);
        juce::Path dashed;
        const float dashes[] = {4.0f, 3.0f};
        juce::PathStrokeType(1.0f).createDashedStroke(dashed, outline, dashes, 2);
        g.setColour(juce::Colour(0xFF9C8CC8));
        g.fillPath(dashed);
    }));
    add("faderRail.png", drawnImage(12, 64, 1.0f, [](juce::Graphics& g) {
        juce::Path line;
        line.startNewSubPath(6.0f, 3.0f);
        line.lineTo(6.0f, 61.0f);
        glowStroke(g, line, lime, 2.4f, 6.0f);
    }));
    both("faderCap", 24, 12, [](juce::Graphics& g) {
        const auto r = juce::Rectangle<float>(0.5f, 0.5f, 23.0f, 11.0f);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFFD9D4E8), r.getTopLeft(), juce::Colour(0xFF7E7894), r.getBottomLeft(), false));
        g.fillRoundedRectangle(r, 3.0f);
        g.setColour(juce::Colour(0xFF3B3550));
        g.drawRoundedRectangle(r, 3.0f, 1.0f);
        g.setColour(lime);
        g.fillRoundedRectangle(6.0f, 5.2f, 12.0f, 1.8f, 0.9f);
    });
    add("sliderTrack.png", drawnImage(24, 6, 1.0f, [](juce::Graphics& g) {
        g.setColour(juce::Colour(0xFF4A3A70));
        g.fillRoundedRectangle(0.0f, 1.0f, 24.0f, 4.0f, 2.0f);
    }));
    add("sliderFill.png", drawnImage(24, 6, 1.0f, [](juce::Graphics& g) {
        g.setColour(lime.withAlpha(0.9f));
        g.fillRoundedRectangle(0.0f, 1.0f, 24.0f, 4.0f, 2.0f);
    }));
    both("thumb", 12, 14, [](juce::Graphics& g) {
        const auto r = juce::Rectangle<float>(0.5f, 0.5f, 11.0f, 13.0f);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xFFE6FF8A), r.getTopLeft(), limeDeep, r.getBottomLeft(), false));
        g.fillRoundedRectangle(r, 3.0f);
        g.setColour(ink.withAlpha(0.6f));
        g.drawRoundedRectangle(r, 3.0f, 1.0f);
    });
    add("lampOn.png", drawnImage(16, 16, 1.0f, [](juce::Graphics& g) {
        g.setColour(juce::Colour(0x557CFF4F));
        g.fillEllipse(0.0f, 0.0f, 16.0f, 16.0f);
        g.setColour(juce::Colour(0xFF7CFF4F));
        g.fillEllipse(3.0f, 3.0f, 10.0f, 10.0f);
    }));
    add("lampOff.png", drawnImage(16, 16, 1.0f, [](juce::Graphics& g) {
        g.setColour(juce::Colour(0xFF6E6688));
        g.fillEllipse(3.0f, 3.0f, 10.0f, 10.0f);
    }));
    add("checkOn.png", drawnImage(16, 16, 1.0f, [](juce::Graphics& g) {
        neonButton(g, 16.0f, 16.0f, true, 3.0f, lime);
        juce::Path tick;
        tick.startNewSubPath(4.0f, 8.5f);
        tick.lineTo(7.0f, 11.5f);
        tick.lineTo(12.0f, 4.5f);
        g.setColour(ink);
        g.strokePath(tick, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }));
    add("checkOff.png", drawnImage(16, 16, 1.0f, [](juce::Graphics& g) { neonButton(g, 16.0f, 16.0f, false, 3.0f, purpleDim); }));
    // 飾り：六角形の固まり・黄緑の斜めの線・くの字の線・斜線
    add("hex.png", drawnImage(150, 52, 1.0f, [](juce::Graphics& g) {
        const float side = 9.0f;
        const float hexH = side * std::sqrt(3.0f);
        for (int col = 0; col < 9; ++col)
            for (int row = 0; row < 3; ++row) {
                const float cx = 12.0f + static_cast<float>(col) * side * 1.5f;
                const float cy = 8.0f + static_cast<float>(row) * hexH + (col % 2 == 1 ? hexH * 0.5f : 0.0f);
                juce::Path hex;
                for (int i = 0; i < 6; ++i) {
                    const float a = juce::MathConstants<float>::pi / 3.0f * static_cast<float>(i);
                    if (i == 0)
                        hex.startNewSubPath(cx + side * std::cos(a), cy + side * std::sin(a));
                    else
                        hex.lineTo(cx + side * std::cos(a), cy + side * std::sin(a));
                }
                hex.closeSubPath();
                const float fade = 1.0f - std::abs(static_cast<float>(col) - 4.0f) / 5.0f;
                g.setColour(purple.withAlpha(0.18f + 0.3f * fade));
                g.strokePath(hex, juce::PathStrokeType(1.0f));
            }
    }));
    add("stripes.png", drawnImage(44, 18, 1.0f, [](juce::Graphics& g) {
        for (int i = 0; i < 3; ++i) {
            juce::Path p;
            const float x = 6.0f + static_cast<float>(i) * 12.0f;
            p.startNewSubPath(x, 16.0f);
            p.lineTo(x + 7.0f, 2.0f);
            glowStroke(g, p, lime, 3.0f, 4.0f);
        }
    }));
    add("chevron.png", drawnImage(70, 220, 1.0f, [](juce::Graphics& g) {
        juce::Path c;
        c.startNewSubPath(68.0f, 6.0f);
        c.lineTo(68.0f, 60.0f);
        c.lineTo(30.0f, 98.0f);
        c.lineTo(30.0f, 122.0f);
        c.lineTo(68.0f, 160.0f);
        c.lineTo(68.0f, 214.0f);
        g.setColour(purple.withAlpha(0.55f));
        g.strokePath(c, juce::PathStrokeType(1.6f));
        juce::Path inner;
        inner.startNewSubPath(60.0f, 74.0f);
        inner.lineTo(40.0f, 94.0f);
        inner.lineTo(40.0f, 126.0f);
        inner.lineTo(60.0f, 146.0f);
        inner.closeSubPath();
        g.setColour(purple.withAlpha(0.18f));
        g.fillPath(inner);
        juce::Path bar;
        bar.startNewSubPath(46.0f, 96.0f);
        bar.lineTo(46.0f, 124.0f);
        glowStroke(g, bar, lime, 3.0f, 5.0f);
    }));
    add("hatch.png", drawnImage(18, 60, 1.0f, [](juce::Graphics& g) {
        g.setColour(purple.withAlpha(0.45f));
        for (int i = 0; i < 8; ++i) {
            const float y = 4.0f + static_cast<float>(i) * 7.0f;
            g.drawLine(2.0f, y + 6.0f, 14.0f, y, 2.0f);
        }
    }));
    e.push_back({"skin.json", textBytes(neonJson())});
    return e;
}

// テンプレート（仕様書 2.106）。部品ごとの大きさの目安・9 分割の線（赤紫）・光のはみ出しの範囲（水色）を描いた PNG と skin.json の雛形
struct TemplatePart {
    const char* name;
    int w, h;
    int slice;
    int outset;
};

static const std::vector<TemplatePart>& templateParts()
{
    static const std::vector<TemplatePart> list = {
        {"window", 1920, 1080, 0, 0}, {"topBar", 80, 68, 24, 8}, {"column", 80, 80, 24, 8}, {"popup", 80, 80, 24, 8}, {"menu", 32, 32, 8, 0},
        {"box", 32, 24, 8, 0}, {"boxOn", 32, 24, 8, 0}, {"button", 32, 24, 8, 0}, {"buttonOn", 32, 24, 8, 0}, {"barBox", 32, 24, 8, 0},
        {"tab", 32, 24, 8, 0}, {"tabOn", 32, 24, 8, 0}, {"fold", 18, 18, 5, 0}, {"chip", 32, 20, 7, 0}, {"chipOn", 32, 20, 7, 0},
        {"select", 32, 24, 8, 0}, {"valueBox", 32, 24, 8, 0}, {"textField", 32, 30, 8, 0}, {"addVst", 32, 24, 8, 0}, {"addColumn", 40, 120, 14, 0},
        {"vstRow", 32, 24, 8, 0}, {"filterRow", 32, 25, 8, 0}, {"padRow", 32, 18, 6, 0}, {"padRowOn", 32, 18, 6, 0}, {"songRow", 32, 18, 6, 0},
        {"songRowOn", 32, 18, 6, 0}, {"transport", 26, 22, 7, 0}, {"transportOn", 26, 22, 7, 0}, {"mute", 48, 42, 10, 0}, {"muteOn", 48, 42, 10, 0},
        {"muteSmall", 32, 24, 7, 0}, {"muteSmallOn", 32, 24, 7, 0}, {"switchOn", 27, 21, 7, 0}, {"switchOff", 27, 21, 7, 0},
        {"monitorOn", 32, 26, 8, 0}, {"monitorOff", 32, 26, 8, 0}, {"monitorBlocked", 32, 26, 8, 0}, {"faderRail", 12, 64, 10, 0},
        {"faderCap", 24, 12, 0, 0}, {"sliderTrack", 24, 6, 3, 0}, {"sliderFill", 24, 6, 3, 0}, {"thumb", 12, 14, 0, 0},
        {"lampOn", 16, 16, 0, 0}, {"lampOff", 16, 16, 0, 0}, {"checkOn", 16, 16, 0, 0}, {"checkOff", 16, 16, 0, 0}, {"roundButton", 30, 24, 8, 0},
    };
    return list;
}

static bool writeSkinTemplate(const juce::File& folder)
{
    folder.getChildFile("images").createDirectory();
    juce::String json;
    json << "{\n  \"format\": \"unleashing-skin\",\n  \"version\": \"" << kAppVersion << "\",\n  \"name\": \"" << ja("テンプレート") << "\",\n  \"author\": \"\",\n  \"base\": \"default\",\n  \"colors\": {},\n"
         // デフォルトは VST の行を線で区切る形（2.135）。テンプレートは全部の絵が出るように箱の行にする
         << "  \"style\": { \"flatRows\": false },\n  \"images\": {\n";
    bool ok = true;
    const auto& parts = templateParts();
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        const auto image = drawnImage(p.w, p.h, 1.0f, [&](juce::Graphics& g) {
            const auto all = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(p.w), static_cast<float>(p.h));
            const auto body = all.reduced(static_cast<float>(p.outset));
            if (p.outset > 0) {
                g.setColour(juce::Colour(0x5533CCFF));   // 光のはみ出しの範囲
                g.fillRect(all);
            }
            g.setColour(juce::Colour(0xFFE8E4F2));
            g.fillRect(body);
            g.setColour(juce::Colour(0xFF9A93B0));
            g.drawRect(body, 1.0f);
            if (p.slice > 0) {
                g.setColour(juce::Colour(0xFFE0309A));   // 9 分割の線
                const float s = static_cast<float>(p.slice);
                g.drawLine(s, 0.0f, s, all.getHeight(), 1.0f);
                g.drawLine(all.getWidth() - s, 0.0f, all.getWidth() - s, all.getHeight(), 1.0f);
                g.drawLine(0.0f, s, all.getWidth(), s, 1.0f);
                g.drawLine(0.0f, all.getHeight() - s, all.getWidth(), all.getHeight() - s, 1.0f);
            }
        });
        const auto file = folder.getChildFile("images").getChildFile(juce::String(p.name) + ".png");
        file.deleteFile();
        {
            juce::FileOutputStream out(file);
            juce::PNGImageFormat png;
            ok = ok && out.openedOk() && png.writeImageToStream(image, out);
        }
        json << "    \"" << p.name << "\": { \"file\": \"images/" << p.name << ".png\"";
        if (p.slice > 0)
            json << ", \"slice\": [" << p.slice << ", " << p.slice << ", " << p.slice << ", " << p.slice << "]";
        if (p.outset > 0)
            json << ", \"outset\": [" << p.outset << ", " << p.outset << ", " << p.outset << ", " << p.outset << "]";
        if (juce::String(p.name) == "window")
            json << ", \"mode\": \"cover\"";
        json << " }" << (i + 1 < parts.size() ? "," : "") << "\n";
    }
    json << "  },\n  \"decor\": []\n}\n";
    ok = ok && folder.getChildFile("skin.json").replaceWithText(json, false, false, "\r\n");
    return ok;
}

// 部品の名前ごとに違う色の絵を入れたパック（部品の地図の試験）
static juce::Colour partColour(int index)
{
    return juce::Colour::fromHSV(static_cast<float>((index * 37) % 360) / 360.0f, 0.75f, 0.35f + 0.5f * static_cast<float>(index % 3) / 2.0f, 1.0f);
}

static std::vector<PackEntry> colourPackEntries(const juce::String& extraImages = {}, const juce::String& decor = "[]")
{
    std::vector<PackEntry> e;
    juce::String images;
    const auto& table = skinPartTable();
    for (size_t i = 0; i < table.size(); ++i) {
        const auto name = juce::String(table[i].name);
        if (name == "window")
            continue;
        juce::Image solid(juce::Image::ARGB, 8, 8, true);
        solid.clear(solid.getBounds(), partColour(static_cast<int>(i)));
        e.push_back({"c/" + name + ".png", pngBytes(solid)});
        images << (images.isEmpty() ? "" : ",\n") << "\"" << name << "\": \"c/" << name << ".png\"";
    }
    if (extraImages.isNotEmpty())
        images << ",\n" << extraImages;
    // もとは箱の行のスキン。2.135 でデフォルトが平らな行（VST の行に絵を使わない）になったので、前のデフォルトの modern にする
    e.push_back({"skin.json", textBytes("{ \"name\": \"colours\", \"base\": \"modern\", \"images\": {\n" + images + "\n}, \"decor\": " + decor + " }")});
    return e;
}

static int partIndex(const juce::String& name)
{
    const auto& table = skinPartTable();
    for (size_t i = 0; i < table.size(); ++i)
        if (name == table[i].name)
            return static_cast<int>(i);
    return -1;
}

static bool closeColour(juce::Colour a, juce::Colour b, int tolerance = 10)
{
    return std::abs(a.getRed() - b.getRed()) <= tolerance && std::abs(a.getGreen() - b.getGreen()) <= tolerance && std::abs(a.getBlue() - b.getBlue()) <= tolerance;
}

// 部品の場所のうち、親に切られずに見えている部分（main の座標）。全部見えていなければ空
static juce::Rectangle<int> fullyVisibleArea(juce::Component& main, juce::Component& c, juce::Rectangle<int> area)
{
    auto r = area;
    juce::Component* at = &c;
    while (at != nullptr && at != &main) {
        if (!at->getLocalBounds().contains(r) || at->getAlpha() < 1.0f || !at->isVisible())
            return {};
        r = r + at->getPosition();
        at = at->getParentComponent();
    }
    return at == &main && main.getLocalBounds().contains(r) ? r : juce::Rectangle<int>();
}

void testPremiumPack()
{
    std::puts("プレミアムスキンパック（仕様書 2.106）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-premium-test");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto skins = folder.getChildFile("skins");
    importedSkins().clear();

    // 名前と戻り先
    check(skinImageParts().size() >= 45 && skinImageParts().contains("valueBox") && skinImageParts().contains("column.monitor"), "部品の名前は約 45（2.105 の 12 か所を含む）", std::to_string(skinImageParts().size()));
    check(isSkinImageKey("button.hover") && isSkinImageKey("column.voice.down") && !isSkinImageKey("button.blink") && !isSkinImageKey("sparkle"), "状態の名前は .hover・.down・.disabled だけ");
    check(juce::String(skinFallbackOf("tab")) == "button" && juce::String(skinFallbackOf("button")) == "box" && skinFallbackOf("box") == nullptr && juce::String(skinFallbackOf("column.pc")) == "column", "戻り先");

    // 2.105 の見本パックは、新しい名前でも同じ絵を使う（見た目が変わらない）
    {
        const auto sample = folder.getChildFile("sample" + juce::String(kSkinPackExtension));
        writeZip(sample, samplePackEntries());
        const auto imported = importSkinInto(skins, sample, false);
        applySkin(imported.index);
        juce::String used;
        check(skinResolve("valueBox", nullptr, &used) == skinPart("box") && used == "box" && skinResolve("tabOn") == skinPart("boxOn") && skinResolve("faderRail") == nullptr,
              "2.105 の見本パック：数字の欄は box、押したタブは boxOn、溝は色のまま", used.toStdString());
        check(skinOwnsColumns() && skinHasBackdrop() && !skinHasStateImages(), "トラックの絵があるパックは窓がトラックの地を描く。状態の絵はない");
        applySkin(skinIndexOf("default"));
        removeImportedSkin(skins, imported.index);
    }

    // 部品の地図：名前ごとに違う色の絵で描いて、それぞれの部品がその色で描かれる
    const auto colours = folder.getChildFile("colours" + juce::String(kSkinPackExtension));
    check(writeZip(colours, colourPackEntries("\"button.disabled\": \"c/box.png\"", "[{ \"file\": \"c/fold.png\", \"on\": \"window\", \"anchor\": \"bottomRight\", \"x\": -4, \"y\": -4, \"width\": 10, \"height\": 10 }]")),
          "試験の前提：色のパックを書ける");
    juce::StringArray skipped;
    auto parsed = parseSkinPack(colours, skipped);
    check(parsed.ok && skipped.isEmpty() && parsed.unknown.isEmpty() && parsed.skin.decor.size() == 1, "色のパックを読める", (parsed.error + " " + skipped.joinIntoString(",") + " " + parsed.unknown.joinIntoString(",")).toStdString());
    importedSkins().clear();
    importedSkins().push_back(parsed.skin);
    applySkin(skinCount() - 1);
    {
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotPad);
        main.addSlot(SlotJukebox);
        main.addSlot(SlotInput);
        for (int i = 0; i < 6; ++i)
            main.refreshNow(0.0f);
        juce::StringArray drawn, wrong;
        const auto look = [&](const char* when) {
            skinMapRecords().clear();
            skinMapRecording() = true;
            const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            skinMapRecording() = false;
            for (const auto& rec : skinMapRecords()) {
                drawn.addIfNotAlreadyThere(rec.name);
                auto* c = rec.component.getComponent();
                const int index = partIndex(rec.name);
                if (c == nullptr || index < 0 || !c->isEnabled())
                    continue;
                // 小窓が開いている間は、小窓の中の部品だけを見る（下は暗い幕で色が変わる）
                if (auto* overlay = main.overlay(); overlay != nullptr && c != overlay && !overlay->isParentOf(c))
                    continue;
                // 溝はつまみと重なるので色を見ない（描かれたことだけを見る）
                if (rec.name == "faderRail" || rec.name.startsWith("slider"))
                    continue;
                // 縦横比を保つ部品は場所の真ん中、ほかは左上の内側
                const bool centred = rec.name == "faderCap" || rec.name == "thumb" || rec.name.startsWith("lamp") || rec.name.startsWith("check");
                const auto area = c == &main ? rec.area.getSmallestIntegerContainer() : fullyVisibleArea(main, *c, rec.area.getSmallestIntegerContainer());
                if (area.getWidth() < 6 || area.getHeight() < 6)
                    continue;
                const auto at = centred ? area.getCentre() : area.getTopLeft() + juce::Point<int>(2, 2);
                // 押せない部品は disabled の絵（box の色）
                const auto expected = partColour(index);
                if (!closeColour(image.getPixelAt(at.x, at.y), expected, 12))
                    wrong.addIfNotAlreadyThere(rec.name + "@" + juce::String(when) + " " + image.getPixelAt(at.x, at.y).toDisplayString(false) + "/" + expected.toDisplayString(false));
            }
        };
        look("main");
        model.setFolded(foldIdOfVoice(0), true);
        model.setFolded(kMasterFoldId, true);
        main.refreshNow(0.0f);
        main.refreshNow(0.0f);
        look("folded");
        model.setFolded(foldIdOfVoice(0), false);
        model.setFolded(kMasterFoldId, false);
        model.setOkeDirect(true);
        model.params().voiceMutes[0].store(true);
        main.refreshNow(0.0f);
        look("direct");
        model.setOkeDirect(false);
        model.params().voiceMutes[0].store(false);
        main.refreshNow(0.0f);
        main.showSettings();
        if (auto* settings = dynamic_cast<SettingsPanel*>(main.overlay()))
            for (int t = 0; t < SettingsPanel::kTabCount; ++t) {
                settings->showTab(t);
                look("settings");
            }
        main.showSaveName();
        look("save-name");
        main.showChannelStrip(stripFxOfVoice(0), ja("マイク"));
        look("strip");
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        juce::StringArray missing;
        for (const auto& p : skinPartTable()) {
            const juce::String name = p.name;
            // window は窓の地・column と box と boxOn は戻り先だけの名前・メニューは別の窓。
            // 鳴っている効果音と BGM・畳んだ列のミュート中・OBS のランプの片方・外したチェックは試験の画面にない
            static const juce::StringArray notHere{"window", "column", "box", "boxOn", "menu", "padRowOn", "songRowOn", "transportOn", "muteSmallOn", "lampOn", "lampOff", "checkOff"};
            if (notHere.contains(name))
                continue;
            if (!drawn.contains(name))
                missing.add(name);
        }
        check(missing.isEmpty(), "全部の部品の名前がどこかの部品で描かれる", missing.joinIntoString(",").toStdString());
        check(drawn.contains("column.voice") || drawn.contains("column"), "マイクのトラックの地を窓が描く");
        check(wrong.isEmpty(), "部品は自分の名前の絵の色で描かれる", wrong.joinIntoString(" | ").substring(0, 1500).toStdString());
        // 飾り：窓の右下。小窓を閉じてから見る（暗い幕で色が変わる）
        if (auto* overlay = main.overlay())
            overlay->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
        check(main.overlay() == nullptr, "試験の前提：小窓を閉じた");
        const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const auto inner = main.getLocalBounds().reduced(2);
        check(closeColour(image.getPixelAt(inner.getRight() - 9, inner.getBottom() - 9), partColour(partIndex("fold"))), "飾りは基準点（右下）からずらした所に置く",
              image.getPixelAt(inner.getRight() - 9, inner.getBottom() - 9).toDisplayString(false).toStdString());
        // 覚えた地は何度描いても作り直さない。列の場所が変わったら作り直す
        const int builds = main.backdropBuildsForTest();
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        check(main.backdropBuildsForTest() == builds, "覚えた地は同じ形なら作り直さない", std::to_string(builds) + " / " + std::to_string(main.backdropBuildsForTest()));
        model.setFolded(foldIdOfVoice(0), true);
        main.refreshNow(0.0f);
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        check(main.backdropBuildsForTest() == builds + 1, "トラックを畳むと作り直す");
        model.setFolded(foldIdOfVoice(0), false);
        main.refreshNow(0.0f);
        // 押せない部品は disabled の絵
        BoxButton off(ja("試験"));
        off.setBounds(0, 0, 40, 20);
        off.setEnabled(false);
        juce::String used;
        skinResolve("button", &off, &used);
        check(used == "button.disabled", "押せない部品は .disabled の絵", used.toStdString());
        check(!main.hoverRepaintForTest(), "乗せた時の絵がないパックではマウスの出入りで描き直さない");
    }

    // 光のはみ出し：列の外（列と列の間）にも描く
    {
        auto entries = colourPackEntries();
        entries.back().data = textBytes(entries.back().data.toString().replace("\"column.monitor\": \"c/column.monitor.png\"", "\"column.monitor\": { \"file\": \"c/column.monitor.png\", \"outset\": [4, 4, 4, 4] }"));
        const auto glow = folder.getChildFile("glow" + juce::String(kSkinPackExtension));
        writeZip(glow, entries);
        skipped.clear();
        parsed = parseSkinPack(glow, skipped);
        check(parsed.ok && parsed.skin.images["column.monitor"].outset[0] == 4, "outset を読む", parsed.error.toStdString());
        importedSkins().clear();
        importedSkins().push_back(parsed.skin);
        applySkin(skinCount() - 1);
        RecordingModel model;
        MainComponent main(model);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        const auto areas = main.backdropAreasForTest();
        juce::Rectangle<int> monitor;
        for (const auto& a : areas)
            if (a.name == "column.monitor")
                monitor = a.area;
        const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        check(!monitor.isEmpty() && closeColour(image.getPixelAt(monitor.getX() - 2, monitor.getCentreY()), partColour(partIndex("column.monitor"))), "トラックの絵は outset の分だけトラックの外（トラックの間）にも出る",
              monitor.isEmpty() ? std::string() : image.getPixelAt(monitor.getX() - 2, monitor.getCentreY()).toDisplayString(false).toStdString());
        // outset は上の帯・列・小窓だけ
        auto bad = colourPackEntries();
        bad.back().data = textBytes(bad.back().data.toString().replace("\"box\": \"c/box.png\"", "\"box\": { \"file\": \"c/box.png\", \"outset\": [4, 4, 4, 4], \"text\": \"#123456\" }"));
        const auto badPack = folder.getChildFile("bad" + juce::String(kSkinPackExtension));
        writeZip(badPack, bad);
        parsed = parseSkinPack(badPack, skipped);
        check(parsed.ok && parsed.unknown.contains("images.box.outset") && parsed.skin.images["box"].outset[0] == 0 && parsed.skin.images["box"].hasText, "箱の outset は知らない項目。文字の色は読む", parsed.unknown.joinIntoString(",").toStdString());
    }

    // 2 倍の絵：倍率 1.5 以上で使う
    {
        SkinImage part;
        part.image = juce::Image(juce::Image::ARGB, 8, 8, true);
        part.image.clear(part.image.getBounds(), juce::Colours::red);
        part.image2x = juce::Image(juce::Image::ARGB, 16, 16, true);
        part.image2x.clear(part.image2x.getBounds(), juce::Colours::blue);
        part.slice[0] = part.slice[1] = part.slice[2] = part.slice[3] = 2;
        juce::Image one(juce::Image::ARGB, 40, 40, true), two(juce::Image::ARGB, 80, 80, true);
        {
            juce::Graphics g(one);
            drawNineSlice(g, part, {0.0f, 0.0f, 40.0f, 40.0f});
        }
        {
            juce::Graphics g(two);
            g.addTransform(juce::AffineTransform::scale(2.0f));
            drawNineSlice(g, part, {0.0f, 0.0f, 40.0f, 40.0f});
        }
        check(one.getPixelAt(20, 20).getRed() > 200 && two.getPixelAt(40, 40).getBlue() > 200 && two.getPixelAt(1, 1).getBlue() > 200, "倍率 1 では 1 倍の絵、2 では 2 倍の絵",
              one.getPixelAt(20, 20).toDisplayString(false).toStdString() + " / " + two.getPixelAt(40, 40).toDisplayString(false).toStdString());
    }

    // 上限：飾り 64 枚・広げて 128 MB
    {
        juce::String decor = "[";
        for (int i = 0; i < 70; ++i)
            decor << (i > 0 ? "," : "") << "{ \"file\": \"c/fold.png\", \"on\": \"window\" }";
        decor << "]";
        const auto many = folder.getChildFile("many" + juce::String(kSkinPackExtension));
        writeZip(many, colourPackEntries({}, decor));
        parsed = parseSkinPack(many, skipped);
        check(parsed.ok && parsed.skin.decor.size() == 64 && parsed.unknown.joinIntoString(",").contains("64"), "飾りは 64 枚まで", std::to_string(parsed.skin.decor.size()));
        std::vector<PackEntry> big;
        juce::Image large(juce::Image::RGB, 4096, 4096, true);
        large.clear(large.getBounds(), juce::Colours::black);
        const auto bytes = pngBytes(large);
        for (const char* name : {"a", "b", "c"})
            big.push_back({juce::String(name) + ".png", bytes});
        big.push_back({"skin.json", textBytes("{ \"name\": \"big\", \"images\": { \"box\": \"a.png\", \"boxOn\": \"b.png\", \"mute\": \"c.png\" } }")});
        const auto huge = folder.getChildFile("decoded" + juce::String(kSkinPackExtension));
        writeZip(huge, big);
        check(huge.getSize() < kMaxSkinPackBytes, "試験の前提：ファイルは小さい", std::to_string(huge.getSize()));
        parsed = parseSkinPack(huge, skipped);
        check(!parsed.ok && parsed.error.contains("128 MB"), "広げると 128 MB を超えるパックは断る", parsed.error.toStdString());
    }

    // ネオンの見本：全部読めて、読みやすさの確かめも通る
    {
        const auto neonPack = folder.getChildFile("neon" + juce::String(kSkinPackExtension));
        check(writeZip(neonPack, neonPackEntries()), "試験の前提：ネオンの見本を書ける");
        skipped.clear();
        parsed = parseSkinPack(neonPack, skipped);
        check(parsed.ok && skipped.isEmpty() && parsed.unknown.isEmpty() && parsed.skin.decor.size() == 7 && parsed.skin.images.count("button.hover") == 1,
              "ネオンの見本は飛ばす画像も知らない項目もなく読める", (parsed.error + " " + skipped.joinIntoString(",") + " " + parsed.unknown.joinIntoString(",")).toStdString());
        importedSkins().clear();
        importedSkins().push_back(parsed.skin);
        applySkin(skinCount() - 1);
        check(skinHasStateImages(), "ネオンには乗せた時の絵がある");
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotPad);
        main.addSlot(SlotJukebox);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        check(main.hoverRepaintForTest(), "乗せた時の絵があるとマウスの出入りで描き直す");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid() && main.createComponentSnapshot(main.getLocalBounds(), true, 1.5f).isValid(), "ネオンで画面を描ける（100 % と 150 %）");
        main.showSettings();
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "ネオンで小窓を描ける");
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);

        // 軽さ：メーターの場所だけを描き直す 1 コマの時間を、色だけのスキン（ダーク）と比べる
        const auto frameMs = [&](int skin) {
            applySkin(skin);
            RecordingModel m2;
            MainComponent bench(m2);
            bench.addSlot(SlotPad);
            bench.addSlot(SlotJukebox);
            for (int i = 0; i < 4; ++i)
                bench.refreshNow(0.0f);
            std::vector<juce::Rectangle<int>> meters;
            std::function<void(juce::Component&)> collect = [&](juce::Component& c) {
                if (!c.isVisible())
                    return;
                if (dynamic_cast<VMeter*>(&c) != nullptr)
                    meters.push_back(bench.getLocalArea(&c, c.getLocalBounds()));
                for (auto* child : c.getChildren())
                    collect(*child);
            };
            for (auto* child : bench.getChildren())
                collect(*child);
            std::printf("  メーター %d 本\n", static_cast<int>(meters.size()));
            bench.createComponentSnapshot(bench.getLocalBounds(), true, 1.0f);
            const double start = juce::Time::getMillisecondCounterHiRes();
            constexpr int kFrames = 30;
            for (int f = 0; f < kFrames; ++f)
                for (const auto& r : meters)
                    bench.createComponentSnapshot(r, true, 1.0f);
            return (juce::Time::getMillisecondCounterHiRes() - start) / kFrames;
        };
        const double plain = frameMs(skinIndexOf("dark"));
        importedSkins().clear();
        importedSkins().push_back(parsed.skin);
        const double rich = frameMs(skinCount() - 1);
        std::printf("  メーターの 1 コマ：ダーク %.2f ms / ネオン %.2f ms（%.0f %%）\n", plain, rich, plain > 0.0 ? rich / plain * 100.0 : 0.0);
        check(rich <= plain * 2.0 + 0.5, "ネオンでもメーターの 1 コマは色だけのスキンの 2 倍まで", std::to_string(plain) + " / " + std::to_string(rich));
    }
    importedSkins().clear();
    applySkin(skinIndexOf("default"));
    folder.deleteRecursively();
}

// 効果音と BGM の内蔵 EQ の ON/OFF（仕様書 2.107）と半透明化（仕様書 2.108）
void testV100d()
{
    std::puts("内蔵 EQ のボタンの大きさ（仕様書 2.107）と半透明化（仕様書 2.108）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    for (int i = 0; i < 6; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, jukeSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
    }
    check(padSlot >= 0 && jukeSlot >= 0, "試験の前提：効果音と BGM のトラックがある");
    if (padSlot >= 0 && jukeSlot >= 0) {
        auto& padOn = main.padStrip(padSlot).eq().power();
        auto& jukeOn = main.jukeboxStrip(jukeSlot).eq().power();
        auto& limiterOn = main.voiceStrip(0).limiter().power();
        auto& pcOn = main.master().eq();
        check(padOn.getWidth() == 27 && padOn.getHeight() == 21 && jukeOn.getWidth() == 27 && padOn.getWidth() == limiterOn.getWidth() && padOn.getHeight() == limiterOn.getHeight() && padOn.getWidth() == pcOn.getWidth(),
              "効果音と BGM の内蔵 EQ の ON/OFF は幅 27・高さ 21（マイクの内蔵リミッター・PC の音の内蔵 EQ と同じ）", std::to_string(padOn.getWidth()) + "x" + std::to_string(padOn.getHeight()));
        check(padOn.getRight() == main.padStrip(padSlot).eq().getWidth(), "右端に寄せる");
        // 足した列の「音量」の字はマイクの列と同じ大きさ（2.105 で × と同じ 13 になっていた後戻り）
        {
            const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            const auto inkWidth = [&](juce::Component& strip, juce::Component& fader) {
                const auto area = main.getLocalArea(&strip, juce::Rectangle<int>(kStripPad, fader.getY() - 15, strip.getWidth() - kStripPad * 2, 13));
                const auto bg = image.getPixelAt(area.getRight() - 2, area.getCentreY());
                int right = -1;
                for (int x = area.getX(); x < area.getRight() - 4; ++x)
                    for (int y = area.getY(); y < area.getBottom(); ++y) {
                        const auto c = image.getPixelAt(x, y);
                        if (std::abs(c.getRed() - bg.getRed()) + std::abs(c.getGreen() - bg.getGreen()) + std::abs(c.getBlue() - bg.getBlue()) > 60)
                            right = x - area.getX();
                    }
                return right;
            };
            const int voiceW = inkWidth(main.voiceStrip(0), main.voiceStrip(0).fader());
            const int padW = inkWidth(main.padStrip(padSlot), main.padStrip(padSlot).fader());
            const int jukeW = inkWidth(main.jukeboxStrip(jukeSlot), main.jukeboxStrip(jukeSlot).fader());
            check(voiceW > 5 && std::abs(padW - voiceW) <= 2 && std::abs(jukeW - voiceW) <= 2, "効果音と BGM の「音量」の字はマイクのトラックと同じ大きさ",
                  std::to_string(voiceW) + " / " + std::to_string(padW) + " / " + std::to_string(jukeW));
        }
        const bool before = model.params().slotEqOn[static_cast<size_t>(padSlot)].load();
        click(padOn, padOn.getLocalBounds().getCentre());
        check(model.params().slotEqOn[static_cast<size_t>(padSlot)].load() != before, "押すと切り替わる");
        click(padOn, padOn.getLocalBounds().getCentre());
    }

    main.showSettings();
    auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
    check(settings != nullptr, "設定の小窓が開く");
    if (settings != nullptr) {
        settings->showTab(0);
        auto& off = settings->translucentOffButton();
        auto& on = settings->translucentOnButton();
        check(off.isVisible() && on.isVisible() && off.text() == "OFF" && on.text() == "ON" && off.accent() && !on.accent(), "基本設定に「半透明化」の OFF と ON。最初は OFF");
        check(off.getY() == on.getY() && on.getX() > off.getRight(), "OFF と ON は 1 行に並ぶ");
        check(on.getTooltip().contains(ja("透かして")) && off.getTooltip().isNotEmpty(), "説明文がある");
        click(on, on.getLocalBounds().getCentre());
        check(model.translucent() && on.accent() && !off.accent(), "ON を押すと半透明化");
        click(off, off.getLocalBounds().getCentre());
        check(!model.translucent() && off.accent(), "OFF で戻る");
        check(kTranslucentAlpha > 0.6f && kTranslucentAlpha < 0.8f, "濃さは 70 %");
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
}

// 押せる部品に説明文があるか（仕様書 2.105）。見えている部品を全部たどって、ない部品を集める
static juce::String describeForTips(juce::Component& c)
{
    juce::String name = typeid(c).name();
    name = name.fromLastOccurrenceOf("::", false, false).fromLastOccurrenceOf(" ", false, false);
    if (auto* b = dynamic_cast<BoxButton*>(&c))
        name << "[" << b->text() << "]";
    if (auto* r = dynamic_cast<CheckRow*>(&c))
        name << "[" << r->text() << "]";
    if (auto* k = dynamic_cast<Knob*>(&c))
        name << "[" << k->title() << "]";
    return name;
}

static void collectMissingTips(juce::Component& c, const juce::String& path, juce::StringArray& missing)
{
    if (!c.isVisible())
        return;
    const auto here = path + "/" + describeForTips(c);
    const auto cursor = c.getMouseCursor();
    const bool pressable = cursor == juce::MouseCursor(juce::MouseCursor::PointingHandCursor) || cursor == juce::MouseCursor(juce::MouseCursor::IBeamCursor)
                           || dynamic_cast<juce::Button*>(&c) != nullptr || dynamic_cast<juce::Slider*>(&c) != nullptr || dynamic_cast<juce::ComboBox*>(&c) != nullptr
                           || dynamic_cast<juce::TextEditor*>(&c) != nullptr;
    if (pressable && c.isEnabled() && c.getWidth() > 0 && c.getHeight() > 0) {
        auto* tip = dynamic_cast<juce::TooltipClient*>(&c);
        if (tip == nullptr || tip->getTooltip().trim().isEmpty())
            missing.addIfNotAlreadyThere(here);
    }
    for (auto* child : c.getChildren())
        collectMissingTips(*child, here, missing);
}

static void checkTips(juce::Component& root, const char* where)
{
    juce::StringArray missing;
    // いちばん外の部品は窓に載せていないので isVisible が偽。子からたどる
    for (auto* child : root.getChildren())
        collectMissingTips(*child, describeForTips(root), missing);
    check(missing.isEmpty(), (juce::String::fromUTF8(where) + ja("：押せる部品に全部説明文がある")).toStdString(),
          missing.isEmpty() ? std::string() : (juce::String(missing.size()) + " " + missing.joinIntoString(" | ").substring(0, 4000)).toStdString());
}

void testTooltips2105()
{
    std::puts("押せる部品の説明文（仕様書 2.105）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    main.addSlot(SlotInput);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    checkTips(main, "画面");
    // 内蔵の 4 つは中身を書く
    auto& voice = main.voiceStrip(0);
    check(voice.fx().power().getTooltip().contains(ja("ハイパス")) && voice.fx().settings().getTooltip().contains(ja("つまみ")), "内蔵フィルタの ON/OFF と設定に説明文", voice.fx().power().getTooltip().toStdString());
    check(voice.reverb().power().getTooltip().contains(ja("響き")) && voice.reverb().settings().getTooltip().contains(ja("強さと長さ")), "内蔵リバーブの ON/OFF と設定に説明文");
    check(voice.limiter().power().getTooltip().contains(ja("−1.0 dBTP")), "内蔵リミッターに説明文");
    check(main.master().eq().getTooltip().contains(ja("1500 Hz")) && main.master().limiter().getTooltip().contains(ja("音割れ")), "PC の音の内蔵 EQ と配信の音の内蔵リミッターに説明文");
    int padSlot = -1, jukeSlot = -1, inSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
        if (s.kind == SlotInput)
            inSlot = s.index;
    }
    if (padSlot >= 0 && jukeSlot >= 0) {
        check(main.padStrip(padSlot).eq().power().getTooltip().contains(ja("1500 Hz")) && main.jukeboxStrip(jukeSlot).eq().power().getTooltip().contains(ja("1500 Hz")), "効果音と BGM の内蔵 EQ に説明文");
    }
    // 畳んだ列
    model.setFolded(foldIdOfVoice(0), true);
    model.setFolded(kMasterFoldId, true);
    main.refreshNow(0.0f);
    main.refreshNow(0.0f);
    checkTips(main, "畳んだトラック");
    model.setFolded(foldIdOfVoice(0), false);
    model.setFolded(kMasterFoldId, false);
    main.refreshNow(0.0f);

    // 小窓
    main.showSettings();
    if (auto* settings = dynamic_cast<SettingsPanel*>(main.overlay()))
        for (int t = 0; t < SettingsPanel::kTabCount; ++t) {
            settings->showTab(t);
            checkTips(*settings, ("設定の小窓のタブ " + std::to_string(t + 1)).c_str());
        }
    main.showSetup();
    if (auto* setup = dynamic_cast<SetupPanel*>(main.overlay()))
        for (int page = 0; page < 3; ++page) {
            setup->showPage(page);
            checkTips(*setup, ("はじめの設定の " + std::to_string(page + 1) + " ページ目").c_str());
        }
    const auto overlayTips = [&](const char* where) {
        if (main.overlay() != nullptr)
            checkTips(*main.overlay(), where);
        else
            check(false, (juce::String::fromUTF8(where) + ja("：開く")).toStdString());
    };
    main.showPcApps();
    overlayTips("アプリを選ぶ小窓");
    main.showSoundCheck();
    overlayTips("音量テストの小窓");
    if (padSlot >= 0) {
        main.showPadKeys(padSlot);
        overlayTips("効果音の設定の小窓");
    }
    if (jukeSlot >= 0) {
        main.showBgmKeys(jukeSlot);
        overlayTips("BGM の設定の小窓");
    }
    main.showChannelStrip(stripFxOfVoice(0), ja("マイク"));
    overlayTips("内蔵フィルタの小窓");
    main.showReverb(stripFxOfVoice(0), ja("マイク"));
    overlayTips("内蔵リバーブの小窓");
    main.showPicker(Column::Voice);
    overlayTips("VST を選ぶ小窓");
    main.showDetails();
    overlayTips("詳しい情報の小窓");
    main.showSaveName();
    overlayTips("保存の名前の小窓");
    main.showNotice(ja("見出し"), ja("本文"));
    overlayTips("知らせの小窓");
    if (inSlot >= 0) {
        main.requestRemoveSend(inSlot);
        if (main.overlay() != nullptr)
            overlayTips("外す確かめの小窓");
    }
    main.showBackupSaver();
    overlayTips("設定のバックアップの小窓");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
}

// v1.00 の 3 回目（仕様書 2.105）
void testV100c()
{
    std::puts("v1.00 の 3 回目：トラックの頭の ×・出力する場所・センド受取先・最前面化（仕様書 2.105）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    main.addSlot(SlotInput);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, jukeSlot = -1, inSlot = -1, sendSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
        if (s.kind == SlotInput)
            inSlot = s.index;
        if (s.kind == SlotSend && sendSlot < 0)
            sendSlot = s.index;
    }
    check(padSlot >= 0 && jukeSlot >= 0 && inSlot >= 0 && sendSlot >= 0, "試験の前提：センド・効果音・BGM・別の入力のトラックがある");
    if (padSlot < 0 || jukeSlot < 0 || inSlot < 0 || sendSlot < 0)
        return;
    auto& pad = main.padStrip(padSlot);
    auto& juke = main.jukeboxStrip(jukeSlot);
    auto& in = main.inputStrip(inSlot);
    auto& send = main.sendStrip(sendSlot);
    const int standard = in.midLineY();
    check(standard == in.trim().getY() - 5 && standard == main.master().okeLineY(), "試験の前提：ほかのトラックの線の高さ", std::to_string(standard));

    // 1. 列の頭
    for (SlotStrip* strip : {static_cast<SlotStrip*>(&pad), static_cast<SlotStrip*>(&juke), static_cast<SlotStrip*>(&in), static_cast<SlotStrip*>(&send)}) {
        const auto x = strip->removeAreaForTest();
        const auto fold = strip->foldButton().getBounds();
        check(x.getRight() <= fold.getX() && x.getRight() >= fold.getX() - 6 && std::abs(x.getCentreY() - fold.getCentreY()) <= 1 && x.getHeight() >= 15,
              "× は畳むボタンのすぐ左で同じ高さ", x.toString().toStdString() + " / " + fold.toString().toStdString());
    }
    check(pad.target().getY() == 32 && juke.target().getY() == 32, "効果音と BGM の出力する場所は名前の行のすぐ下（上から 32）", std::to_string(pad.target().getY()));
    check(in.input().getY() == 32 && send.slots().getY() == 32, "別の入力とセンドも中身は上から 32", std::to_string(in.input().getY()) + " / " + std::to_string(send.slots().getY()));
    check(pad.row(0).getY() >= pad.target().getBottom() + 4 && juke.visibleListHeight() > 0, "出力する場所の下に 1〜11 の行と曲の一覧");

    // 3. 線は 1 本でほかの列と同じ高さ
    check(pad.midLineY() < 0 && juke.midLineY() < 0, "「設定」の下の線はない");
    check(pad.topLineY() == standard && juke.topLineY() == standard, "「設定」の上の線はほかのトラックと同じ高さ", std::to_string(pad.topLineY()) + " / " + std::to_string(juke.topLineY()) + " / " + std::to_string(standard));
    check(pad.keys().getY() == standard + 5 && pad.keys().getBottom() <= pad.eq().getY() - 3 && juke.keys().getBounds() == pad.keys().getBounds().withX(juke.keys().getX()),
          "「設定」は線の 5 下から内蔵 EQ の 3 上まで。BGM も同じ", pad.keys().getBounds().toString().toStdString());
    check(pad.row(PadPlayer::kPads - 1).getBottom() <= standard - 3 && juke.play().getBottom() <= standard - 3, "11 行目と前／次のボタンは線より上（仕様書 2.110）",
          std::to_string(pad.row(PadPlayer::kPads - 1).getBottom()) + " / " + std::to_string(juke.play().getBottom()));

    // 4. センド受取先
    check(send.sourceButton(0).getY() > send.slots().getBottom() && send.sourceButton(0).getBottom() <= send.fader().getY() - 20, "センド受取先のボタンは下（VST の欄の下で音量の帯の上）",
          send.sourceButton(0).getBounds().toString().toStdString());
    const auto chipRows = [&send] {
        int rows = 0, lastY = -1;
        for (int i = 0; i < send.sourceCount(); ++i)
            if (send.sourceButton(i).getY() != lastY) {
                lastY = send.sourceButton(i).getY();
                ++rows;
            }
        return rows;
    };
    check((chipRows() == 1 ? send.topLineY() == standard : send.topLineY() < standard) && send.labelYForTest() == send.topLineY() + 4 && send.sourceButton(0).getY() >= send.labelYForTest() + 13,
          "線はほかのトラックと同じ高さ（2 段ならその分上）。その下に「センド受取先」の字、その下にボタン",
          std::to_string(chipRows()) + " / " + std::to_string(send.topLineY()) + " / " + std::to_string(send.labelYForTest()) + " / " + std::to_string(standard));
    check(send.slots().getBottom() <= send.topLineY() - 6, "VST の欄は線の 6 上まで");
    // 入力の列を増やしてボタンを 2 段にすると線が上へずれる
    for (int i = 0; i < 3; ++i)
        main.addSlot(SlotInput);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    const int rows = chipRows();
    check(rows >= 2 && send.topLineY() < standard && send.sourceButton(send.sourceCount() - 1).getBottom() <= send.fader().getY() - 20, "ボタンが 2 段になると線と字は上へずれる",
          std::to_string(rows) + " / " + std::to_string(send.topLineY()));
    main.refreshNow(0.0f);

    // 5. 最前面化
    auto& bar = main.infoBar();
    auto& top = bar.topMostButton();
    check(top.isVisible() && top.text() == ja("最前面化") && top.getX() > bar.breakButton().getRight() && top.getX() <= bar.breakButton().getRight() + 8, "「全ミュート」の右に「最前面化」",
          top.getBounds().toString().toStdString());
    check(!model.alwaysOnTop() && !top.accent() && top.getTooltip().contains(ja("前に出したまま")), "最初は切。説明文がある");
    click(top, top.getLocalBounds().getCentre());
    check(model.alwaysOnTop() && top.accent(), "押すと最前面化して点いた色");
    click(top, top.getLocalBounds().getCentre());
    check(!model.alwaysOnTop() && !top.accent(), "もう一度押すと戻る");
    check(bar.warningsLeft() >= static_cast<float>(top.getRight()), "知らせの字は最前面化のボタンより右");
    for (int skin = 0; skin < builtInSkinCount(); ++skin) {
        applySkin(skin);
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "全部のスキンで描ける");
    }
    applySkin(skinIndexOf("default"));
}

void testLoudnessLabel()
{
    std::puts("LUFS の表示（仕様書 2.42）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& label = main.master().loudness();
    check(label.shortText() == ja("−16.8") && label.wholeText() == ja("−17.2"), "短期と全体を出す", (label.shortText() + " / " + label.wholeText()).toStdString());
    auto& reset = main.master().loudnessReset();
    check(label.isVisible() && label.getHeight() >= 40 && reset.isVisible() && reset.text() == ja("リセット"), "LUFS の 2 行と「リセット」がある", std::to_string(label.getX()) + " " + std::to_string(label.getHeight()));
    // VST の欄の下、内蔵リミッターの上の線のすぐ上（仕様書 2.100）
    check(reset.getY() >= main.master().masterSlots().getBottom() && reset.getBottom() <= label.getY() && reset.getRight() <= label.getRight() && label.getBottom() <= main.master().limiter().getY() - 5,
          "LUFS と「リセット」は VST の欄の下で、内蔵リミッターの上の線より上（仕様書 2.100）", std::to_string(label.getY()) + " / " + std::to_string(reset.getBottom()) + " / " + std::to_string(main.master().limiter().getY()));
    check(label.getTooltip().contains(ja("瞬間 −17.1 LUFS")) && label.getTooltip().contains(ja("20 分 34 秒")), "乗せたときに瞬間と測った時間を出す", label.getTooltip().toStdString());
    reset.onClick();
    check(model.loudnessResets == 1, "「リセット」で全体を測り直す");
    check(LoudnessLabel::valueText(-999.0f) == ja("—") && LoudnessLabel::valueText(-9.04f) == ja("−9.0"), "値がないときは —・マイナスは見本の文字");
    check(LoudnessLabel::durationText(3725.0) == ja("1 時間 2 分") && LoudnessLabel::durationText(59.0) == ja("59 秒"), "測った時間の書き方");
}

// 録音機（仕様書 2.49）。ヘッドホン全体の上に置く。見た目と押せるボタンだけを確かめる
void testRecorder()
{
    std::puts("録音機（仕様書 2.49）");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& monitor = main.monitor();
    auto& rec = monitor.recorder();
    const auto centre = [](juce::Component& c) { return c.getLocalBounds().getCentre(); };
    check(rec.isVisible() && rec.getY() >= monitor.rowsView().getBottom() && rec.getBottom() + 10 < monitor.extraOutput().getY(), "録音機はモニターの行の下で OBS 以外の出力の上（仕様書 2.98）",
          std::to_string(rec.getY()) + " " + std::to_string(rec.getBottom()) + " " + std::to_string(monitor.extraOutput().getY()));
    check(rec.recordButton().isEnabled() && !rec.stopButton().isEnabled() && !rec.playButton().isEnabled() && !rec.rewindButton().isEnabled() && !rec.forwardButton().isEnabled() && !rec.saveButton().isEnabled(),
          "最初は ● だけ押せる");
    check(!rec.trashButton().isEnabled() && rec.trashButton().isVisible() && rec.trashButton().getRight() <= rec.saveButton().getX(), "ゴミ箱は「保存」の左。録音がなければ押せない");
    {
        // 0.31・C1：薄いボタンは押しても何も起きない
        int saves = 0;
        const auto keep = rec.onSave;
        rec.onSave = [&] { ++saves; };
        rec.saveButton().onClick();
        const int direct = saves;
        saves = 0;
        click(rec.saveButton(), centre(rec.saveButton()));
        check(direct == 1 && saves == 0, "薄い「保存」は押しても何も起きない");
        rec.onSave = keep;
    }
    click(rec.recordButton(), centre(rec.recordButton()));
    main.refreshNow(0.0f);
    check(model.recorderDemo.state == RecorderView::Recording && main.overlay() == nullptr, "● で聞かずに録り始める");
    check(rec.recordButton().lit() && rec.stopButton().isEnabled() && !rec.playButton().isEnabled() && !rec.saveButton().isEnabled(), "録音中は ■ だけ押せる");
    model.recorderDemo.length = 125.0;
    click(rec.stopButton(), centre(rec.stopButton()));
    main.refreshNow(0.0f);
    check(model.recorderDemo.state == RecorderView::Stopped && rec.playButton().isEnabled() && rec.saveButton().isEnabled() && !rec.recordButton().lit(), "止めると再生と保存ができる");
    click(rec.playButton(), centre(rec.playButton()));
    main.refreshNow(0.0f);
    check(model.recorderDemo.state == RecorderView::Playing && rec.playButton().kind() == TransportButton::Kind::Pause, "▶ で再生して、⏸ に変わる");
    model.recorderDemo.position = 60.0;
    click(rec.forwardButton(), centre(rec.forwardButton()));
    check(std::abs(model.recorderDemo.position - 65.0) < 1e-9, "▶▶ を 1 回押すと 5 秒進む", std::to_string(model.recorderDemo.position));
    click(rec.rewindButton(), centre(rec.rewindButton()));
    click(rec.rewindButton(), centre(rec.rewindButton()));
    check(std::abs(model.recorderDemo.position - 55.0) < 1e-9, "◀◀ を 1 回押すと 5 秒戻る", std::to_string(model.recorderDemo.position));
    click(rec.playButton(), centre(rec.playButton()));
    main.refreshNow(0.0f);
    check(model.recorderDemo.state == RecorderView::Stopped && rec.playButton().kind() == TransportButton::Kind::Play, "⏸ で止まる");
    // 保存していない録音があれば、消してよいかを聞く
    click(rec.recordButton(), centre(rec.recordButton()));
    auto* ask = dynamic_cast<ChoicePanel*>(main.overlay());
    check(ask != nullptr && model.recorderDemo.state == RecorderView::Stopped, "保存していない録音があれば、消してよいかを聞く");
    if (ask != nullptr)
        ask->onChoice(0);
    check(model.recorderDemo.state == RecorderView::Stopped && std::abs(model.recorderDemo.length - 125.0) < 1e-9, "「やめる」なら前の録音を残す");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    check(main.overlay() == nullptr, "聞く窓が閉じる");
    model.recorderSave(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-recording.wav"));
    main.refreshNow(0.0f);
    click(rec.recordButton(), centre(rec.recordButton()));
    check(model.recorderDemo.state == RecorderView::Recording && main.overlay() == nullptr, "保存した後なら聞かずに録り始める");
    check(RecorderPanel::clockText(754.0) == "12:34" && RecorderPanel::clockText(3725.0) == "1:02:05" && RecorderPanel::clockText(754.0, true) == "0:12:34", "時間の書き方");
    // 保存している間は録れない
    model.recorderDemo = {RecorderView::Stopped, 10.0, 60.0, false, false, {}, true, 0.5};
    main.refreshNow(0.0f);
    check(!rec.saveButton().isEnabled() && !rec.recordButton().isEnabled() && rec.playButton().isEnabled(), "保存している間は ● と保存を押せない");
}

// スキン（仕様書 2.50）。増やしたスキンもここで全部確かめる
// アプリ毎の選択の小窓（仕様書 2.55）
void testPcAppsPanel()
{
    std::puts("アプリ毎の選択の小窓");
    DemoModel model(false);
    MainComponent main(model);
    main.setSize(1400, 860);
    auto& button = main.master().apps();
    model.setOkeDirect(false);
    main.refreshNow(0.0f);
    main.refreshNow(0.0f);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    check(!button.isVisible(), "別の再生先から取るときはボタンが出ない");
    model.setOkeDirect(true);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    check(button.isVisible() && button.text() == ja("音を入れるアプリを選択"), "デスクトップ音声を直接のときにボタンが出る");
    check(button.accent(), "全部の音のときも点いた色（仕様書 2.104。0.35 までは光らなかった）");
    click(button, button.getLocalBounds().getCentre());
    auto* panel = dynamic_cast<PcAppsPanel*>(main.overlay());
    check(panel != nullptr, "押すと小窓が出る");
    if (panel == nullptr)
        return;
    check(panel->rowCount() == 6 && panel->rowKey(0) == kPcAppSystemKey, "システム音が先頭で、全部の行が出る");
    check(!panel->rowEnabled(1), "全部の音のときは行を触れない");
    panel->clickRowCheck(2);   // 押せない行を直接呼ぶのは試験だけ。次で戻す
    panel->clickRowCheck(2);
    check(panel->shownNote().contains(ja("全部")), "全部の音のときの言葉", panel->shownNote().toStdString());
    panel->clickAll();
    check(model.pcAppsOnly() && panel->rowEnabled(1), "チェックを外すと行を触れる");
    const bool discordBefore = panel->rowOn(2);
    panel->clickRowCheck(2);
    check(panel->rowOn(2) != discordBefore && model.pcApps()[2].on != discordBefore, "チェックが本体へ届く");
    panel->clickRowCheck(2);
    click(panel->mixerButton(), panel->mixerButton().getLocalBounds().getCentre());
    check(panel->mixerButton().text() == ja("Windows の音量") && model.volumeMixerOpened, "「Windows の音量」で Windows の音量ミキサーを開く");
    check(panel->mixerButton().getY() < panel->getLocalBounds().getCentreY(), "「Windows の音量」は小窓の一番上");
    panel->refreshForTest();
    check(panel->rowCount() == 6, "同じ一覧なら作り直さない");
    // アプリごとの配信の音量のスライダー（仕様書 2.56）
    {
        auto& slider = panel->rowSlider(1);
        check(slider.getWidth() > 60 && slider.isVisible(), "行にスライダーが出る");
        check(std::abs(slider.db()) < 0.001f, "最初は 0 dB");
        const bool checkBefore = panel->rowOn(1);
        const int movesBefore = model.pcVolumeMoves;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        click(slider, {slider.getWidth() / 2, slider.getHeight() / 2});
        check(panel->rowOn(1) == checkBefore, "スライダーを押してもチェックは変わらない");
        slider.setDb(-12.0f);
        check(model.pcVolumeMoves == movesBefore + 1, "動かすと本体へ知らせる");
        juce::MouseWheelDetails wheel{};
        wheel.deltaY = 0.2f;
        const float before = slider.db();
        slider.mouseWheelMove(event(slider, {5, 5}, {5, 5}), wheel);
        check(slider.db() == before, "ホイールでは値が変わらない（一覧のスクロールへ回す）");
        slider.setDb(0.0f);
        // 全部の音のときは動かせない
        panel->clickAll();
        check(!panel->rowEnabled(1) && !panel->rowComponent(1).isEnabled(), "全部の音のときは行ごと動かせない");
        {   // 印ではなく、引いた後の値で見る（最終チェック 1 回目の G1）
            auto& s = panel->rowSlider(1);
            const float before = s.db();   // 直前に setDb(0.0f) してある
            const int moves = model.pcVolumeMoves;
            drag(s, {s.getWidth() / 2, s.getHeight() / 2}, {0, s.getHeight() / 2});
            s.mouseDoubleClick(event(s, {5, 5}, {5, 5}, {}, 2));
            check(s.db() == before && model.pcVolumeMoves == moves, "全部の音のときは薄いスライダーを引いてもダブルクリックしても値が変わらない", std::to_string(s.db()));
        }
        panel->clickAll();
        check(panel->shownNote().contains(ja("配信の音だけ")) || panel->shownNote().contains(ja("流れません")), "配信の音だけが変わると出る", panel->shownNote().toStdString());
    }
    // チェックがひとつもないときは言葉で知らせる
    for (const auto& v : model.pcApps())
        model.setPcAppOn(v.key, false);
    panel->refreshForTest();
    check(panel->shownNote().contains(ja("流れません")), "何も選んでいないと PC の音が流れないと出る", panel->shownNote().toStdString());
    panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    check(main.overlay() == nullptr, "Esc で閉じる");
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    check(button.accent(), "選んだ音だけのときはボタンが光る");
}

// 出力の列（仕様書 2.57）。出力デバイスの音を受け取る列
void testSkins()
{
    std::puts("スキン（仕様書 2.50）");
    const auto& table = skinTable();
    check(table.size() >= 5 && juce::String(table[0].id) == "default" && juce::String(table[1].id) == "modern" && juce::String(table[2].id) == "kawaii" && juce::String(table[3].id) == "classic" && juce::String(table[4].id) == "dark", "デフォルト・モダン・カワイイ・クラシック・ダークの順");
    check(skinIndexOf("no-such-skin") == skinIndexOf("classic"), "知らない名前はクラシック");

    // 読めるかどうか。文字と背景の明るさの比
    const auto luminance = [](juce::Colour c) {
        const auto one = [](float v) { return v <= 0.03928f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
        return 0.2126f * one(c.getFloatRed()) + 0.7152f * one(c.getFloatGreen()) + 0.0722f * one(c.getFloatBlue());
    };
    const auto contrast = [&](juce::Colour a, juce::Colour b) {
        const float la = luminance(a), lb = luminance(b);
        return (juce::jmax(la, lb) + 0.05f) / (juce::jmin(la, lb) + 0.05f);
    };
    for (size_t i = 0; i < table.size(); ++i) {
        applySkin(static_cast<int>(i));
        const std::string name = table[i].id;
        check(activeSkinIndex() == static_cast<int>(i), name + " に切り替わる");
        const struct { const char* what; juce::Colour fg, bg; float least; } pairs[] = {
            {"文字とトラック", colour::text, colour::top, 4.5f}, {"文字と箱", colour::text, colour::box, 4.5f}, {"文字とウィンドウ", colour::text, colour::window, 4.5f},
            {"小さな文字とトラック", colour::muted, colour::top, 3.0f}, {"小さな文字と箱", colour::muted, colour::box, 3.0f},
            {"押したボタン", colour::onAccent, colour::accent, 3.0f}, {"モニターのボタン", colour::monitorOnText, colour::monitorOn, 3.0f},
            {"ON の文字", colour::onOff, colour::off, 3.0f}, {"注意の文字", colour::warnText, colour::warnBg, 3.0f}, {"＋ のボタン", colour::addText, colour::addBg, 3.0f},
            {"ウィンドウの文字", colour::text, colour::popup, 4.5f}, {"上の帯の文字", colour::text, colour::barTop, 4.5f}, {"ミュートの文字", juce::Colours::white, colour::red, 2.5f},
        };
        for (const auto& pair : pairs)
            check(contrast(pair.fg, pair.bg) >= pair.least, name + " の" + pair.what + "が読める", std::to_string(contrast(pair.fg, pair.bg)));

        // 全部の形を描ける
        RecordingModel model;
        model.demoSkin = static_cast<int>(i);
        model.recorderDemo = {RecorderView::Stopped, 30.0, 90.0, false, false, {}};
        model.addSlot(SlotInput);
        model.addSlot(SlotPad);
        model.addSlot(SlotJukebox);
        MainComponent main(model);
        main.refreshNow(0.0f);
        const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        // 紙のざらつきのあるスキンは少しだけ揺れる
        const auto drawn = image.isValid() ? image.getPixelAt(main.getWidth() / 2, 66) : juce::Colour();
        const int allowed = skinStyle().paperGrain ? 6 : 0;
        check(image.isValid() && std::abs(drawn.getRed() - colour::window.getRed()) <= allowed && std::abs(drawn.getGreen() - colour::window.getGreen()) <= allowed && std::abs(drawn.getBlue() - colour::window.getBlue()) <= allowed, name + " の窓の色で描ける", juce::String::toHexString(static_cast<int>(drawn.getARGB())).toStdString());
        main.showSettings();
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), name + " で設定を描ける");
        main.showDetails();
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), name + " で詳しい情報を描ける");
        main.showPicker(Column::Voice);
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), name + " で VST の一覧を描ける");
    }

    // 設定で切り替える
    applySkin(skinIndexOf("classic"));
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    int notified = 0;
    main.onSkinChanged = [&] { ++notified; };
    main.showSettings();
    auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
    check(settings != nullptr && settings->skinButtonCount() == static_cast<int>(table.size()), "設定にスキンの数だけボタンが並ぶ");
    if (settings != nullptr) {
        // 枠と比べる。前は窓の幅と比べていて、5 個目が設定の枠から飛び出したのを見逃した（2026-11-09 ゆるいこ）
        const auto inner = settings->panelBounds().reduced(20, 0);
        juce::Array<int> skinRows;
        bool skinsInside = true;
        // 場所は設定の小窓の中の位置で見る（ボタンはスクロールの欄の中にある・最終チェック 1 回目の G2）
        const auto areaOf = [&](juce::Component& c) { return settings->getLocalArea(&c, c.getLocalBounds()); };
        for (int i = 0; i < settings->skinButtonCount(); ++i) {
            skinsInside = skinsInside && inner.contains(areaOf(settings->skinButton(i)));
            skinRows.addIfNotAlreadyThere(areaOf(settings->skinButton(i)).getY());
        }
        check(skinsInside, "スキンのボタンが設定の枠の中に入る");
        check(skinRows.size() == 2, "スキンのボタンは二段に並ぶ", juce::String(skinRows.size()).toStdString());
        check(settings->skinButton(0).getWidth() == settings->skinButton(settings->skinButtonCount() - 1).getWidth(), "二段目のボタンも同じ幅");

        // どのタブでも、部品が枠の中に入って重ならない
        for (const int tab : {SettingsPanel::kBasic, SettingsPanel::kSound, SettingsPanel::kHotkeys, SettingsPanel::kVst}) {
            settings->showTab(tab);
            juce::String outside, overlap;
            const auto& children = settings->getChildren();
            for (int i = 0; i < children.size(); ++i) {
                if (!children[i]->isVisible())
                    continue;
                if (!settings->panelBounds().contains(children[i]->getBounds()))
                    outside << children[i]->getBounds().toString() << " ";
                for (int j = i + 1; j < children.size(); ++j)
                    if (children[j]->isVisible() && children[i]->getBounds().intersects(children[j]->getBounds()))
                        overlap << children[i]->getBounds().toString() << " / " << children[j]->getBounds().toString() << " ";
            }
            check(outside.isEmpty(), "設定の部品が枠の中に入る", outside.toStdString());
            check(overlap.isEmpty(), "設定の部品が重ならない", overlap.toStdString());
        }
        settings->showTab(SettingsPanel::kBasic);
        check(settings->closeQuitsButton().getY() > areaOf(settings->skinButton(settings->skinButtonCount() - 1)).getBottom(), "スキンの下の行が二段目の分だけ下がる");

        check(settings->skinButton(skinIndexOf("classic")).accent(), "今のスキンが光る");
        const int dark = skinIndexOf("dark");
        click(settings->skinButton(dark), settings->skinButton(dark).getLocalBounds().getCentre());
        check(model.skin() == dark && activeSkinIndex() == dark && notified == 1, "押すとすぐ変わって覚える");
        check(settings->skinButton(dark).accent() && !settings->skinButton(skinIndexOf("classic")).accent(), "光るボタンも変わる");
        check(skinStyle().darkTitleBar && !skinStyle().segmentedMeters, "ダークはタイトルバーも暗く、メーターは 1 本の棒");
        settings->showTab(SettingsPanel::kHotkeys);
        check(!settings->skinButton(0).isVisible(), "ほかのタブでは出さない");
        settings->showTab(SettingsPanel::kBasic);
        check(settings->skinButton(0).isVisible(), "基本設定のタブに出す");
        settings->chooseSkin(skinIndexOf("classic"));
    }
    applySkin(skinIndexOf("classic"));
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
}

// 上の帯：機材を開かずに始めた（ドライバーの名前が空のまま）ときも「ASIO を選んでください」を出す（v1.00 の検査 3 回目）。
// main の中に書くと大きな RecordingModel が main の領域に載って、次の大きな試験の入り口でスタックがあふれたので、関数に分ける
// 音量の自動調整（仕様書 2.113）
__declspec(noinline) void testAutoGainUi()
{
    std::puts("音量の自動調整（仕様書 2.113）");
    RecordingModel model;
    MainComponent main(model);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    auto& m = main.master();
    auto& row = m.autoGain();
    const int inner = kStripWidth - kStripPad * 2;
    check(row.isVisible() && m.masterLineY() == m.okeLineY() && row.getY() == m.masterLineY() + 5 && row.getBottom() <= m.limiter().getY() && row.getX() == m.masterSlots().getX() && row.getWidth() == inner,
          "配信の音のトラック：線（PC の音の線と同じ高さ）・音量の自動調整・内蔵リミッターの順", std::to_string(m.masterLineY()) + " / " + std::to_string(m.okeLineY()) + " / " + row.getBounds().toString().toStdString());
    check(m.loudness().getBottom() <= m.masterLineY() - 5 && m.masterSlots().getBottom() <= m.masterVstLineY() - 6 && m.masterSlots().getHeight() >= 28, "LUFS の 2 行は線の上・VST の欄は残る",
          std::to_string(m.masterSlots().getHeight()));
    check(row.settings().getRight() <= row.getWidth() && row.settings().getWidth() == 25 && row.settings().getHeight() == row.getHeight(), "名前の隣に「設定」だけ");
    check(row.getTooltip().contains(ja("目標ラウドネス")) && row.getTooltip().contains(ja("上げ下げ")) && row.settings().getTooltip().contains(ja("目標ラウドネス")) && row.settings().getTooltip().contains(ja("最初の音量の測定")),
          "行と「設定」に説明文（目標ラウドネス）");
    check(row.valueText().isEmpty(), "OFF の間は今の量を出さない");
    check(!row.settings().filled(), "OFF の間は「設定」は白い箱（仕様書 2.125）");
    model.params().autoGainOn.store(true);
    model.autoDemo.db = 3.1f;
    main.refreshNow(0.0f);
    check(row.valueText() == "+3.1 dB", "ON の間は今の量を出す", row.valueText().toStdString());
    check(row.settings().filled(), "ON の間は「設定」を黄色にする（仕様書 2.125）");
    {
        const auto name = row.nameArea();
        const auto value = row.valueArea();
        const float need = textWidth(signedGainText(12.0), uiFont(AutoGainRow::kValueSize));
        check(!name.intersects(value) && name.getBottom() <= value.getY() && value.getRight() <= static_cast<float>(row.settings().getX()) && value.getWidth() >= need && name.getRight() <= static_cast<float>(row.settings().getX()),
              "今の量の字は名前と「設定」に重ならない（+12.0 dB も入る）", name.toString().toStdString() + " / " + value.toString().toStdString());
    }
    check(signedGainText(0.04) == "0.0 dB" && signedGainText(-2.0) == juce::String::fromUTF8("−2.0 dB") && signedGainText(11.96) == "+12.0 dB", "量の書き方");
    m.setFolded(false, true);
    check(!row.isVisible(), "畳むと出ない");
    m.setFolded(false, false);
    check(row.isVisible(), "戻すと出る");
    model.params().autoGainOn.store(false);
    main.refreshNow(0.0f);

    // 設定の小窓
    row.settings().onClick();
    auto* panel = main.autoGainPanel();
    check(panel != nullptr && panel->state() == AutoGainPanel::State::Settings, "「設定」で小窓が開く");
    if (panel == nullptr)
        return;
    check(panel->target().value() == -18.0f && panel->target().getTooltip().contains(ja("−18")), "目標ラウドネスは最初 −18 LUFS");
    panel->target().setFromX(-50.0f);
    check(model.params().autoGainTarget.load() == -30.0f, "目標ラウドネスは −30 まで", std::to_string(model.params().autoGainTarget.load()));
    panel->target().setValue(-17.3f);
    check(model.params().autoGainTarget.load() == -17.5f, "目標ラウドネスは 0.5 刻み");
    panel->target().setValue(-18.0f);
    bool warning = false;
    check(panel->statusText(warning).contains(ja("OFF の間")) && !warning, "OFF の間の言葉");
    // ON にしたら LUFS の行の全体を測り直す（2026-11-17 ゆるいこ）
    const int resets = model.loudnessResets;
    model.params().autoGainOn.store(true);
    panel->power().onChange();
    check(model.loudnessResets == resets + 1, "ON にすると LUFS の全体を測り直す");
    model.params().autoGainOn.store(false);
    panel->power().onChange();
    check(model.loudnessResets == resets + 1, "OFF にしたときは測り直さない");
    model.params().autoGainOn.store(true);
    model.autoDemo = {2.0f, false};
    check(panel->statusText(warning) == ja("今 +2.0 dB") && !warning, "ON の間は今の量");
    model.autoDemo.guarding = true;
    check(panel->statusText(warning).contains(ja("音割れ防止")) && warning, "内蔵リミッターが強く掛かっているときの言葉");
    model.params().limiterOn.store(false);
    check(panel->statusText(warning).contains(ja("内蔵リミッターが OFF なので使えません")) && warning, "内蔵リミッターが OFF のときは使えないと出す");
    check(panel->resultText() == ja("まだ測っていません（0.0 dB から始めます）"), "まだ測っていないときの言葉", panel->resultText().toStdString());
    model.params().limiterOn.store(true);
    model.autoDemo = {};
    check(panel->power().getTooltip().contains(ja("ノイズ")) && panel->power().getTooltip().contains(ja("内蔵リミッターが ON のときだけ使えます")) && panel->measureButton().getTooltip().contains(ja("10 秒")) &&
              panel->closeButton().getTooltip().isNotEmpty() && panel->stopButton().getTooltip().isNotEmpty() && row.getTooltip().contains(ja("内蔵リミッターが ON のときだけ使えます")),
          "小窓の部品に説明文（内蔵リミッターが ON のときだけ使える）");
    check(AutoGainPanel::noteText().contains(ja("内蔵リミッターが ON のときだけ使えます")) && !AutoGainPanel::noteText().contains(ja("推奨")), "下の小さい文に内蔵リミッターが要ることを書く");
    // 目標ラウドネスへ上げ下げする（仕様書 2.118）
    check(AutoGainPanel::noteText().startsWith(ja("目標ラウドネスより小さいときは上げ、大きいときは下げます。")) && !AutoGainPanel::noteText().contains(ja("下げません")) &&
              panel->target().getTooltip().contains(ja("目標ラウドネス")) && panel->power().getTooltip().contains(ja("上げ下げ")) && !panel->power().getTooltip().contains(ja("下げません")),
          "小窓の文は目標ラウドネスへ上げ下げする形");
    model.autoDemo.db = -2.0f;
    main.master().autoGain().sync();
    check(main.master().autoGain().valueText() == ja("−2.0 dB"), "下げているときはトラックに −2.0 dB と出る", main.master().autoGain().valueText().toStdString());
    model.autoDemo.db = 3.1f;
    main.master().autoGain().sync();
    // −19 を下回ると赤字（2026-11-17 ゆるいこ）
    panel->target().setValue(-19.0f);
    check(!panel->belowAd(), "−19 ちょうどでは出さない");
    panel->target().setValue(-19.5f);
    check(panel->belowAd() && AutoGainPanel::adWarning() == ja("YouTubeの広告より小さな音です"), "−19 を下回ると「YouTubeの広告より小さな音です」");
    check(panel->adWarningArea().getY() >= panel->target().getBottom() && panel->adWarningArea().getBottom() <= panel->power().getY() && panel->adWarningArea().getRight() <= panel->target().getRight(),
          "赤字はつまみの下で ON/OFF より上", panel->adWarningArea().toString().toStdString());
    panel->target().setValue(-18.0f);
    check(!panel->belowAd(), "−18 では出さない");

    // 最初の音量の測定
    const int restart0 = model.params().autoGainRestart.load();
    model.autoMeasureDemo = {};
    panel->measureButton().onClick();
    check(panel->state() == AutoGainPanel::State::Measuring && model.autoMeasureRunning && model.autoMeasureStarts == 1 && !panel->measureButton().isVisible() && panel->stopButton().isVisible(),
          "「最初の音量を測定する」で測り始める");
    panel->tickForTest(1.0);
    check(panel->state() == AutoGainPanel::State::Measuring, "前の値のうちは待つ");
    model.autoMeasureDemo = {true, 10.0, -22.0f, -21.5f};
    panel->tickForTest(10.1);
    check(panel->state() == AutoGainPanel::State::Settings && !model.autoMeasureRunning && model.params().autoGainMeasured.load() == -22.0f && model.params().autoGainRestart.load() == restart0 + 1 &&
              panel->message() == ja("測れました：−22.0 LUFS（+4.0 dB から始めます）") && !panel->messageIsWarning(),
          "10 秒で結果を覚えて、最初の量へ移り直す", panel->message().toStdString());
    check(panel->resultText() == ja("前回の結果：−22.0 LUFS（+4.0 dB から始めます）"), "前回の結果", panel->resultText().toStdString());
    // 音が入っていない
    model.autoMeasureDemo = {};
    panel->measureButton().onClick();
    model.autoMeasureDemo = {true, 10.0, -999.0f, -999.0f};
    panel->tickForTest(10.1);
    check(panel->message().contains(ja("音が入っていませんでした")) && panel->messageIsWarning() && model.params().autoGainMeasured.load() == -22.0f, "音が入っていなければ前の結果のまま");
    // 音のスレッドが動いていない
    model.autoMeasureDemo = {};
    panel->measureButton().onClick();
    panel->tickForTest(15.1);
    check(panel->state() == AutoGainPanel::State::Settings && panel->message().contains(ja("測れませんでした")) && !model.autoMeasureRunning, "15 秒で諦める");
    // やめる
    panel->measureButton().onClick();
    panel->stopButton().onClick();
    check(panel->state() == AutoGainPanel::State::Settings && !model.autoMeasureRunning && panel->message().contains(ja("やめました")), "「やめる」で止める");
    // 休憩
    panel->measureButton().onClick();
    model.setBreak(true);
    panel->tickForTest(2.0);
    check(panel->state() == AutoGainPanel::State::Settings && panel->message().contains(ja("全ミュート")) && !model.autoMeasureRunning, "全ミュートにしたらやめる");
    const int starts = model.autoMeasureStarts;
    panel->measureButton().onClick();
    check(panel->state() == AutoGainPanel::State::Settings && model.autoMeasureStarts == starts && panel->message().contains(ja("測れません")), "全ミュートの間は測り始めない");
    model.setBreak(false);
    // 測っている途中で小窓を閉じたら止める
    panel->measureButton().onClick();
    check(model.autoMeasureRunning, "試験の前提：測っている");
    main.showDetails();
    check(!model.autoMeasureRunning, "測っている途中で小窓を閉じたら止める");
    model.params().autoGainOn.store(false);
}

// アプリの列（仕様書 2.114）
__declspec(noinline) void testAppColumnUi()
{
    std::puts("アプリのトラック（仕様書 2.114）");
    RecordingModel model;
    MainComponent main(model);
    const auto menu = AddSendButton::buildMenu(false);
    bool hasItem = false;
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
        hasItem = hasItem || (it.getItem().itemID == SlotApp + 1 && it.getItem().text == ja("アプリ"));
    check(hasItem, "「＋ 追加」に「アプリ」");
    main.addSlot(SlotApp);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    int slot = -1;
    for (const auto& s : model.sends())
        if (s.kind == SlotApp)
            slot = s.index;
    check(slot >= 0, "アプリのトラックを足せる");
    if (slot < 0)
        return;
    auto& p = model.params();
    check(!p.monitorOn[static_cast<size_t>(sendReturnPoint(slot))].load() && p.slotEqOn[static_cast<size_t>(slot)].load() && p.stripFx[static_cast<size_t>(stripFxOfSlot(slot))].limiterOn.load(),
          "最初はモニター OFF・内蔵 EQ ON・内蔵リミッター ON");
    auto& app = main.appStrip(slot);
    auto& voice = main.voiceStrip(0);
    check(app.isVisible() && app.name() == ja("アプリ 1"), "トラックの名前は「アプリ 1」", app.name().toStdString());
    check(app.lineAboveEqY() == voice.reverbLineY() && app.eq().getY() == voice.reverb().getY() && app.limiter().getY() == voice.limiter().getY(),
          "内蔵 EQ の上の線と内蔵 EQ・内蔵リミッターの高さがマイクのトラックと揃う", std::to_string(app.lineAboveEqY()) + " / " + std::to_string(voice.reverbLineY()));
    check(app.apps().getY() == 32 && app.slots().getY() == 62 && app.slots().getBottom() <= app.lineAboveEqY() - 6, "名前の下に「音を入れるアプリを選択」、その下から VST の欄");
    check(app.shownText() == ja("音を入れるアプリを選択") && app.apps().getTooltip().isNotEmpty() && app.eq().getTooltip().isNotEmpty() && app.limiter().getTooltip().isNotEmpty(), "選んでいないときの字と説明文");
    check(app.mute().getTooltip().contains(ja("自分に聞こえる音は変わりません")), "ミュートは配信だけ");
    model.setAppColumnApp(slot, "discord.exe", "Discord");
    app.sync();
    check(app.shownText() == "Discord", "選んだアプリの名前がボタンに出る", app.shownText().toStdString());
    model.appDemo[static_cast<size_t>(slot)].running = false;
    app.sync();
    check(app.shownText() == ja("Discord（起動していません）"), "起動していなければ「（起動していません）」");
    model.appDemo[static_cast<size_t>(slot)].running = true;
    model.appDemo[static_cast<size_t>(slot)].doubled = true;
    model.appDemo[static_cast<size_t>(slot)].doubledOn = "CABLE Input";
    app.sync();
    check(app.slots().alert() == ja("二重になっています") && app.slots().alertTip().contains(ja("CABLE Input")), "別の再生先へも出しているときは札と説明文");
    model.appDemo[static_cast<size_t>(slot)].doubled = false;
    app.sync();
    check(app.slots().alert().isEmpty(), "出力先を変えたら札が消える");

    // 選ぶ小窓
    main.addSlot(SlotApp);
    main.refreshNow(0.0f);
    int second = -1;
    for (const auto& s : model.sends())
        if (s.kind == SlotApp && s.index != slot)
            second = s.index;
    check(second >= 0, "試験の前提：2 本目のアプリのトラック");
    if (second < 0)
        return;
    main.showAppPicker(second);
    auto* picker = main.appPickerPanel();
    check(picker != nullptr, "「音を入れるアプリを選択」で小窓が開く");
    if (picker == nullptr)
        return;
    const auto& items = picker->items();
    const bool noSystem = std::none_of(items.begin(), items.end(), [](const auto& it) { return it.key == kPcAppSystemKey; });
    int discord = -1, chrome = -1;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].key == "discord.exe")
            discord = static_cast<int>(i);
        if (items[i].key == "chrome.exe")
            chrome = static_cast<int>(i);
    }
    check(noSystem && discord >= 0 && chrome >= 0 && items[static_cast<size_t>(discord)].usedBy == ja("アプリ 1"), "システム音は出さない・ほかのトラックで使っている行にトラックの名前");
    picker->clickRow(discord + 1);
    check(picker->chosenKey().isEmpty(), "ほかのトラックで使っているアプリは選べない");
    picker->clickRow(chrome + 1);
    check(picker->chosenKey() == "chrome.exe" && model.appColumn(second).name == "Google Chrome", "行を押すとそのアプリを選ぶ");
    picker->clickRow(0);
    check(picker->chosenKey().isEmpty(), "「選ばない」で外す");
    picker->clickRow(chrome + 1);
    main.showDetails();

    // PC の音の小窓：アプリの列で使っているアプリの行は薄くして押せない
    model.setOkeDirect(true);
    model.setPcAppsOnly(true);
    main.showPcApps();
    if (auto* pc = dynamic_cast<PcAppsPanel*>(main.overlay())) {
        pc->refreshForTest();
        bool dim = false, other = false;
        for (int i = 0; i < pc->rowCount(); ++i) {
            if (pc->rowKey(i) == "discord.exe")
                dim = !pc->rowEnabled(i) && pc->rowUsedBy(i) == ja("アプリ 1");
            if (pc->rowKey(i) == "spotify.exe")
                other = pc->rowEnabled(i) && pc->rowUsedBy(i).isEmpty();
        }
        check(dim && other, "PC の音の小窓：アプリのトラックで使っている行は薄くして押せない");
    } else {
        check(false, "PC の音の小窓が開く");
    }
    main.showDetails();

    // アプリのトラックの親子の行（仕様書 2.122・2.127）：知らせを出して、行ごと薄くして押せなくする
    model.setPcAppFamilyForTest("obs64.exe", true);
    main.showPcApps();
    if (auto* pc = dynamic_cast<PcAppsPanel*>(main.overlay())) {
        pc->refreshForTest();
        bool family = false, other = false;
        for (int i = 0; i < pc->rowCount(); ++i) {
            if (pc->rowKey(i) == "obs64.exe")
                family = pc->rowFamilyOfColumn(i) && !pc->rowSliderWorks(i) && !pc->rowEnabled(i);
            if (pc->rowKey(i) == "spotify.exe")
                other = !pc->rowFamilyOfColumn(i) && pc->rowSliderWorks(i);
        }
        check(family && other, "PC の音の小窓：アプリのトラックと親子の行は薄くして押せない");
    } else {
        check(false, "PC の音の小窓が開く（親子の行）");
    }
    main.showDetails();
    model.setPcAppFamilyForTest("obs64.exe", false);
}

__declspec(noinline) void testTopBarDriver()   // main へ埋め込まない（上のとおり）
{
    std::puts("上の帯のドライバーの欄（v1.00 の検査 3 回目）");
    RecordingModel model;
    TopBar bar(model);
    bar.update(TopInfo{});
    check(bar.driverBox().text() == ja("ASIO を選んでください"), "ドライバーの名前が空のままでも「ASIO を選んでください」", bar.driverBox().text().toStdString());
    TopInfo named;
    named.driver = "Yamaha Steinberg USB ASIO";
    bar.update(named);
    check(bar.driverBox().text() == named.driver, "名前が来たら名前を出す", bar.driverBox().text().toStdString());
}

// マイクと別の入力の内蔵リバーブと内蔵リミッターは一番下。センドへ送るがあるときはその上下に線（仕様書 2.112・2026-11-17 ゆるいこ）
void testLimiterAtBottom()
{
    std::puts("マイクと別の入力の内蔵リバーブと内蔵リミッターは一番下（仕様書 2.112）");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotInput);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, inSlot = -1, sendSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotInput)
            inSlot = s.index;
        if (s.kind == SlotSend && sendSlot < 0)
            sendSlot = s.index;
    }
    check(padSlot >= 0 && inSlot >= 0 && sendSlot >= 0, "試験の前提：センド・効果音・別の入力がある");
    if (padSlot < 0 || inSlot < 0 || sendSlot < 0)
        return;
    auto& voice = main.voiceStrip(0);
    auto& pad = main.padStrip(padSlot);
    auto& in = main.inputStrip(inSlot);
    const auto overlaps = [](juce::Component& strip) {
        // センドへ送るの数字の欄とバーは、詰めた形で 1 ずつ重ねている（前から）。それ以外を見る
        juce::String text;
        const auto& children = strip.getChildren();
        for (int i = 0; i < children.size(); ++i)
            for (int j = i + 1; j < children.size(); ++j) {
                auto* a = children[i];
                auto* b = children[j];
                const bool sendPair = (dynamic_cast<SendBar*>(a) != nullptr && dynamic_cast<ValueBox*>(b) != nullptr) || (dynamic_cast<ValueBox*>(a) != nullptr && dynamic_cast<SendBar*>(b) != nullptr);
                if (a->isVisible() && b->isVisible() && a->getBounds().intersects(b->getBounds()) && !(sendPair && a->getBounds().getIntersection(b->getBounds()).getHeight() <= 1))
                    text << a->getBounds().toString() << " x " << b->getBounds().toString() << "; ";
            }
        return text;
    };
    const auto sendSpan = [&voice] {
        int lowest = -1, highest = 1 << 20;
        for (int i = 0; i < kMaxSends; ++i)
            if (auto* bar = voice.sendSlider(i); bar != nullptr && bar->isVisible()) {
                lowest = std::max(lowest, bar->getBottom());
                highest = std::min(highest, bar->getY());
            }
        return std::make_pair(lowest, highest);
    };
    const int standard = pad.topLineY();
    int aligned = 0, notAligned = 0;
    const auto checkVoice = [&](const std::string& suffix) {
        const auto [lowest, highest] = sendSpan();
        // 線は内蔵リバーブの 5 上。帯をやめてセンドが多い形だけは前の詰め方の 3 上（v1.00 の検査 3 回目）
        const int lineGap = voice.reverb().getY() - voice.reverbLineY();
        check(voice.reverb().getBottom() + 2 == voice.limiter().getY() && (lineGap == 5 || (lineGap == 3 && !voice.volumeBandShown())),
              "内蔵リバーブのすぐ下に内蔵リミッター、内蔵リバーブの 5 上に線（帯がなくセンドが多いときは 3 上）" + suffix, std::to_string(voice.reverbLineY()) + " / " + std::to_string(voice.reverb().getY()));
        if (voice.volumeBandShown()) {
            ++aligned;
            check(voice.limiter().getY() == pad.eq().getY() && voice.reverbLineY() == standard, "帯があれば内蔵リミッターは効果音の内蔵 EQ と、線は効果音の線と同じ高さ" + suffix,
                  std::to_string(voice.limiter().getY()) + " / " + std::to_string(pad.eq().getY()) + " / " + std::to_string(voice.reverbLineY()) + " / " + std::to_string(standard));
        } else {
            ++notAligned;
            std::printf("  （帯なし%s：線 %d・ほかのトラック %d）\n", suffix.c_str(), voice.reverbLineY(), standard);
        }
        check(lowest > 0 && voice.upperLineY() >= 0 && voice.upperLineY() < highest && lowest <= voice.reverbLineY() - 3 && voice.slots().getBottom() <= voice.upperLineY() - 3,
              "センドへ送るは上下の線の間。上の線の上に VST の欄" + suffix,
              std::to_string(voice.slots().getBottom()) + " / " + std::to_string(voice.upperLineY()) + " / " + std::to_string(highest) + " / " + std::to_string(lowest) + " / " + std::to_string(voice.reverbLineY()));
        const auto text = overlaps(voice);
        check(text.isEmpty(), "声のトラックの部品が重ならない" + suffix, text.toStdString());
    };
    checkVoice("");
    check(aligned == 1, "センド 2 本・左右別なしでは帯があって高さが揃う");

    // センドがなければ線は 1 本で、今までと同じ場所
    {
        std::vector<int> drop;
        for (const auto& s : model.sends())
            if (s.kind == SlotSend)
                drop.push_back(s.index);
        for (auto it = drop.rbegin(); it != drop.rend(); ++it)
            model.removeSend(*it);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        check(voice.upperLineY() < 0 && voice.reverbLineY() == standard && voice.limiter().getY() == pad.eq().getY(), "センドがなければ線は内蔵リバーブの上の 1 本だけで高さが揃う",
              std::to_string(voice.upperLineY()) + " / " + std::to_string(voice.reverbLineY()) + " / " + std::to_string(standard));
        model.addSend();
        model.addSend();
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        sendSlot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotSend && sendSlot < 0)
                sendSlot = s.index;
    }

    // 左右別。2 本の列とも同じ並びで、パンは送る量と線の間
    model.stereoInput = true;
    model.setVoiceSplit(true);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    checkVoice("（左右別）");
    auto& right = main.voiceStrip(1);
    check(voice.pan().isVisible() && voice.pan().getBottom() <= voice.reverbLineY() && voice.pan().getY() >= sendSpan().first,
          "パンは送る量の下で線の上", voice.pan().getBounds().toString().toStdString());
    check(right.limiter().getY() == voice.limiter().getY() && right.reverbLineY() == voice.reverbLineY() && right.isVisible(), "右のトラックも同じ高さ", std::to_string(right.limiter().getY()));

    // 別の入力。センドで受取先にすると送る行が出る。内蔵リバーブと内蔵リミッターと線は動かない
    const auto before = in.limiter().getY();
    const auto lineBefore = in.midLineY();
    check(in.topLineY() < 0 && lineBefore == standard, "別の入力：送る行がなければ線は 1 本でほかのトラックと同じ高さ");
    check(sendSlot >= 0, "試験の前提：センドがある");
    model.setSendSource(sendSlot, inSlot, true);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    check(in.sendShown(sendSlot), "試験の前提：別の入力に送る行が出る");
    check(in.limiter().getY() == before && in.limiter().getY() == pad.eq().getY() && in.midLineY() == lineBefore && in.trim().getBottom() + 2 == in.limiter().getY(),
          "別の入力のずれ調整と内蔵リミッターと線は送る行が出ても動かない",
          std::to_string(before) + " / " + std::to_string(in.limiter().getY()) + " / " + std::to_string(pad.eq().getY()));
    check(in.topLineY() >= 0 && in.topLineY() < in.sendSlider(sendSlot)->getY() && in.sendSlider(sendSlot)->getBottom() <= in.midLineY() - 3 && in.slots().getBottom() <= in.topLineY() - 6,
          "別の入力もセンドへ送るの上下に線", std::to_string(in.topLineY()) + " / " + std::to_string(in.midLineY()));
    const auto text = overlaps(in);
    check(text.isEmpty(), "別の入力の部品が重ならない", text.toStdString());
    model.setSendSource(sendSlot, inSlot, false);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    check(!in.sendShown(sendSlot) && in.topLineY() < 0 && in.midLineY() == lineBefore, "送る行が消えると上の線も消える");

    // 列を最大まで足す（センドへ送る行を詰める形）
    while (model.sends().size() < static_cast<size_t>(kMaxSends))
        model.addSend();
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    checkVoice("（トラックを最大まで足して左右別）");
    std::printf("  帯があって揃った形 %d・帯がない形 %d\n", aligned, notAligned);
    model.setVoiceSplit(false);
    model.stereoInput = false;
    main.refreshNow(0.0f);
    checkVoice("（トラックを最大まで足して左右別なし）");
    std::printf("  帯があって揃った形 %d・帯がない形 %d\n", aligned, notAligned);
}

// 声の列の下の行は足した列と同じ「音量」の帯の上から積む。センドがなければ内蔵リミッターが効果音の内蔵 EQ と並ぶ（2026-11-15 ゆるいこ）
void testVoiceLowerRows()
{
    std::puts("声のトラックの下の行の高さ");
    RecordingModel model;
    MainComponent main(model);
    {
        std::vector<int> drop;
        for (const auto& s : model.sends())
            if (s.kind == SlotSend)
                drop.push_back(s.index);
        for (auto it = drop.rbegin(); it != drop.rend(); ++it)
            model.removeSend(*it);
    }
    main.addSlot(SlotPad);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1;
    for (const auto& s : model.sends())
        if (s.kind == SlotPad)
            padSlot = s.index;
    check(padSlot >= 0, "試験の前提：センドを外して効果音のトラックを足せる");
    if (padSlot < 0)
        return;
    auto& voice = main.voiceStrip(0);
    auto& pad = main.padStrip(padSlot);
    check(voice.volumeBandShown() && voice.limiter().getY() == pad.eq().getY(), "センドがなければ声の内蔵リミッターが効果音の内蔵 EQ と並ぶ",
          std::to_string(voice.limiter().getY()) + " / " + std::to_string(pad.eq().getY()));
    check(voice.fader().getY() == pad.fader().getY() && voice.fader().getHeight() == kFaderHeight, "声のフェーダーは足したトラックと同じ位置と長さのまま",
          std::to_string(voice.fader().getY()) + " / " + std::to_string(pad.fader().getY()));
}

// 効果音と BGM の出力する場所と BGM のキー設定（仕様書 2.62・2.63・2026-11-10 ゆるいこ）
void testPadBgmTargets()
{
    std::puts("効果音と BGM の出力する場所と BGM のキー設定");
    RecordingModel model;
    MainComponent main(model);
    main.addSlot(SlotPad);
    main.addSlot(SlotJukebox);
    model.setSong(0, "C:\\Music\\opening.flac");
    model.setSong(1, "C:\\Music\\ending-theme.wav");
    for (int i = 0; i < 8; ++i)
        main.refreshNow(0.0f);
    int padSlot = -1, jukeSlot = -1;
    for (const auto& s : model.sends()) {
        if (s.kind == SlotPad)
            padSlot = s.index;
        if (s.kind == SlotJukebox)
            jukeSlot = s.index;
    }
    check(padSlot >= 0 && jukeSlot >= 0, "試験の前提：効果音と BGM のトラックを足せる");
    if (padSlot < 0 || jukeSlot < 0)
        return;
    auto& pad = main.padStrip(padSlot);
    auto& juke = main.jukeboxStrip(jukeSlot);

    // 並び。窓の高さはそのまま（実際の窓と同じ）。横のスクロールバーが出て列が低くなった形も見る
    const auto overlaps = [](juce::Component& strip) {
        juce::String text;
        const auto& children = strip.getChildren();
        for (int i = 0; i < children.size(); ++i)
            for (int j = i + 1; j < children.size(); ++j)
                if (children[i]->isVisible() && children[j]->isVisible() && children[i]->getBounds().intersects(children[j]->getBounds()))
                    text << children[i]->getBounds().toString() << " / " << children[j]->getBounds().toString() << " ";
        return text;
    };
    const auto checkLayout = [&](const char* when) {
        const juce::String suffix = juce::String::fromUTF8(when);
        for (SlotStrip* strip : {static_cast<SlotStrip*>(&pad), static_cast<SlotStrip*>(&juke)}) {
            const int line = strip->fader().getY() - 20;
            EqRow& eq = strip == &pad ? pad.eq() : juke.eq();
            check(eq.getBottom() <= line && eq.getBottom() >= line - 12, ("内蔵 EQ は音量の線のすぐ上" + suffix).toStdString(), std::to_string(eq.getBottom()) + " / " + std::to_string(line));
            const auto text = overlaps(*strip);
            check(text.isEmpty(), ("部品が重ならない" + suffix).toStdString(), text.toStdString());
        }
        check(pad.eq().getY() == juke.eq().getY() && pad.target().getY() == juke.target().getY(), ("内蔵 EQ と出力する場所が 2 つのトラックで揃う" + suffix).toStdString(),
              std::to_string(pad.eq().getY()) + " / " + std::to_string(juke.eq().getY()));
        // 出力する場所は名前の行のすぐ下（仕様書 2.105）
        check(pad.target().getBottom() <= pad.row(0).getY() && pad.keys().getBottom() <= pad.eq().getY(), ("効果音は出力・1〜11・設定・内蔵 EQ の順" + suffix).toStdString());
        check(juke.target().getBottom() <= juke.visibleListTop() && juke.play().getBottom() <= juke.keys().getY() && juke.keys().getBottom() <= juke.eq().getY(),
              ("BGM は出力・一覧・前と次のボタン・設定・内蔵 EQ の順" + suffix).toStdString());
        check(pad.row(PadPlayer::kPads - 1).getBottom() <= pad.keys().getY(), ("効果音の 11 行目が設定に重ならない" + suffix).toStdString());
        // 11 行目は線の 3 上に収まる。列が低いときは行を詰める（仕様書 2.110）
        {
            bool ordered = true;
            for (int p = 1; p < PadPlayer::kPads; ++p)
                ordered = ordered && pad.row(p).getY() > pad.row(p - 1).getBottom() && pad.row(p).getHeight() == pad.row(0).getHeight();
            check(ordered && pad.row(0).getHeight() >= 14 && pad.row(PadPlayer::kPads - 1).getBottom() <= pad.topLineY() - 3,
                  ("効果音の 11 行は同じ高さで並び、線の 3 上に収まる" + suffix).toStdString(),
                  std::to_string(pad.row(0).getHeight()) + " / " + std::to_string(pad.row(PadPlayer::kPads - 1).getBottom()) + " / " + std::to_string(pad.topLineY()));
            if (suffix.isEmpty())
                check(pad.row(0).getHeight() == PadRow::kHeight, "普段の高さでは行を詰めない（18）", std::to_string(pad.row(0).getHeight()));
        }
        const int step = SongRow::kHeight + 2;
        check(juke.visibleListHeight() >= 5 * step && juke.visibleListHeight() < 11 * step, ("BGM の一覧は 5 行以上見えて、残りはスクロールで見る" + suffix).toStdString(), std::to_string(juke.visibleListHeight()));
    };
    checkLayout("");
    const int fullHeight = pad.getHeight();
    main.setMaxWidth(900);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);
    check(pad.getHeight() < fullHeight, "試験の前提：横のスクロールバーが出てトラックが低くなる", std::to_string(pad.getHeight()) + " / " + std::to_string(fullHeight));
    checkLayout("（横のスクロールバーあり）");
    main.setMaxWidth(4000);
    for (int i = 0; i < 4; ++i)
        main.refreshNow(0.0f);

    // 出力する場所
    auto& box = pad.target().box();
    check(box.text() == ja("配信に流れる音") && !box.warn(), "最初は「配信に流れる音」", box.text().toStdString());
    check(box.getTooltip().contains(ja("出力する場所")), "触れると何の欄か分かる", box.getTooltip().toStdString());
    box.onSelect(1);
    check(model.demoSlotTarget[static_cast<size_t>(padSlot)] == 1 && box.text() == "ADAT (3+4)", "出力デバイスを選ぶと名前が出る", box.text().toStdString());
    check(box.getTooltip().contains(ja("配信には流れません")), "配信に流れないことを伝える", box.getTooltip().toStdString());
    check(juke.target().box().text() == ja("配信に流れる音"), "BGM は別に選ぶ");
    model.demoSlotTargetProblem = ja("見つかりません");
    pad.target().sync();
    juke.target().sync();
    check(box.text() == ja("見つかりません") && box.warn(), "出せないときは理由を警告の色で欄に出す", box.text().toStdString());
    check(box.getTooltip().contains("ADAT"), "名前は触れたときに見られる", box.getTooltip().toStdString());
    check(juke.target().box().text() == ja("配信に流れる音") && !juke.target().box().warn(), "配信に流れる音のときは理由を出さない");
    model.demoSlotTargetProblem.clear();
    pad.target().sync();
    box.onSelect(0);
    check(box.text() == ja("配信に流れる音") && !box.warn(), "「配信に流れる音」に戻せる");

    // BGM のキー設定
    click(juke.keys(), juke.keys().getLocalBounds().getCentre());
    auto* keys = dynamic_cast<BgmKeysPanel*>(main.overlay());
    check(keys != nullptr, "BGM の「キー設定」で BGM のキー設定が開く");
    if (keys == nullptr)
        return;
    check(keys->rowText(kBgmKeyPlay) == ja("再生") && keys->rowText(kBgmKeyPause) == ja("一時停止") && keys->rowText(kBgmKeyPrevious) == ja("前の曲") && keys->rowText(kBgmKeyNext) == ja("次の曲"),
          "再生・一時停止・前の曲・次の曲が並ぶ");
    check(keys->rowText(kBgmKeySong) == "opening" && keys->rowText(kBgmKeySong + 1) == "ending-theme", "曲ごとの行に曲の名前が出る", keys->rowText(kBgmKeySong).toStdString());
    check(keys->rowText(kBgmKeySong + 2) == ja("曲なし"), "曲のない行は「曲なし」");
    check(keys->view().getViewedComponent()->getHeight() > keys->view().getHeight(), "行が多いのでスクロールする");
    check(keys->keyButton(kBgmKeyPlay).text() == ja("キーなし") && !keys->clearButton(kBgmKeyPlay).isVisible(), "最初はキーなし");
    click(keys->keyButton(kBgmKeyPlay), keys->keyButton(kBgmKeyPlay).getLocalBounds().getCentre());
    check(keys->capturing() == kBgmKeyPlay && model.hotkeysPaused && keys->keyButton(kBgmKeyPlay).text() == ja("キーを押してください"), "押すとキーを待つ。その間はホットキーを止める");
    model.demoKeys({vk::control, vk::menu, 'B'});
    keys->captureWatch().pollForTest();
    check(keys->capturing() < 0 && !model.hotkeysPaused && model.hotkeys[kHotkeyBgm + kBgmKeyPlay] == "Ctrl + Alt + B" && keys->keyButton(kBgmKeyPlay).text() == "Ctrl + Alt + B",
          "組み合わせのキーが入る", keys->keyButton(kBgmKeyPlay).text().toStdString());
    check(keys->clearButton(kBgmKeyPlay).isVisible(), "入れたキーは × で外せる");
    keys->keyButton(kBgmKeySong + 1).onClick();
    model.demoKeys({vk::f1 + 12});
    keys->captureWatch().pollForTest();
    check(model.hotkeys[kHotkeyBgm + kBgmKeySong + 1] == "F13", "曲ごとにキーを入れられる");
    keys->keyButton(kBgmKeyPause).onClick();
    model.demoKeys({'R'});
    keys->captureWatch().pollForTest();
    check(model.hotkeys[kHotkeyBgm + kBgmKeyPause] == "R" && keys->shownNote().contains(ja("そのまま届きます")), "文字のキーだけでも入る（仕様書 2.101）", keys->shownNote().toStdString());
    keys->keyButton(kBgmKeyNext).onClick();
    model.demoKeys({'R'});
    keys->captureWatch().pollForTest();
    check(keys->chainMark(kBgmKeyPause).isVisible() && keys->chainMark(kBgmKeyNext).isVisible() && !keys->chainMark(kBgmKeyPlay).isVisible(), "同じキーの行に鎖のマーク");
    keys->clearButton(kBgmKeyNext).onClick();
    keys->clearButton(kBgmKeyPause).onClick();
    click(keys->clearButton(kBgmKeyPlay), keys->clearButton(kBgmKeyPlay).getLocalBounds().getCentre());
    check(model.hotkeys.count(kHotkeyBgm + kBgmKeyPlay) == 0 && keys->keyButton(kBgmKeyPlay).text() == ja("キーなし"), "× でキーが外れる");
    keys->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    check(main.overlay() == nullptr, "Esc で閉じる");
    // 登録できなかったキーは理由を出す
    model.demoBgmKeyProblemRow = kBgmKeySong + 1;
    main.showBgmKeys(jukeSlot);
    keys = dynamic_cast<BgmKeysPanel*>(main.overlay());
    check(keys != nullptr && keys->shownNote().contains(ja("2 曲目")), "登録できなかったキーは何曲目かと理由を出す", keys != nullptr ? keys->shownNote().toStdString() : std::string());
    model.demoBgmKeyProblemRow = -1;
}

// モニターの行が入らないときはスクロールバーを出す（2026-11-08 ゆるいこ）。センドへ送るバーの太さ（仕様書 2.47）
void testMonitorScroll()
{
    std::puts("モニターのスクロールとセンドへ送るバー");
    RecordingModel model;
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& monitor = main.monitor();
    auto& view = monitor.rowsView();
    const auto* content = view.getViewedComponent();
    check(content != nullptr && content->getHeight() <= view.getHeight() && !view.getVerticalScrollBar().isVisible(), "入るときはスクロールバーを出さない",
          std::to_string(content != nullptr ? content->getHeight() : -1) + " / " + std::to_string(view.getHeight()));
    for (int i = 0; i < 3; ++i)
        main.addSlot(SlotSend);
    main.addSlot(SlotInput);
    main.refreshNow(0.0f);
    check(content->getHeight() > view.getHeight() && view.getVerticalScrollBar().isVisible(), "トラックが増えて入らないときはスクロールバーを出す",
          std::to_string(content->getHeight()) + " / " + std::to_string(view.getHeight()));
    auto& last = monitor.button(MasterOut);
    check(last.isVisible() && last.getBottom() <= content->getHeight(), "一番下の行までスクロールで届く");
    check(content->getWidth() + view.getScrollBarThickness() <= view.getWidth(), "行はスクロールバーと重ならない", std::to_string(content->getWidth()));
    view.setViewPosition(0, content->getHeight());
    check(view.getViewPositionY() > 0, "スクロールできる");
    auto& rec = monitor.recorder();
    check(rec.getY() >= view.getBottom(), "スクロールしても録音機は動かない");

    // 声の列のセンドへ送るバー
    auto* bar = main.voiceStrip(0).sendSlider(0);
    check(bar != nullptr && bar->isVisible() && bar->getHeight() >= SendBar::kTightHeight, "センドへ送るバーは太い", bar != nullptr ? std::to_string(bar->getHeight()) : "");
    check(main.voiceStrip(0).fader().getHeight() >= kMinFaderHeight, "センドが 5 本でもフェーダーは短くなりすぎない", std::to_string(main.voiceStrip(0).fader().getHeight()));
}

// 0.32 に入れた v0.33 の案（仕様書 2.64〜2.70 のうち画面の側）
void testV033()
{
    std::puts("ミュートのまま喋っているときの知らせ（仕様書 2.64）");
    {
        const auto db = [](float v) { return std::pow(10.0f, v / 20.0f); };
        const double tick = 1.0 / 30.0;
        // 雑音だけ
        {
            MuteTalkWatch w;
            bool any = false;
            for (int i = 0; i < 30 * 20; ++i)
                any = w.feed(tick, {db(-62.0f + static_cast<float>(i % 3)), 0.0f}, {true, false}, 1, false).alerting || any;
            check(!any, "雑音だけでは知らせない");
        }
        // 声
        {
            MuteTalkWatch w;
            for (int i = 0; i < 30 * 10; ++i)
                w.feed(tick, {db(-62.0f), 0.0f}, {true, false}, 1, false);
            int startedAt = -1, chimes = 0;
            for (int i = 0; i < 30 * 12; ++i) {
                const auto r = w.feed(tick, {db(-24.0f), 0.0f}, {true, false}, 1, false);
                if (r.started && startedAt < 0)
                    startedAt = i;
                chimes += r.chime ? 1 : 0;
            }
            check(startedAt >= 0 && startedAt < 30, "喋り始めて 1 秒以内に知らせる", std::to_string(startedAt));
            check(chimes == 2, "知らせ始めに 1 回、声が続いていれば 10 秒ごとにもう 1 回鳴らす", std::to_string(chimes));
            bool cleared = false;
            int stoppedAt = -1;
            for (int i = 0; i < 30 * 5; ++i) {
                const auto r = w.feed(tick, {db(-62.0f), 0.0f}, {true, false}, 1, false);
                cleared = cleared || r.muteCleared;
                if (!r.alerting && stoppedAt < 0)
                    stoppedAt = i;
            }
            check(stoppedAt >= 85 && stoppedAt <= 95 && !cleared, "声が 3 秒来なければ札を戻す。タスクバーの点滅は残す", std::to_string(stoppedAt));
            for (int i = 0; i < 30 * 2; ++i)
                w.feed(tick, {db(-24.0f), 0.0f}, {true, false}, 1, false);
            const auto unmuted = w.feed(tick, {db(-24.0f), 0.0f}, {false, false}, 1, false);
            check(!unmuted.alerting && unmuted.muteCleared, "ミュートを解いたらすぐ止める");
        }
        // キーボードの連打（1 秒に 8 回・1 回 1 フレーム）
        {
            MuteTalkWatch w;
            for (int i = 0; i < 30 * 10; ++i)
                w.feed(tick, {db(-62.0f), 0.0f}, {true, false}, 1, false);
            bool any = false;
            for (int i = 0; i < 30 * 10; ++i)
                any = w.feed(tick, {i % 4 == 0 ? db(-20.0f) : db(-62.0f), 0.0f}, {true, false}, 1, false).alerting || any;
            check(!any, "キーボードの連打では知らせない");
        }
        // 休憩・ミュートしていない・左右別の片側
        {
            MuteTalkWatch w;
            for (int i = 0; i < 30 * 10; ++i)
                w.feed(tick, {db(-62.0f), db(-62.0f)}, {true, false}, 2, true);
            bool any = false;
            for (int i = 0; i < 30 * 3; ++i)
                any = w.feed(tick, {db(-24.0f), 0.0f}, {true, false}, 1, true).alerting || any;
            check(!any, "休憩中は知らせない");
            for (int i = 0; i < 30 * 3; ++i)
                any = w.feed(tick, {db(-24.0f), 0.0f}, {false, false}, 1, false).alerting || any;
            check(!any, "ミュートしていなければ知らせない");
            for (int i = 0; i < 30 * 3; ++i)
                any = w.feed(tick, {db(-24.0f), db(-62.0f)}, {false, true}, 2, false).alerting || any;
            check(!any, "左右別でミュートしていない側の声では知らせない");
            for (int i = 0; i < 30 * 3; ++i)
                any = w.feed(tick, {db(-62.0f), db(-24.0f)}, {false, true}, 2, false).alerting || any;
            check(any, "ミュートしている側の声で知らせる");
            const auto onBreak = w.feed(tick, {db(-62.0f), db(-24.0f)}, {false, true}, 2, true);
            check(onBreak.muteCleared && !onBreak.alerting, "休憩にしたらすぐ止める");
        }

        // 画面の側：上の帯の札・ヘッドホンの音・タスクバーの点滅
        RecordingModel model;
        MainComponent main(model);
        main.setSize(1100, MainComponent::kHeight);
        main.refreshNow(0.0f);
        int attention = 0, cleared = 0;
        main.onAttention = [&](bool on) { (on ? attention : cleared) += 1; };
        auto& p = model.params();
        p.voiceMute.store(true);
        MeterPeaks quiet, loud;
        quiet.voiceIn = {db(-62.0f), 0.0f};
        loud.voiceIn = {db(-24.0f), 0.0f};
        for (int i = 0; i < 30 * 10; ++i)
            main.feedMuteAlertForTest(tick, quiet);
        for (int i = 0; i < 30; ++i)
            main.feedMuteAlertForTest(tick, loud);
        check(main.infoBar().muteAlertShown() && model.chimes == 1 && attention == 1, "札を点滅させて、知らせの音を鳴らして、点滅を頼む", std::to_string(model.chimes) + " " + std::to_string(attention));
        check(model.alertLog.size() == 1 && model.alertLog[0] == "on", "知らせ始めを記録に残す");
        main.infoBar().update();
        main.infoBar().repaint();
        (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const auto tag = main.infoBar().muteTagForTest();
        check(tag.getWidth() > textWidth(TopBar::muteAlertText(), uiFont(12.0f, true)) && tag.getRight() == static_cast<float>(main.infoBar().getWidth()),
              "セーブデータの段の右端に「ミュート中です（声が入っています）」と出す（仕様書 2.98）", num(tag.getWidth()));
        p.voiceMute.store(false);
        main.feedMuteAlertForTest(tick, loud);
        check(!main.infoBar().muteAlertShown() && cleared == 1, "ミュートを解いたら札も点滅も止める");
        // 設定で切ったとき
        model.demoAlertFlash = false;
        model.demoAlertChime = false;
        p.voiceMute.store(true);
        for (int i = 0; i < 30 * 2; ++i)
            main.feedMuteAlertForTest(tick, loud);
        check(main.infoBar().muteAlertShown() && model.chimes == 1 && attention == 1, "設定で切ると音と点滅は出さない。札はいつも出す");
        p.voiceMute.store(false);
        main.feedMuteAlertForTest(tick, loud);

        // 問題の言葉の札と重ならない（狭い窓・問題あり）
        DemoModel alerts(true);
        MainComponent narrow(alerts);
        narrow.setSize(MainComponent::kMinWidth, MainComponent::kHeight);
        narrow.refreshNow(0.0f);
        alerts.params().voiceMute.store(true);
        for (int i = 0; i < 30 * 10; ++i)
            narrow.feedMuteAlertForTest(tick, quiet);
        for (int i = 0; i < 30; ++i)
            narrow.feedMuteAlertForTest(tick, loud);
        narrow.refreshNow(0.0f);
        (void)narrow.createComponentSnapshot(narrow.getLocalBounds(), true, 1.0f);
        const auto a = narrow.infoBar().muteTagForTest(), b = narrow.infoBar().problemTagForTest();
        check(a.isEmpty() || b.isEmpty() || !a.intersects(b), "狭い窓でも札がほかの札と重ならない", a.toString().toStdString() + " / " + b.toString().toStdString());
        // 広い窓では両方が出て、重ならない
        narrow.setSize(1400, MainComponent::kHeight);
        narrow.refreshNow(0.0f);
        (void)narrow.createComponentSnapshot(narrow.getLocalBounds(), true, 1.0f);
        const auto wa = narrow.infoBar().muteTagForTest(), wb = narrow.infoBar().problemTagForTest();
        check(!wa.isEmpty() && !wb.isEmpty() && !wa.intersects(wb) && wb.getRight() <= wa.getX(), "広い窓では知らせの札と問題の札が並んで重ならない", wa.toString().toStdString() + " / " + wb.toString().toStdString());
    }

    std::puts("サブタイトル（仕様書 2.68）");
    {
        check(juce::String(kSubtitle) == "- Extra Stream Mixer -", "「- Extra Stream Mixer -」");
        RecordingModel model;
        MainComponent main(model);
        main.setSize(MainComponent::kMinWidth, MainComponent::kHeight);
        main.refreshNow(0.0f);
        const auto& box = main.topBar().panelButton();
        check(box.getX() > 14 + static_cast<int>(textWidth(kSubtitle, uiFont(10.0f))), "広くなった名前の欄に ASIO の欄が重ならない", std::to_string(box.getX()));
    }

    std::puts("録音の保存先とフォルダーのボタン（仕様書 2.67）");
    {
        RecordingModel model;
        model.recorderDemo = {RecorderView::Stopped, 3599.0, 3725.0, false, false, {}};
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto& rec = main.monitor().recorder();
        rec.update(true);
        auto& folder = rec.folderButton();
        check(folder.getWidth() == 24 && folder.getHeight() == 24 && folder.getRight() + 4 == rec.trashButton().getX() && folder.getY() == rec.trashButton().getY(), "時間の右でゴミ箱の左。ゴミ箱と同じ大きさ", folder.getBounds().toString().toStdString());
        click(folder, folder.getLocalBounds().getCentre());
        check(model.openedSaveFolder == 1, "押すと録音の保存先を開く");
        model.recorderDemo.state = RecorderView::Recording;
        rec.update(true);
        check(folder.isEnabled(), "録音中も押せる");
        // 「0:59:59 / 1:02:05」がボタンに重ならない
        const float mainW = textWidth("0:59:59", uiFont(17.0f, true)) + 2.0f;
        const float room = static_cast<float>(folder.getX()) - 3.0f - (mainW + 4.0f);
        const float need = textWidth("/ 1:02:05", uiFont(11.0f));
        check(room > 0.0f && (need <= room || 11.0f * room / need >= 8.0f), "1 時間を超える録音の時間がボタンに重ならない（入らなければ字を小さくする）", num(room) + " / " + num(need));
        model.recorderSave(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("x.wav"));
        check(model.recordingSaveFolder() == juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName(), "保存した場所が次の保存先になる");
    }

    std::puts("設定の「音と録音」のタブ（仕様書 2.64・2.65・2.67）");
    {
        RecordingModel model;
        MainComponent main(model);
        main.refreshNow(0.0f);
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr, "設定を開ける");
        if (settings != nullptr) {
            settings->showTab(SettingsPanel::kSound);
            check(settings->alertFlashRow().isVisible() && settings->matchLoudnessRow().isVisible() && settings->saveFolderChangeButton().isVisible() && settings->tempFolderChangeButton().isVisible(), "4 つの設定が「音と録音」に並ぶ");
            check(settings->alertFlashRow().isOn() && settings->alertChimeRow().isOn() && settings->matchLoudnessRow().isOn(), "最初はどれも ON");
            click(settings->alertChimeRow(), settings->alertChimeRow().getLocalBounds().getCentre());
            click(settings->matchLoudnessRow(), settings->matchLoudnessRow().getLocalBounds().getCentre());
            check(!model.demoAlertChime && !model.demoMatchLoudness && !settings->alertChimeRow().isOn() && model.demoAlertFlash, "押すと切り替わる");
            check(settings->saveFolderChangeButton().getY() < settings->tempFolderChangeButton().getY(), "保存先は一時ファイルの上");
            settings->showTab(SettingsPanel::kBasic);
            check(!settings->alertFlashRow().isVisible() && !settings->tempFolderChangeButton().isVisible(), "基本設定には出さない");
        }
    }

    std::puts("配信前の音合わせ（仕様書 2.66）");
    {
        using G = CheckGenre;
        SoundCheckView v;
        v.valid = true;
        v.seconds = 10.0;
        v.voicedSeconds = 8.0;
        v.streamIntegrated = -19.0f;
        v.preIntegrated = -19.0f;
        v.voiceIntegrated = -20.0f;
        v.otherIntegrated = -26.0f;
        auto r = judgeSoundCheck(G::Talk, v, false);
        check(r.stream.green && r.stream.verdict == ja("広告より大きな音です"), "−19.0 ちょうどは緑");
        check(!r.voice.green && r.voice.verdict == ja("小さな声か他の音に埋もれています"), "配信の中の声が −20 なら差が足りていても赤", r.voice.value.toStdString());
        v.voiceIntegrated = -19.0f;
        v.otherIntegrated = -25.0f;
        r = judgeSoundCheck(G::Talk, v, false);
        check(r.voice.green && r.voice.value.contains(ja("ほかの音より 6.0 dB 大きい")), "配信の中の声 −19.0 で差 6.0 は緑", r.voice.value.toStdString());
        v.otherIntegrated = -24.9f;
        r = judgeSoundCheck(G::Talk, v, false);
        check(!r.voice.green && r.voice.verdict == ja("小さな声か他の音に埋もれています"), "差 5.9 は赤（片方だけ足りないときも赤）");
        r = judgeSoundCheck(G::Singing, v, false);
        check(r.voice.green, "歌枠は差 5 dB で緑");
        v.streamIntegrated = -19.1f;
        v.preIntegrated = -19.1f;
        r = judgeSoundCheck(G::Game, v, false);
        check(!r.stream.green && r.stream.verdict == ja("広告より小さな音です"), "−19.1 は赤");
        r = judgeSoundCheck(G::Asmr, v, false);
        check(r.stream.green && r.stream.verdict == ja("広告のほうが大きくなることがあります"), "ASMR は −24 まで緑");
        v.streamIntegrated = -24.0f;
        v.preIntegrated = -24.0f;
        v.voiceIntegrated = -24.0f;
        v.otherIntegrated = -999.0f;
        r = judgeSoundCheck(G::Asmr, v, false);
        check(r.stream.green && r.voice.green && r.voice.value.contains(ja("ほかの音なし")), "ASMR の −24.0 ちょうどは緑。ほかの音がなければ差は足りている", r.voice.value.toStdString());
        v.streamIntegrated = -24.1f;
        v.preIntegrated = -24.1f;
        v.voiceIntegrated = -24.1f;
        r = judgeSoundCheck(G::Asmr, v, false);
        check(!r.stream.green && !r.voice.green, "ASMR の −24.1 は赤");
        // 配信の中の声はマスターの後の大きさで見る
        v.streamIntegrated = -16.0f;
        v.preIntegrated = -10.0f;
        v.voiceIntegrated = -12.0f;
        v.otherIntegrated = -20.0f;
        check(std::abs(voiceInStream(v) - (-18.0)) < 1e-6, "配信の中の声は「配信の全体＋（声−マスターの前）」");
        // 測れないとき
        check(judgeSoundCheck(G::Talk, v, true).voice.verdict == ja("声がミュートされていました"), "声をミュートしていた");
        v.voicedSeconds = 2.9;
        check(!judgeSoundCheck(G::Talk, v, false).voice.measured, "声が 3 秒より短いと測れない");
        v.streamIntegrated = -999.0f;
        check(judgeSoundCheck(G::Talk, v, false).stream.verdict == ja("音がありませんでした"), "配信に流れる音が無音");

        // 小窓
        RecordingModel model;
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto& button = main.infoBar().soundCheckButton();
        check(button.isVisible() && button.getRight() < main.infoBar().breakButton().getX(), "「音量テスト」は休憩の左");
        check(button.text() == ja("音量テスト") && button.getWidth() >= button.preferredWidth(), "名前は「音量テスト」で欠けない（2.89）", std::to_string(button.getWidth()) + " / " + std::to_string(button.preferredWidth()));
        model.setBreak(true);
        main.infoBar().update();
        main.showSoundCheck();
        check(main.soundCheckPanel() == nullptr && !button.isEnabled() && button.getTooltip() == ja("全ミュート中は測れません"), "休憩中は押せない");
        model.setBreak(false);
        main.infoBar().update();
        click(button, button.getLocalBounds().getCentre());
        auto* panel = main.soundCheckPanel();
        check(panel != nullptr && panel->state() == SoundCheckPanel::State::Choose, "押すとジャンルを選ぶ小窓が出る");
        if (panel != nullptr) {
            click(panel->genreButton(2), panel->genreButton(2).getLocalBounds().getCentre());
            check(panel->state() == SoundCheckPanel::State::Measuring && model.checkRunning && model.checkStarts == 1, "押すとすぐ測り始める");
            model.checkDemo = {true, 10.0, 6.0, -17.2f, -16.0f, -18.0f, -17.0f, -27.0f, -16.4f, -15.0f};
            panel->tickForTest(10.1);
            check(panel->state() == SoundCheckPanel::State::Result && !model.checkRunning, "10 秒で結果を出して止める");
            check(panel->result().stream.green && panel->result().voice.green, "結果は緑", panel->result().voice.value.toStdString());
            click(panel->againButton(), panel->againButton().getLocalBounds().getCentre());
            check(panel->state() == SoundCheckPanel::State::Measuring && model.checkStarts == 2, "「もう一度」で測り直す");
            model.setBreak(true);
            panel->tickForTest(1.0);
            check(panel->state() == SoundCheckPanel::State::Stopped && panel->stoppedText() == ja("全ミュートにしたのでやめました") && !model.checkRunning, "測っている途中で休憩にしたらやめる");
            model.setBreak(false);
            (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        }
    }

    std::puts("スキンを読み込む（仕様書 2.69）");
    {
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-ui-skins");
        folder.deleteRecursively();
        folder.createDirectory();
        const auto write = [&](const char* name, const char* text) {
            const auto f = folder.getChildFile(juce::String::fromUTF8(name));
            f.replaceWithText(juce::String::fromUTF8(text));
            return f;
        };
        const auto good = write("mint.unleashing-skin", R"({"name":"ミント","author":"毘沙門天ゆるいこ","base":"kawaii","colors":{"window":"#E3F1EC","accent":"#FF8FD4BE","outside":"#CDE7DF"},"style":{"strawberries":false,"cap":"bar","meterOn":3.5},"glitter":true})");
        const auto newer = write("newer.unleashing-skin", R"({"name":"未来","version":"9.9","colors":{"sparkle":"#FFFFFF"}})");
        const auto broken = write("broken.unleashing-skin", R"({"name":"壊れ",)");
        const auto badBase = write("base.unleashing-skin", R"({"name":"違う","base":"no-such"})");
        const auto badColour = write("colour.unleashing-skin", R"({"name":"色","colors":{"text":"red"}})");
        const auto dim = write("dim.unleashing-skin", R"({"name":"読めない","colors":{"text":"#DCD6D2"}})");
        const auto sameAsBuiltIn = write("dark.unleashing-skin", R"({"name":"ダーク","base":"dark"})");
        RecordingModel model;
        model.demoSkinsFolder = folder.getChildFile("installed");
        MainComponent main(model);
        main.refreshNow(0.0f);
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr && settings->importSkinButton().isVisible() && settings->importSkinButton().getX() > settings->skinButton(settings->skinButtonCount() - 1).getX(), "スキンのボタンの最後に「読み込む」");
        if (settings != nullptr) {
            settings->importSkinFile(good, false, false);
            const int mint = skinIndexOf(juce::String::fromUTF8("file:ミント"));
            check(isImportedSkin(mint) && settings->skinButtonCount() == builtInSkinCount() + 1 && settings->skinButton(mint).text() == juce::String::fromUTF8("ミント"), "読み込んだスキンが組み込みの後に名前で並ぶ");
            check(activeSkinIndex() == mint && model.skin() == mint && colour::window == juce::Colour(0xFFE3F1EC) && colour::accent == juce::Colour(0xFF8FD4BE), "読み込むとすぐそのスキンになる");
            check(colour::text == juce::Colour(kawaiiPalette().text) && !skinStyle().strawberries && skinStyle().cap == SkinStyle::Cap::Bar && std::abs(skinStyle().meterOn - 3.5f) < 1e-6f, "書いていない色と形はもとにするスキンのまま");
            check(settings->skinNote().contains(ja("知らない項目を飛ばしました")) && settings->skinNote().contains("glitter"), "知らない項目は飛ばして知らせる", settings->skinNote().toStdString());
            check(settings->skinButton(mint).getTooltip().contains(ja("作った人：毘沙門天ゆるいこ")), "作った人をヒントに出す");
            settings->importSkinFile(good, false, false);
            check(settings->skinNote().contains(ja("もう読み込んであります")), "同じ名前は上書きしてよいかを聞く");
            settings->importSkinFile(newer, false, false);
            check(settings->skinNote().contains(ja("新しいバージョンで作ったスキンです")), "新しいバージョンで作ったファイルは知らせてから読む", settings->skinNote().toStdString());
            for (const auto& [file, what] : std::initializer_list<std::pair<juce::File, const char*>>{{broken, "壊れたファイル"}, {badBase, "知らないもとのスキン"}, {badColour, "色の書き方の間違い"}, {dim, "明るさの差が足りないスキン"}}) {
                const int before = settings->skinButtonCount();
                settings->importSkinFile(file, false, false);
                check(settings->skinNoteWarns() && settings->skinNote().startsWith(ja("読み込めませんでした")) && settings->skinButtonCount() == before, std::string(what) + "は断る", settings->skinNote().toStdString());
            }
            settings->importSkinFile(sameAsBuiltIn, false, false);
            check(skinIndexOf(juce::String::fromUTF8("file:ダーク（読み込み）")) >= builtInSkinCount(), "組み込みと同じ名前には「（読み込み）」を付ける");
            // 並び。枠の中に収まって重ならない
            juce::String outside;
            const auto areaOf = [&](juce::Component& c) { return settings->getLocalArea(&c, c.getLocalBounds()); };   // 小窓の中の位置（最終チェック 1 回目の G2）
            for (int i = 0; i < settings->skinButtonCount(); ++i)
                if (!settings->panelBounds().contains(areaOf(settings->skinButton(i))))
                    outside << areaOf(settings->skinButton(i)).toString() << " ";
            check(outside.isEmpty() && settings->closeQuitsButton().getY() > areaOf(settings->importSkinButton()).getBottom(), "読み込んだスキンが増えても枠の中に並ぶ", outside.toStdString());
            const auto snapshot = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            check(snapshot.isValid(), "読み込んだスキンで描ける");
            // 外す
            settings->chooseSkin(skinIndexOf(juce::String::fromUTF8("file:ミント")));
            settings->removeSkinNow(skinIndexOf(juce::String::fromUTF8("file:ミント")));
            check(!isImportedSkin(skinIndexOf(juce::String::fromUTF8("file:ミント"))) && model.skin() == skinIndexOf("default") && activeSkinIndex() == skinIndexOf("default"), "使っていたスキンを外すとデフォルトに戻る");
            check(settings->skinButtonCount() == builtInSkinCount() + static_cast<int>(importedSkins().size()), "ボタンも減る");
            settings->removeSkinNow(0);
            check(skinName(0) == juce::String::fromUTF8("デフォルト"), "組み込みのスキンは外せない");
        }
        // 窓へ落として入れる
        check(main.isInterestedInFileDrag(juce::StringArray{good.getFullPathName()}) && !main.isInterestedInFileDrag(juce::StringArray{"C:\\a.wav"}), "スキンのファイルは窓のどこへ落としても受け取る。音のファイルはトラックの行に任せる");
        main.filesDropped(juce::StringArray{good.getFullPathName()}, 10, 10);
        check(activeSkinIndex() == skinIndexOf(juce::String::fromUTF8("file:ミント")) && main.overlay() != nullptr, "落としたスキンに切り替えて知らせる");

        // 見本：デフォルトの全部の色と形
        const auto sample = parseSkin(skinToJson(ja("サンプル"), "default", juce::String(), defaultPalette(), defaultStyle()), "x");
        bool same = sample.ok && sample.unknown.isEmpty();
        for (const auto& c : skinColourNames())
            same = same && sample.skin.palette.*(c.member) == defaultPalette().*(c.member);
        for (const auto& f : skinFlagNames())
            same = same && sample.skin.style.*(f.member) == defaultStyle().*(f.member);
        check(same, "見本のファイルを読むとデフォルトと同じになる");

        importedSkins().clear();
        applySkin(skinIndexOf("classic"));
        folder.deleteRecursively();
    }

    std::puts("設定をバックアップ・読み込む（仕様書 2.70）");
    {
        RecordingModel model;
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto menu = main.saveBar().menuForTest();
        juce::StringArray items;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            items.add(it.getItem().text);
        check(items.indexOf(ja("設定をバックアップ…")) > items.indexOf(ja("削除…")) && items.indexOf(ja("設定を読み込む…")) == items.indexOf(ja("設定をバックアップ…")) + 1, "「削除…」の下に「設定をバックアップ…」「設定を読み込む…」", items.joinIntoString("|").toStdString());
        check(!items.contains(ja("エクスポート")) && !items.contains(ja("インポート")), "エクスポートとインポートの言葉は使わない");
    }
}

// v0.33 の 2.73（ヘッドホンに Windows の再生デバイス）・2.74（内蔵 EQ と内蔵リミッターの一言）・2.77（ヘッドホンの出力に「なし」）
void testV033Phones()
{
    std::puts("内蔵 EQ と内蔵リミッターの一言は 2.98 でやめた");
    {
        // 一言と「現在音は出ていません」は描かない。音が来ていない形でも全部のスキンで描ける
        DemoModel model(false);
        MainComponent main(model);
        main.setSize(1400, 734);
        main.refreshNow(0.0f);
        for (int i = 0; i < skinCount(); ++i) {
            applySkin(i);
            main.repaint();
            check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), (skinName(i) + ja(" で音が来ていない形を描ける")).toStdString());
        }
        applySkin(skinIndexOf("default"));
    }

    std::puts("ヘッドホンの出力の「なし」と Windows の再生デバイス（仕様書 2.73・2.77）");
    {
        DemoModel model(false);
        MainComponent main(model);
        main.setSize(1400, 734);
        main.refreshNow(0.0f);
        auto& box = main.monitor().output();
        juce::StringArray texts;
        int headerAt = -1;
        juce::String header;
        const auto menu = box.customMenu();
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
            const auto& item = it.getItem();
            if (item.isSectionHeader) {
                headerAt = texts.size();
                header = item.text;
            } else if (!item.isSeparator) {
                texts.add(item.text);
            }
        }
        // 並ぶのは「なし」と ASIO の出力の組だけ。Windows の再生デバイスはやめた（仕様書 2.80）
        check(texts.size() == 3 && texts[0] == ja("なし") && texts[1] == "OUT 1/2" && texts[2] == "PH 3/4", "いちばん上に「なし」、その下に ASIO の出力の組だけ", texts.joinIntoString(" / ").toStdString());
        check(headerAt < 0, "見出しは出さない", std::to_string(headerAt) + " " + header.toStdString());
        box.onCustomChoice(1);
        main.refreshNow(0.0f);
        check(model.phonesNone() && box.text() == ja("なし") && !box.warn(), "「なし」を選ぶと欄に「なし」と出る", box.text().toStdString());
        box.onCustomChoice(3);
        main.refreshNow(0.0f);
        check(!model.phonesNone() && box.text() == "PH 3/4" && !box.warn(), "ASIO の組を選べる", box.text().toStdString());
        // 「なし」でも測れる。PC の音を Windows から直接聞く形になり、Windows の再生先へ流して測る（仕様書 2.129。前は「なし」では押せなかった）。
        // 測定は設定の基本設定にある（仕様書 2.95）
        box.onCustomChoice(1);
        main.showSettings();
        auto* settings = dynamic_cast<SettingsPanel*>(main.overlay());
        check(settings != nullptr && settings->measureControl().measureButton().isEnabled(), "「なし」の間も「測定する」を押せる（2.129）",
              settings != nullptr ? settings->measureControl().note().toStdString() : std::string("no settings"));
        model.direct = true;
        if (settings != nullptr) {
            settings->refreshNow();
            check(settings->measureControl().measureButton().isEnabled(), "デスクトップ音声を直接なら「なし」でも測れる");
        }
        model.direct = false;
        box.onCustomChoice(2);
        if (settings != nullptr) {
            settings->refreshNow();
            check(settings->measureControl().measureButton().isEnabled(), "出力を選び直すと押せる");
        }
        (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
    }
    {
        DemoModel model(false);
        model.wasapiDemo = true;
        MainComponent main(model);
        main.setSize(1400, 734);
        main.refreshNow(0.0f);
        int items = 0;
        juce::String first;
        bool anyHeader = false;
        const auto menu = main.monitor().output().customMenu();
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
            if (it.getItem().isSectionHeader)
                anyHeader = true;
            else if (!it.getItem().isSeparator && items++ == 0)
                first = it.getItem().text;
        }
        check(first == ja("なし") && items == 1 && !anyHeader, "WASAPI のときは「なし」だけ（仕様書 2.80）", first.toStdString());
        check(model.phonesNone(), "WASAPI はいつも「なし」の扱い");
    }
}


// PC の音と配信の音を縦の列にする（仕様書 2.98・2026-11-15 ゆるいこ）
void testV035Columns()
{
    std::puts("PC の音と配信の音の縦のトラック（仕様書 2.98）");
    DemoModel model(false);
    MainComponent main(model);
    main.refreshNow(0.0f);
    auto& m = main.master();
    auto& mon = main.monitor();
    auto& voice = main.voiceStrip(0);
    auto& p = model.params();
    check(m.getWidth() == kStripWidth * 2 + 8 && m.getRight() == mon.getX() - 8, "声のトラックと同じ幅 128 の 2 本を間 8 で並べて、モニターの左に置く", std::to_string(m.getWidth()));
    check(m.okeSlots().getRight() <= m.masterSlots().getX() && m.okeSlots().getWidth() == m.masterSlots().getWidth() && m.okeSlots().getWidth() == kStripWidth - kStripPad * 2,
          "左が PC の音・右が配信の音で、VST の欄はトラックの幅いっぱい");
    check(m.eq().getY() == m.limiter().getY() && m.eq().getY() >= m.okeSlots().getBottom() && m.limiter().getY() >= m.masterSlots().getBottom() && m.eq().getWidth() == 27,
          "内蔵 EQ と内蔵リミッターは VST の欄の下で同じ高さ（ボタンは 27）", std::to_string(m.eq().getY()) + " / " + std::to_string(m.limiter().getY()));
    check(m.okeSlots().getY() == m.masterSlots().getY() && m.endpoint().getY() > m.okeSlots().getBottom(),
          "PC の音の VST の欄は再生先のすぐ下から・配信の音の「＋ VST」は名前のすぐ下から（仕様書 2.100）", std::to_string(m.masterSlots().getY()));
    check(m.okeFader().getY() == voice.fader().getY() && m.masterFader().getY() == voice.fader().getY() && m.okeMute().getY() == voice.mute().getY() && m.masterMute().getY() == voice.mute().getY(),
          "フェーダーとミュートは声のトラックと同じ高さ", std::to_string(m.okeFader().getY()) + " / " + std::to_string(voice.fader().getY()));
    check(m.mode().getWidth() == kStripWidth - kStripPad * 2 && m.endpoint().isVisible() && m.endpoint().getY() > m.mode().getBottom(), "流し方と再生先はトラックの幅いっぱいで上下に並ぶ");
    check(m.okeFold().isVisible() && m.masterFold().isVisible() && m.okeFold().getRight() == m.okeSlots().getRight() && m.masterFold().getRight() == m.masterSlots().getRight(),
          "どちらにも声のトラックと同じ畳むボタン");

    // 配信の音のミュート（仕様書 2.98）
    auto& mute = m.masterMute();
    check(mute.isVisible() && !p.masterMute.load(), "配信の音の下はミュートで、最初は OFF");
    click(mute, mute.getLocalBounds().getCentre());
    check(p.masterMute.load(), "押すと配信の音をミュートする");
    main.refreshNow(0.0f);
    (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
    const auto tag = main.infoBar().masterTagForTest();
    check(!tag.isEmpty() && tag.getRight() == static_cast<float>(main.infoBar().getWidth()), "セーブデータの段の右端に「配信の音をミュート中」", tag.toString().toStdString());
    model.setBreak(true);
    model.setBreak(false);
    check(p.masterMute.load(), "休憩を押して戻しても配信の音のミュートは変わらない");
    click(mute, mute.getLocalBounds().getCentre());
    main.refreshNow(0.0f);
    (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
    check(!p.masterMute.load() && main.infoBar().masterTagForTest().isEmpty(), "もう一度押すと戻って札も消える");

    // 畳む（仕様書 2.98）。細くなって右に寄り、窓が狭くなる
    const int before = main.getWidth();
    const int monitorRight = mon.getRight();
    click(m.okeFold(), {9, 9});
    check(model.isFolded(kOkeFoldId) && m.okeFolded() && m.currentWidth() == kFoldedWidth + 8 + kStripWidth && m.getWidth() == m.currentWidth(), "PC の音を畳むと幅 40 になる", std::to_string(m.getWidth()));
    check(main.getWidth() == before - (kStripWidth - kFoldedWidth) && m.getRight() == mon.getX() - 8 && mon.getRight() == monitorRight - (kStripWidth - kFoldedWidth), "右に寄せたまま窓が 88 狭くなる", std::to_string(main.getWidth()));
    check(!m.okeSlots().isVisible() && !m.mode().isVisible() && !m.eq().isVisible() && m.okeMute().isVisible() && m.okeMute().getWidth() < 50 && m.okeSwatch().isVisible(),
          "畳むと ■ と音量バーと小さなミュートだけになる");
    click(m.okeMute(), m.okeMute().getLocalBounds().getCentre());
    check(p.okeMute.load(), "畳んだまま小さなミュートを押せる");
    click(m.okeMute(), m.okeMute().getLocalBounds().getCentre());
    click(m.masterFold(), {9, 9});
    check(model.isFolded(kMasterFoldId) && m.getWidth() == kFoldedWidth * 2 + 8 && main.getWidth() == before - (kStripWidth - kFoldedWidth) * 2 && !m.masterSlots().isVisible() && !m.masterLock().isVisible() && m.masterMute().getWidth() < 50,
          "2 つとも畳める", std::to_string(m.getWidth()));
    for (int i = 0; i < skinCount(); ++i) {
        applySkin(i);
        main.repaint();
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), (skinName(i) + ja(" で畳んだ形を描ける")).toStdString());
    }
    applySkin(skinIndexOf("default"));
    click(m.okeFold(), {9, 9});
    click(m.masterFold(), {9, 9});
    check(!model.isFolded(kOkeFoldId) && !model.isFolded(kMasterFoldId) && main.getWidth() == before && m.okeSlots().isVisible() && m.masterLock().isVisible(), "戻すと元の幅と並び");

    // デスクトップ音声を直接のとき
    model.setOkeDirect(true);
    main.refreshNow(0.0f);
    check(m.mode().text() == ja("デスクトップ音声") && m.apps().isVisible() && !m.endpoint().isVisible() && m.apps().getY() == m.endpoint().getY(), "直接のときは欄に「デスクトップ音声」で、下に「音を入れるアプリを選択」");
    model.setOkeDirect(false);
    main.refreshNow(0.0f);

    // モニター（仕様書 2.98）
    check(mon.swatch().isVisible() && mon.swatch().getBottom() <= mon.output().getY(), "モニターの名前の前に ■");
    check(mon.output().getY() < mon.phones().getY() && mon.phones().getBottom() < mon.rowsView().getY(), "名前の下に出力、その下にヘッドホン全体、その下にモニターの行");
    check(mon.extraOutput().getY() > mon.recorder().getBottom() && mon.extraOutput().getHeight() == 46, "OBS 以外の出力は録音機の下で高さ 46");
    mon.swatch().choose(6);
    check(model.trackColour(kMonitorColourId) == 6 && model.trackColour(kMasterColourId) != 6, "モニターの色はほかのトラックと別に残る");
    model.colours[static_cast<size_t>(kMonitorColourId)] = -1;
    main.refreshNow(0.0f);

    // 5 つのスキンで全部の形を描ける
    for (int i = 0; i < skinCount(); ++i) {
        applySkin(i);
        main.repaint();
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), (skinName(i) + ja(" で描ける")).toStdString());
    }
    applySkin(skinIndexOf("default"));
}

void testLanguage2145()
{
    std::puts("画面の言語（仕様書 2.145）");
    namespace L = unleashing::lang;
    check(L::isJa() && ja("配信の音") == juce::String::fromUTF8("配信の音"), "試験の前提：日本語のときは日本語の字のまま");
    int rows = 0, empty = 0;
    for (const auto& e : L::kTable) {
        if (*e.ja == 0)
            continue;
        ++rows;
        if (*e.en == 0 || *e.ko == 0)
            ++empty;
    }
    check(rows > 900 && empty == 0, "言語の表に英語と韓国語が全部ある", std::to_string(rows) + " 行・空き " + std::to_string(empty));

    // 英語の字・保存する名前・並びの幅
    L::setCurrent(L::Lang::En);
    check(ja("ミュート") == "Mute" && ja("設定") == "Settings", "英語のときは表の字になる", ja("ミュート").toStdString() + " / " + ja("設定").toStdString());
    const auto wasapiKey = juce::String::fromUTF8("USB マイクの接続（WASAPI）");
    check(tr(wasapiKey) != wasapiKey && tr(wasapiKey).contains("WASAPI"), "保存する名前は画面に出すときに訳す", tr(wasapiKey).toStdString());
    {
        const auto f = uiFont(12.0f);
        check(std::abs(textWidth(ja("ミュート"), f) - rawTextWidth(juce::String::fromUTF8("ミュート"), f)) < 0.01f, "並びは日本語の字の幅で決める");
        juce::Image img(juce::Image::ARGB, 600, 60, true);
        juce::Graphics g(img);
        g.setFont(f);
        // 表の訳で試す。英数字だけで表にない字（VST の名前など）は日本語と同じ描き方で縮めない
        const juce::String text = ja("この言語で表示します。次の起動から切り替わります");
        const float w = rawTextWidth(text, f);
        fitStats() = {};
        fitText(g, text, juce::Rectangle<float>(0.0f, 0.0f, w + 2.0f, 20.0f), juce::Justification::centredLeft, false);
        check(fitStats().shrunk == 0, "枠に入る字は縮めない");
        fitStats() = {};
        fitText(g, text, juce::Rectangle<float>(0.0f, 0.0f, w * 0.9f, 20.0f), juce::Justification::centredLeft, false);
        check(fitStats().shrunk == 1 && fitStats().overflow == 0 && fitStats().minScale > 0.88f && fitStats().minScale < 0.92f, "入らない字は 1 行のまま 90 % に縮める",
              std::to_string(fitStats().minScale));
        check(g.getCurrentFont().getHeight() == f.getHeight(), "描いた後は字の大きさを戻す");
        fitStats() = {};
        fitText(g, text, juce::Rectangle<float>(0.0f, 0.0f, w * 0.5f, 20.0f), juce::Justification::centredLeft, false);
        check(fitStats().overflow == 1, "80 % でも入らない字は数える");
        fitStats() = {};
        fitText(g, "Stream De-Esser Pro Max", juce::Rectangle<float>(0.0f, 0.0f, 40.0f, 20.0f), juce::Justification::centredLeft, true);
        check(fitStats().shrunk == 0, "英数字だけで表にない字（VST の名前など）は縮めない");
        fitStats() = {};
        fitFittedText(g, text + " " + text, juce::Rectangle<int>(0, 0, juce::roundToInt(w * 0.95f), 40), juce::Justification::topLeft, 2, 1.0f);
        check(fitStats().overflow == 0, "2 行の欄は 2 行に入れる");
    }

    // 英語と韓国語で主な画面を描いて、80 % でも入らない字が 0
    for (const auto l : {L::Lang::En, L::Lang::Ko}) {
        L::setCurrent(l);
        const std::string name = l == L::Lang::En ? "英語" : "韓国語";
        fitStats() = {};
        RecordingModel model;
        MainComponent main(model);
        for (const int kind : {SlotSend, SlotInput, SlotPad, SlotJukebox, SlotApp})
            main.addSlot(kind);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        main.showSettings();
        if (auto* s = dynamic_cast<SettingsPanel*>(main.overlay())) {
            for (int t = 0; t < SettingsPanel::kTabCount; ++t) {
                s->showTab(t);
                main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            }
        }
        check(fitStats().overflow == 0, name + "：主な画面と設定の 5 つのタブに 80 % でも入らない字がない",
              std::to_string(fitStats().overflow) + " " + fitStats().worst.toStdString());
        std::printf("    %s：縮めた字 %d 回・一番小さい %.0f %%・訳をつないだ字で入らなかった %d（%s）\n", name.c_str(), fitStats().shrunk, fitStats().minScale * 100.0f,
                    fitStats().otherOverflow, fitStats().worstOther.toRawUTF8());
    }

    // 設定の言語の行（英語の画面）
    L::setCurrent(L::Lang::En);
    {
        RecordingModel model;
        MainComponent main(model);
        main.showSettings();
        auto* s = dynamic_cast<SettingsPanel*>(main.overlay());
        check(s != nullptr, "設定が開く");
        if (s != nullptr) {
            s->showTab(0);
            auto& jaB = s->languageButton(0);
            auto& enB = s->languageButton(1);
            auto& koB = s->languageButton(2);
            check(jaB.isVisible() && jaB.text() == juce::String::fromUTF8("日本語") && enB.text() == "English" && koB.text() == juce::String::fromUTF8("한국어"),
                  "基本設定に言語の 3 つのボタン。それぞれの言語の字");
            check(enB.accent() && !jaB.accent() && !koB.accent() && s->languageNote().isEmpty(), "今の言語のボタンが点く");
            check(jaB.getY() == enB.getY() && enB.getY() == koB.getY() && jaB.getBottom() < s->translucentOffButton().getY(), "1 行に並び、ほかの行より上");
            click(jaB, jaB.getLocalBounds().getCentre());
            check(model.languageChoice() == 0 && jaB.accent() && s->languageNote() == juce::String::fromUTF8("再起動で切り替わります"), "日本語を選ぶと、日本語で「再起動で切り替わります」");
            check(L::current() == L::Lang::En, "今の画面の言語は次の起動まで変わらない");
            click(enB, enB.getLocalBounds().getCentre());
            check(model.languageChoice() == 1 && s->languageNote().isEmpty(), "今の言語に戻すと一言が消える");
            s->showTab(1);
            check(!jaB.isVisible(), "ほかのタブでは出さない");
        }
    }
    L::setCurrent(L::Lang::Ja);
    {
        RecordingModel model;
        MainComponent main(model);
        main.showSettings();
        if (auto* s = dynamic_cast<SettingsPanel*>(main.overlay())) {
            s->showTab(0);
            check(s->languageButton(0).accent() && s->translucentOffButton().getY() - s->languageButton(0).getY() >= 40, "日本語の画面でも言語の行が一番上にある");
        }
    }
    // 画面を描く重さ（日本語と英語と韓国語）。英語と韓国語は字ごとに幅を測る分だけ重くなる。記録のために出す
    for (const auto l : {L::Lang::Ja, L::Lang::En, L::Lang::Ko}) {
        L::setCurrent(l);
        RecordingModel model;
        MainComponent main(model);
        for (const int kind : {SlotSend, SlotPad, SlotJukebox})
            main.addSlot(kind);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 20; ++i)
            main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const double ms = (juce::Time::getMillisecondCounterHiRes() - t0) / 20.0;
        std::printf("    画面全体を描く重さ（%s）：%.2f ms\n", l == L::Lang::Ja ? "日本語" : l == L::Lang::En ? "英語" : "韓国語", ms);
    }
    L::setCurrent(L::Lang::Ja);
    check(L::isJa(), "試験の後は日本語に戻す");
}

// 「音を入れるアプリを選択」の一覧が、押している間に増える（仕様書 2.146 の 9）
class AppsChangingModel final : public DemoModel {
public:
    AppsChangingModel() : DemoModel(false) {}
    bool insertBefore = false;
    std::vector<PcAppView> pcApps() override
    {
        auto v = DemoModel::pcApps();
        if (insertBefore) {
            PcAppView extra;
            extra.key = "aaa-new.exe";
            extra.name = "AAA New App";
            extra.running = true;
            v.insert(v.begin(), extra);
        }
        return v;
    }
};

void testIds2146()
{
    std::puts("安定した ID なしの参照（仕様書 2.146）");
    namespace L = unleashing::lang;

    // 1 読み込んだスキンの ID は画面の言語で変わらない
    {
        const auto jaJson = juce::String::fromUTF8("{\"name\":\"ダーク\",\"base\":\"dark\"}");
        const auto enJson = juce::String("{\"name\":\"Dark\",\"base\":\"dark\"}");
        L::setCurrent(L::Lang::Ja);
        const auto a = parseSkin(jaJson, "x").skin.id;
        const auto c = parseSkin(enJson, "x").skin.id;
        L::setCurrent(L::Lang::En);
        const auto b = parseSkin(jaJson, "x").skin.id;
        const auto d = parseSkin(enJson, "x").skin.id;
        L::setCurrent(L::Lang::Ja);
        check(a == b, "1 読み込んだスキン「ダーク」の ID は日本語と英語で同じ", (a + " / " + b).toStdString());
        check(c == d, "1 読み込んだスキン「Dark」の ID は日本語と英語で同じ", (c + " / " + d).toStdString());
    }

    L::setCurrent(L::Lang::En);
    // 2 コード付きの VST の調べの失敗を訳す
    {
        const auto s = juce::String::fromUTF8("調べている最中に落ちました（C0000005）");
        check(!tr(s).containsAnyOf(juce::String::fromUTF8("調べ落")), "2 コード付きの失敗の理由も英語になる", tr(s).toStdString());
    }
    // 3 音量の説明文に日本語が残らない
    {
        RecordingModel model;
        MainComponent main(model);
        const auto tip = main.voiceStrip(0).fader().getTooltip();
        check(!tip.containsAnyOf(juce::String::fromUTF8("戻にます")), "3 音量の説明文に日本語が残らない", tip.toStdString());
    }
    // 4 読めないスキンの知らせに日本語が残らない
    {
        const auto r = parseSkin("{\"name\":\"Low\",\"base\":\"default\",\"colors\":{\"text\":\"#FFFFFF\",\"top\":\"#FFFFFF\"}}", "x");
        check(!r.ok && r.error.isNotEmpty(), "4 試験の前提：明るさの差が足りないスキンは断る", r.error.toStdString());
        check(!r.error.containsAnyOf(juce::String::fromUTF8("文字とトラック箱ウィンドウ")), "4 断る知らせの組の名前も英語になる", r.error.toStdString());
    }
    // 5 場所の区切りが文の # とぶつからない
    {
        const auto source = juce::String::fromUTF8("。#RRGGBB か #AARRGGBB で書きます）");
        check(L::sourceOf(ja("。#RRGGBB か #AARRGGBB で書きます）")) == source, "5 # を含む文の元の日本語を取り違えない",
              L::sourceOf(ja("。#RRGGBB か #AARRGGBB で書きます）")).toStdString());
    }
    // 6 人が付けた名前は字そのものの幅で測る（センドの元のボタン）
    {
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotInput);
        main.addSlot(SlotSend);
        int input = -1, send = -1;
        for (const auto& s : model.sends()) {
            if (s.kind == SlotInput)
                input = s.index;
            if (s.kind == SlotSend && send < 0)
                send = s.index;
        }
        check(input >= 0 && send >= 0 && L::sourceOf("Singing").isNotEmpty(), "6 試験の前提：別の入力とセンドがあり、「Singing」は表の訳（歌枠）と同じ字");
        if (input >= 0 && send >= 0) {
            model.renameSend(input, "Singing");
            for (int i = 0; i < 4; ++i)
                main.refreshNow(0.0f);
            auto& strip = main.sendStrip(send);
            int chip = -1;
            for (int i = 0; i < strip.sourceCount(); ++i)
                if (strip.sourceButton(i).text() == "Singing")
                    chip = i;
            check(chip >= 0, "6 試験の前提：センドの元に「Singing」のボタン");
            if (chip >= 0) {
                fitStats() = {};
                strip.sourceButton(chip).createComponentSnapshot(strip.sourceButton(chip).getLocalBounds(), true, 1.0f);
                check(fitStats().shrunk == 0, "6 名前「Singing」のボタンは字の幅で作り、字を縮めない", std::to_string(fitStats().shrunk) + " " + std::to_string(fitStats().minScale));
            }
        }
    }
    L::setCurrent(L::Lang::Ja);

    // 7 「PC の音」の流し方の欄に今の印が付く
    {
        RecordingModel model;
        MainComponent main(model);
        model.setOkeDirect(true);
        main.refreshNow(0.0f);
        auto& m = main.master();
        const auto list = m.mode().items();
        check(m.mode().tickedIndex(list) == 0, "7 流し方の一覧に、今の選び方（デスクトップ音声を直接）の印が付く",
              m.mode().text().toStdString() + " " + std::to_string(m.mode().tickedIndex(list)));
        model.setOkeDirect(false);
        main.refreshNow(0.0f);
        check(m.mode().tickedIndex(m.mode().items()) == 1, "7 別の再生先から取るにしたら、そちらに印が付く");
    }

    // 8 セーブデータの名前は大文字と小文字を区別せずに比べる（Windows のファイル名と同じ）
    {
        RecordingModel model;
        model.saveInfo.names = {"Main"};
        model.saveInfo.current = "main";   // 「main」で保存したら、ファイルは前からある「Main.xml」のまま
        MainComponent main(model);
        const auto menu = main.saveBar().menuForTest();
        bool ticked = false;
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            if (it.getItem().text == "Main")
                ticked = it.getItem().isTicked;
        check(ticked, "8 開いているセーブデータに印が付く（大文字と小文字だけ違う名前）");
    }

    // 17 トラックの名前は、ほかのトラックと同じにできない（サイドチェインの元やキーの一覧で見分けられなくなる）
    {
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotSend);
        main.addSlot(SlotSend);
        main.refreshNow(0.0f);
        std::vector<SendInfo> sends;
        for (const auto& s : model.sends())
            sends.push_back(s);
        check(sends.size() >= 2, "17 試験の前提：トラックが 2 つ以上");
        if (sends.size() >= 2) {
            const auto first = sends[0];
            const auto second = sends[1];
            main.showSendRename(second.index);
            auto* n = dynamic_cast<SaveNamePanel*>(main.overlay());
            check(n != nullptr, "17 試験の前提：名前を変える窓");
            if (n != nullptr) {
                n->setNameForTest(first.name);
                juce::String now;
                for (const auto& s : model.sends())
                    if (s.index == second.index)
                        now = s.name;
                check(now == second.name && n->message().isNotEmpty(), "17 ほかのトラックと同じ名前には変えない", (now + " / " + n->message()).toStdString());
                n->setNameForTest(second.name);   // 自分の今の名前のまま
                juce::MessageManager::getInstance()->runDispatchLoopUntil(160);
                check(main.overlay() == nullptr, "17 自分の今の名前のままなら受けて窓を閉じる");
            }
        }
    }

    // 9 アプリの選ぶ小窓：押している間に一覧が増えても、押したアプリを選ぶ
    {
        AppsChangingModel model;
        MainComponent main(model);
        main.addSlot(SlotApp);
        main.refreshNow(0.0f);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotApp)
                slot = s.index;
        main.showAppPicker(slot);
        auto* picker = main.appPickerPanel();
        juce::Component* list = nullptr;
        if (picker != nullptr)
            for (auto* c : picker->getChildren())
                if (auto* vp = dynamic_cast<juce::Viewport*>(c))
                    list = vp->getViewedComponent();
        int chrome = -1;
        if (picker != nullptr)
            for (size_t i = 0; i < picker->items().size(); ++i)
                if (picker->items()[i].key == "chrome.exe")
                    chrome = static_cast<int>(i);
        check(picker != nullptr && list != nullptr && chrome >= 0, "9 試験の前提：小窓と一覧と Chrome の行");
        if (picker != nullptr && list != nullptr && chrome >= 0) {
            const int rowH = list->getHeight() / static_cast<int>(picker->items().size() + 1);
            const juce::Point<int> at(20, (chrome + 1) * rowH + rowH / 2);
            list->mouseDown(event(*list, at, at));
            model.insertBefore = true;   // 押している間に上へ 1 行増える
            picker->refreshForTest();
            list->mouseUp(event(*list, at, at));
            check(picker->chosenKey() == "chrome.exe", "9 押している間に行が増えても、押した Chrome を選ぶ", picker->chosenKey().toStdString());
        }
    }
    check(L::isJa(), "試験の後は日本語に戻す");
}

// --- 落ちたときの記録（最終チェック 1 回目の T2）--------------------------------------------------
// 落ちたら、試験の一時の置き場に test_ui-crash.dmp（ミニダンプ）を書き、落ちたスレッドの呼び出しの並びを標準エラーに出す。
// 落ちたスレッドはスタックが残り少ないので、書くのは新しく作ったスレッドで行う。Windows の設定は変えない

namespace crashreport {

DWORD g_mainThread = 0;
wchar_t g_dumpPath[MAX_PATH] = {};
EXCEPTION_POINTERS* g_ex = nullptr;
DWORD g_thread = 0;

std::string moduleOf(DWORD64 address)
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(address), &module))
        return "?";
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    const char* name = std::strrchr(path, '\\');
    char text[300];
    std::snprintf(text, sizeof text, "%s+0x%llx", name != nullptr ? name + 1 : path, static_cast<unsigned long long>(address - reinterpret_cast<DWORD64>(module)));
    return text;
}

DWORD WINAPI writer(void*)
{
    const HANDLE process = GetCurrentProcess();
    HANDLE file = CreateFileW(g_dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{g_thread, g_ex, FALSE};
        MiniDumpWriteDump(process, GetCurrentProcessId(), file, static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory), &info, nullptr, nullptr);
        CloseHandle(file);
    }
    const auto code = g_ex->ExceptionRecord->ExceptionCode;
    CONTEXT ctx = *g_ex->ContextRecord;
    // 落ちたスレッドのスタックの範囲。Rsp を含む予約の初めから終わりまで
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(reinterpret_cast<void*>(ctx.Rsp), &mbi, sizeof mbi);
    auto* base = static_cast<unsigned char*>(mbi.AllocationBase);
    unsigned char* end = base;
    for (MEMORY_BASIC_INFORMATION r{}; VirtualQuery(end, &r, sizeof r) == sizeof r && r.AllocationBase == mbi.AllocationBase;)
        end = static_cast<unsigned char*>(r.BaseAddress) + r.RegionSize;
    std::fprintf(stderr, "CRASH code 0x%08lX thread %lu %s stack reserve %llu KB used %llu KB at %s\n", static_cast<unsigned long>(code), static_cast<unsigned long>(g_thread),
                 g_thread == g_mainThread ? "(main)" : "(other)", static_cast<unsigned long long>((end - base) / 1024),
                 static_cast<unsigned long long>((end - reinterpret_cast<unsigned char*>(ctx.Rsp)) / 1024), moduleOf(ctx.Rip).c_str());
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(process, nullptr, TRUE);
    HANDLE thread = OpenThread(THREAD_ALL_ACCESS, FALSE, g_thread);
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    // 深い繰り返しでも全部は出さない。最初の 80 と最後の 40、同じ所の続きはまとめる
    std::vector<std::string> lines;
    for (int i = 0; i < 100000 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); ++i) {
        if (frame.AddrPC.Offset == 0)
            break;
        char buffer[sizeof(SYMBOL_INFO) + 256] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD64 displacement = 0;
        std::string line = moduleOf(frame.AddrPC.Offset);
        if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol))
            line += std::string(" ") + symbol->Name;
        lines.push_back(line);
    }
    std::fprintf(stderr, "frames %zu\n", lines.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i >= 80 && i + 40 < lines.size()) {
            if (i == 80)
                std::fprintf(stderr, "  ...\n");
            continue;
        }
        std::fprintf(stderr, "  %zu %s\n", i, lines[i].c_str());
    }
    std::fflush(stderr);
    if (thread != nullptr)
        CloseHandle(thread);
    return 0;
}

LONG WINAPI filter(EXCEPTION_POINTERS* ex)
{
    g_ex = ex;
    g_thread = GetCurrentThreadId();
    if (HANDLE t = CreateThread(nullptr, 1 << 20, writer, nullptr, 0, nullptr)) {
        WaitForSingleObject(t, 120000);
        CloseHandle(t);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void install()
{
    g_mainThread = GetCurrentThreadId();
    const auto dump = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test_ui-crash.dmp");
    dump.deleteFile();
    wcsncpy_s(g_dumpPath, dump.getFullPathName().toWideCharPointer(), _TRUNCATE);
    ULONG guarantee = 64 * 1024;   // 落ちたスレッドが記録の係を作れるだけのスタックを残す
    SetThreadStackGuarantee(&guarantee);
    SetUnhandledExceptionFilter(filter);
}

} // namespace crashreport

// 閉じる頼みは、頼んだときに開いていた小窓だけを閉じる（最終チェック 1 回目の T1。ASan で見つけた）
static void testOverlayCloseOwn()
{
    std::puts("小窓の閉じる頼みは頼んだ小窓だけ（最終チェック 1 回目）");
    DemoModel model(false);
    MainComponent main(model);
    main.setSize(1400, MainComponent::kHeight);
    main.askBeforeQuit([] {});
    auto* choice = dynamic_cast<ChoicePanel*>(main.overlay());
    check(choice != nullptr && choice->onChoice != nullptr, "試験の前提：確かめの小窓が開く");
    if (choice == nullptr || !choice->onChoice)
        return;
    choice->onChoice(0);   // やめる：後で閉じる頼み
    main.showSettings();   // 同じ処理の中で別の小窓を開く
    auto* settings = main.overlay();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    check(settings != nullptr && main.overlay() == settings, "閉じる頼みの後に開いた小窓は閉じない");
    if (main.overlay() != nullptr) {
        main.overlay()->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    }
    check(main.overlay() == nullptr, "その小窓は Esc で閉じる");
}

// 読み取り専用のスキンも外せる。外せなかったら外したと言わない（最終チェック 1 回目の G3）
static void testSkinReadOnly()
{
    std::puts("読み取り専用のスキン（最終チェック 1 回目）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-skin-readonly");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto skins = folder.getChildFile("skins");
    importedSkins().clear();
    const auto source = folder.getChildFile(juce::String("ro") + kSkinExtension);
    source.replaceWithText(R"({"name":"ReadOnly","base":"default"})");
    source.setReadOnly(true);
    const auto imported = importSkinInto(skins, source, false);
    check(imported.error.isEmpty() && isImportedSkin(imported.index), "試験の前提：読み取り専用のスキンを読み込める", imported.error.toStdString());
    const auto installed = skins.getChildFile(importedSkinAt(imported.index) != nullptr ? importedSkinAt(imported.index)->fileName : juce::String());
    check(installed.existsAsFile() && installed.hasWriteAccess(), "写したスキンは読み取り専用にしない");
    installed.setReadOnly(true);   // ほかの道で読み取り専用になっても
    const bool removed = removeImportedSkin(skins, imported.index);
    check(removed && !installed.exists(), "読み取り専用のスキンも外せる");
    source.setReadOnly(false);
    importedSkins().clear();
    folder.deleteRecursively();
}

// 起動の片付けは本体の一時ファイルだけを消す（最終チェック 1 回目の D10）
static void testTempCleanup()
{
    std::puts("起動の片付けは本体の一時ファイルだけ（最終チェック 1 回目）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-temp-cleanup");
    folder.deleteRecursively();
    folder.createDirectory();
    for (const auto* name : {"settings.xml.tmp", "session.backup.xml.tmp", "settings_temp1a2b3c.xml", "catalog.tmp.xml", ".running_temp12.flag", "song_temp.wav", "other.tmp", "report_temp.docx"})
        folder.getChildFile(name).replaceWithText("x");
    removeOldTempFiles(folder);
    const bool ownGone = !folder.getChildFile("settings.xml.tmp").exists() && !folder.getChildFile("session.backup.xml.tmp").exists()
        && !folder.getChildFile("settings_temp1a2b3c.xml").exists() && !folder.getChildFile("catalog.tmp.xml").exists() && !folder.getChildFile(".running_temp12.flag").exists();
    const bool othersKept = folder.getChildFile("song_temp.wav").exists() && folder.getChildFile("other.tmp").exists() && folder.getChildFile("report_temp.docx").exists();
    check(ownGone, "本体の一時ファイルは消す");
    check(othersKept, "ほかのファイル（song_temp.wav・other.tmp など）は消さない");
    folder.deleteRecursively();
}

// --- 壊したスキンを読ませる（最終チェック）-----------------------------
// test_ui --fuzz-skins <回数> <種>
// 見本のスキンパックと見本のスキンをでたらめに壊して、読む・取り込む・当てて描く・次の起動で読み直す、を回す。
// 落ちたときに何を読んでいたかが分かるように、回すたびに入力を last-input に写す

static std::uint32_t pngCrc(const std::uint8_t* p, size_t n)
{
    std::uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return c ^ 0xFFFFFFFFu;
}

static void putBigEndian(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);
    p[3] = static_cast<std::uint8_t>(v);
}

static void fuzzSkins(int rounds, unsigned seed, bool deep)
{
    std::printf("壊したスキンを読ませる（%d 回・種 %u%s）\n", rounds, seed, deep ? "" : "・深い重ねなし");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-fuzz-skins");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto skins = folder.getChildFile("skins");
    const auto work = folder.getChildFile("in");
    work.createDirectory();
    importedSkins().clear();
    applySkin(skinIndexOf("default"));
    std::mt19937 rng(seed);
    const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    const auto base = samplePackEntries();
    int jsonIndex = -1;
    std::vector<int> pngIndexes;
    for (int i = 0; i < static_cast<int>(base.size()); ++i) {
        if (base[static_cast<size_t>(i)].name == "skin.json")
            jsonIndex = i;
        else
            pngIndexes.push_back(i);
    }
    check(jsonIndex >= 0 && !pngIndexes.empty(), "試験の前提：見本のパックに skin.json と画像がある");
    if (jsonIndex < 0 || pngIndexes.empty())
        return;
    const auto& jsonData = base[static_cast<size_t>(jsonIndex)].data;
    const auto baseJson = juce::String::createStringFromData(jsonData.getData(), static_cast<int>(jsonData.getSize()));
    static const char* const numbers[] = {"-1", "0", "1e308", "-1e308", "999999999", "-999999999", "4294967296", "1e-320", "0.5", "-0", "65536", "2147483647"};
    const auto longText = juce::String::repeatedString(juce::String::fromUTF8("あ"), 5000);
    const juce::StringArray strings{"", "../../evil.png", "C:/Windows/win.ini", "\\\\?\\C:\\evil.png", "images/../../evil.png", "/evil.png", "images\\..\\..\\evil.png",
                                    "CON", "images/" + longText + ".png", longText, "#GGGGGG", "#FFFFFFFFFF", "cover", "tile", "stretch"};

    // JSON の数と文字の値の場所（# の後の色の字や名前の中の字は数にしない）
    const auto numberSpans = [](const juce::String& t) {
        std::vector<std::pair<int, int>> spans;
        for (int i = 0; i < t.length(); ++i) {
            const auto c = t[i];
            const bool starts = juce::CharacterFunctions::isDigit(c) || (c == '-' && i + 1 < t.length() && juce::CharacterFunctions::isDigit(t[i + 1]));
            const auto prev = i > 0 ? t[i - 1] : static_cast<juce::juce_wchar>(' ');
            if (!starts || juce::CharacterFunctions::isLetterOrDigit(prev) || prev == '#' || prev == '.' || prev == '-')
                continue;
            int end = i + 1;
            while (end < t.length() && (juce::CharacterFunctions::isDigit(t[end]) || t[end] == '.'))
                ++end;
            spans.emplace_back(i, end);
            i = end;
        }
        return spans;
    };
    const auto valueSpans = [](const juce::String& t) {
        std::vector<std::pair<int, int>> spans;
        for (int i = 0; i + 1 < t.length(); ++i) {
            if (t[i] != ':')
                continue;
            int q = i + 1;
            while (q < t.length() && t[q] == ' ')
                ++q;
            if (q >= t.length() || t[q] != '"')
                continue;
            const int close = t.indexOfChar(q + 1, '"');
            if (close > q)
                spans.emplace_back(q + 1, close);
        }
        return spans;
    };
    const auto mutateJson = [&](juce::String t, int kind) {
        switch (kind) {
        case 0: {   // 数を極端な値にする
            for (int n = pick(1, 6); n > 0; --n) {
                const auto spans = numberSpans(t);
                if (spans.empty())
                    break;
                const auto s = spans[static_cast<size_t>(pick(0, static_cast<int>(spans.size()) - 1))];
                t = t.replaceSection(s.first, s.second - s.first, numbers[pick(0, static_cast<int>(std::size(numbers)) - 1)]);
            }
            return t;
        }
        case 1: {   // 文字の値を変な字にする（場所の外・長すぎる名前・壊れた色）
            for (int n = pick(1, 3); n > 0; --n) {
                const auto spans = valueSpans(t);
                if (spans.empty())
                    break;
                const auto s = spans[static_cast<size_t>(pick(0, static_cast<int>(spans.size()) - 1))];
                t = t.replaceSection(s.first, s.second - s.first, strings[pick(0, strings.size() - 1)]);
            }
            return t;
        }
        case 2: {   // 字を数か所でたらめに替える
            static const char marks[] = "{}[]\",:0123456789-.eE abc\\";
            for (int n = pick(1, 5); n > 0 && t.isNotEmpty(); --n) {
                const int at = pick(0, t.length() - 1);
                t = t.replaceSection(at, 1, juce::String::charToString(static_cast<juce::juce_wchar>(marks[pick(0, static_cast<int>(sizeof marks) - 2)])));
            }
            return t;
        }
        case 3:   // 途中で切る
            return t.substring(0, pick(0, t.length()));
        case 4: {   // 配列を深く重ねる（1 MB に収まる深さまで）
            static const int depths[] = {64, 1000, 10000, 100000, 400000};
            const int d = depths[pick(0, static_cast<int>(std::size(depths)) - 1)];
            return "{\"format\":\"unleashing-skin\",\"version\":\"1.00\",\"name\":\"deep\",\"style\":{\"x\":" + juce::String::repeatedString("[", d) + juce::String::repeatedString("]", d) + "}}";
        }
        case 5: {   // 物を深く重ねる
            static const int depths[] = {64, 1000, 10000, 100000, 180000};
            const int d = depths[pick(0, static_cast<int>(std::size(depths)) - 1)];
            return "{\"format\":\"unleashing-skin\",\"name\":\"deep\",\"colors\":" + juce::String::repeatedString("{\"a\":", d) + "1" + juce::String::repeatedString("}", d) + "}";
        }
        case 6: {   // 画像の項目をとても多くする
            juce::String extra;
            for (int i = 0, n = pick(100, 4000); i < n; ++i)
                extra << "\"x" << i << "\": {\"file\": \"images/box.png\", \"slice\": [7, 7, 7, 7]},";
            return t.replace("\"images\": {", "\"images\": {" + extra);
        }
        default: {   // 9 分割の数をとても長い配列にする
            juce::String many;
            for (int i = 0, n = pick(5, 20000); i < n; ++i)
                many << (i ? "," : "") << numbers[pick(0, static_cast<int>(std::size(numbers)) - 1)];
            return t.replace("[7, 7, 7, 7]", "[" + many + "]");
        }
        }
    };
    const auto mutatePng = [&](std::vector<PackEntry>& entries) {
        auto& e = entries[static_cast<size_t>(pngIndexes[static_cast<size_t>(pick(0, static_cast<int>(pngIndexes.size()) - 1))])];
        auto* p = static_cast<std::uint8_t*>(e.data.getData());
        const int size = static_cast<int>(e.data.getSize());
        switch (pick(0, 3)) {
        case 0:   // 中のバイトを替える
            for (int n = pick(1, 20); n > 0 && size > 8; --n)
                p[pick(8, size - 1)] = static_cast<std::uint8_t>(pick(0, 255));
            break;
        case 1: {   // 頭の縦横を極端な値にして、CRC も合わせる（大きさで断る所を通す）
            static const std::uint32_t sizes[] = {0, 1, 20000, 65535, 0x7FFFFFFFu, 0xFFFFFFFFu};
            if (size >= 33) {
                putBigEndian(p + 16, sizes[pick(0, static_cast<int>(std::size(sizes)) - 1)]);
                putBigEndian(p + 20, sizes[pick(0, static_cast<int>(std::size(sizes)) - 1)]);
                putBigEndian(p + 29, pngCrc(p + 12, 17));
            }
            break;
        }
        case 2: {   // 画像でないでたらめなバイトにする
            juce::MemoryBlock junk(static_cast<size_t>(pick(0, 4096)));
            for (size_t i = 0; i < junk.getSize(); ++i)
                static_cast<std::uint8_t*>(junk.getData())[i] = static_cast<std::uint8_t>(pick(0, 255));
            e.data = junk;
            break;
        }
        default:   // 名前を場所の外や変な名前にする
            e.name = strings[pick(1, 7)];
            break;
        }
    };

    const auto now = [] { return juce::Time::getMillisecondCounterHiRes() / 1000.0; };
    if (deep) {
        // 深く重ねた形は、でたらめに引くのを待たずに深さを決めて必ず試す
        for (const int d : {1000, 10000, 100000, 400000}) {
            const auto arrays = "{\"format\":\"unleashing-skin\",\"name\":\"deep\",\"style\":{\"x\":" + juce::String::repeatedString("[", d) + juce::String::repeatedString("]", d) + "}}";
            std::printf("  配列を %d 重ねた skin.json（%d バイト）を読む\n", d, static_cast<int>(arrays.getNumBytesAsUTF8()));
            const double t = now();
            const auto r = parseSkin(arrays, "deep");
            std::printf("    読んだ：%s %.2f 秒\n", r.ok ? "読めた" : "断った", now() - t);
        }
    }
    int parsedOk = 0, refused = 0, imported = 0, slow = 0, outside = 0;
    double worstRead = 0.0, worstImport = 0.0, worstDraw = 0.0;
    juce::String worstKind;
    const auto packFile = work.getChildFile("fuzz" + juce::String(kSkinPackExtension));
    const auto skinFile = work.getChildFile("fuzz" + juce::String(kSkinExtension));
    for (int round = 1; round <= rounds; ++round) {
        auto entries = base;
        int jsonKind = pick(0, 9);   // 8 と 9 は JSON を壊さない（画像と zip だけ壊す）
        if (!deep && (jsonKind == 4 || jsonKind == 5))
            jsonKind = 0;
        juce::String json = jsonKind <= 7 ? mutateJson(baseJson, jsonKind) : baseJson;
        entries[static_cast<size_t>(jsonIndex)].data = textBytes(json);
        if (jsonKind >= 8 || pick(0, 2) == 0)
            mutatePng(entries);
        if (pick(0, 9) == 0)   // 小さな項目をとても多く足す
            for (int i = 0, n = pick(500, 3000); i < n; ++i)
                entries.push_back({"images/n" + juce::String(i) + ".png", textBytes("x")});
        writeZip(packFile, entries);
        if (pick(0, 9) == 0) {   // zip そのもののバイトを替える
            juce::MemoryBlock bytes;
            packFile.loadFileAsData(bytes);
            auto* b = static_cast<std::uint8_t*>(bytes.getData());
            for (int n = pick(1, 30); n > 0 && bytes.getSize() > 0; --n)
                b[pick(0, static_cast<int>(bytes.getSize()) - 1)] = static_cast<std::uint8_t>(pick(0, 255));
            packFile.replaceWithData(bytes.getData(), bytes.getSize());
        }
        skinFile.replaceWithText(json, false, false, nullptr);
        packFile.copyFileTo(folder.getChildFile("last-input" + juce::String(kSkinPackExtension)));
        skinFile.copyFileTo(folder.getChildFile("last-input" + juce::String(kSkinExtension)));
        const juce::String kind = "json " + juce::String(jsonKind) + "・round " + juce::String(round);

        for (const auto& source : {packFile, skinFile}) {
            double t = now();
            juce::StringArray skipped;
            const auto r = isSkinPackFile(source) ? parseSkinPack(source, skipped) : parseSkin(source.loadFileAsString(), "fuzz");
            const double read = now() - t;
            (r.ok ? parsedOk : refused) += 1;
            t = now();
            const auto result = importSkinInto(skins, source, true);
            const double took = now() - t;
            double draw = 0.0;
            if (result.error.isEmpty() && result.index >= 0) {
                ++imported;
                t = now();
                applySkin(result.index);
                {
                    RecordingModel model;
                    MainComponent main(model);
                    main.addSlot(SlotPad);
                    main.refreshNow(0.0f);
                    main.refreshNow(0.0f);
                    (void) main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
                    main.showSettings();
                    (void) main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
                }
                applySkin(skinIndexOf("default"));
                importedSkins().clear();
                loadImportedSkins(skins);   // 次の起動で読み直す
                draw = now() - t;
            }
            worstRead = juce::jmax(worstRead, read);
            worstImport = juce::jmax(worstImport, took);
            if (draw > worstDraw) {
                worstDraw = draw;
                worstKind = kind;
            }
            if (read > 2.0 || took > 2.0 || draw > 4.0) {
                ++slow;
                std::printf("  slow %s %s read %.2f import %.2f draw %.2f s\n", kind.toRawUTF8(), source.getFileName().toRawUTF8(), read, took, draw);
            }
            applySkin(skinIndexOf("default"));
            importedSkins().clear();
            skins.deleteRecursively();
        }
        // 取り込みは skins の中だけに書く
        for (const auto& f : {folder.getChildFile("evil.png"), folder.getParentDirectory().getChildFile("evil.png"), work.getChildFile("evil.png"), juce::File("C:\\evil.png")})
            if (f.exists())
                ++outside;
        if (round % 50 == 0)
            std::printf("  %d 回・読めた %d・断った %d・取り込んだ %d\n", round, parsedOk, refused, imported);
    }
    std::printf("  一番長い：読む %.2f 秒・取り込む %.2f 秒・当てて描いて読み直す %.2f 秒（%s）\n", worstRead, worstImport, worstDraw, worstKind.toRawUTF8());
    check(slow == 0, "壊したスキンでも固まらない（読む・取り込む 2 秒・描く 4 秒まで）", std::to_string(slow) + " 回");
    check(outside == 0, "取り込みは skins の外へ書かない", std::to_string(outside));
    check(parsedOk + refused == rounds * 2, "全部の回を最後まで回した", std::to_string(parsedOk + refused));
    folder.deleteRecursively();
}

// --- 最終チェック 1 回目の C の組（画面）--------------------------------------------------------

// 描き直しを頼まれた回数を数える控えの絵。窓に付けると、中の部品が頼んだ描き直しも全部ここへ届く（描きはしない）
struct RepaintCounter final : public juce::CachedComponentImage {
    int count = 0;
    void paint(juce::Graphics&) override {}
    bool invalidateAll() override
    {
        ++count;
        return true;
    }
    bool invalidate(const juce::Rectangle<int>&) override
    {
        ++count;
        return true;
    }
    void releaseResources() override {}
};

// 窓に数えを付けて work を流し、描き直しを頼まれた回数を返す。窓は見えている扱いにする（見えない部品の頼みは親へ届かない）
int repaintsDuring(juce::Component& window, const std::function<void()>& work)
{
    const bool wasVisible = window.isVisible();
    window.setVisible(true);
    auto* counter = new RepaintCounter();
    window.setCachedComponentImage(counter);   // 窓が持つ
    counter->count = 0;
    work();
    const int n = counter->count;
    window.setCachedComponentImage(nullptr);
    window.setVisible(wasVisible);
    return n;
}

// 直した後にだけある口を呼ぶ（直す前の版でも同じ試験が作れるように）
template <class P>
juce::String bodyTipOf(P& p)
{
    if constexpr (requires { p.bodyTip(); })
        return p.bodyTip();
    else
        return {};
}
template <class P>
juce::String noteTextOf(P& p)
{
    if constexpr (requires { p.noteText(); })
        return p.noteText();
    else
        return "(no note)";
}
template <class T>
constexpr bool hasLatencyField = requires(T v) { v.latencyMs; };
template <class T>
void setLatencyIfAny(T& v, double ms)
{
    if constexpr (hasLatencyField<T>)
        v.latencyMs = ms;
}

// 選ぶ欄の一覧を作った回数を数える窓口（F4）
class CountingInputsModel final : public DemoModel {
public:
    CountingInputsModel() : DemoModel(false) {}
    SettingsChoice slotInputs(int slot) override
    {
        ++slotCalls;
        return DemoModel::slotInputs(slot);
    }
    SettingsChoice voiceInputs(int strip) override
    {
        ++voiceCalls;
        return DemoModel::voiceInputs(strip);
    }
    int slotCalls = 0, voiceCalls = 0;
};

// 「詳しい情報を開く」が測定の欄に隠れず押せるか（G2）
bool detailsReachable(SettingsPanel& s, std::string& detail)
{
    s.showTab(SettingsPanel::kBasic);
    BoxButton* details = nullptr;
    for (auto* c : s.getChildren())
        if (auto* b = dynamic_cast<BoxButton*>(c); b != nullptr && b->text() == ja("詳しい情報を開く"))
            details = b;
    const auto measure = s.measureControl().getBounds();
    const auto& off = s.startupOffButton();
    const juce::Rectangle<int> startupNote(off.getX(), off.getBottom() + 4, s.panelBounds().getRight() - 20 - off.getX(), 18);   // 起動時の一言の行
    detail = details != nullptr ? (details->getBounds().toString() + " / " + measure.toString()).toStdString() : std::string("no details");
    return details != nullptr && details->isVisible() && s.getComponentAt(details->getBounds().getCentre()) == details && details->getBottom() <= measure.getY()
           && !startupNote.intersects(measure) && s.panelBounds().contains(measure) && s.translucentOffButton().getY() > off.getY() - 200;
}

__declspec(noinline) void testFinal1C()
{
    std::puts("最終チェック 1 回目の C の組（画面）");
    namespace L = unleashing::lang;

    // G2：読み込んだスキンが 4 つ以上でも「詳しい情報を開く」が「測定する」に隠れない。英語と韓国語でも
    for (const auto l : {L::Lang::Ja, L::Lang::En, L::Lang::Ko}) {
        L::setCurrent(l);
        const std::string lname = l == L::Lang::Ja ? "日本語" : l == L::Lang::En ? "英語" : "韓国語";
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-ui-final1c-skins");
        folder.deleteRecursively();
        folder.createDirectory();
        importedSkins().clear();
        RecordingModel model;
        model.demoSkinsFolder = folder.getChildFile("installed");
        MainComponent main(model);
        main.refreshNow(0.0f);
        main.showSettings();
        auto* s = dynamic_cast<SettingsPanel*>(main.overlay());
        check(s != nullptr, "試験の前提：設定が開く");
        if (s == nullptr)
            continue;
        std::string worst;
        int bad = 0;
        for (int n = 1; n <= 10; ++n) {
            const auto f = folder.getChildFile("skin" + juce::String(n) + ".unleashing-skin");
            f.replaceWithText("{\"name\":\"Skin " + juce::String(n) + "\",\"base\":\"default\"}");
            s->importSkinFile(f, false, false);
            std::string detail;
            if (!detailsReachable(*s, detail)) {
                ++bad;
                if (worst.empty())
                    worst = std::to_string(n) + " skins: " + detail;
            }
        }
        check(static_cast<int>(importedSkins().size()) == 10, "試験の前提：スキンを 10 個読み込んだ（" + lname + "）", std::to_string(importedSkins().size()));
        check(bad == 0, "読み込んだスキンが 1〜10 個でも「詳しい情報を開く」を押せて、測定の欄・起動時の一言と重ならない（" + lname + "）", worst);
        {
            // 名前の順で一番下の段に並ぶスキンを読み込むと、そのボタンが見える所までスクロールする
            const auto f = folder.getChildFile("zeta.unleashing-skin");
            f.replaceWithText("{\"name\":\"Zeta\",\"base\":\"default\"}");
            s->importSkinFile(f, false, false);
            auto& active = s->skinButton(model.skin());
            const auto area = s->getLocalArea(&active, active.getLocalBounds());
            check(active.text() == "Zeta" && s->getComponentAt(area.getCentre()) == &active, "一番下の段に入ったスキンを読み込むと、そのボタンが見える所までスクロールする（" + lname + "）", area.toString().toStdString());
        }
        // どの段のスキンも選べる（スクロールの欄の中でも押せば変わる）
        auto& last = s->skinButton(s->skinButtonCount() - 1);
        click(last, last.getLocalBounds().getCentre());
        check(model.skin() == s->skinButtonCount() - 1 && last.accent(), "一番下の段のスキンも押せば選べる（" + lname + "）");
        check(main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f).isValid(), "スキンが 10 個の設定を描ける（" + lname + "）");
        importedSkins().clear();
        applySkin(skinIndexOf("classic"));
        folder.deleteRecursively();
    }
    L::setCurrent(L::Lang::Ja);

    // G6：知らせの本文が長くても「閉じる」の行に重ならない。窓に入らない分は「…」で切って、全文は説明文で見せる
    {
        const juce::Rectangle<int> area(0, 0, 984, 734);
        juce::StringArray names;
        for (int i = 0; i < 25; ++i)
            names.add("unknownSkinKey" + juce::String(i));
        const auto text = ja("「ネオン2」に切り替えました。設定のスキンのボタンからいつでも選び直せます。知らない項目を飛ばしました（") + names.joinIntoString(ja("・")) + ja("）");
        for (const auto l : {L::Lang::Ja, L::Lang::En, L::Lang::Ko}) {
            L::setCurrent(l);
            ChoicePanel panel(area, ja("スキンを読み込みました"), text, juce::StringArray{ja("閉じる")});
            panel.setBounds(area);
            const auto buttons = panel.buttonAreaForTest();
            check(panel.textBottomForTest() <= static_cast<float>(buttons.getY() - 2) && area.contains(panel.panelBounds()) && panel.panelBounds().contains(buttons) && bodyTipOf(panel).isEmpty(),
                  std::string("長い知らせの本文が「閉じる」より上で終わり、小窓が窓に収まる（") + (l == L::Lang::Ja ? "日本語" : l == L::Lang::En ? "英語" : "韓国語") + "）",
                  std::to_string(panel.textBottomForTest()) + " / " + buttons.toString().toStdString() + " / " + panel.panelBounds().toString().toStdString());
        }
        L::setCurrent(L::Lang::Ja);
        juce::String huge;
        for (int i = 0; i < 40; ++i)
            huge << text;
        ChoicePanel big(area, ja("スキンを読み込みました"), huge, juce::StringArray{ja("閉じる")});
        big.setBounds(area);
        check(big.textBottomForTest() <= static_cast<float>(big.buttonAreaForTest().getY() - 2) && area.contains(big.panelBounds()) && bodyTipOf(big) == huge,
              "窓に入らない長さの本文は切って、全文は説明文で見せる", std::to_string(big.textBottomForTest()) + " / " + big.panelBounds().toString().toStdString());
        ChoicePanel brief(area, ja("スキンを読み込みました"), ja("「ミント」に切り替えました。"), juce::StringArray{ja("閉じる")});
        brief.setBounds(area);
        check(brief.panelBounds().getHeight() == 172 && brief.panelBounds().getWidth() == 500 && bodyTipOf(brief).isEmpty(), "短い本文の小窓は今までと同じ大きさ", brief.panelBounds().toString().toStdString());
    }

    // G5：VST の行の × で確かめている間に一覧が替わったら、別の VST を外さない
    {
        RecordingModel model;
        SlotView a, b;
        a.name = "Alpha";
        b.name = "Beta";
        model.okeRows = {a, b};
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto& oke = main.master().okeSlots();
        oke.refresh();
        if (auto* row = oke.row(1)) {
            click(*row, {row->getWidth() - 10, 12});
            auto* ask = dynamic_cast<ChoicePanel*>(main.overlay());
            check(ask != nullptr && ask->title().contains("Beta"), "PC の音の VST の × も確かめる");
            model.okeRows = {b};   // 確かめている間に Alpha が消えて Beta が 0 番目になった
            if (ask != nullptr)
                ask->onChoice(MainComponent::kRemoveYes);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
            check(model.log.isEmpty(), "確かめている間に一覧が替わったら外さない（押した行と違う VST を外さない）", model.log.joinIntoString(",").toStdString());
        } else {
            check(false, "試験の前提：PC の音の VST の行");
        }
    }

    // G10：アプリのトラックの説明文と選ぶ小窓の字を、PC の音の流し方で分ける
    {
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotApp);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotApp)
                slot = s.index;
        model.setPcAppsOnly(true);
        model.setPcAppOn("chrome.exe", true);
        for (const bool direct : {true, false}) {
            model.setOkeDirect(direct);
            for (int i = 0; i < 4; ++i)
                main.refreshNow(0.0f);
            const auto tip = slot >= 0 ? main.appStrip(slot).apps().getTooltip() : juce::String();
            if (direct)
                check(tip.contains(ja("PC の音から外れて")), "デスクトップ音声を直接のときは「PC の音から外れて」", tip.toStdString());
            else
                check(!tip.contains(ja("PC の音から外れて")) && tip.contains(ja("二重")), "別の再生先から取るときは外れると言い切らず、二重になりうると言う", tip.toStdString());
            main.showAppPicker(slot);
            if (auto* picker = main.appPickerPanel()) {
                picker->refreshForTest();
                bool chromeInPc = false;
                for (const auto& it : picker->items())
                    if (it.key == "chrome.exe")
                        chromeInPc = it.inPc;
                check(chromeInPc == direct, std::string("選ぶ小窓の行の「PC の音から外して」は直接のときだけ（") + (direct ? "直接" : "別の再生先") + "）");
                const auto note = noteTextOf(*picker);
                check(direct ? note.contains(ja("PC の音から外れて")) : (!note.contains(ja("PC の音から外れて")) && note.contains(ja("二重"))), "選ぶ小窓の下の字も流し方で分ける", note.toStdString());
            }
            main.showDetails();
        }
    }
    // G10：英語と韓国語でも、選ぶ小窓の下の字（別の再生先から取るとき）が 2 行に入る
    for (const auto l : {L::Lang::En, L::Lang::Ko}) {
        L::setCurrent(l);
        RecordingModel model;
        MainComponent main(model);
        main.addSlot(SlotApp);
        main.refreshNow(0.0f);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotApp)
                slot = s.index;
        model.setOkeDirect(false);
        main.showAppPicker(slot);
        fitStats() = {};
        main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        check(main.appPickerPanel() != nullptr && fitStats().overflow == 0, std::string("選ぶ小窓の下の字が入る（") + (l == L::Lang::En ? "英語" : "韓国語") + "）",
              std::to_string(fitStats().overflow) + " " + fitStats().worst.toStdString());
    }
    L::setCurrent(L::Lang::Ja);

    // G11：VST の行は丸・×・再開・名前で説明文を分ける。1 行目は今までどおり VST の名前
    {
        RecordingModel model;
        SlotView normal, isolated;
        normal.name = "Comp";
        isolated.name = "Verb";
        isolated.state = SlotView::State::Isolated;
        isolated.message = ja("音の異常で止めました");
        model.okeRows = {normal, isolated};
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto& oke = main.master().okeSlots();
        oke.refresh();
        auto* row = oke.row(0);
        auto* stopped = oke.row(1);
        if (row != nullptr && stopped != nullptr) {
            const auto tipAt = [](SlotRow& r, juce::Point<int> p) {
                r.mouseMove(event(r, p, p));
                return r.getTooltip();
            };
            const auto power = tipAt(*row, {10, 10});
            const auto close = tipAt(*row, {row->getWidth() - 8, 10});
            const auto name = tipAt(*row, {60, 10});
            const auto resume = tipAt(*stopped, {stopped->getWidth() - 18 - 14, 10});
            check(power.startsWith("Comp") && power.contains(ja("止めます")), "丸に乗せると止める説明", power.toStdString());
            check(close.startsWith("Comp") && close.contains(ja("外します")), "× に乗せると外す説明", close.toStdString());
            check(name.startsWith("Comp") && name.contains(ja("画面を開きます")) && name.contains(ja("並べ替え")), "名前に乗せると画面を開く・並べ替える説明", name.toStdString());
            check(resume.startsWith("Verb") && resume.contains(ja("音の異常で止めました")) && resume.contains(ja("もう一度")), "再開に乗せると止めた理由と再開の説明", resume.toStdString());
            check(power != close && close != name && name != power, "場所ごとに説明文が違う");
        } else {
            check(false, "試験の前提：VST の行");
        }
    }

    // G12：WASAPI のときはマイクの入力の説明文に ASIO と書かない。機材の欄は ASIO と USB マイクの接続の両方を言う
    {
        RecordingModel model;
        model.wasapiDemo = true;
        MainComponent main(model);
        for (int i = 0; i < 2; ++i)
            main.refreshNow(0.0f);
        const auto wasapiTip = main.voiceStrip(0).input().getTooltip();
        check(wasapiTip == ja("マイクの入力（Windows の録音デバイス）を選びます"), "WASAPI のときマイクの入力の説明文は Windows の録音デバイス", wasapiTip.toStdString());
        model.wasapiDemo = false;
        main.refreshNow(0.0f);
        check(main.voiceStrip(0).input().getTooltip() == ja("マイクの入力（ASIO の入力）を選びます"), "ASIO に戻すと ASIO の入力", main.voiceStrip(0).input().getTooltip().toStdString());
        const auto driverTip = const_cast<SelectBox&>(main.topBar().driverBox()).getTooltip();
        check(driverTip == ja("使う機材（ASIO のドライバーか USB マイクの接続）を選びます"), "上の帯の機材の欄の説明文", driverTip.toStdString());
        main.showSetup();
        if (auto* setup = dynamic_cast<SetupPanel*>(main.overlay()))
            check(setup->driverBox().getTooltip() == ja("使う機材（ASIO のドライバーか USB マイクの接続）を選びます"), "はじめの設定の機材の欄の説明文", setup->driverBox().getTooltip().toStdString());
    }

    // F2：設定・はじめの設定・詳しい情報の小窓は、何も変わらなければ描き直さない。変わったら描き直す
    {
        RecordingModel model;
        MainComponent main(model);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        main.showSettings();
        auto* s = dynamic_cast<SettingsPanel*>(main.overlay());
        if (s != nullptr) {
            juce::String counts;
            int total = 0;
            for (int t = 0; t < SettingsPanel::kTabCount; ++t) {
                s->showTab(t);
                s->refreshNow();
                const int n = repaintsDuring(main, [&] {
                    for (int i = 0; i < 8; ++i)
                        s->refreshNow();
                });
                counts << n << " ";
                total += n;
            }
            check(total == 0, "設定を開いているだけ（何も変わらない）では描き直さない（5 つのタブ）", counts.toStdString());
            s->showTab(SettingsPanel::kBasic);
            s->refreshNow();
            const int changed = repaintsDuring(main, [&] {
                model.startupOn = !model.startupOn;
                s->refreshNow();
            });
            model.startupOn = !model.startupOn;
            s->refreshNow();
            check(changed > 0 && s->startupOnButton().accent() == model.startupOn, "起動時の設定が変わったら描き直す", std::to_string(changed));
        }
        main.showSetup();
        if (auto* setup = dynamic_cast<SetupPanel*>(main.overlay())) {
            setup->refreshForTest();
            const int n = repaintsDuring(main, [&] {
                for (int i = 0; i < 8; ++i)
                    setup->refreshForTest();
            });
            check(n == 0, "はじめの設定を開いているだけでは描き直さない", std::to_string(n));
        }
        main.showDetails();
        DetailsPanel* details = nullptr;
        for (auto* c : main.getChildren())
            if (auto* d = dynamic_cast<DetailsPanel*>(c))
                details = d;
        if (details != nullptr) {
            details->refreshForTest();
            const int n = repaintsDuring(main, [&] {
                for (int i = 0; i < 8; ++i)
                    details->refreshForTest();
            });
            check(n == 0, "詳しい情報を開いているだけでは描き直さない（数字が同じとき）", std::to_string(n));
            const int moved = repaintsDuring(main, [&] {
                model.setDirectTrimMs(model.directTrimMs() + 1.0);
                details->refreshForTest();
            });
            check(moved > 0, "微調整の値が変わったら描き直す", std::to_string(moved));
        } else {
            check(false, "試験の前提：詳しい情報が開く");
        }
    }

    // F3：セーブデータの名前を詰める計算は、名前と ＊ と欄の幅が同じならやり直さない
    {
        RecordingModel model;
        juce::String longName;
        for (int i = 0; i < 25; ++i)
            longName << ja("歌枠");
        longName << "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuv";
        model.saveInfo.current = longName.substring(0, 100);
        model.saveInfo.modified = true;
        SaveBar bar(model);
        bar.setSize(SaveBar::kWidth, SaveBar::kHeight);
        bar.update();
        const auto shown = bar.shownName();
        const int before = rawTextWidthCallsForTest();
        bar.update();
        bar.update();
        const int again = rawTextWidthCallsForTest() - before;
        check(again == 0 && bar.shownName() == shown && shown.endsWith(ja(" ＊")) && shown.contains(juce::String::fromUTF8("…")), "名前と ＊ と欄が同じなら字の幅を測り直さない。出る字は同じ", std::to_string(again) + " / " + shown.toStdString());
        model.saveInfo.current = "Short";
        bar.update();
        check(bar.shownName() == juce::String("Short") + ja(" ＊"), "名前が変わったら出し直す", bar.shownName().toStdString());
        model.saveInfo.modified = false;
        bar.update();
        check(bar.shownName() == "Short", "＊ が消えたら出し直す", bar.shownName().toStdString());
    }

    // F4：選んでいる 1 つの名前を出すだけなら、選ぶ欄の一覧を作らない
    {
        CountingInputsModel model;
        MainComponent main(model);
        main.addSlot(SlotInput);
        int slot = -1;
        for (const auto& s : model.sends())
            if (s.kind == SlotInput)
                slot = s.index;
        main.refreshNow(0.0f);
        model.slotCalls = model.voiceCalls = 0;
        for (int i = 0; i < 5; ++i)
            main.refreshNow(0.0f);
        const auto slotChoice = model.DemoModel::slotInputs(slot);
        const auto voiceChoice = model.DemoModel::voiceInputs(0);
        check(model.slotCalls == 0 && model.voiceCalls == 0, "欄を開かなければ入力の一覧を作らない", std::to_string(model.slotCalls) + " / " + std::to_string(model.voiceCalls));
        check(slot >= 0 && main.inputStrip(slot).input().text() == slotChoice.items[slotChoice.selected] && main.voiceStrip(0).input().text() == voiceChoice.items[voiceChoice.selected],
              "欄に出る字は今までと同じ（選んでいる項目の名前）", slot >= 0 ? (main.inputStrip(slot).input().text() + " / " + main.voiceStrip(0).input().text()).toStdString() : std::string());
    }

    // F5：画面に出ない遅延の値が変わっても VST の行を作り直さない
    {
        class LatencyModel final : public DemoModel {
        public:
            LatencyModel() : DemoModel(false) {}
            std::vector<SlotView> slots(Column col) override
            {
                if (col != Column::Oke)
                    return DemoModel::slots(col);
                SlotView v;
                v.name = "Delay";
                setLatencyIfAny(v, latency);
                return {v};
            }
            double latency = 1.0;
        } model;
        SlotList list(model, Column::Oke, ja("＋ VST"));
        list.setSize(120, 300);
        list.refresh();
        auto* first = list.row(0);
        model.latency = 2.0;
        list.refresh();
        check(first != nullptr && list.row(0) == first && !hasLatencyField<SlotView>, "画面に出ない遅延の値で VST の行を作り直さない（SlotView に遅延を持たない）");
    }

    // F6：「音を入れるアプリを選択」の dB は丸めてから符号を決める（−0.0 と +0.0 を出さない）
    {
        RecordingModel model;
        MainComponent main(model);
        main.refreshNow(0.0f);
        model.setOkeDirect(true);
        model.setPcAppsOnly(true);
        main.showPcApps();
        if (auto* pc = dynamic_cast<PcAppsPanel*>(main.overlay()); pc != nullptr && pc->rowCount() > 0) {
            pc->refreshForTest();
            const auto textOf = [&](float db) {
                pc->rowSlider(0).setDb(db);
                return pc->rowDbText(0);
            };
            const auto nearMinus = textOf(-0.036f), nearPlus = textOf(0.02f), minus = textOf(-3.04f), plus = textOf(1.26f), zero = textOf(0.0f);
            check(nearMinus == "0.0 dB" && nearPlus == "0.0 dB" && zero == "0.0 dB", "0 dB の近くは「0.0 dB」（−0.0 と +0.0 を出さない）", (nearMinus + " / " + nearPlus + " / " + zero).toStdString());
            check(minus == juce::String::fromUTF8("−3.0 dB") && plus == "+1.3 dB", "ほかの値は今までどおり符号つき", (minus + " / " + plus).toStdString());
        } else {
            check(false, "試験の前提：アプリを選ぶ小窓の行");
        }
    }

    // F11：プレミアムスキンパックで、描くたびにスキンの表をたどり直さない
    {
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-ui-final1c-pack");
        folder.deleteRecursively();
        folder.createDirectory();
        const auto neonPack = folder.getChildFile("neon" + juce::String(kSkinPackExtension));
        juce::StringArray skipped;
        const bool written = writeZip(neonPack, neonPackEntries());
        auto parsed = parseSkinPack(neonPack, skipped);
        check(written && parsed.ok, "試験の前提：ネオンの見本を読める");
        importedSkins().clear();
        importedSkins().push_back(parsed.skin);
        applySkin(skinCount() - 1);
        RecordingModel model;
        MainComponent main(model);
        for (int i = 0; i < 4; ++i)
            main.refreshNow(0.0f);
        const auto firstImage = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const int scans = skinScansForTest();
        const auto secondImage = main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        const int again = skinScansForTest() - scans;
        bool same = firstImage.getWidth() == secondImage.getWidth() && firstImage.getHeight() == secondImage.getHeight();
        for (int y = 0; same && y < firstImage.getHeight(); y += 3)
            for (int x = 0; same && x < firstImage.getWidth(); x += 3)
                same = firstImage.getPixelAt(x, y) == secondImage.getPixelAt(x, y);
        check(again == 0 && skinHasBackdrop() && skinOwnsColumns(), "プレミアムスキンパックで描くたびに飾りの一覧をたどらない", std::to_string(again));
        check(same, "2 回目に描いた絵も同じ");
        applySkin(skinIndexOf("dark"));
        check(!skinHasBackdrop() && !skinOwnsColumns() && !skinOwnsTopBar() && !skinHasStateImages(), "スキンを替えたら答えも替わる（色だけのスキンでは地を覚えない）");
        importedSkins().clear();
        applySkin(skinIndexOf("classic"));
        folder.deleteRecursively();
    }
}

__declspec(noinline) void testFinal1D()
{
    std::puts("最終チェック 1 回目の D の組（PC とファイル）");
    namespace L = unleashing::lang;
    L::setCurrent(L::Lang::Ja);

    // E3：つなぐ・外す・つなぎ直すが済んだけれど Windows の音を戻せなかったときは、済んだ見出しで知らせる
    {
        const auto notice = ja("Windows の音を入れ直せませんでした。PC の音が出ないときは PC を再起動してください");
        RecordingModel model;
        MainComponent main(model);
        main.refreshNow(0.0f);
        auto& box = main.monitor().extraOutput();
        const auto shown = [&](const juce::String& title) {
            auto* c = dynamic_cast<ChoicePanel*>(main.overlay());
            const bool ok = c != nullptr && c->title() == title && c->text() == notice;
            if (c != nullptr && c->onChoice)
                c->onChoice(0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            return ok;
        };
        model.micNoticeForTest = notice;
        box.buildMenu();   // 選ぶときは開いたときの一覧で引く
        box.choose(OutputBox::kFirstMic + 0);
        main.refreshNow(0.0f);
        if (auto* caution = dynamic_cast<ChoicePanel*>(main.overlay()); caution != nullptr && caution->onChoice)
            caution->onChoice(1);   // つなぐ
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micAttached == 0 && shown(ja("つなぎました")), "つないだ後に Windows の音を戻せなかったら「つなぎました」の見出しで知らせる");
        model.micNoticeForTest = notice;
        if (box.onMicRepair)
            box.onMicRepair();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(shown(ja("つなぎ直しました")), "つなぎ直した後も「つなぎ直しました」の見出しで知らせる");
        model.micNoticeForTest = notice;
        box.buildMenu();
        box.choose(OutputBox::kDetachMic);
        main.refreshNow(0.0f);
        if (auto* detach = dynamic_cast<ChoicePanel*>(main.overlay()); detach != nullptr && detach->onChoice)
            detach->onChoice(1);   // 外す
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micAttached < 0 && shown(ja("外しました")), "外した後も「外しました」の見出しで知らせる");
        // 知らせがなければ今までどおり何も出さない
        box.buildMenu();
        box.choose(OutputBox::kFirstMic + 0);
        main.refreshNow(0.0f);
        if (auto* caution = dynamic_cast<ChoicePanel*>(main.overlay()); caution != nullptr && caution->onChoice)
            caution->onChoice(1);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        check(model.micAttached == 0 && main.overlay() == nullptr, "知らせがなければ何も出さずに閉じる");
    }

    // D6：読み込めるスキンは 100 個まで。数に上限がなく、全部を起動のたびに読み直していた
    {
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-skin-count-test");
        folder.deleteRecursively();
        folder.createDirectory();
        const auto skins = folder.getChildFile("skins");
        skins.createDirectory();
        importedSkins().clear();
        const auto plainSkin = [](const juce::String& name) { return "{ \"name\": \"" + name + "\", \"base\": \"default\" }"; };
        for (int i = 0; i < 100; ++i) {
            const auto name = "s" + juce::String(i).paddedLeft('0', 3);
            skins.getChildFile(name + kSkinExtension).replaceWithText(plainSkin(name));
        }
        loadImportedSkins(skins);
        check(importedSkins().size() == 100, "試験の前提：100 個を読む", std::to_string(importedSkins().size()));
        const auto extra = folder.getChildFile("extra" + juce::String(kSkinExtension));
        extra.replaceWithText(plainSkin("extra"));
        const auto refused = importSkinInto(skins, extra, false);
        check(refused.error == ja("スキンは 100 個まで読み込めます") && !skins.getChildFile("extra" + juce::String(kSkinExtension)).exists() && importedSkins().size() == 100,
              "101 個目は「スキンは 100 個まで読み込めます」で断って写さない", refused.error.toStdString());
        const auto again = folder.getChildFile("again" + juce::String(kSkinExtension));
        again.replaceWithText(plainSkin("s005"));
        const auto over = importSkinInto(skins, again, true);
        check(over.error.isEmpty() && isImportedSkin(over.index) && importedSkins().size() == 100, "100 個あっても同じ名前の上書きはできる", over.error.toStdString());
        skins.getChildFile(juce::String("zzz") + kSkinExtension).replaceWithText(plainSkin("zzz"));
        loadImportedSkins(skins);
        check(importedSkins().size() == 100 && !isImportedSkin(skinIndexOf("file:zzz")), "フォルダーに 101 個あっても読むのは 100 個まで", std::to_string(importedSkins().size()));
        importedSkins().clear();
        applySkin(skinIndexOf("default"));
        folder.deleteRecursively();
    }

    // D7：スキンの項目は全部で 3000 個まで。JUCE の JSON の読み手は項目を足すたびに前の全部と比べるので、
    // 違う名前の項目を十数万書いたスキンで、読むたびに（起動のたびにも）数秒止まった。
    // 初めは 1 つの { } ごとに 1000 個だった。2026-11-22 にゆるいこが「全部で」を選び、仕様どおりの形の最大（約 2050 個）を断らない 3000 個にした
    {
        // 文は先に作る（juce::String へ 1 つずつ足すと、作るだけで何十秒もかかる）
        const auto manyKeys = [](int count) {
            std::string text = "{\"name\": \"many-keys\", \"base\": \"default\"";
            for (int i = 0; i < count; ++i)
                text += ", \"k" + std::to_string(i) + "\": 0";
            return juce::String::fromUTF8(text.c_str(), static_cast<int>(text.size())) + "}";
        };
        const auto hugeText = manyKeys(100000);
        const double started = juce::Time::getMillisecondCounterHiRes();
        const auto huge = parseSkin(hugeText, "many");
        const double ms = juce::Time::getMillisecondCounterHiRes() - started;
        check(!huge.ok && huge.error.contains(ja("全部で 3000 個")) && ms < 500.0, "項目を 10 万書いたスキンは読まずにすぐ断る", huge.error.toStdString() + " / " + std::to_string(ms) + " ms");
        // 比べるための数（合否は付けない）：前の版はこの文をそのまま JUCE の JSON の読み手に渡していた（スキンパックは 2 回）
        const double parseStarted = juce::Time::getMillisecondCounterHiRes();
        const auto parsed = juce::JSON::parse(hugeText);
        std::printf("  （参考）同じ文を JSON::parse だけで読むと %.0f ms・項目 %d\n", juce::Time::getMillisecondCounterHiRes() - parseStarted,
                    parsed.getDynamicObject() != nullptr ? parsed.getDynamicObject()->getProperties().size() : -1);
        check(huge.unknown.isEmpty(), "断ったときは知らない項目の名前を集めない", std::to_string(huge.unknown.size()));
        const auto atLimitText = manyKeys(2998);   // name と base を入れて 3000 個（1 つの { } に 1000 個を超えても読む）
        const double atLimitStarted = juce::Time::getMillisecondCounterHiRes();
        const auto atLimit = parseSkin(atLimitText, "many");
        const double atLimitMs = juce::Time::getMillisecondCounterHiRes() - atLimitStarted;
        check(atLimit.ok && atLimit.unknown.size() == 2998, "全部で 3000 個までは読む（1 つの { } に 3000 個でも）", atLimit.error.toStdString());
        // 上限ちょうどでも画面を止めない（1 つの { } に全部を書いた一番遅い形）
        check(atLimitMs < 500.0, "全部で 3000 個のスキンも 0.5 秒かからずに読む", std::to_string(atLimitMs) + " ms");
        const auto overLimit = parseSkin(manyKeys(2999), "many");
        check(!overLimit.ok && overLimit.error.contains(ja("全部で 3000 個")), "3001 個は断る", overLimit.error.toStdString());
        // { } を分けても全部の数で数える。colors と style と知らない項目の { } に分けて、name と base を入れて書く
        const auto spreadKeys = [](int perObject) {
            juce::String text = "{\"name\": \"spread\", \"base\": \"default\"";
            for (const char* group : {"colors", "style", "extra"}) {
                text << ", \"" << group << "\": {";
                for (int i = 0; i < perObject; ++i)
                    text << (i > 0 ? ", " : "") << "\"k" << juce::String(i) << "\": 0";
                text << "}";
            }
            return text + "}";
        };
        const auto wide = parseSkin(spreadKeys(700), "spread");   // 2 + 3 + 2100 = 2105 個（仕様どおりの最大の約 2050 個より多い）
        check(wide.ok, "{ } に分けて全部で 2105 個は読む（全部の部品と状態と飾りを書いたプレミアムスキンパックを断らない）", wide.error.toStdString());
        const auto wideOver = parseSkin(spreadKeys(999), "spread");   // 2 + 3 + 2997 = 3002 個。どの { } も 1000 個より少ない
        check(!wideOver.ok && wideOver.error.contains(ja("全部で 3000 個")), "{ } ごとに 1000 個より少なくても、全部で 3001 個を超えれば断る", wideOver.error.toStdString());
        // 文字の中の「:」と「{」は数えない
        const auto quoted = parseSkin(juce::String("{\"name\": \"a:b{c\", \"base\": \"default\", \"author\": 'x:y\\':z'}"), "q");
        check(quoted.ok && quoted.skin.name == "a:b{c", "名前や作った人の中の記号は項目と数えない", quoted.error.toStdString());
        // スキンパックの skin.json も同じ
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-skin-keys-test");
        folder.deleteRecursively();
        folder.createDirectory();
        auto entries = samplePackEntries();
        entries.back().data = textBytes(manyKeys(5000));
        const auto pack = folder.getChildFile("keys" + juce::String(kSkinPackExtension));
        writeZip(pack, entries);
        juce::StringArray skipped;
        const auto packed = parseSkinPack(pack, skipped);
        check(!packed.ok && packed.error.contains(ja("全部で 3000 個")), "スキンパックの skin.json も全部で 3000 個まで", packed.error.toStdString());
        folder.deleteRecursively();
    }
}

// メーターが動いた 1 コマの描き直しの重さ（--bench-meters・最終チェック 1 回目の F1）。メーターの場所だけを窓ごと描いた時間を、
// 窓が実際にする形（1 回の描きで全部のメーターの場所を切り抜く）で測る。部品ごとの paint の時間も出す。合否は付けない
int benchMeters()
{
    RecordingModel model;
    MainComponent main(model);
    for (const int kind : {SlotSend, SlotInput, SlotPad, SlotJukebox, SlotApp})
        main.addSlot(kind);
    for (int i = 0; i < 8; ++i)
        main.refreshNow(1.0f / 30.0f);
    std::vector<juce::Rectangle<int>> meters;
    std::function<void(juce::Component&)> collect = [&](juce::Component& c) {
        if (!c.isVisible())
            return;
        if (dynamic_cast<VMeter*>(&c) != nullptr || dynamic_cast<HMeter*>(&c) != nullptr)
            meters.push_back(main.getLocalArea(&c, c.getLocalBounds()));
        for (auto* child : c.getChildren())
            collect(*child);
    };
    for (auto* child : main.getChildren())
        collect(*child);
    juce::RectangleList<int> dirty;
    for (const auto& r : meters)
        dirty.add(r);
    struct Listener final : public juce::ComponentListener {
        std::map<std::string, double> self;
        void componentPainted(juce::Component& c, const juce::ComponentPaintDiagnostics& d) override
        {
            self[typeid(c).name()] += d.paintDuration.get<std::chrono::duration<double, std::micro>>();
        }
    } listener;
    std::vector<juce::Component*> all;
    std::function<void(juce::Component&)> attach = [&](juce::Component& c) {
        c.addComponentListener(&listener);
        all.push_back(&c);
        for (auto* child : c.getChildren())
            attach(*child);
    };
    attach(main);
    juce::Image image(juce::Image::ARGB, main.getWidth(), main.getHeight(), true);
    const auto frame = [&] {
        juce::Graphics g(image);
        g.reduceClipRegion(dirty);
        main.paintEntireComponent(g, true);
    };
    for (int skin : {skinIndexOf("classic"), skinIndexOf("dark")}) {
        applySkin(skin);
        main.refreshNow(0.0f);
        frame();
        listener.self.clear();
        constexpr int kFrames = 300;
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        for (int f = 0; f < kFrames; ++f)
            frame();
        const double ms = (juce::Time::getMillisecondCounterHiRes() - t0) / kFrames;
        std::printf("skin %s  meters %d  frame %.3f ms  (30 fps = %.1f ms/s)\n", skinId(skin).toRawUTF8(), static_cast<int>(meters.size()), ms, ms * 30.0);
        std::vector<std::pair<double, std::string>> rows;
        for (const auto& [name, us] : listener.self)
            rows.emplace_back(us / kFrames, name);
        std::sort(rows.rbegin(), rows.rend());
        for (size_t i = 0; i < rows.size() && i < 12; ++i)
            std::printf("  %8.1f us  %s\n", rows[i].first, rows[i].second.c_str());
    }
    for (auto* c : all)
        c->removeComponentListener(&listener);
    applySkin(skinIndexOf("classic"));
    return 0;
}

// --- 最終チェック 1 回目の E の組（試験と重複）---------------------------------------------------------

// 英語と韓国語で、写し（--snapshot）の全部の状態を描いて、80 % まで縮めても入らない字を数える（最終チェック 1 回目の H9）。
// 前は主な画面と設定の 5 つのタブだけを見ていた。仕様書 2.145 の 68 の状態は手で撮っただけで、訳を直した後にはみ出しが戻っても気づけなかった。
// 状態の作り方は本体の写しと同じ関数（SnapshotStates.h）を通す
void testFitAllStates()
{
    namespace L = unleashing::lang;
    std::puts("英語と韓国語で写しの全部の状態の字のはみ出しを数える（最終チェック 1 回目の H9）");
    const auto& states = snapshotStates();
    check(states.size() >= 68 && states.contains("approved") && states.contains("settings-vst") && states.contains("pc-apps"), "試験の前提：写しの状態の名前を本体から読む",
          std::to_string(states.size()) + " の状態");
    for (const auto l : {L::Lang::En, L::Lang::Ko}) {
        L::setCurrent(l);
        const std::string name = l == L::Lang::En ? "英語" : "韓国語";
        int over = 0, other = 0, shrunk = 0;
        float smallest = 1.0f;
        juce::StringArray where, otherWhere;
        for (const auto& state : states) {
            fitStats() = {};
            {
                DemoModel model(state == "alerts");
                prepareSnapshotModel(model, state);
                if (state == "settings-vst")   // 2.146 で表に足したコード付きの調べの失敗も、出る場所で入るかを見る
                    model.excluded.push_back({"C:/Program Files/Common Files/VST3/Crashy.vst3", "Crashy.vst3", tr(juce::String::fromUTF8("調べている最中に落ちました（c0000005）"))});
                MainComponent main(model);
                main.refreshNow(0.0f);
                prepareSnapshotScreen(model, main, state);
                (void)main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            }
            const auto& st = fitStats();
            over += st.overflow;
            other += st.otherOverflow;
            shrunk += st.shrunk;
            smallest = juce::jmin(smallest, st.minScale);
            if (st.overflow > 0)
                where.add(state + ": " + st.worst);
            if (st.otherOverflow > 0)
                otherWhere.add(state + ": " + st.worstOther);
        }
        check(over == 0, name + "：写しの全部の状態で、80 % まで縮めても入らない表の訳がない", std::to_string(over) + " " + where.joinIntoString(" | ").toStdString());
        std::printf("    %s：%d の状態・縮めた字 %d 回・一番小さい %.0f %%・訳をつないだ字や名前で入らなかった %d（%s）\n", name.c_str(), states.size(), shrunk, smallest * 100.0f, other,
                    otherWhere.joinIntoString(" | ").toRawUTF8());
    }
    L::setCurrent(L::Lang::Ja);
}

void testFinal1E()
{
    testFitAllStates();
}

int main(int argc, char** argv)
{
    useWorkTemp();
    SetConsoleOutputCP(CP_UTF8);
    // ファイルへ書くときも 1 行ずつ出す。落ちたときに最後の数十行が消えて、どこで落ちたか分からなかった（v1.00 の検査 3 回目）
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // Windows では _IOLBF も全部ためるので、ためない
    juce::ScopedJuceInitialiser_GUI init;
    crashreport::install();   // 落ちたときの記録（最終チェック 1 回目の T2）
    // 配布の zip に入れるスキンの見本を書く（仕様書 2.69）。デフォルトの全部の色と形。
    // 渡すのはフォルダーだけ。コマンドの引数は Windows の文字コードで来るので、日本語の名前はここで付ける
    if (argc >= 3 && std::string(argv[1]) == "--write-skin-sample") {
        const juce::File folder{juce::String(argv[2])};
        folder.createDirectory();
        const auto out = folder.getChildFile(ja("サンプル") + kSkinExtension);   // 説明書 15-1 の名前（仕様書 2.133）
        const bool ok = out.replaceWithText(skinToJson(ja("サンプル"), "default", juce::String(), defaultPalette(), defaultStyle()), false, false, "\r\n");
        std::printf("%s %s\n", ok ? "wrote" : "could not write", out.getFullPathName().toRawUTF8());
        // スキンパックの見本（仕様書 2.105）
        const auto pack = folder.getChildFile(ja("サンプルパック") + kSkinPackExtension);
        const bool packOk = writeZip(pack, samplePackEntries());
        std::printf("%s %s\n", packOk ? "wrote" : "could not write", pack.getFullPathName().toRawUTF8());
        // プレミアムスキンパックの見本とテンプレート（仕様書 2.106）
        const auto neonPack = folder.getChildFile(ja("ネオン") + kSkinPackExtension);
        const bool neonOk = writeZip(neonPack, neonPackEntries());
        std::printf("%s %s\n", neonOk ? "wrote" : "could not write", neonPack.getFullPathName().toRawUTF8());
        const bool templateOk = writeSkinTemplate(folder.getChildFile("template"));
        std::printf("%s template\n", templateOk ? "wrote" : "could not write");
        return ok && packOk && neonOk && templateOk ? 0 : 1;
    }
    Look look;
    juce::LookAndFeel::setDefaultLookAndFeel(&look);
    if (argc >= 2 && std::string(argv[1]) == "--fuzz-skins") {
        // 4 つ目に nodeep と書くと、配列と物を深く重ねる形を外す（落ちる形を見つけた後で、ほかの形を回すとき）
        fuzzSkins(argc >= 3 ? std::atoi(argv[2]) : 300, argc >= 4 ? static_cast<unsigned>(std::atoi(argv[3])) : 1u, !(argc >= 5 && std::string(argv[4]) == "nodeep"));
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        return g_fail == 0 ? 0 : 1;
    }
    // 最終チェック 1 回目の C の組で足した試験だけを流す（確かめるとき）
    if (argc >= 2 && std::string(argv[1]) == "--final-1c") {
        testFinal1C();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        return g_fail == 0 ? 0 : 1;
    }
    // 最終チェック 1 回目の D の組で足した試験だけを流す（確かめるとき）
    if (argc >= 2 && std::string(argv[1]) == "--final-1d") {
        testFinal1D();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        return g_fail == 0 ? 0 : 1;
    }
    // 最終チェック 1 回目の E の組で足した試験だけを流す（確かめるとき）。%APPDATA% の保存の速さ（H13）も
    if (argc >= 2 && std::string(argv[1]) == "--final-1e") {
        testFinal1E();
        testFiles();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        return g_fail == 0 ? 0 : 1;
    }
    // メーターが動いた 1 コマの描き直しの重さ（最終チェック 1 回目の F1）
    if (argc >= 2 && std::string(argv[1]) == "--bench-meters") {
        const int code = benchMeters();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        std::fflush(stdout);
        return code;
    }
    testNumbers();
    testControls();
    testMeters();
    testMain();
    testKeyChords();
    testLoudnessLabel();
    testRecorder();
    testMonitorScroll();
    testSkins();
    testPcAppsPanel();
    testPadBgmTargets();
    testVoiceLowerRows();
    testTrackColours();
    testAboutTab();
    testSetupAndMeasure();
    testMasterLock();
    testTraySettings();
    testSaves();
    testFiles();
    testCapture();
    testV033();
    testV033Phones();
    testV035Columns();
    testLines2102();
    testV100();
    testV100b();
    testV100c();
    testTooltips2105();
    testSkinPack();
    testPremiumPack();
    testV100d();
    testLimiterAtBottom();
    testTopBarDriver();
    testAutoGainUi();
    testAppColumnUi();
    testInput2142();
    testLanguage2145();
    testIds2146();
    testOverlayCloseOwn();
    testSkinReadOnly();
    testTempCleanup();
    testFinal1C();
    testFinal1D();
    testFinal1E();
    juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
