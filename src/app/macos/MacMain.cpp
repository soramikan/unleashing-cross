#include "MacMixerModel.h"
#include "../ui/MainComponent.h"

namespace unleashing {

class MacWindow final : public juce::DocumentWindow {
public:
    explicit MacWindow(MacMixerModel& model)
        : juce::DocumentWindow("Unleashing Cross", ui::colour::window, closeButton | minimiseButton),
          model_(model), main_(model), content_(main_)
    {
        setUsingNativeTitleBar(true);
        applyWindowSettings();
        setContentNonOwned(&content_, true);
        model_.onWindowSettings = [this] { applyWindowSettings(); };
        content_.onSizeChanged = [this] { setContentComponentSize(content_.getWidth(), content_.getHeight()); };
        centreWithSize(getWidth(), getHeight());
        main_.startUpdates();
        setVisible(true);
    }

    ~MacWindow() override
    {
        model_.onWindowSettings = {};
        main_.stopUpdates();
        clearContentComponent();
    }

    void closeButtonPressed() override { juce::JUCEApplication::quit(); }

private:
    void applyWindowSettings()
    {
        setAlwaysOnTop(model_.alwaysOnTop());
        setAlpha(model_.translucent() ? ui::kTranslucentAlpha : 1.0f);
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
            const auto area = display->userBounds;
            const double fit = juce::jmax(0.5, (area.getHeight() - 48.0) / ui::MainComponent::kHeight);
            const double wanted = model_.displayScale() > 0.0 ? model_.displayScale() : 1.0;
            const double scale = std::min(fit, wanted);
            main_.setMaxWidth(juce::roundToInt(area.getWidth() / scale));
            content_.setDisplayScale(scale);
            if (getContentComponent() == &content_)
                setContentComponentSize(content_.getWidth(), content_.getHeight());
            if (isVisible())
                centreWithSize(getWidth(), getHeight());
        }
    }

    MacMixerModel& model_;
    ui::MainComponent main_;
    ui::ScaledContent content_;
};

class MacApplication final : public juce::JUCEApplication, private juce::Timer {
public:
    const juce::String getApplicationName() override { return "Unleashing Cross"; }
    const juce::String getApplicationVersion() override { return UNLEASHING_VERSION; }
    bool moreThanOneInstanceAllowed() override
    {
        const auto args = getCommandLineParameterArray();
        return args.contains("--data");
    }

    void initialise(const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();
        const auto folder = MacMixerModel::dataFolder(args);
        lang::setCurrent(lang::chooseAtStart(args, folder));
        ui::loadImportedSkins(folder.getChildFile("skins"));
        model_ = std::make_shared<MacMixerModel>(folder, MacMixerModel::sendToObs(args));
        lang::Lang overrideLanguage;
        const int languageAt = args.indexOf("--lang");
        if (languageAt < 0 || !lang::parse(args[languageAt + 1], overrideLanguage))
            lang::setCurrent(static_cast<lang::Lang>(model_->languageChoice()));
        ui::applySkin(model_->skin());
        look_.applyColours();
        juce::LookAndFeel::setDefaultLookAndFeel(&look_);
        window_ = std::make_unique<MacWindow>(*model_);
        model_->restoreDevice();
        const int reportAt = args.indexOf("--audio-report");
        if (reportAt >= 0 && reportAt + 1 < args.size()) {
            auto file = juce::File::getCurrentWorkingDirectory().getChildFile(args[reportAt + 1]);
            report_ = file.createOutputStream();
            if (report_ != nullptr && report_->openedOk())
                startTimerHz(1);
        }
    }

    void shutdown() override
    {
        stopTimer();
        window_.reset();
        model_.reset();
        report_.reset();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }

private:
    void timerCallback() override
    {
        report_->writeText(juce::JSON::toString(model_->audioReport(), true) + "\n", false, false, "\n");
        report_->flush();
    }

    ui::Look look_;
    std::shared_ptr<MacMixerModel> model_;
    std::unique_ptr<MacWindow> window_;
    std::unique_ptr<juce::FileOutputStream> report_;
};

} // namespace unleashing

START_JUCE_APPLICATION(unleashing::MacApplication)
