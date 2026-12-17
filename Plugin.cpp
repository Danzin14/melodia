#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>

// Grade: 64 semicolcheias = 4 compassos
struct Note { int pitch, start, len; };
struct Song { std::array<Note, 64> mel {}; std::array<Note, 16> chord {}; int nm = 0, nc = 0; };
struct Cfg  { int melSeed, chordSeed, key, scale, octave, sevenths; float density; };

static Song makeSong (const Cfg& c)
{
    static const int sc[4][7] = { {0,2,3,5,7,8,11}, {0,2,3,5,7,8,10}, {0,1,3,5,7,8,10}, {0,2,4,5,7,9,11} };
    static const int prog[6][4] = { {0,5,2,6}, {0,3,4,0}, {0,5,3,4}, {0,0,5,4}, {0,6,5,4}, {0,3,5,4} };
    static const char* rhythm[5] = { "x..x..x.x...x...", "x.....x.x.....x.", "x.x...x...x.x...",
                                     "x..x..x...x..x..", "x...x.x.....x.xx" };
    auto pitch = [&] (int d, int base) { return base + c.key + 12 * (d / 7) + sc[c.scale][d % 7]; };
    Song s;
    juce::Random cr (c.chordSeed);
    const int p = cr.nextInt (6);
    for (int bar = 0; bar < 4; ++bar)
        for (int v = 0; v < 3 + c.sevenths; ++v)
            s.chord[(size_t) s.nc++] = { pitch (prog[p][bar] + 2 * v, 48), bar * 16, 16 };

    juce::Random base (c.melSeed);
    const int r1 = base.nextInt (5), r2 = base.nextInt (5);
    int d = 7;
    for (int bar = 0; bar < 4; ++bar)
    {
        juce::Random r (c.melSeed + (bar == 2 ? 0 : bar) * 7919);   // compasso 3 repete o motivo do 1
        if (bar == 2) d = 7;
        const char* pat = rhythm[bar % 2 == 0 ? r1 : r2];
        for (int i = 0; i < 16; ++i)
        {
            const bool keep = r.nextFloat() < c.density, extra = r.nextFloat() < (c.density - 0.6f) * 0.6f;
            if (! ((pat[i] == 'x' && (keep || i == 0)) || (extra && i % 2 == 0))) continue;
            d = juce::jlimit (2, 13, d + r.nextInt (5) - 2);
            if (i % 8 == 0)                                          // tempo forte: nota do acorde
                for (int off : { 0, 1, -1, 2, -2 })
                {
                    const int rel = (d + off - prog[p][bar] + 14) % 7;
                    if (rel == 0 || rel == 2 || rel == 4) { d += off; break; }
                }
            s.mel[(size_t) s.nm++] = { pitch (d, 60 + 12 * c.octave), bar * 16 + i, 1 };
        }
    }
    for (int i = 0; i < s.nm; ++i)
    {
        const int next = i + 1 < s.nm ? s.mel[(size_t) i + 1].start : 64;
        s.mel[(size_t) i].len = juce::jmin (6, next - s.mel[(size_t) i].start);
    }
    if (s.nm > 1) s.mel[(size_t) s.nm - 1].pitch = pitch (7, 60 + 12 * c.octave);   // termina na tônica
    return s;
}

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)) {}

    std::atomic<int> melSeed { 1 }, chordSeed { 2 }, key { 7 }, scale { 0 }, octave { 0 }, sevenths { 0 }, chordsOn { 1 }, step { -1 };
    std::atomic<float> density { 0.75f };
    Song song() const { return makeSong ({ melSeed, chordSeed, key, scale, octave, sevenths, density }); }

    void prepareToPlay (double r, int) override { rate = r; last = -1; held.fill (false); level.fill (0); phase.fill (0); }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        audio.clear(); midi.clear();
        double ppq = 0, bpm = 140; bool playing = false;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition())
            {
                playing = pos->getIsPlaying();
                ppq = pos->getPpqPosition().orFallback (0.0);
                bpm = pos->getBpm().orFallback (140.0);
            }
        const auto s = song();
        const bool chords = chordsOn != 0;
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const double p = ppq + i * bpm / 60.0 / rate;
            const int now = playing && p >= 0 ? (int) (p * 4.0) % 64 : -1;
            if (now != last)
            {
                std::array<bool, 128> want {}, hit {};
                auto scan = [&] (const Note& n)
                {
                    if (now >= n.start && now < n.start + n.len) want[(size_t) n.pitch] = true;
                    if (now == n.start) hit[(size_t) n.pitch] = true;
                };
                for (int k = 0; k < s.nm; ++k) scan (s.mel[(size_t) k]);
                if (chords) for (int k = 0; k < s.nc; ++k) scan (s.chord[(size_t) k]);
                for (size_t n = 0; n < 128; ++n)
                {
                    if (held[n] && (! want[n] || hit[n])) { midi.addEvent (juce::MidiMessage::noteOff (1, (int) n), i); held[n] = false; }
                    if (want[n] && ! held[n]) { midi.addEvent (juce::MidiMessage::noteOn (1, (int) n, 0.75f), i); held[n] = true; }
                }
                last = now; step = now;
            }
            float out = 0;
            for (size_t n = 0; n < 128; ++n)
            {
                if (! held[n] && level[n] < 0.001f) continue;
                level[n] += ((held[n] ? 1.0f : 0.0f) - level[n]) * (held[n] ? 0.004f : 0.0008f);
                phase[n] = std::fmod (phase[n] + juce::MidiMessage::getMidiNoteInHertz ((int) n) / rate, 1.0);
                out += (float) std::sin (phase[n] * juce::MathConstants<double>::twoPi) * level[n] * 0.1f;
            }
            for (int ch = 0; ch < audio.getNumChannels(); ++ch) audio.setSample (ch, i, out);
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

    void getStateInformation (juce::MemoryBlock& data) override
    {
        juce::MemoryOutputStream o (data, false);
        for (int v : { melSeed.load(), chordSeed.load(), key.load(), scale.load(), octave.load(), sevenths.load(), chordsOn.load() }) o.writeInt (v);
        o.writeFloat (density);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (size < 32) return;
        juce::MemoryInputStream in (data, (size_t) size, false);
        melSeed = in.readInt(); chordSeed = in.readInt();
        key = juce::jlimit (0, 11, in.readInt()); scale = juce::jlimit (0, 3, in.readInt());
        octave = juce::jlimit (-1, 1, in.readInt()); sevenths = juce::jlimit (0, 1, in.readInt());
        chordsOn = in.readInt(); density = in.readFloat();
    }

private:
    double rate = 44100; int last = -1;
    std::array<bool, 128> held {};
    std::array<float, 128> level {};
    std::array<double, 128> phase {};
};

static const juce::Colour bg (0xff121018), panel (0xff1e1b29), accent (0xff9b6bff), gold (0xffffb454);

struct Editor : juce::AudioProcessorEditor, private juce::Timer
{
    Processor& p;
    juce::LookAndFeel_V4 look;
    juce::ComboBox key, scale, octave;
    juce::Slider density;
    juce::ToggleButton sevenths { "Acordes com 7a" }, chordsOn { "Tocar acordes" };
    juce::TextButton newMel { "NOVA MELODIA" }, newChords { "NOVOS ACORDES" },
                     dragMel { "Arrastar melodia" }, dragChords { "Arrastar acordes" };

    Editor (Processor& proc) : AudioProcessorEditor (proc), p (proc)
    {
        look.setColour (juce::TextButton::buttonColourId, panel);
        look.setColour (juce::ComboBox::backgroundColourId, panel);
        look.setColour (juce::PopupMenu::backgroundColourId, panel);
        look.setColour (juce::Slider::thumbColourId, accent);
        look.setColour (juce::Slider::trackColourId, accent);
        setLookAndFeel (&look);
        key.addItemList ({ "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 1);
        scale.addItemList ({ "Menor harmonica", "Menor natural", "Frigia", "Maior" }, 1);
        octave.addItemList ({ "Oitava grave", "Oitava media", "Oitava aguda" }, 1);
        key.setSelectedId (p.key + 1); scale.setSelectedId (p.scale + 1); octave.setSelectedId (p.octave + 2);
        density.setRange (0.3, 1.0); density.setValue (p.density);
        density.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        sevenths.setToggleState (p.sevenths != 0, juce::dontSendNotification);
        chordsOn.setToggleState (p.chordsOn != 0, juce::dontSendNotification);
        key.onChange = [this] { p.key = key.getSelectedId() - 1; };
        scale.onChange = [this] { p.scale = scale.getSelectedId() - 1; };
        octave.onChange = [this] { p.octave = octave.getSelectedId() - 2; };
        density.onValueChange = [this] { p.density = (float) density.getValue(); };
        sevenths.onClick = [this] { p.sevenths = sevenths.getToggleState() ? 1 : 0; };
        chordsOn.onClick = [this] { p.chordsOn = chordsOn.getToggleState() ? 1 : 0; };
        newMel.onClick = [this] { p.melSeed = juce::Random::getSystemRandom().nextInt (1000000); };
        newChords.onClick = [this] { p.chordSeed = juce::Random::getSystemRandom().nextInt (1000000); };
        newMel.setColour (juce::TextButton::buttonColourId, accent);
        newChords.setColour (juce::TextButton::buttonColourId, accent.darker (0.5f));
        dragMel.addMouseListener (this, false); dragChords.addMouseListener (this, false);
        for (auto* c : std::initializer_list<juce::Component*> { &key, &scale, &octave, &density, &sevenths, &chordsOn,
                                                                &newMel, &newChords, &dragMel, &dragChords })
            addAndMakeVisible (c);
        setSize (600, 440);
        startTimerHz (30);
    }
    ~Editor() override { setLookAndFeel (nullptr); }
    void timerCallback() override { repaint(); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (bg);
        g.setColour (juce::Colours::white); g.setFont (26.0f);
        g.drawText ("MELODIA", 20, 10, 200, 34, juce::Justification::left);
        g.setFont (14.0f);
        g.drawText ("Densidade", 20, 92, 90, 24, juce::Justification::left);
        const juce::Rectangle<float> roll (20, 130, 560, 190);
        g.setColour (panel); g.fillRoundedRectangle (roll, 8.0f);
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        for (int b = 1; b < 4; ++b) g.fillRect (roll.getX() + b * 140.0f, roll.getY(), 1.0f, roll.getHeight());
        const auto s = p.song();
        auto draw = [&] (const Note& n, juce::Colour col)
        {
            const float y = juce::jmap ((float) n.pitch, 46.0f, 100.0f, roll.getBottom() - 8, roll.getY() + 4);
            g.setColour (col);
            g.fillRoundedRectangle (roll.getX() + n.start * 8.75f + 1, y, n.len * 8.75f - 2, 5.0f, 2.0f);
        };
        for (int i = 0; i < s.nc; ++i) draw (s.chord[(size_t) i], accent.withAlpha (0.7f));
        for (int i = 0; i < s.nm; ++i) draw (s.mel[(size_t) i], gold);
        if (p.step >= 0)
        {
            g.setColour (juce::Colours::white.withAlpha (0.7f));
            g.fillRect (roll.getX() + p.step * 8.75f, roll.getY(), 2.0f, roll.getHeight());
        }
    }

    void resized() override
    {
        key.setBounds (20, 52, 80, 30); scale.setBounds (110, 52, 200, 30); octave.setBounds (320, 52, 140, 30);
        density.setBounds (110, 92, 190, 24); sevenths.setBounds (310, 92, 140, 24); chordsOn.setBounds (450, 92, 130, 24);
        newMel.setBounds (20, 332, 275, 46); newChords.setBounds (305, 332, 275, 46);
        dragMel.setBounds (20, 386, 275, 36); dragChords.setBounds (305, 386, 275, 36);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const bool mel = e.eventComponent == &dragMel;
        if (! mel && e.eventComponent != &dragChords) return;
        const auto s = p.song();
        juce::MidiMessageSequence seq;
        for (int i = 0; i < (mel ? s.nm : s.nc); ++i)
        {
            const Note n = mel ? s.mel[(size_t) i] : s.chord[(size_t) i];
            seq.addEvent (juce::MidiMessage::noteOn (1, n.pitch, 0.75f), n.start * 240);
            seq.addEvent (juce::MidiMessage::noteOff (1, n.pitch), (n.start + n.len) * 240);
        }
        seq.sort(); seq.updateMatchedPairs();
        juce::MidiFile file;
        file.setTicksPerQuarterNote (960);
        file.addTrack (seq);
        auto out = juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile (mel ? "melodia.mid" : "acordes.mid");
        out.deleteFile();
        if (auto stream = out.createOutputStream()) file.writeTo (*stream);
        else return;
        juce::DragAndDropContainer::performExternalDragDropOfFiles ({ out.getFullPathName() }, false, this);
    }
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
