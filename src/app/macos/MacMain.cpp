#include "MacMixerModel.h"
#include "../ui/MainComponent.h"

namespace unleashing {

class MacWindow final : public juce::DocumentWindow {
public:
    explicit MacWindow(ui::MixerModel& model)
        : juce::DocumentWindow("Unleashing Cross", ui::colour::window, closeButton | minimiseButton),
          main_(model), content_(main_)
    {
        setUsingNativeTitleBar(true);
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
            const auto area = display->userBounds;
            const double scale = juce::jlimit(0.5, 1.0, (area.getHeight() - 48.0) / ui::MainComponent::kHeight);
            main_.setMaxWidth(juce::roundToInt(area.getWidth() / scale));
            content_.setDisplayScale(scale);
        }
        setContentNonOwned(&content_, true);
        content_.onSizeChanged = [this] { setContentComponentSize(content_.getWidth(), content_.getHeight()); };
        centreWithSize(getWidth(), getHeight());
        main_.startUpdates();
        setVisible(true);
    }

    ~MacWindow() override
    {
        main_.stopUpdates();
        clearContentComponent();
    }

    void closeButtonPressed() override { juce::JUCEApplication::quit(); }

private:
    ui::MainComponent main_;
    ui::ScaledContent content_;
};

class MacApplication final : public juce::JUCEApplication, private juce::Timer {
public:
    const juce::String getApplicationName() override { return "Unleashing Cross"; }
    const juce::String getApplicationVersion() override { return UNLEASHING_VERSION; }
    bool moreThanOneInstanceAllowed() override { return false; }

    void initialise(const juce::String&) override
    {
        lang::setCurrent(lang::fromWindows());
        ui::applySkin(ui::skinIndexOf("classic"));
        juce::LookAndFeel::setDefaultLookAndFeel(&look_);
        model_ = std::make_shared<MacMixerModel>();
        window_ = std::make_unique<MacWindow>(*model_);
        const auto args = getCommandLineParameterArray();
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
