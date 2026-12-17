#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>

// Grade: 64 semicolcheias = 4 compassos
struct Note { int pitch, start, len; };
struct Song { std::array<Note, 64> mel {}; std::array<Note, 16> chord {}; int nm = 0, nc = 0; };
struct Cfg  { int melSeed, chordSeed, key, scale, octave, sevenths, style; float density; };

static Song makeSong (const Cfg& c)
{
    static const int sc[4][7] = { {0,2,3,5,7,8,11}, {0,2,3,5,7,8,10}, {0,1,3,5,7,8,10}, {0,2,4,5,7,9,11} };
    // 0 = Trap, 1 = Drill, 2 = R&B
    static const int prog[3][4][4] = {
        { {0,5,2,6}, {0,0,5,4}, {0,3,4,0}, {0,5,3,4} },
        { {0,5,4,4}, {0,0,5,6}, {0,3,5,4}, {0,6,5,4} },
        { {3,4,2,5}, {0,3,6,2}, {5,3,0,4}, {1,4,0,5} } };
    static const char* rhythm[3][4] = {
        { "x..x..x.x...x...", "x.....x.x.....x.", "x.x...x...x.x...", "x...x.x.....x.xx" },
        { "x..x..x...x..x..", "x..x....x..x..x.", "x.....x..x..x...", "x..x..x.x..x.x.." },
        { "x...x..x..x.....", "x.....x...x.x...", "..x.x...x..x....", "x..x....x.....x." } };
    auto pitch = [&] (int d, int base) { return base + c.key + 12 * (d / 7) + sc[c.scale][d % 7]; };
    Song s;
    juce::Random cr (c.chordSeed);
    const int p = cr.nextInt (4);
    const int sevenths = c.style == 2 ? 1 : c.sevenths;
    for (int bar = 0; bar < 4; ++bar)
        for (int v = 0; v < 3 + sevenths; ++v)
            s.chord[(size_t) s.nc++] = { pitch (prog[c.style][p][bar] + 2 * v, 48), bar * 16, 16 };

    juce::Random base (c.melSeed);
    const int r1 = base.nextInt (4), r2 = base.nextInt (4);
    int d = 7;
    for (int bar = 0; bar < 4; ++bar)
    {
        juce::Random r (c.melSeed + (bar == 2 ? 0 : bar) * 7919);   // compasso 3 repete o motivo do 1
        if (bar == 2) d = 7;
        const char* pat = rhythm[c.style][bar % 2 == 0 ? r1 : r2];
        for (int i = 0; i < 16; ++i)
        {
            const bool keep = r.nextFloat() < c.density, extra = r.nextFloat() < (c.density - 0.6f) * 0.6f;
            if (! ((pat[i] == 'x' && (keep || i == 0)) || (extra && i % 2 == 0))) continue;
            d = juce::jlimit (2, 13, d + r.nextInt (5) - 2);
            if (i % 8 == 0)                                          // tempo forte: nota do acorde
                for (int off : { 0, 1, -1, 2, -2 })
                {
                    const int rel = (d + off - prog[c.style][p][bar] + 14) % 7;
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

    std::atomic<int> melSeed { 1 }, chordSeed { 2 }, key { 7 }, scale { 0 }, octave { 0 }, sevenths { 0 }, chordsOn { 1 }, step { -1 },
                     style { 0 }, autoInt { 1 }, sound { 0 };
    std::atomic<double> tempo { 140.0 };
    std::atomic<float> volume { 1.0f };
    std::atomic<float> density { 0.75f };
    // automático: BPM acima do típico do estilo = menos notas; abaixo = mais notas
    float intensity() const
    {
        if (autoInt == 0) return density;
        const float base[3] = { 0.75f, 0.70f, 0.60f }, typical[3] = { 140.0f, 142.0f, 90.0f };
        const int st = style;
        return juce::jlimit (0.35f, 0.95f, base[st] + (typical[st] - (float) tempo.load()) / typical[st] * 0.6f);
    }
    Song song() const { return makeSong ({ melSeed, chordSeed, key, scale, octave, sevenths, style, intensity() }); }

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
        tempo = bpm;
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
                    if (want[n] && ! held[n]) { midi.addEvent (juce::MidiMessage::noteOn (1, (int) n, 0.75f), i); held[n] = true; age[n] = 0; }
                }
                last = now; step = now;
            }
            float out = 0;
            for (size_t n = 0; n < 128; ++n)
            {
                if (! held[n] && level[n] < 0.001f) continue;
                const int snd = sound;
                const float attack = snd == 2 ? 0.0002f : snd == 3 ? 0.001f : 0.01f;
                level[n] += ((held[n] ? 1.0f : 0.0f) - level[n]) * (held[n] ? attack : 0.0004f);
                const double t = age[n]++ / rate, two = juce::MathConstants<double>::twoPi;
                phase[n] += juce::MidiMessage::getMidiNoteInHertz ((int) n) / rate;
                if (phase[n] >= 1000.0) phase[n] -= 1000.0;
                const double w = two * phase[n];
                double v;
                if (snd == 0)      v = (std::sin (w) + 0.4 * std::sin (2 * w) + 0.2 * std::sin (3 * w)) * std::exp (-3.0 * t);   // pluck
                else if (snd == 1) v = std::sin (w + 2.0 * std::exp (-4.0 * t) * std::sin (3.5 * w)) * std::exp (-1.5 * t);      // sino
                else if (snd == 2) v = (std::sin (w) + std::sin (w * 1.005) + 0.3 * std::sin (w * 2.0)) * 0.5;                    // pad
                else               v = std::sin (w + 0.3 * std::sin (two * 5.0 * t)) + 0.1 * std::sin (3 * w);                    // flauta
                out += (float) v * level[n] * 0.08f;
            }
            for (int ch = 0; ch < audio.getNumChannels(); ++ch) audio.setSample (ch, i, out * volume.load());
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
        o.writeFloat (density); o.writeInt (style); o.writeInt (autoInt); o.writeInt (sound);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (size < 32) return;
        juce::MemoryInputStream in (data, (size_t) size, false);
        melSeed = in.readInt(); chordSeed = in.readInt();
        key = juce::jlimit (0, 11, in.readInt()); scale = juce::jlimit (0, 3, in.readInt());
        octave = juce::jlimit (-1, 1, in.readInt()); sevenths = juce::jlimit (0, 1, in.readInt());
        chordsOn = in.readInt(); density = in.readFloat();
        if (in.getNumBytesRemaining() >= 12)
        {
            style = juce::jlimit (0, 2, in.readInt()); autoInt = in.readInt(); sound = juce::jlimit (0, 3, in.readInt());
        }
    }

private:
    double rate = 44100; int last = -1;
    std::array<bool, 128> held {};
    std::array<float, 128> level {};
    std::array<double, 128> phase {}, age {};
};

static const juce::Colour bg (0xff020817), panel (0xff06132b), accent (0xff007bff), neon (0xff00d5ff);

static void glowBox (juce::Graphics& g, juce::Rectangle<float> r, float strength)
{
    g.setColour (panel); g.fillRoundedRectangle (r, 8.0f);
    for (int i = 3; i > 0; --i)
    {
        g.setColour (accent.withAlpha (strength * 0.12f));
        g.drawRoundedRectangle (r, 8.0f, (float) i * 2.5f);
    }
    g.setColour (accent.withAlpha (0.35f + strength * 0.5f));
    g.drawRoundedRectangle (r, 8.0f, 1.0f);
}

struct NeonLook : juce::LookAndFeel_V4
{
    NeonLook()
    {
        setColour (juce::ComboBox::backgroundColourId, panel);
        setColour (juce::ComboBox::outlineColourId, accent.withAlpha (0.6f));
        setColour (juce::ComboBox::textColourId, neon);
        setColour (juce::ComboBox::arrowColourId, neon);
        setColour (juce::PopupMenu::backgroundColourId, panel);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, accent);
        setColour (juce::TextButton::textColourOffId, neon);
        setColour (juce::ToggleButton::textColourId, neon);
        setColour (juce::ToggleButton::tickColourId, neon);
        setColour (juce::Slider::thumbColourId, neon);
        setColour (juce::Slider::trackColourId, accent);
        setColour (juce::Slider::rotarySliderFillColourId, neon);
        setColour (juce::Slider::rotarySliderOutlineColourId, panel.brighter (0.2f));
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        const bool main = b.getButtonText() == "GERAR";
        glowBox (g, b.getLocalBounds().toFloat().reduced (3.0f), down ? 1.0f : over ? 0.8f : main ? 0.7f : 0.15f);
    }
};

struct Editor : juce::AudioProcessorEditor, private juce::Timer
{
    Processor& p;
    NeonLook look;
    juce::Slider volume;
    juce::TextButton dice { "SORTEAR" }, prev { "<" }, next { ">" };
    juce::ComboBox key, scale, octave, style, sound, favs;
    juce::ToggleButton autoInt { "Auto (BPM)" };
    juce::TextButton save { "Salvar favorito" };
    juce::Slider density;
    juce::ToggleButton sevenths { "Acordes com 7a" }, chordsOn { "Tocar acordes" };
    juce::TextButton newMel { "GERAR" }, newChords { "NOVOS ACORDES" },
                     dragMel { "Arrastar melodia" }, dragChords { "Arrastar acordes" };

    Editor (Processor& proc) : AudioProcessorEditor (proc), p (proc)
    {
        setLookAndFeel (&look);
        key.addItemList ({ "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 1);
        scale.addItemList ({ "Menor harmonica", "Menor natural", "Frigia", "Maior" }, 1);
        octave.addItemList ({ "Oitava grave", "Oitava media", "Oitava aguda" }, 1);
        style.addItemList ({ "Trap", "Drill", "R&B" }, 1);
        sound.addItemList ({ "Pluck", "Sino", "Pad", "Flauta" }, 1);
        style.setSelectedId (p.style + 1); sound.setSelectedId (p.sound + 1);
        style.onChange = [this] { p.style = style.getSelectedId() - 1; };
        sound.onChange = [this] { p.sound = sound.getSelectedId() - 1; };
        autoInt.setToggleState (p.autoInt != 0, juce::dontSendNotification);
        autoInt.onClick = [this] { p.autoInt = autoInt.getToggleState() ? 1 : 0; };
        save.onClick = [this] { saveFav(); };
        favs.onChange = [this] { loadFav (favs.getSelectedId() - 1); };
        refreshFavs();
        for (auto* c : std::initializer_list<juce::Component*> { &style, &sound, &favs, &autoInt, &save })
            addAndMakeVisible (c);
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
        volume.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        volume.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        volume.setRange (0.0, 1.0); volume.setValue (p.volume.load());
        volume.onValueChange = [this] { p.volume = (float) volume.getValue(); };
        dice.onClick = [this] { newMel.onClick(); newChords.onClick(); };
        auto move = [this] (int d)
        {
            const int n = favs.getNumItems();
            if (n > 0) favs.setSelectedItemIndex ((juce::jmax (favs.getSelectedItemIndex(), d > 0 ? -1 : 0) + d + n) % n);
        };
        prev.onClick = [move] { move (-1); };
        next.onClick = [move] { move (1); };
        for (auto* c : std::initializer_list<juce::Component*> { &volume, &dice, &prev, &next })
            addAndMakeVisible (c);
        dragMel.addMouseListener (this, false); dragChords.addMouseListener (this, false);
        for (auto* c : std::initializer_list<juce::Component*> { &key, &scale, &octave, &density, &sevenths, &chordsOn,
                                                                &newMel, &newChords, &dragMel, &dragChords })
            addAndMakeVisible (c);
        setSize (900, 600);
        startTimerHz (30);
    }
    ~Editor() override { setLookAndFeel (nullptr); }
    void timerCallback() override
    {
        density.setEnabled (p.autoInt == 0);
        if (p.autoInt != 0) density.setValue (p.intensity(), juce::dontSendNotification);
        repaint();
    }

    static juce::File favFile()
    {
        return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("Melodia/favoritos.txt");
    }
    static juce::StringArray readFavs()
    {
        juce::StringArray a;
        a.addLines (favFile().loadFileAsString());
        a.removeEmptyStrings();
        return a;
    }
    void refreshFavs()
    {
        favs.clear (juce::dontSendNotification);
        const int n = readFavs().size();
        for (int i = 0; i < n; ++i) favs.addItem ("Favorito " + juce::String (i + 1), i + 1);
        favs.setTextWhenNothingSelected ("Meus favoritos");
        favs.setTextWhenNoChoicesAvailable ("Nenhum salvo");
    }
    void saveFav()
    {
        juce::StringArray v;
        for (int x : { p.melSeed.load(), p.chordSeed.load(), p.key.load(), p.scale.load(), p.octave.load(),
                       p.sevenths.load(), p.style.load(), p.sound.load() }) v.add (juce::String (x));
        v.add (juce::String (p.intensity()));
        auto all = readFavs();
        all.add (v.joinIntoString (";"));
        favFile().getParentDirectory().createDirectory();
        if (favFile().replaceWithText (all.joinIntoString ("\n"))) refreshFavs();
    }
    void loadFav (int index)
    {
        const auto all = readFavs();
        if (index < 0 || index >= all.size()) return;
        const auto v = juce::StringArray::fromTokens (all[index], ";", "");
        if (v.size() < 9) return;
        p.melSeed = v[0].getIntValue(); p.chordSeed = v[1].getIntValue();
        p.density = v[8].getFloatValue(); p.autoInt = 0;   // mantém a melodia igual em qualquer BPM
        key.setSelectedId (v[2].getIntValue() + 1); scale.setSelectedId (v[3].getIntValue() + 1);
        octave.setSelectedId (v[4].getIntValue() + 2); style.setSelectedId (v[6].getIntValue() + 1);
        sound.setSelectedId (v[7].getIntValue() + 1);
        p.sevenths = v[5].getIntValue(); sevenths.setToggleState (p.sevenths != 0, juce::dontSendNotification);
        autoInt.setToggleState (false, juce::dontSendNotification);
        density.setValue (p.density, juce::dontSendNotification);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (bg);
        glowBox (g, { 8, 8, 884, 84 }, 0.1f);
        glowBox (g, { 8, 100, 196, 492 }, 0.1f);
        glowBox (g, { 212, 100, 680, 492 }, 0.1f);
        g.setColour (neon); g.setFont (juce::Font (32.0f, juce::Font::bold));
        g.drawText ("MELODY GENERATOR", 28, 20, 360, 38, juce::Justification::left);
        g.setFont (14.0f);
        g.drawText ("GERADOR DE MELODIAS", 28, 58, 300, 20, juce::Justification::left);
        g.drawText ("PRESET", 420, 14, 260, 18, juce::Justification::centred);
        g.drawText ("VOLUME", 800, 12, 80, 16, juce::Justification::centred);
        const char* labels[] = { "ESTILO", "ESCALA", "TONALIDADE", "SOM", "OITAVA", "INTENSIDADE" };
        for (int i = 0; i < 6; ++i) g.drawText (labels[i], 24, 114 + i * 62, 160, 18, juce::Justification::left);

        const auto s = p.song();
        int lo = 127, hi = 0;
        auto range = [&] (const Note& n) { lo = juce::jmin (lo, n.pitch); hi = juce::jmax (hi, n.pitch); };
        for (int i = 0; i < s.nm; ++i) range (s.mel[(size_t) i]);
        for (int i = 0; i < s.nc; ++i) range (s.chord[(size_t) i]);
        lo -= 1; hi += 1;
        const float top = 180, h = 340, left = 270, w = 608, row = h / (float) (hi - lo + 1), col = w / 64.0f;
        glowBox (g, { 224, 172, 660, 356 }, 0.25f);
        static const char* names[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        g.setFont (juce::jmin (11.0f, row + 2));
        for (int n = lo; n <= hi; ++n)
        {
            const float y = top + (float) (hi - n) * row;
            const bool black = juce::MidiMessage::isMidiNoteBlack (n);
            g.setColour (black ? bg : juce::Colour (0xff9fcfff));
            g.fillRect (230.0f, y, 36.0f, row - 1);
            g.setColour (black ? neon : bg);
            if (n % 12 == 0) g.drawText (names[0] + juce::String (n / 12), 232, (int) y, 32, (int) row, juce::Justification::right);
        }
        for (int b = 0; b <= 16; ++b)
        {
            g.setColour (accent.withAlpha (b % 4 == 0 ? 0.45f : 0.15f));
            g.fillRect (left + b * col * 4, top, 1.0f, h);
        }
        auto draw = [&] (const Note& n, juce::Colour c)
        {
            const juce::Rectangle<float> r (left + n.start * col + 1, top + (hi - n.pitch) * row + 1,
                                            n.len * col - 2, juce::jmax (4.0f, row - 2));
            g.setColour (c.withAlpha (0.25f)); g.fillRoundedRectangle (r.expanded (3.0f), 4.0f);
            g.setColour (c); g.fillRoundedRectangle (r, 2.0f);
        };
        for (int i = 0; i < s.nc; ++i) draw (s.chord[(size_t) i], accent);
        for (int i = 0; i < s.nm; ++i) draw (s.mel[(size_t) i], neon);
        if (p.step >= 0)
        {
            g.setColour (juce::Colours::white);
            g.fillRect (left + p.step * col, top, 2.0f, h);
        }
    }

    void resized() override
    {
        prev.setBounds (420, 36, 40, 38); favs.setBounds (462, 39, 176, 32); next.setBounds (640, 36, 40, 38);
        save.setBounds (686, 36, 110, 38); volume.setBounds (812, 30, 56, 56);
        juce::Component* left[] = { &style, &scale, &key, &sound, &octave };
        for (int i = 0; i < 5; ++i) left[i]->setBounds (24, 134 + i * 62, 164, 32);
        density.setBounds (20, 444, 172, 26); autoInt.setBounds (22, 474, 166, 26);
        sevenths.setBounds (22, 510, 166, 26); chordsOn.setBounds (22, 544, 166, 26);
        newMel.setBounds (370, 110, 260, 54); dice.setBounds (640, 110, 110, 54);
        newChords.setBounds (224, 538, 210, 44); dragMel.setBounds (449, 538, 210, 44); dragChords.setBounds (674, 538, 210, 44);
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
