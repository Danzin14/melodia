#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>

// 32 colcheias = 4 compassos. -1 = pausa
using Melody = std::array<int, 32>;

static Melody makeMelody (int seed, int key, int scale, float density)
{
    static const int scales[3][7] = { {0,2,3,5,7,8,11}, {0,2,3,5,7,8,10}, {0,2,4,5,7,9,11} };
    juce::Random r (seed);
    Melody m;
    int degree = 7;
    for (int i = 0; i < 32; ++i)
    {
        if (i == 16) { r.setSeed (seed); degree = 7; }        // repete o motivo
        const bool play = r.nextFloat() < density || i % 16 == 0;
        degree = juce::jlimit (0, 14, degree + r.nextInt (5) - 2);
        if (i % 16 == 0) degree = 7;                          // começa na tônica
        if (i >= 28) degree = i < 30 ? 9 : 7;                 // final resolvido
        m[(size_t) i] = play ? 60 + key + 12 * (degree / 7 - 1) + scales[scale][degree % 7] : -1;
    }
    return m;
}

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)) {}

    std::atomic<int> seed { 1 }, key { 7 }, scale { 0 };
    std::atomic<float> density { 0.6f };
    Melody melody() const { return makeMelody (seed, key, scale, density); }

    void prepareToPlay (double r, int) override { rate = r; env = 0; current = -1; lastStep = -1; }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        audio.clear(); midi.clear();
        double ppq = 0, bpm = 140; bool playing = false;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition())
            {
                playing = pos->getIsPlaying();
                ppq = pos->getPpqPosition().orFallback (0.0);
                bpm = pos->getBpm().orFallback (140.0);
            }
        const auto notes = melody();
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const double p = ppq + i * bpm / 60.0 / rate;
            const int step = playing && p >= 0 ? (int) (p * 2.0) % 32 : -1;
            if (step != lastStep)
            {
                if (current >= 0) midi.addEvent (juce::MidiMessage::noteOff (1, current), i);
                current = step >= 0 ? notes[(size_t) step] : -1;
                if (current >= 0)
                {
                    midi.addEvent (juce::MidiMessage::noteOn (1, current, 0.8f), i);
                    freq = juce::MidiMessage::getMidiNoteInHertz (current);
                    env = 1.0f;
                }
                lastStep = step;
            }
            phase = std::fmod (phase + freq / rate, 1.0);     // som de prévia (triângulo)
            const float s = (float) (4.0 * std::abs (phase - 0.5) - 1.0) * env * 0.2f;
            env *= (float) std::exp (-4.0 / rate);
            for (int c = 0; c < audio.getNumChannels(); ++c) audio.setSample (c, i, s);
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Melodia"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& d) override
    {
        juce::MemoryOutputStream o (d, false);
        o.writeInt (seed); o.writeInt (key); o.writeInt (scale); o.writeFloat (density);
    }
    void setStateInformation (const void* d, int n) override
    {
        if (n < 16) return;
        juce::MemoryInputStream in (d, (size_t) n, false);
        seed = in.readInt(); key = juce::jlimit (0, 11, in.readInt());
        scale = juce::jlimit (0, 2, in.readInt()); density = in.readFloat();
    }

private:
    double rate = 44100, phase = 0, freq = 440;
    float env = 0;
    int current = -1, lastStep = -1;
};

struct Editor : juce::AudioProcessorEditor
{
    Processor& p;
    juce::ComboBox key, scale;
    juce::Slider density;
    juce::TextButton generate { "Gerar melodia" }, drag { "Arraste o MIDI daqui" };

    Editor (Processor& proc) : AudioProcessorEditor (proc), p (proc)
    {
        key.addItemList ({ "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 1);
        scale.addItemList ({ "Menor harmonica", "Menor natural", "Maior" }, 1);
        key.setSelectedId (p.key + 1); scale.setSelectedId (p.scale + 1);
        density.setRange (0.2, 1.0); density.setValue (p.density);
        density.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        key.onChange = [this] { p.key = key.getSelectedId() - 1; };
        scale.onChange = [this] { p.scale = scale.getSelectedId() - 1; };
        density.onValueChange = [this] { p.density = (float) density.getValue(); };
        generate.onClick = [this] { p.seed = juce::Random::getSystemRandom().nextInt(); };
        drag.addMouseListener (this, false);
        for (auto* c : std::initializer_list<juce::Component*> { &key, &scale, &density, &generate, &drag })
            addAndMakeVisible (c);
        setSize (360, 240);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1d1a24));
        g.setColour (juce::Colours::white);
        g.drawText ("Densidade", 20, 62, 100, 24, juce::Justification::left);
    }

    void resized() override
    {
        key.setBounds (20, 20, 90, 30); scale.setBounds (120, 20, 220, 30);
        density.setBounds (110, 62, 230, 24);
        generate.setBounds (20, 104, 320, 50); drag.setBounds (20, 170, 320, 50);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (e.eventComponent != &drag || juce::DragAndDropContainer::isDragAndDropActive()) return;
        juce::MidiMessageSequence seq;
        const auto m = p.melody();
        for (int i = 0; i < 32; ++i)
            if (m[(size_t) i] >= 0)
            {
                seq.addEvent (juce::MidiMessage::noteOn (1, m[(size_t) i], 0.8f), i * 480);
                seq.addEvent (juce::MidiMessage::noteOff (1, m[(size_t) i]), (i + 1) * 480);
            }
        seq.updateMatchedPairs();
        juce::MidiFile file;
        file.setTicksPerQuarterNote (960);
        file.addTrack (seq);
        auto out = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("melodia.mid");
        out.deleteFile();
        if (auto stream = out.createOutputStream()) file.writeTo (*stream);
        else return;
        juce::DragAndDropContainer::performExternalDragDropOfFiles ({ out.getFullPathName() }, false, this);
    }
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
