// Unleashing - Extra Stream Mixer - の入口。
#include <JuceHeader.h>

#include <set>
#include <thread>

#include "AppCore.h"
#include "TitleBarTint.h"
#include "ui/DemoModel.h"
#include "ui/MainComponent.h"
#include "ui/SnapshotStates.h"

namespace {

using namespace unleashing;

// 画面の言語を決める（仕様書 2.145）。窓と字を作る前に 1 回だけ決める。決め方は lang::chooseAtStart（試験も同じものを通す・最終チェック 1 回目の H6）
void chooseLanguage(const juce::StringArray& args)
{
    lang::setCurrent(lang::chooseAtStart(args, dataFolderFor(args)));
}

// --snapshot <出力.png> [--state approved|split|alerts|pc-folded|both-folded|master-mute|settings|details|picker|crash|scanning|loading|save|save-confirm|save-name|save-delete|four-sends|folded|bgm|bgm-missing|slots|strip-panel|pad-keys|pad-bgm|pad-bgm-problem|bgm-keys|wasapi|colours|recorder|recording|playback|break] [--scale 2.0] [--skin default|modern|kawaii|classic|dark]
// 音を動かさずに画面を画像にする。見本と見比べるために使う（仕様書 13 章）。マウスは動かさない
int runSnapshot(const juce::StringArray& args)
{
    const int at = args.indexOf("--snapshot");
    const juce::File out(args[at + 1]);
    const int stateAt = args.indexOf("--state");
    const auto state = stateAt >= 0 ? args[stateAt + 1] : juce::String("approved");
    const int scaleAt = args.indexOf("--scale");
    const float scale = scaleAt >= 0 ? args[scaleAt + 1].getFloatValue() : 2.0f;
    const int skinAt = args.indexOf("--skin");
    if (skinAt >= 0) {
        ui::applySkin(ui::skinIndexOf(args[skinAt + 1]));
        if (auto* look = dynamic_cast<ui::Look*>(&juce::LookAndFeel::getDefaultLookAndFeel()))
            look->applyColours();
    }
    // スキンパックの見た目（仕様書 2.105）。--skin-pack <ファイル>
    if (const int packAt = args.indexOf("--skin-pack"); packAt >= 0) {
        juce::StringArray skipped;
        auto r = ui::parseSkinPack(juce::File(args[packAt + 1]), skipped);
        if (r.ok) {
            ui::importedSkins().clear();
            ui::importedSkins().push_back(r.skin);
            ui::applySkin(ui::skinCount() - 1);
            if (auto* look = dynamic_cast<ui::Look*>(&juce::LookAndFeel::getDefaultLookAndFeel()))
                look->applyColours();
        }
    }

    ui::DemoModel model(state == "alerts");
    ui::prepareSnapshotModel(model, state);
    ui::MainComponent main(model);
    main.refreshNow(0.0f);
    ui::prepareSnapshotScreen(model, main, state);
    // 部品の地図（--map・仕様書 2.106）。描いた部品の枠と名前を書き込む
    const bool map = args.contains("--map");
    if (map) {
        ui::skinMapRecords().clear();
        ui::skinMapRecording() = true;
    }
    auto image = main.createComponentSnapshot(main.getLocalBounds(), true, scale);
    if (map) {
        ui::skinMapRecording() = false;
        juce::Graphics g(image);
        g.addTransform(juce::AffineTransform::scale(scale));
        std::vector<std::pair<juce::Rectangle<int>, juce::String>> drawn;
        for (const auto& rec : ui::skinMapRecords()) {
            auto* c = rec.component.getComponent();
            // 画面の確認の窓は Windows に出していないので isShowing は使えない。main までの全部が見えているか
            bool shown = c != nullptr;
            for (auto* at = c; shown && at != nullptr && at != &main; at = at->getParentComponent())
                shown = at->isVisible();
            if (!shown)
                continue;
            const auto area = main.getLocalArea(c, rec.area.getSmallestIntegerContainer());
            if (std::any_of(drawn.begin(), drawn.end(), [&](const auto& d) { return d.first == area && d.second == rec.name; }))
                continue;
            drawn.emplace_back(area, rec.name);
            const auto colour = juce::Colour::fromHSV(static_cast<float>(static_cast<juce::uint32>(rec.name.hashCode()) % 360u) / 360.0f, 0.85f, 0.95f, 1.0f);
            g.setColour(colour);
            g.drawRect(area.toFloat(), 1.0f);
            const auto font = ui::uiFont(9.0f, true);
            const float w = ui::textWidth(rec.name, font) + 4.0f;
            const juce::Rectangle<float> tag(static_cast<float>(area.getX()), static_cast<float>(area.getY()), w, 11.0f);
            g.setColour(juce::Colours::black.withAlpha(0.75f));
            g.fillRect(tag);
            g.setColour(colour);
            g.setFont(font);
            ui::fitText(g, rec.name, tag, juce::Justification::centred, false);
        }
    }
    out.deleteFile();
    juce::FileOutputStream stream(out);
    juce::PNGImageFormat png;
    return stream.openedOk() && png.writeImageToStream(image, stream) ? 0 : 1;
}

// --skin-preview <パック> <フォルダ>（仕様書 2.106）。ミキサーを起動せず（音の機材も OBS も開かない）主な画面 8 枚を
// 100 % と 150 % で書き出す。同じフォルダに部品の地図 map.png と報告 report.txt も書く
int runSkinPreview(const juce::StringArray& args)
{
    const int at = args.indexOf("--skin-preview");
    if (at < 0 || at + 2 >= args.size())
        return 2;
    const juce::File pack(args[at + 1]);
    const juce::File folder(args[at + 2]);
    folder.createDirectory();
    juce::StringArray skipped;
    const auto parsed = ui::parseSkinPack(pack, skipped);
    juce::StringArray report;
    report.add("Unleashing " + juce::String(ui::kAppVersion) + " --skin-preview");
    report.add(ui::ja("パック：") + pack.getFullPathName() + " (" + juce::String(static_cast<double>(pack.getSize()) / (1024.0 * 1024.0), 2) + " MB)");
    const auto writeReport = [&] { folder.getChildFile("report.txt").replaceWithText(report.joinIntoString("\r\n") + "\r\n"); };
    if (!parsed.ok) {
        report.add(ui::ja("読み込めませんでした：") + parsed.error);
        writeReport();
        return 1;
    }
    report.add(ui::ja("名前：") + parsed.skin.name + (parsed.skin.author.isNotEmpty() ? ui::ja("（作った人：") + parsed.skin.author + ui::ja("）") : juce::String()));
    juce::int64 decoded = 0;
    // 同じ画像をいくつの部品で使っても 1 回だけ数える（読み込みと同じ。v1.00 の検査 2 回目）
    std::set<const void*> counted;
    const auto bytes = [&counted](const juce::Image& i) -> juce::int64 {
        if (!i.isValid() || !counted.insert(i.getPixelData().get()).second)
            return 0;
        return static_cast<juce::int64>(i.getWidth()) * i.getHeight() * 4;
    };
    for (const auto& [key, part] : parsed.skin.images)
        decoded += bytes(part.image) + bytes(part.image2x);
    for (const auto& d : parsed.skin.decor)
        decoded += bytes(d.art.image) + bytes(d.art.image2x);
    report.add(ui::ja("広げた画像の合計：") + juce::String(static_cast<double>(decoded) / (1024.0 * 1024.0), 1) + ui::ja(" MB（上限 128 MB）"));
    report.add({});
    report.add(ui::ja("■ 部品（画像：自分の絵・戻り先：戻り先の絵を使う・色：今までどおり色で描く）"));
    // 当てた形で戻り先をたどる
    ui::importedSkins().clear();
    ui::importedSkins().push_back(parsed.skin);
    ui::applySkin(ui::skinCount() - 1);
    for (const auto& p : ui::skinPartTable()) {
        juce::String used;
        const auto* found = ui::skinResolve(p.name, nullptr, &used);
        juce::String line = juce::String(p.name).paddedRight(' ', 16);
        if (found == nullptr)
            line << ui::ja("色");
        else if (used == p.name)
            line << ui::ja("画像");
        else
            line << ui::ja("戻り先 ") << used;
        juce::StringArray states;
        for (const auto& st : ui::skinStateNames())
            if (ui::skinPart((juce::String(p.name) + "." + st).toRawUTF8()) != nullptr)
                states.add(st);
        if (!states.isEmpty())
            line << ui::ja("（状態：") << states.joinIntoString(ui::ja("・")) << ui::ja("）");
        report.add(line);
    }
    report.add({});
    report.add(ui::ja("■ 飾り：") + juce::String(static_cast<int>(parsed.skin.decor.size())) + ui::ja(" 枚（上限 64 枚）"));
    for (const auto& d : parsed.skin.decor)
        report.add("  " + d.on + " / " + juce::String(d.art.image.getWidth()) + "x" + juce::String(d.art.image.getHeight()));
    report.add({});
    report.add(ui::ja("■ 飛ばした画像：") + (skipped.isEmpty() ? ui::ja("なし") : skipped.joinIntoString(ui::ja("・"))));
    report.add(ui::ja("■ 知らない項目：") + (parsed.unknown.isEmpty() ? ui::ja("なし") : parsed.unknown.joinIntoString(ui::ja("・"))));
    report.add({});
    report.add(ui::ja("■ 書き出した画面"));
    static const char* const states[] = {"approved", "pad-bgm", "slots", "folded", "settings", "bgm-keys", "setup", "alerts"};
    int failed = 0;
    for (const char* scale : {"1.0", "1.5"}) {
        for (const char* state : states) {
            const auto file = folder.getChildFile(juce::String(state) + "-" + juce::String(scale).replace(".", "") + ".png");
            juce::StringArray one{"--snapshot", file.getFullPathName(), "--state", state, "--scale", scale, "--skin-pack", pack.getFullPathName()};
            const int result = runSnapshot(one);
            failed += result != 0 ? 1 : 0;
            report.add("  " + file.getFileName() + (result == 0 ? juce::String() : ui::ja("（書けませんでした）")));
        }
    }
    const auto mapFile = folder.getChildFile("map.png");
    juce::StringArray mapArgs{"--snapshot", mapFile.getFullPathName(), "--state", "pad-bgm", "--scale", "1.5", "--skin-pack", pack.getFullPathName(), "--map"};
    failed += runSnapshot(mapArgs) != 0 ? 1 : 0;
    report.add("  map.png" + ui::ja("（部品の地図）"));
    writeReport();
    return failed == 0 ? 0 : 1;
}

// タスクトレイのアイコン（仕様書 2.37）。左クリックで窓を出す。右クリックで「開く」「終了」
class TrayIcon final : public juce::SystemTrayIconComponent, private juce::Timer {
public:
    TrayIcon(std::function<void()> show, std::function<void()> quit, std::function<juce::String()> problem)
        : show_(std::move(show)), quit_(std::move(quit)), problem_(std::move(problem))
    {
        plain_ = iconImage(32);
        setIconImage(plain_, plain_);
        updateTooltip();
        startTimer(1000);
    }

    // ミュートのまま喋っているとき（仕様書 2.64）。アイコンの右下に赤い丸を重ねて、触れたときの文字も変える
    void setAlert(bool on)
    {
        if (on == alert_)
            return;
        alert_ = on;
        if (on) {
            auto marked = plain_.createCopy();
            juce::Graphics g(marked);
            const float d = static_cast<float>(marked.getWidth()) * 0.46f;
            const juce::Rectangle<float> dot(static_cast<float>(marked.getWidth()) - d - 0.5f, static_cast<float>(marked.getHeight()) - d - 0.5f, d, d);
            g.setColour(juce::Colours::white);
            g.fillEllipse(dot.expanded(1.5f));
            g.setColour(juce::Colour(0xFFD93025));
            g.fillEllipse(dot);
            setIconImage(marked, marked);
        } else {
            setIconImage(plain_, plain_);
        }
        updateTooltip();
    }
    bool alert() const { return alert_; }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu()) {
            // 先に前へ出さないと、メニューの外を押しても閉じない
            juce::Process::makeForegroundProcess();
            juce::PopupMenu menu;
            menu.addItem(1, ui::ja("開く"));
            menu.addItem(2, ui::ja("終了"));
            menu.showMenuAsync(juce::PopupMenu::Options(), [this](int chosen) {
                if (chosen == 1)
                    show_();
                else if (chosen == 2)
                    quit_();
            });
        } else {
            show_();
        }
    }

private:
    // exe のアイコン（資源の 1 番）を絵にする
    static juce::Image iconImage(int size)
    {
        juce::Image image(juce::Image::ARGB, size, size, true);
        auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
        if (icon == nullptr)
            return image;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size;
        info.bmiHeader.biHeight = -size;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib != nullptr && bits != nullptr) {
            const auto old = SelectObject(dc, dib);
            DrawIconEx(dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);
            GdiFlush();
            const auto* px = static_cast<const juce::uint32*>(bits);
            juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x) {
                    const juce::uint32 v = px[y * size + x];
                    const auto a = static_cast<juce::uint8>(v >> 24);
                    if (a == 0)
                        continue;
                    // 描いた結果は透明度を掛けた値なので戻す
                    const auto un = [a](juce::uint32 c) { return static_cast<juce::uint8>(juce::jmin(255u, c * 255u / a)); };
                    data.setPixelColour(x, y, juce::Colour(un((v >> 16) & 0xFF), un((v >> 8) & 0xFF), un(v & 0xFF), a));
                }
            SelectObject(dc, old);
        }
        if (dib != nullptr)
            DeleteObject(dib);
        DeleteDC(dc);
        DestroyIcon(icon);
        return image;
    }

    void timerCallback() override { updateTooltip(); }

    // 上の帯に理由が出ているときは、乗せたときの文字にも出す
    void updateTooltip()
    {
        const auto problem = alert_ ? ui::ja("ミュート中に声が入っています") : problem_();
        auto tip = problem.isEmpty() ? juce::String("Unleashing") : "Unleashing" + ui::ja("（") + problem + ui::ja("）");
        if (tip.length() > 120)
            tip = tip.substring(0, 119) + ui::ja("…");
        if (tip != tip_) {
            tip_ = tip;
            setIconTooltip(tip);
        }
    }

    std::function<void()> show_, quit_;
    std::function<juce::String()> problem_;
    juce::String tip_;
    juce::Image plain_;
    bool alert_ = false;
};

class MainWindow final : public juce::DocumentWindow {
public:
    explicit MainWindow(ui::MixerModel& model)
        : juce::DocumentWindow("Unleashing", ui::colour::window, juce::DocumentWindow::closeButton | juce::DocumentWindow::minimiseButton), main_(model), content_(main_)
    {
        setUsingNativeTitleBar(true);
        setResizable(false, false);
        setContentNonOwned(&content_, true);
        centreWithSize(getWidth(), getHeight());
        // 列の増減と畳むのに合わせて、窓の幅を変える（仕様書 10.1）
        content_.onSizeChanged = [this] { fitToContent(); };
    }

    ui::MainComponent& main() { return main_; }

    void setDisplayScale(double scale)
    {
        // 高さは固定なので、画面に入らない倍率では下のミュートに手が届かない。入る大きさまで小さくする（仕様書 10.1）
        const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
        if (display != nullptr) {
            const double room = display->userArea.getHeight() - kWindowFrameHeight;
            scale = juce::jmin(scale, juce::jmax(0.5, room / ui::MainComponent::kHeight));
        }
        content_.setDisplayScale(scale);
        applyMaxWidth();
        fitToContent();
    }

    // 窓が前に出たとき。ミュート中の知らせの点滅とトレイの印を止める（仕様書 2.64）
    std::function<void()> onActivated;
    void activeWindowStatusChanged() override
    {
        juce::DocumentWindow::activeWindowStatusChanged();
        if (isActiveWindow() && onActivated)
            onActivated();
    }

    // × の動き。トレイにしまう設定なら本体が決める（仕様書 2.37）
    std::function<void()> onClose;
    void closeButtonPressed() override
    {
        if (onClose)
            onClose();
        else
            juce::JUCEApplication::quit();
    }

private:
    static constexpr int kWindowFrameHeight = 48;   // タイトルバーと枠の分

    void fitToContent()
    {
        setContentComponentSize(content_.getWidth(), content_.getHeight());
        // 列が増えて右へ伸びても、モニターが画面の外へ出ないようにする
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds())) {
            const auto area = display->userArea;
            const int x = juce::jmax(area.getX(), juce::jmin(getX(), area.getRight() - getWidth()));
            if (x != getX())
                setTopLeftPosition(x, getY());
        }
    }

    // 画面より広くなるときは、列の部分だけ横にスクロールする
    void applyMaxWidth()
    {
        const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
        if (display != nullptr)
            main_.setMaxWidth(juce::roundToInt((display->userArea.getWidth() - 16) / content_.displayScale()));
    }

    ui::MainComponent main_;
    ui::ScaledContent content_;
};

} // namespace

class UnleashingApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }

    // 本体は 1 つしか起動できない（仕様書 11 章）。VST を調べる子プロセスと画面の確認は別
    bool moreThanOneInstanceAllowed() override
    {
        const auto args = getCommandLineParameterArray();
        return args.contains("--scan-one") || args.contains("--snapshot") || args.contains("--skin-preview") || args.contains("--data");
    }

    // もう一度 exe を開いたら、トレイにしまっていても窓を出す（仕様書 2.37）
    void anotherInstanceStarted(const juce::String&) override { showWindow(); }

    void initialise(const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();

        // VST を調べる子プロセス（仕様書 9.2）
        if (args.size() >= 3 && args[0] == "--scan-one") {
            unleashing::PluginHost host;
            setApplicationReturnValue(host.runScanChild(args[1], juce::File(args[2])));
            quit();
            return;
        }

        chooseLanguage(args);   // 字体と字を作る前に（仕様書 2.145）
        look_ = std::make_unique<ui::Look>();
        juce::LookAndFeel::setDefaultLookAndFeel(look_.get());

        if (args.contains("--snapshot")) {
            setApplicationReturnValue(runSnapshot(args));
            quit();
            return;
        }
        // スキンの見た目を書き出す（仕様書 2.106）。ミキサーは起動しない
        if (args.contains("--skin-preview")) {
            setApplicationReturnValue(runSkinPreview(args));
            quit();
            return;
        }

        // --data <フォルダ> は確認用。いつもの保存を使わない。--no-asio は機材を開かない。
        // 確認用は --obs を付けたときだけ OBS へ渡す。いつもの本体と同じ共有メモリへ書いて、配信の音に混ざるため（v0.34 の検査 1 回目）
        const int dataAt = args.indexOf("--data");
        const auto folder = dataFolderFor(args);   // 起動のときの言語と同じ場所（最終チェック 1 回目の H6）
        // マイクの橋も同じ（v0.34 の検査 2 回目）。作るときに渡す。作った後では最初の設定の読み込みに間に合わない（3 回目）
        core_ = std::make_unique<unleashing::AppCore>(folder, dataAt < 0 || args.contains("--obs"), dataAt < 0 || args.contains("--mic"));
        if (args.contains("--no-asio"))
            core_->disableAsio();
        unleashing::AppLog::instance().write(juce::String("screen language ") + unleashing::lang::codeOf(unleashing::lang::current()));
        // スキン（仕様書 2.50）。窓を作る前に色を入れ替える
        ui::applySkin(core_->skin());
        look_->applyColours();
        window_ = std::make_unique<MainWindow>(*core_);
        window_->main().onSkinChanged = [this] { skinChanged(); };
        window_->setDisplayScale(core_->initialDisplayScale());
        window_->centreWithSize(window_->getWidth(), window_->getHeight());
        window_->onClose = [this] { closeRequested(); };
        // ミュートのまま喋っているときの知らせ（仕様書 2.64）
        window_->main().onAttention = [this](bool on) { setAttention(on); };
        window_->onActivated = [this] { setAttention(false); };
        core_->onTrayChanged = [this](bool on) { setTrayShown(on); };
        setTrayShown(core_->trayOnClose());
        // 最前面化（仕様書 2.105）
        window_->setAlwaysOnTop(core_->alwaysOnTop());
        core_->onAlwaysOnTopChanged = [this](bool on) {
            if (window_ != nullptr)
                window_->setAlwaysOnTop(on);
        };
        // 半透明化（仕様書 2.108）。窓ごと透かす。Windows の窓の枠はそのまま
        window_->setAlpha(core_->translucent() ? ui::kTranslucentAlpha : 1.0f);
        core_->onTranslucentChanged = [this](bool on) {
            if (window_ != nullptr)
                window_->setAlpha(on ? ui::kTranslucentAlpha : 1.0f);
        };
        // Windows の起動時に開く（仕様書 2.38）。ショートカットがあれば今の exe へ向け直す
        if (dataAt < 0) {
            StartupShortcut startup;
            if (startup.refresh(juce::File::getSpecialLocation(juce::File::currentExecutableFile)))
                unleashing::AppLog::instance().write("startup shortcut now points at this exe");
        }
        const auto last = core_->lastRun();
        // 起動時に開いたときは、トレイにしまう設定なら窓を出さない。前回が途中で終わっていたら確かめを出すので窓を出す
        const bool startHidden = args.contains(StartupShortcut::kArgument) && core_->trayOnClose() && !last.wasUnclean;
        if (startHidden)
            unleashing::AppLog::instance().write("started with Windows, hidden in the tray");
        else
            window_->setVisible(true);
        unleashing::tintTitleBar(*window_);
        core_->onDisplayScaleChanged = [this](double scale) { window_->setDisplayScale(scale); };
        window_->main().startUpdates();

        // 窓を先に出して、「読み込み中」と出してから VST を読み込む
        const auto start = [this](bool safeMode) {
            window_->main().runWithBusy(ui::ja("起動しています"), safeMode ? ui::ja("VST は読み込みません") : ui::ja("前回の VST を読み込んでいます"), [this, safeMode] {
                core_->startUp(safeMode);
                window_->main().showSetupIfNeeded();   // 初回の小窓（仕様書 2.95）
            });
        };
        // ASIO を開いて動き出すまでの間に終わっていたら、ASIO を開かずに開けるようにする（仕様書 2.21）。VST の読み込みの途中ならそちらを優先する
        const bool asioCase = last.loadingPlugin.isEmpty() && last.openingAsio.isNotEmpty();
        const auto startAfterAsioCrash = [this, start](bool skipAsio) {
            if (skipAsio)
                core_->disableAsio();
            start(false);
        };
        if (last.wasUnclean)
            window_->main().showCrashPanel(last.loadingPlugin, asioCase ? std::function<void(bool)>(startAfterAsioCrash) : std::function<void(bool)>(start), last.inWindow, asioCase ? last.openingAsio : juce::String());
        else
            start(false);
    }

    void shutdown() override
    {
        tray_.reset();
        const bool mixerRan = core_ != nullptr;
        if (mixerRan) {
            // 終了のときに固まる VST があるので、保存と印を済ませてから保険を掛ける（Melodyne で確認）
            window_->setVisible(false);
            window_->main().stopUpdates();
            // VST の中で音のスレッドが固まっていると、機材を止めるところで戻ってこない。窓だけ消えて残らないように先に保険を掛ける
            std::thread([] {
                Sleep(30000);
                TerminateProcess(GetCurrentProcess(), 0);
            }).detach();
            core_->shutDown();
            std::thread([] {
                Sleep(8000);
                TerminateProcess(GetCurrentProcess(), 0);
            }).detach();
        }
        window_.reset();
        core_.reset();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        // 普通に終わると、Windows は上の保険のスレッドを先に消してから DLL を片付ける。そこで VST の DLL が固まると保険が効かない。
        // 保存は済んでいるので、ここで終わらせる。窓のないプロセスが残ったときに、どこまで進んだかを記録で分かるようにする
        if (mixerRan) {
            unleashing::AppLog::instance().write("plugins released, ending the process");
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }

    // Windows の終了のときに JUCE が呼ぶ。返すと止められることがあるので、先に保存する（0.30 の検査）
    void systemRequestedQuit() override
    {
        if (core_ != nullptr)
            core_->saveForWindowsExit();
        quit();
    }

    // 処理されなかった C++ の例外（仕様書 2.24）。JUCE が時計・後回しの処理・描画で受け止めてここへ渡す。記録して動き続ける
    void unhandledException(const std::exception* e, const juce::String& sourceFile, int lineNumber) override
    {
        const auto what = e != nullptr ? ": " + juce::String::fromUTF8(e->what()) : juce::String();
        unleashing::AppLog::instance().write("unhandled exception" + what + " (" + juce::File(sourceFile).getFileName() + " " + juce::String(lineNumber) + ")");
    }

private:
    void skinChanged()
    {
        window_->setBackgroundColour(ui::colour::window);
        unleashing::tintTitleBar(*window_);
        core_->tintVstWindows();
    }

    // 自分で終わるとき。保存していない録音があれば聞く（仕様書 2.49）。Windows の終了では聞かず、テープは次の起動で読める
    void requestQuit()
    {
        if (core_ != nullptr && window_ != nullptr && core_->recorderUnsaved()) {
            showWindow();
            window_->main().askBeforeQuit([this] {
                core_->discardTapeOnQuit();
                quit();
            });
            return;
        }
        quit();
    }

    // × を押したとき（仕様書 2.37）
    void closeRequested()
    {
        // 前回の案内に答える前はまだ動いていない。しまうと音が出ないままトレイに入る（0.31・C6）
        if (core_ == nullptr || !core_->hasStarted() || !core_->trayOnClose() || tray_ == nullptr) {
            requestQuit();
            return;
        }
        window_->setVisible(false);
        core_->hideVstWindows();
        unleashing::AppLog::instance().write("hidden in the tray");
        if (!core_->trayNoticeShown()) {
            tray_->showInfoBubble("Unleashing", ui::ja("タスクトレイにしまいました。終わるときはアイコンを右クリックして「終了」を選んでください"));
            core_->markTrayNoticeShown();
        }
    }

    // タスクバーの点滅とトレイの印。窓が前にあれば点滅させない。窓を前に出したら Windows が点滅を止める
    void setAttention(bool on)
    {
        if (window_ == nullptr)
            return;
        if (on && window_->isActiveWindow() && window_->isVisible())
            on = false;
        if (on == attention_)
            return;
        attention_ = on;
        if (auto* hwnd = static_cast<HWND>(window_->getWindowHandle())) {
            FLASHWINFO info{};
            info.cbSize = sizeof(info);
            info.hwnd = hwnd;
            info.dwFlags = on ? (FLASHW_TRAY | FLASHW_TIMERNOFG) : FLASHW_STOP;
            FlashWindowEx(&info);
        }
        if (tray_ != nullptr)
            tray_->setAlert(on);
    }
    bool attention_ = false;

    void showWindow()
    {
        if (window_ == nullptr)
            return;
        setAttention(false);
        const bool wasHidden = !window_->isVisible();
        window_->setVisible(true);
        window_->setMinimised(false);
        window_->toFront(true);
        unleashing::tintTitleBar(*window_);
        if (wasHidden && core_ != nullptr) {
            core_->showVstWindows();
            unleashing::AppLog::instance().write("shown from the tray");
        }
    }

    void setTrayShown(bool on)
    {
        if (!on) {
            tray_.reset();
            // しまっている間に切ったら（設定は窓の中なので普通はない）窓を出す
            if (window_ != nullptr && !window_->isVisible())
                showWindow();
            return;
        }
        if (tray_ == nullptr) {
            tray_ = std::make_unique<TrayIcon>([this] { showWindow(); }, [this] { requestQuit(); }, [this] { return core_ != nullptr ? core_->topInfo().problem : juce::String(); });
            tray_->setAlert(attention_);
        }
    }

    std::unique_ptr<ui::Look> look_;
    std::unique_ptr<unleashing::AppCore> core_;
    std::unique_ptr<MainWindow> window_;
    std::unique_ptr<TrayIcon> tray_;
};

START_JUCE_APPLICATION(UnleashingApplication)
