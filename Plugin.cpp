#include <JuceHeader.h>

static constexpr float kRange = 2.0f;               // 波形に表示する秒数（Positionの最大）
static constexpr int kColumns = 360, kDots = 64;
static juce::String jp(const char* s) { return juce::String::fromUTF8(s); }
static juce::Font font(float h, int style = juce::Font::plain) { return juce::Font(juce::FontOptions("Meiryo UI", h, style)); }

struct Grain { bool active = false; double pos = 0, step = 1; int age = 0, len = 1; float amp = 0, left = 1, right = 1;
    // 水っぽさ用：音程の滑りと、粒ごとのバンドパスフィルター
    double glide = 1; float water = 0, g = 0.1f, k = 1, ic1[2] {}, ic2[2] {}; };

class SimpleGrain : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState params;
    std::atomic<float> peaks[kColumns] {}, dots[kDots] {};
    std::atomic<int> head { 0 };

    SimpleGrain()
        : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                          .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          params(*this, nullptr, "PARAMS", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        auto add = [&l](const char* id, const char* name, float lo, float hi, float def, float skew = 1.0f) {
            l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{id, 1}, name,
                  juce::NormalisableRange<float>(lo, hi, 0.0f, skew), def)); };
        add("size", "Size", 10.0f, 500.0f, 120.0f, 0.5f);
        add("density", "Density", 1.0f, 100.0f, 20.0f, 0.5f);
        add("pitch", "Pitch", -24.0f, 24.0f, 0.0f);
        add("position", "Position", 0.0f, 1.0f, 0.15f);
        add("spray", "Spray", 0.0f, 1.0f, 0.05f);
        add("pan", "Pan Spread", 0.0f, 1.0f, 0.5f);
        add("mix", "Mix", 0.0f, 1.0f, 0.5f);
        add("gain", "Gain", 0.0f, 2.0f, 1.0f);
        add("water", "Water", 0.0f, 1.0f, 0.6f);
        l.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"freeze", 1}, "Freeze", false));
        return l;
    }

    bool isBusesLayoutSupported(const BusesLayout& b) const override
    {
        const auto out = b.getMainOutputChannelSet();
        return out == b.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay(double sr, int) override
    {
        rate = sr;
        ring.setSize(2, (int) (sr * 4.0));
        ring.clear();
        write = wait = count = 0;
        peak = 0;
        for (auto& g : grains) g.active = false;
        for (auto& p : peaks) p = 0.0f;
        for (auto& d : dots) d = -1.0f;
        reverb.setSampleRate(sr);
        reverb.reset();
        mix.reset(sr, 0.02); gain.reset(sr, 0.02);
        mix.setCurrentAndTargetValue(value("mix"));
        gain.setCurrentAndTargetValue(value("gain"));
    }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int size = ring.getNumSamples(), chans = juce::jmin(2, buffer.getNumChannels());
        if (size == 0 || chans == 0) return;
        const bool freeze = value("freeze") > 0.5f;
        const int perColumn = juce::jmax(1, (int) (rate * kRange / kColumns));
        mix.setTargetValue(value("mix"));
        gain.setTargetValue(value("gain"));

        const float water = value("water");
        juce::Reverb::Parameters rv;
        rv.roomSize = 0.75f; rv.damping = 0.25f; rv.width = 1.0f;
        rv.dryLevel = 0.5f;               // JUCE側で2倍されるので原寸
        rv.wetLevel = 0.2f * water;
        reverb.setParameters(rv);

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float inL = buffer.getSample(0, i), inR = buffer.getSample(chans - 1, i);
            if (! freeze)
            {
                ring.setSample(0, write, inL);
                ring.setSample(1, write, inR);
                peak = juce::jmax(peak, std::abs(inL), std::abs(inR));
                if (++count >= perColumn)
                {
                    const int h = head.load();
                    peaks[h] = peak;
                    head = (h + 1) % kColumns;
                    peak = 0; count = 0;
                }
                write = (write + 1) % size;
            }

            if (--wait <= 0)
            {
                spawn(freeze);
                // 水が多いほど、粒の間隔を不規則にする
                const float jitter = 1.0f + water * (random.nextFloat() * 1.6f - 0.8f);
                wait = juce::jmax(1, (int) (rate / value("density") * jitter));
            }

            float wet[2] = { 0, 0 };
            for (auto& g : grains)
            {
                if (! g.active) continue;
                const int a = (int) g.pos, b = (a + 1) % size;
                const float frac = (float) (g.pos - a);
                const float t = (float) g.age / (float) g.len;
                const float hann = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::twoPi * t);
                // 水滴の形：すぐ立ち上がって、すっと消える
                const float drop = juce::jmin(1.0f, t * 12.0f) * std::exp(-3.5f * t) * (1.0f - t) * 1.6f;
                const float env = (hann + g.water * (drop - hann)) * g.amp;
                const float a1 = 1.0f / (1.0f + g.g * (g.g + g.k)), a2 = g.g * a1, a3 = g.g * a2;
                for (int ch = 0; ch < chans; ++ch)
                {
                    const float* s = ring.getReadPointer(ch);
                    const float pan = chans == 1 ? 1.0f : (ch == 0 ? g.left : g.right);
                    const float x = s[a] + frac * (s[b] - s[a]);
                    const float v3 = x - g.ic2[ch];
                    const float v1 = a1 * g.ic1[ch] + a2 * v3;
                    const float v2 = g.ic2[ch] + a2 * g.ic1[ch] + a3 * v3;
                    g.ic1[ch] = 2.0f * v1 - g.ic1[ch];
                    g.ic2[ch] = 2.0f * v2 - g.ic2[ch];
                    const float band = g.k * v1;
                    const float out = x + g.water * (band * 2.2f + x * 0.25f - x);
                    wet[ch] += out * env * pan;
                }
                g.pos = std::fmod(g.pos + g.step, (double) size);
                g.step *= g.glide;
                g.g = juce::jmin(2.0f, g.g * (float) g.glide);
                if (++g.age >= g.len) g.active = false;
            }

            if (chans == 2) reverb.processStereo(&wet[0], &wet[1], 1);
            else            reverb.processMono(&wet[0], 1);

            const float m = mix.getNextValue(), v = gain.getNextValue();
            for (int ch = 0; ch < chans; ++ch)
                buffer.setSample(ch, i, ((ch == 0 ? inL : inR) * (1.0f - m) + wet[ch] * m) * v);
        }

        // 画面に出す粒の位置（今から何秒前かを0〜1で）
        for (int i = 0; i < kDots; ++i)
        {
            const auto& g = grains[i];
            float d = -1.0f;
            if (g.active) d = (float) (std::fmod(write - g.pos + size, (double) size) / (rate * kRange));
            dots[i] = d;
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "SimpleGrain"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 5.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& data) override
    { if (auto xml = params.copyState().createXml()) copyXmlToBinary(*xml, data); }
    void setStateInformation(const void* data, int size) override
    { if (auto xml = getXmlFromBinary(data, size)) params.replaceState(juce::ValueTree::fromXml(*xml)); }

private:
    float value(const char* id) const { return params.getRawParameterValue(id)->load(); }

    void spawn(bool freeze)
    {
        for (auto& g : grains)
        {
            if (g.active) continue;
            const int size = ring.getNumSamples();
            const float water = value("water");
            // ときどきオクターブや5度上の粒を混ぜて、キラッとさせる
            double semi = value("pitch");
            if (random.nextFloat() < water * 0.4f) semi += random.nextBool() ? 12.0 : 7.0;
            const double rise = water * (4.0 + 8.0 * random.nextDouble()); // 粒の中で上がる半音数
            g.step = juce::jmin(4.0, std::pow(2.0, semi / 12.0));
            const double endStep = juce::jmin(4.0, g.step * std::pow(2.0, rise / 12.0));
            g.len = juce::jmax(2, (int) (value("size") * (1.0f - 0.55f * water) * 0.001 * rate));
            g.glide = std::pow(endStep / g.step, 1.0 / g.len);
            const float cutoff = juce::jmin((float) (rate * 0.2), 400.0f * std::pow(10.0f, random.nextFloat())); // 400〜4000Hz
            g.g = std::tan(juce::MathConstants<float>::pi * cutoff / (float) rate);
            g.k = 1.0f / (1.5f + 5.0f * random.nextFloat());
            g.water = water;
            g.ic1[0] = g.ic1[1] = g.ic2[0] = g.ic2[1] = 0.0f;
            double back = value("position") + (random.nextDouble() - 0.5) * value("spray");
            back = juce::jlimit(0.0, 1.0, back) * kRange * rate;
            // 再生が録音位置を追い越さないようにする
            const double minBack = (freeze ? endStep : juce::jmax(0.0, endStep - 1.0)) * g.len + 2.0;
            back = juce::jmax(back, minBack);
            g.pos = std::fmod(write - back + size, (double) size);
            g.age = 0;
            const float angle = ((random.nextFloat() * 2.0f - 1.0f) * value("pan") + 1.0f)
                                * juce::MathConstants<float>::pi * 0.25f;
            g.left = std::cos(angle) * juce::MathConstants<float>::sqrt2;
            g.right = std::sin(angle) * juce::MathConstants<float>::sqrt2;
            g.amp = 1.0f / std::sqrt(juce::jmax(1.0f, value("density") * value("size") * 0.001f));
            g.active = true;
            return;
        }
    }

    juce::AudioBuffer<float> ring;
    juce::Random random;
    juce::Reverb reverb;
    Grain grains[kDots];
    juce::SmoothedValue<float> mix, gain;
    double rate = 44100;
    int write = 0, wait = 0, count = 0;
    float peak = 0;
};

static const juce::Colour kMint(0xff7df5cf), kAqua(0xff5fd4ff);

struct GlassLook : juce::LookAndFeel_V4
{
    GlassLook()
    {
        setColour(juce::Slider::textBoxTextColourId, juce::Colours::white);
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::TextButton::buttonColourId, juce::Colours::white.withAlpha(0.12f));
        setColour(juce::TextButton::buttonOnColourId, kAqua.withAlpha(0.75f));
        setColour(juce::TextButton::textColourOnId, juce::Colour(0xff06303a));
    }
    juce::Font getTextButtonFont(juce::TextButton&, int) override { return font(14.0f, juce::Font::bold); }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos,
                          float start, float end, juce::Slider& s) override
    {
        const auto area = juce::Rectangle<int>(x, y, w, h).toFloat();
        const float r = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f - 5.0f;
        const auto c = area.getCentre();
        const float angle = start + pos * (end - start);
        const float from = s.getMinimum() < 0 ? (start + end) * 0.5f : start;
        g.setColour(juce::Colours::white.withAlpha(0.10f));
        g.fillEllipse(c.x - r + 6, c.y - r + 6, (r - 6) * 2, (r - 6) * 2);
        juce::Path track, fill;
        track.addCentredArc(c.x, c.y, r, r, 0, start, end, true);
        fill.addCentredArc(c.x, c.y, r, r, 0, juce::jmin(from, angle), juce::jmax(from, angle), true);
        const juce::PathStrokeType stroke(5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        g.setColour(juce::Colours::white.withAlpha(0.18f));
        g.strokePath(track, stroke);
        g.setGradientFill(juce::ColourGradient(kMint, area.getX(), c.y, kAqua, area.getRight(), c.y, false));
        g.strokePath(fill, stroke);
        g.setColour(juce::Colours::white);
        g.drawLine({ c.getPointOnCircumference(r * 0.3f, angle), c.getPointOnCircumference(r - 8.0f, angle) }, 2.5f);
    }
};

struct Wave : juce::Component
{
    SimpleGrain& proc;
    explicit Wave(SimpleGrain& p) : proc(p) { setMouseCursor(juce::MouseCursor::LeftRightResizeCursor); }
    juce::RangedAudioParameter& position() { return *proc.params.getParameter("position"); }

    void paint(juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        const float w = b.getWidth(), mid = b.getCentreY();
        g.setColour(juce::Colours::white.withAlpha(0.10f));
        g.fillRoundedRectangle(b, 14.0f);

        const float spray = proc.params.getRawParameterValue("spray")->load();
        const float x = w * (1.0f - position().getValue());
        g.setColour(kMint.withAlpha(0.18f));
        g.fillRect(juce::Rectangle<float>(x - w * spray * 0.5f, 0, w * spray, b.getHeight()).getIntersection(b));

        const int head = proc.head.load();
        g.setGradientFill(juce::ColourGradient(kMint, 0, 0, kAqua, w, 0, false));
        for (int i = 0; i < kColumns; ++i)
        {
            const float amp = std::sqrt(juce::jmin(1.0f, proc.peaks[(head + i) % kColumns].load()));
            const float half = juce::jmax(0.5f, amp * (mid - 12.0f));
            g.fillRect(i * w / kColumns, mid - half, w / kColumns * 0.7f, half * 2);
        }

        g.setColour(juce::Colours::white);
        g.fillRect(juce::jlimit(0.0f, w - 2.0f, x - 1.0f), 0.0f, 2.0f, b.getHeight());
        for (int i = 0; i < kDots; ++i)
        {
            const float d = proc.dots[i].load();
            if (d >= 0.0f && d <= 1.0f)
                g.fillEllipse(w * (1.0f - d) - 3.0f, 26.0f + (i * 37) % (int) (b.getHeight() - 52), 6.0f, 6.0f);
        }

        g.setFont(font(12.0f));
        g.setColour(juce::Colours::white.withAlpha(0.8f));
        const auto text = getLocalBounds().reduced(10, 4);
        g.drawText(jp("2秒前"), text, juce::Justification::bottomLeft);
        g.drawText(jp("いま"), text, juce::Justification::bottomRight);
        g.drawText(jp("入力の波形　ドラッグで粒を取る位置を移動　●＝鳴っている粒"), text, juce::Justification::topLeft);
    }
    void set(float x) { position().setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, 1.0f - x / getWidth())); }
    void mouseDown(const juce::MouseEvent& e) override { position().beginChangeGesture(); set(e.position.x); }
    void mouseDrag(const juce::MouseEvent& e) override { set(e.position.x); }
    void mouseUp(const juce::MouseEvent&) override { position().endChangeGesture(); }
};

struct Info { const char *id, *name, *hint; int x; };
static const Info kInfo[9] = {
    { "size", "長さ", "1粒の長さ", 10 }, { "density", "密度", "1秒の粒の数", 100 }, { "pitch", "音程", "半音単位", 190 },
    { "position", "位置", "何秒前の音か", 290 }, { "spray", "ばらつき", "位置のランダムさ", 380 }, { "pan", "広がり", "左右に散らす", 470 },
    { "mix", "ミックス", "原音 ⇔ 粒", 570 }, { "gain", "音量", "全体の出力", 660 },
    { "water", "水", "水っぽさ", 760 } };

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(SimpleGrain& p) : AudioProcessorEditor(p), wave(p)
    {
        setLookAndFeel(&look);
        for (int i = 0; i < 9; ++i)
        {
            auto& k = knobs[i];
            const juce::String id = kInfo[i].id;
            k.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 84, 18);
            links[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(p.params, id, k);
            k.textFromValueFunction = [id](double v) {
                if (id == "size") return juce::String(juce::roundToInt(v)) + " ms";
                if (id == "density") return juce::String(v, 1) + " /s";
                if (id == "pitch") return juce::String(v, 1) + " st";
                if (id == "position") return juce::String(v * kRange, 2) + " s";
                return juce::String(juce::roundToInt(v * 100)) + " %"; };
            k.valueFromTextFunction = [id](const juce::String& t) {
                const double v = t.getDoubleValue();
                if (id == "size" || id == "density" || id == "pitch") return v;
                return id == "position" ? v / kRange : v / 100.0; };
            k.setDoubleClickReturnValue(true, p.params.getParameter(id)->convertFrom0to1(p.params.getParameter(id)->getDefaultValue()));
            k.updateText();
            addAndMakeVisible(k);
        }
        freeze.setButtonText(jp("フリーズ（音を止めて保持）"));
        freeze.setClickingTogglesState(true);
        freezeLink = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(p.params, "freeze", freeze);
        addAndMakeVisible(freeze);
        addAndMakeVisible(wave);
        setSize(860, 440);
        startTimerHz(30);
    }
    ~Editor() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff0f6f62), 0, 0, juce::Colour(0xff164a86), (float) getWidth(), (float) getHeight(), false));
        g.fillAll();
        g.setColour(juce::Colours::white);
        g.setFont(font(22.0f, juce::Font::bold));
        g.drawText("SimpleGrain", 14, 8, 200, 32, juce::Justification::centredLeft);

        const char* titles[] = { "粒のかたち", "取り出す場所", "出力", "しずく" };
        const juce::Rectangle<int> panels[] = { { 10, 225, 270, 205 }, { 290, 225, 270, 205 }, { 570, 225, 180, 205 }, { 760, 225, 90, 205 } };
        for (int i = 0; i < 4; ++i)
        {
            g.setColour(juce::Colours::white.withAlpha(0.10f));
            g.fillRoundedRectangle(panels[i].toFloat(), 14.0f);
            g.setColour(juce::Colours::white.withAlpha(0.25f));
            g.drawRoundedRectangle(panels[i].toFloat(), 14.0f, 1.0f);
            g.setColour(kMint);
            g.setFont(font(14.0f, juce::Font::bold));
            g.drawText(jp(titles[i]), panels[i].withHeight(30), juce::Justification::centred);
        }
        for (const auto& k : kInfo)
        {
            g.setColour(juce::Colours::white);
            g.setFont(font(15.0f, juce::Font::bold));
            g.drawText(jp(k.name), k.x, 258, 90, 20, juce::Justification::centred);
            g.setColour(juce::Colours::white.withAlpha(0.7f));
            g.setFont(font(11.0f));
            g.drawText(jp(k.hint), k.x, 398, 90, 18, juce::Justification::centred);
        }
    }
    void resized() override
    {
        freeze.setBounds(630, 10, 220, 30);
        wave.setBounds(10, 48, 840, 166);
        for (int i = 0; i < 9; ++i) knobs[i].setBounds(kInfo[i].x, 280, 90, 116);
    }

private:
    void timerCallback() override { wave.repaint(); }

    GlassLook look;
    Wave wave;
    juce::Slider knobs[9];
    juce::TextButton freeze;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> links[9];
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> freezeLink;
};

juce::AudioProcessorEditor* SimpleGrain::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SimpleGrain(); }
