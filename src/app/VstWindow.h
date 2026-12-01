// VST の画面を出す窓（仕様書 2.24・9.4）。本体と試験（test_vst）で同じものを使う
#pragma once

#include <JuceHeader.h>

#include <functional>
#include <memory>

#include "AppFiles.h"
#include "HangWatch.h"
#include "TitleBarTint.h"
#include "VstChain.h"
#include "ui/Theme.h"

namespace unleashing {

// exe の場所に英数字以外があるか。Waves の V15 以降は、そういう場所では本来の画面を出せない（仕様書 2.58・2026-11-09 に再現）
inline bool pathHasNonAscii(const juce::String& path)
{
    for (auto text = path.getCharPointer(); !text.isEmpty(); ++text)
        if (*text > 0x7e)
            return true;
    return false;
}

inline bool exeFolderHasNonAscii()
{
    return pathHasNonAscii(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName());
}

// 本来の画面を出せなかったときの窓。つまみだけの窓の上に理由と直し方を出す（仕様書 2.58）
class FallbackEditor final : public juce::AudioProcessorEditor {
public:
    static juce::String noticeFor(bool nonAsciiFolder)
    {
        return nonAsciiFolder ? lang::tr("Unleashing を置いたフォルダーの場所に日本語や記号が入っていると、一部の VST は本来の画面で開けません。C:\\Unleashing のように英数字だけの場所へフォルダーごと移してください。設定とセーブデータは残ります。")
                              : lang::tr("この VST の画面を開けなかったので、つまみだけで開いています。");
    }

    FallbackEditor(juce::AudioProcessor& processor, const juce::String& notice) : juce::AudioProcessorEditor(processor), inner_(processor), notice_(notice)
    {
        addAndMakeVisible(inner_);
        const int width = juce::jmax(inner_.getWidth(), kMinWidth);
        // 文字の折り返しは幅で決まる
        juce::AttributedString text;
        text.append(notice_, ui::uiFont(13.0f), juce::Colours::black);
        juce::TextLayout layout;
        layout.createLayout(text, static_cast<float>(width - kPad * 2));
        noticeHeight_ = static_cast<int>(std::ceil(layout.getHeight())) + kPad * 2;
        setSize(width, noticeHeight_ + inner_.getHeight());
    }

    const juce::String& notice() const { return notice_; }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xfffff4d6));
        g.setColour(juce::Colours::black);
        g.setFont(ui::uiFont(13.0f));
        ui::fitFittedText(g, notice_, getLocalBounds().removeFromTop(noticeHeight_).reduced(kPad), juce::Justification::centredLeft, 8, 1.0f);
    }

    void resized() override { inner_.setBounds(getLocalBounds().withTrimmedTop(noticeHeight_)); }

private:
    static constexpr int kPad = 8;
    static constexpr int kMinWidth = 420;
    juce::GenericAudioProcessorEditor inner_;
    juce::String notice_;
    int noticeHeight_ = 40;
};

class VstWindow final : public juce::DocumentWindow {
public:
    VstWindow(std::shared_ptr<VstSlot> slot, std::function<void()> onClose)
        : juce::DocumentWindow(slot->description.name, ui::colour::window, juce::DocumentWindow::closeButton), slot_(std::move(slot)), onClose_(std::move(onClose))
    {
        setUsingNativeTitleBar(true);
        slot_->windowOpened();
        auto* instance = slot_->instance();
        // VST が C++ の例外を投げても本体ごと落ちないように受け止めて、つまみだけの窓にする（2.24）
        juce::AudioProcessorEditor* editor = nullptr;
        try {
            editor = instance->createEditorIfNeeded();
        } catch (...) {
            AppLog::instance().write("plugin threw while creating its window: " + slot_->description.name);
            editor = nullptr;
        }
        if (editor == nullptr) {
            AppLog::instance().write("plugin gave no window, showing the knobs: " + slot_->description.name);
            showFallback(*instance);
            return;
        }
        // VST3 の画面は、窓を表示したときに組み立てる（attached）。ここで投げる VST もある
        if (show(editor))
            return;
        AppLog::instance().write("plugin threw while showing its window: " + slot_->description.name + (thrown_.isNotEmpty() ? " (" + thrown_ + ")" : juce::String()));
        threwWhileShowing_ = true;
        // 組み立てかけの画面を外してから、つまみだけの窓で出し直す
        try {
            clearContentComponent();
        } catch (...) {
        }
        setVisible(false);
        showFallback(*instance);
    }

    static bool& offscreenForTest()
    {
        static bool offscreen = false;
        return offscreen;
    }

    // 試験から変える。exe の場所は変えられないので
    static int& folderCaseForTest()
    {
        static int value = -1;   // −1 は本物の場所を見る
        return value;
    }

    ~VstWindow() override
    {
        HangWatch::Doing doing("closing the window of " + slot_->description.name);
        clearContentComponent();
        slot_->windowClosed();
    }

    void closeButtonPressed() override
    {
        if (onClose_)
            onClose_();
    }

    float getDesktopScaleFactor() const override { return 1.0f; }

    // 試験用。VST が窓を表示する途中で例外を投げて、つまみだけの窓に替えたか
    bool threwWhileShowing() const { return threwWhileShowing_; }
    // 試験用。つまみだけの窓に出している知らせ。本来の画面なら空
    juce::String noticeShown() const
    {
        if (const auto* fallback = dynamic_cast<const FallbackEditor*>(getContentComponent()))
            return fallback->notice();
        return {};
    }

private:
    void showFallback(juce::AudioProcessor& instance)
    {
        const int folderCase = folderCaseForTest();
        const bool nonAscii = folderCase >= 0 ? folderCase != 0 : exeFolderHasNonAscii();
        // つまみだけの窓も VST のつまみを読むので、ここでも投げることがある。受け止めて空の窓を出す。閉じられないと次に開けない
        FallbackEditor* fallback = nullptr;
        try {
            fallback = new FallbackEditor(instance, FallbackEditor::noticeFor(nonAscii));
        } catch (...) {
            AppLog::instance().write("plugin threw while making the knobs window: " + slot_->description.name);
        }
        if (fallback != nullptr && show(fallback))
            return;
        centreWithSize(360, 120);
        if (offscreenForTest())
            setTopLeftPosition(-20000, -20000);
        setVisible(true);
    }

    // 窓に載せて表示する。途中で例外が出たら false
    bool show(juce::AudioProcessorEditor* editor)
    {
        try {
            setContentOwned(editor, true);
            setResizable(editor->isResizable(), false);
            centreWithSize(getWidth(), getHeight());
            if (offscreenForTest())
                setTopLeftPosition(-20000, -20000);   // 耐久試験で、使っている人の画面の邪魔をしない
            setVisible(true);
            tintTitleBar(*this);   // タイトルバーをスキンに合わせる（仕様書 2.50）
            return true;
        } catch (const std::exception& e) {
            thrown_ = juce::String::fromUTF8(e.what());
            return false;
        } catch (...) {
            return false;
        }
    }

    std::shared_ptr<VstSlot> slot_;
    std::function<void()> onClose_;
    juce::String thrown_;
    bool threwWhileShowing_ = false;
};

} // namespace unleashing
