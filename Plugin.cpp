#include <JuceHeader.h>

struct Grain { bool active = false; double pos = 0, step = 1; int age = 0, len = 1, note = 0; float amp = 0, left = 1, right = 1; };

class SimpleGrain : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState params;
    juce::AudioFormatManager formats;

    SimpleGrain()
        : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          params(*this, nullptr, "PARAMS", layout())
    { formats.registerBasicFormats(); }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        auto add = [&l](const char* id, const char* name, float lo, float hi, float def) {
            l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{id, 1}, name, lo, hi, def)); };
        add("position", "Position", 0.0f, 1.0f, 0.25f);
        add("size", "Size (ms)", 10.0f, 500.0f, 100.0f);
        add("density", "Density (Hz)", 1.0f, 100.0f, 25.0f);
        add("spray", "Spray", 0.0f, 1.0f, 0.05f);
        add("pitch", "Pitch (st)", -24.0f, 24.0f, 0.0f);
        add("gain", "Gain", 0.0f, 1.0f, 0.5f);
        add("pan", "Pan Spread", 0.0f, 1.0f, 0.7f);
        return l;
    }

    bool load(const juce::File& f)
    {
        std::unique_ptr<juce::AudioFormatReader> r(formats.createReaderFor(f));
        if (r == nullptr || r->lengthInSamples < 2) return false;
        const int n = (int) juce::jmin<juce::int64>(r->lengthInSamples, (juce::int64) (r->sampleRate * 60)); // 最大60秒
        juce::AudioBuffer<float> temp((int) juce::jmin(2u, r->numChannels), n);
        r->read(&temp, 0, n, 0, true, true);
        {
            const juce::SpinLock::ScopedLockType sl(lock);
            std::swap(sample, temp);
            sourceRate = r->sampleRate;
            for (auto& g : grains) g.active = false;
        }
        params.state.setProperty("file", f.getFullPathName(), nullptr);
        return true;
    }

    void prepareToPlay(double sr, int) override
    {
        rate = sr;
        for (auto& g : grains) g.active = false;
        for (int i = 0; i < 128; ++i) { held[i] = false; wait[i] = 0; }
    }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        out.clear();
        const juce::SpinLock::ScopedTryLockType sl(lock);
        auto it = midi.begin();
        for (int i = 0; i < out.getNumSamples(); ++i)
        {
            for (; it != midi.end() && (*it).samplePosition <= i; ++it)
            {
                const auto m = (*it).getMessage();
                if (m.isNoteOn()) { held[m.getNoteNumber()] = true; wait[m.getNoteNumber()] = 0; }
                else if (m.isNoteOff()) held[m.getNoteNumber()] = false;
                else if (m.isAllNotesOff() || m.isAllSoundOff()) for (auto& h : held) h = false;
            }
            if (! sl.isLocked() || sample.getNumSamples() < 2) continue;

            for (int n = 0; n < 128; ++n)
                if (held[n] && --wait[n] <= 0) { spawn(n); wait[n] = (int) (rate / value("density")); }

            const int len = sample.getNumSamples();
            const float gain = value("gain");
            for (auto& g : grains)
            {
                if (! g.active) continue;
                const int a = (int) g.pos, b = (a + 1) % len;
                const float frac = (float) (g.pos - a);
                const float window = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::twoPi * g.age / g.len);
                for (int ch = 0; ch < out.getNumChannels(); ++ch)
                {
                    const float* s = sample.getReadPointer(juce::jmin(ch, sample.getNumChannels() - 1));
                    out.addSample(ch, i, (s[a] + frac * (s[b] - s[a])) * window * g.amp * gain * (ch == 0 ? g.left : g.right));
                }
                g.pos = std::fmod(g.pos + g.step, (double) len);
                if (++g.age >= g.len) g.active = false;
            }
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "SimpleGrain"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.5; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& data) override
    { if (auto xml = params.copyState().createXml()) copyXmlToBinary(*xml, data); }

    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
        {
            params.replaceState(juce::ValueTree::fromXml(*xml));
            const juce::File f(params.state.getProperty("file").toString());
            if (f.existsAsFile()) load(f);
        }
    }

private:
    float value(const char* id) const { return params.getRawParameterValue(id)->load(); }

    void spawn(int note)
    {
        for (auto& g : grains)
        {
            if (g.active) continue;
            const int len = sample.getNumSamples();
            double start = value("position") + (random.nextDouble() - 0.5) * value("spray");
            start -= std::floor(start);
            g.pos = juce::jmin(start * len, (double) len - 1);
            g.step = std::pow(2.0, (note - 60 + value("pitch")) / 12.0) * sourceRate / rate;
            g.len = juce::jmax(2, (int) (value("size") * 0.001 * rate));
            g.age = 0;
            // グレインごとに定位をランダムに決める（等パワー、中央で左右とも1）
            const float pan = (random.nextFloat() * 2.0f - 1.0f) * value("pan");
            const float angle = (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
            g.left = std::cos(angle) * juce::MathConstants<float>::sqrt2;
            g.right = std::sin(angle) * juce::MathConstants<float>::sqrt2;
            g.note = note;
            // 重なりが多いほど1粒を小さくする
            g.amp = 1.0f / std::sqrt(juce::jmax(1.0f, value("density") * value("size") * 0.001f));
            g.active = true;
            return;
        }
    }

    juce::AudioBuffer<float> sample;
    juce::SpinLock lock;
    juce::Random random;
    Grain grains[256];
    bool held[128] = {};
    int wait[128] = {};
    double rate = 44100, sourceRate = 44100;
};

class Editor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget
{
public:
    explicit Editor(SimpleGrain& p) : AudioProcessorEditor(p), proc(p)
    {
        const char* ids[] = { "position", "size", "density", "spray", "pitch", "gain", "pan" };
        for (int i = 0; i < 7; ++i)
        {
            knobs[i].setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 18);
            labels[i].setText(proc.params.getParameter(ids[i])->getName(32), juce::dontSendNotification);
            labels[i].setJustificationType(juce::Justification::centred);
            addAndMakeVisible(knobs[i]);
            addAndMakeVisible(labels[i]);
            links[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.params, ids[i], knobs[i]);
        }
        button.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Sample", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                 [this](const juce::FileChooser& c) { if (c.getResult().existsAsFile()) open(c.getResult()); });
        };
        const juce::File current(proc.params.state.getProperty("file").toString());
        if (current.existsAsFile()) button.setButtonText(current.getFileName());
        addAndMakeVisible(button);
        setSize(560, 170);
    }
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff2b2b2b)); }
    void resized() override
    {
        button.setBounds(10, 10, getWidth() - 20, 30);
        for (int i = 0; i < 7; ++i)
        {
            labels[i].setBounds(i * 80, 50, 80, 20);
            knobs[i].setBounds(i * 80, 70, 80, 90);
        }
    }
    bool isInterestedInFileDrag(const juce::StringArray&) override { return true; }
    void filesDropped(const juce::StringArray& files, int, int) override { open(juce::File(files[0])); }

private:
    void open(const juce::File& f) { if (proc.load(f)) button.setButtonText(f.getFileName()); }

    SimpleGrain& proc;
    juce::TextButton button { "Load sample (or drop a file here)" };
    juce::Slider knobs[7];
    juce::Label labels[7];
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> links[7];
    std::unique_ptr<juce::FileChooser> chooser;
};

juce::AudioProcessorEditor* SimpleGrain::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SimpleGrain(); }
