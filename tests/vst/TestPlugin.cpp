// 試験用の VST3。動きは保存データの文字列で決める。製品には含めない。
// 例："gain=0.5;clip=0.25;latency=480;nanAfter=100;hangAfter=50"
#include <JuceHeader.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif

namespace {

// 環境変数に自分の名前が入っていたら、壊れた動きをする
bool namedIn(const char* variable)
{
   #if JUCE_WINDOWS
    char value[128] = {};
    GetEnvironmentVariableA(variable, value, sizeof value);
    return std::strcmp(value, JucePlugin_Name) == 0;
   #else
    const auto* value = std::getenv(variable);
    return value != nullptr && std::strcmp(value, JucePlugin_Name) == 0;
   #endif
}

// 作るときの動きの指定。VST は C ランタイムを別に持つので、プロセスの環境変数を直接読む
juce::String configFromEnvironment()
{
   #if JUCE_WINDOWS
    char value[512] = {};
    GetEnvironmentVariableA("UNL_TEST_CONFIG", value, sizeof value);
    return juce::String(value);
   #else
    const auto* value = std::getenv("UNL_TEST_CONFIG");
    return value != nullptr ? juce::String::fromUTF8(value) : juce::String();
   #endif
}

[[noreturn]] void crashNow()
{
   #if JUCE_WINDOWS
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    TerminateProcess(GetCurrentProcess(), 0xC0000005);
   #endif
    std::abort();
}

// 調べる段階で落ちる・固まる VST の試験。DLL を読み込んだ瞬間に動く
struct LoadTimeBehaviour {
    LoadTimeBehaviour()
    {
        if (namedIn("UNL_TEST_CRASH_ON_SCAN"))
            crashNow();
        if (namedIn("UNL_TEST_HANG_ON_SCAN")) {
            for (;;)
                juce::Thread::sleep(1000);
        }
    }
} loadTimeBehaviour;

// 窓に載ったとき・窓から外れたときに C++ の例外を投げる画面（仕様書 2.24。Clarity Vx V17 の報告）。
// VST3 の attached と removed の中で、画面が窓に載り外れするのに合わせて投げる
class TestEditor final : public juce::AudioProcessorEditor {
public:
    explicit TestEditor(juce::AudioProcessor& p) : juce::AudioProcessorEditor(p) { setSize(240, 120); }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::darkgrey); }

    void parentHierarchyChanged() override
    {
        const bool onDesktop = getPeer() != nullptr;
        if (onDesktop && !onDesktop_) {
            onDesktop_ = true;
            if (namedIn("UNL_TEST_THROW_ON_ATTACH"))
                throw std::runtime_error("test plugin threw while its view was attached");
        } else if (!onDesktop && onDesktop_) {
            onDesktop_ = false;
            if (namedIn("UNL_TEST_THROW_ON_REMOVE"))
                throw std::runtime_error("test plugin threw while its view was removed");
        }
    }

private:
    bool onDesktop_ = false;
};

} // namespace

class TestProcessor final : public juce::AudioProcessor {
#if UNL_TEST_MULTI_OUT
    // 出力が 10 組ある VST。SYNCROOM の VST3 1.1.2 と同じ形（仕様書 2.75）
    static BusesProperties multiOutBuses()
    {
        auto p = BusesProperties().withInput("In", juce::AudioChannelSet::stereo(), true).withOutput("Out", juce::AudioChannelSet::stereo(), true);
        for (int i = 2; i <= 10; ++i)
            p = p.withOutput("Out " + juce::String(i), juce::AudioChannelSet::stereo(), true);
        return p;
    }
#endif

public:
    TestProcessor()
#if UNL_TEST_MULTI_OUT
        : AudioProcessor(multiOutBuses())
#elif UNL_TEST_MONO_ONLY
        : AudioProcessor(BusesProperties().withInput("In", juce::AudioChannelSet::mono(), true).withOutput("Out", juce::AudioChannelSet::mono(), true))
#elif UNL_TEST_SIDECHAIN
        // 1 は最初からサイドチェインが有効、2 は最初は無効の VST（仕様書 9.5）
        : AudioProcessor(BusesProperties().withInput("In", juce::AudioChannelSet::stereo(), true).withInput("Side", juce::AudioChannelSet::stereo(), UNL_TEST_SIDECHAIN == 1).withOutput("Out", juce::AudioChannelSet::stereo(), true))
#else
        : AudioProcessor(BusesProperties().withInput("In", juce::AudioChannelSet::stereo(), true).withOutput("Out", juce::AudioChannelSet::stereo(), true))
#endif
    {
        // 読み込みで落ちる VST の試験（仕様書 9.4）
        if (namedIn("UNL_TEST_CRASH_ON_LOAD"))
            crashNow();
#if UNL_TEST_HAS_BYPASS
        addParameter(bypass_ = new juce::AudioParameterBool(juce::ParameterID("bypass", 1), "Bypass", false));
#endif
#if UNL_TEST_SELF_MOVING
        // 音を流すと中身が動く VST の試験（仕様書 11.1）。つまみの値は全部、保存の中身に入る
        addParameter(threshold_ = new juce::AudioParameterFloat(juce::ParameterID("threshold", 1), "Threshold", 0.0f, 1.0f, 0.5f));
        addParameter(reduction_ = new juce::AudioParameterFloat(juce::ParameterID("reduction", 1), "Reduction", 0.0f, 1.0f, 0.5f));
        addParameter(meter_ = new juce::AudioParameterFloat(juce::ParameterID("meter", 1), "Meter", 0.0f, 1.0f, 0.0f));
#endif
        config_ = configFromEnvironment();
        applyConfig();
    }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    // 画面は窓の例外の試験のときだけ持つ。ほかの試験はつまみだけの窓のまま
    bool hasEditor() const override { return namedIn("UNL_TEST_THROW_ON_ATTACH") || namedIn("UNL_TEST_THROW_ON_REMOVE"); }
    juce::AudioProcessorEditor* createEditor() override { return hasEditor() ? new TestEditor(*this) : nullptr; }

    bool isBusesLayoutSupported(const BusesLayout& l) const override
    {
#if UNL_TEST_MONO_ONLY
        return l.getMainInputChannelSet() == juce::AudioChannelSet::mono() && l.getMainOutputChannelSet() == juce::AudioChannelSet::mono();
#else
        return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
#endif
    }

#if UNL_TEST_HAS_BYPASS
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypass_; }
#endif

    void prepareToPlay(double, int) override
    {
        // C++ の例外を投げる VST の試験（仕様書 2.24。Clarity Vx V17 で本体が abort した報告）
        if (namedIn("UNL_TEST_THROW_ON_PREPARE"))
            throw std::runtime_error("test plugin threw in prepareToPlay");
        throwOnProcess_ = namedIn("UNL_TEST_THROW_ON_PROCESS");
        applyConfig();
        for (auto& b : delay_)
            b.assign(1 << 18, 0.0f);
        write_ = 0;
        blocks_ = 0;
    }

    void releaseResources() override {}

    void reset() override
    {
        // 再開の試験のため、壊れた後に初期化されたら壊れた動きをやめる
        if (nanAfter_ > 0 && blocks_ > nanAfter_)
            nanDisabled_ = true;
        blocks_ = 0;
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        if (throwOnProcess_)
            throw std::runtime_error("test plugin threw in processBlock");
#if UNL_TEST_HAS_BYPASS
        // JUCE の VST3 は bypass を自前で持つ VST に processBlock だけを呼ぶ
        if (bypass_->get()) {
            processBlockBypassed(buffer, midi);
            return;
        }
#else
        juce::ignoreUnused(midi);
#endif
        ++blocks_;
        if (hangAfter_ > 0 && blocks_ > hangAfter_) {
            volatile int spin = 0;
            for (;;)
                spin = spin + 1;
        }
#if UNL_TEST_SELF_MOVING
        // adaptive=1 はノイズを追うモードの真似。中身とつまみが自分で動いて、本体に知らせる
        if (adaptive_ && blocks_ % 40 == 0) {
            ++learned_;
            threshold_->setValueNotifyingHost(static_cast<float>(learned_ % 100) / 100.0f);
        }
        // meter=1 はメーターの真似。中身は変わらず、知らせだけが続く
        if (meterOn_)
            meter_->setValueNotifyingHost(static_cast<float>(blocks_ % 100) / 100.0f);
#endif
        const int n = buffer.getNumSamples();
        const bool makeNan = !nanDisabled_ && nanAfter_ > 0 && blocks_ > nanAfter_ && (nanFor_ <= 0 || blocks_ <= nanAfter_ + nanFor_);
        const int channels = juce::jmin(2, getMainBusNumOutputChannels());
        for (int c = 0; c < channels; ++c) {
            auto* d = buffer.getWritePointer(c);
            auto& dl = delay_[static_cast<size_t>(c)];
            size_t w = write_;
            for (int i = 0; i < n; ++i) {
                dl[w & (dl.size() - 1)] = d[i];
                float v = dl[(w - static_cast<size_t>(latency_)) & (dl.size() - 1)];
                if (clip_ > 0.0f)
                    v = juce::jlimit(-clip_, clip_, v);
                v *= gain_;
                d[i] = makeNan ? std::nanf("") : v;
                ++w;
            }
        }
        write_ += static_cast<size_t>(n);
#if UNL_TEST_MULTI_OUT
        // 2 組目から先には目印の音を書く。本体がそれを配信へ混ぜていないかを試験で見る
        for (int c = 2; c < buffer.getNumChannels(); ++c)
            juce::FloatVectorOperations::fill(buffer.getWritePointer(c), 0.5f, n);
#endif
#if UNL_TEST_SIDECHAIN
        // key=1 はサイドチェインの音をそのまま足す。届いているかを確かめるため
        if (keyGain_ > 0.0f && getBus(true, 1) != nullptr && getBus(true, 1)->isEnabled()) {
            auto side = getBusBuffer(buffer, true, 1);
            for (int c = 0; c < channels; ++c) {
                const auto* key = side.getReadPointer(juce::jmin(c, side.getNumChannels() - 1));
                auto* d = buffer.getWritePointer(c);
                for (int i = 0; i < n; ++i)
                    d[i] += key[i] * keyGain_;
            }
        }
#endif
    }

#if UNL_TEST_HAS_BYPASS
    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        const int n = buffer.getNumSamples();
        const int channels = juce::jmin(2, getMainBusNumOutputChannels());
        for (int c = 0; c < channels; ++c) {
            auto* d = buffer.getWritePointer(c);
            auto& dl = delay_[static_cast<size_t>(c)];
            size_t w = write_;
            for (int i = 0; i < n; ++i) {
                dl[w & (dl.size() - 1)] = d[i];
                d[i] = dl[(w - static_cast<size_t>(latency_)) & (dl.size() - 1)];
                ++w;
            }
        }
        write_ += static_cast<size_t>(n);
    }
#endif

    void getStateInformation(juce::MemoryBlock& out) override
    {
        if (namedIn("UNL_TEST_THROW_ON_STATE"))
            throw std::runtime_error("test plugin threw in getStateInformation");
        out.setSize(0);
        juce::MemoryOutputStream s(out, false);
        s.writeString(config_);
#if UNL_TEST_SELF_MOVING
        s.writeInt(learned_);
        s.writeFloat(threshold_->get());
        s.writeFloat(reduction_->get());
#endif
    }

    void setStateInformation(const void* data, int size) override
    {
        // 保存の中身を黙って受け付けない VST の試験（最終チェック 1 回目の C6。認証が切れた VST・版の違いで読めない VST）
        if (namedIn("UNL_TEST_IGNORE_STATE"))
            return;
        juce::MemoryInputStream s(data, static_cast<size_t>(size), false);
        config_ = s.readString();
#if UNL_TEST_SELF_MOVING
        learned_ = s.readInt();
        *threshold_ = s.readFloat();
        *reduction_ = s.readFloat();
#endif
        applyConfig();
    }

private:
    float valueOf(const char* key, float fallback) const
    {
        juce::StringArray parts;
        parts.addTokens(config_, ";", "");
        for (const auto& p : parts)
            if (p.startsWith(juce::String(key) + "="))
                return p.fromFirstOccurrenceOf("=", false, false).getFloatValue();
        return fallback;
    }

    void applyConfig()
    {
        gain_ = valueOf("gain", 1.0f);
        clip_ = valueOf("clip", 0.0f);
        latency_ = static_cast<int>(valueOf("latency", 0.0f));
        nanAfter_ = static_cast<long long>(valueOf("nanAfter", 0.0f));
        nanFor_ = static_cast<long long>(valueOf("nanFor", 0.0f));
        hangAfter_ = static_cast<long long>(valueOf("hangAfter", 0.0f));
        keyGain_ = valueOf("key", 0.0f);
#if UNL_TEST_SELF_MOVING
        adaptive_ = valueOf("adaptive", 0.0f) > 0.5f;
        meterOn_ = valueOf("meter", 0.0f) > 0.5f;
#endif
        setLatencySamples(latency_);
    }

    juce::String config_;
    float gain_ = 1.0f;
    float clip_ = 0.0f;
    int latency_ = 0;
    long long nanAfter_ = 0;
    long long nanFor_ = 0;
    bool nanDisabled_ = false;
    bool throwOnProcess_ = false;
    long long hangAfter_ = 0;
    long long blocks_ = 0;
    float keyGain_ = 0.0f;
    std::vector<float> delay_[2];
    size_t write_ = 0;
#if UNL_TEST_HAS_BYPASS
    juce::AudioParameterBool* bypass_ = nullptr;
#endif
#if UNL_TEST_SELF_MOVING
    juce::AudioParameterFloat* threshold_ = nullptr;
    juce::AudioParameterFloat* reduction_ = nullptr;
    juce::AudioParameterFloat* meter_ = nullptr;
    bool adaptive_ = false;
    bool meterOn_ = false;
    int learned_ = 0;
#endif
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new TestProcessor();
}
