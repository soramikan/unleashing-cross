#include "../PluginHost.h"

namespace unleashing {

class MacPluginScan final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "Unleashing Plugin Scanner"; }
    const juce::String getApplicationVersion() override { return UNLEASHING_VERSION; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();
        const int result = args.size() == 3 && args[0] == "--scan-one"
            ? PluginHost().runScanChild(args[1], juce::File(args[2])) : 2;
        setApplicationReturnValue(result);
        quit();
    }

    void shutdown() override {}
};

}

START_JUCE_APPLICATION(unleashing::MacPluginScan)
